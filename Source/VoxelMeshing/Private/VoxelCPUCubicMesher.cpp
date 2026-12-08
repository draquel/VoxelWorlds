// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCPUCubicMesher.h"
#include "VoxelMeshing.h"
#include "VoxelMaterialRegistry.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

static TAutoConsoleVariable<int32> CVarMeshCubicRowMasks(
	TEXT("voxel.Mesh.CubicRowMasks"),
	1,
	TEXT("A/B (G311): 1 = the cubic chunk pass builds its face masks from bit rows of the chunk's solid and occluding voxels, ")
	TEXT("made once in the array's order, and skips the slices with no face (default); 0 = every voxel and its neighbour read ")
	TEXT("for each of the 6 x ChunkSize slices, as before. The meshes are the same, bit for bit."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarMeshCubicRowMasksCheck(
	TEXT("voxel.Mesh.CubicRowMasksCheck"),
	0,
	TEXT("Diagnostic (G311): 1 = every cubic chunk pass is meshed a second time the other way (voxel.Mesh.CubicRowMasks) and the ")
	TEXT("two meshes compared array for array; the counts in voxel.Mesh.CubicStats, a difference logged. Doubles the cost."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarMeshCubicStageTimes(
	TEXT("voxel.Mesh.CubicStageTimes"),
	0,
	TEXT("Diagnostic (G311): 1 = the cubic chunk pass times its stages (the bit rows, the masks, the merge, the quads, the solid ")
	TEXT("count; per face direction, the boundary slices apart) for voxel.Mesh.CubicStats, at a small cost of its own."),
	ECVF_Default);

/**
 * One chunk pass's stage times in cycles (G311), gathered when voxel.Mesh.CubicStageTimes is 1 and added to the
 * process's counters at the pass's end.
 */
struct FVoxelCubicStageTimes
{
	/** The bit rows' build (the row path). */
	uint64 Rows = 0;
	/** The face masks per face direction: the non-boundary slices, the boundary slice. */
	uint64 Mask[6] = {};
	uint64 MaskBoundary[6] = {};
	/** The merge per face direction (the quads' emission in it): the non-boundary slices, the boundary slice. */
	uint64 Merge[6] = {};
	uint64 MergeBoundary[6] = {};
	/** The quads' attributes (EmitQuad, EmitMergedQuad: positions, normals, UVs, colours, AO), inside the merge. */
	uint64 Emit = 0;
	/** The solid voxels' count. */
	uint64 SolidCount = 0;
	/** The simple path's voxel loop (its quads in Emit). */
	uint64 SimpleLoop = 0;
	/** Slices looked at, and of them those with a face (the masks merged). */
	uint64 Slices = 0;
	uint64 SlicesWithFaces = 0;
	/** Quads emitted. */
	uint64 Quads = 0;
};

/**
 * The chunk's solid and occluding voxels as bit rows (G311). Row R = Y + Z * N holds bit X for the voxel (X, Y, Z). The
 * neighbours' planes the WholeChunk domain reads are held as rows of the plane's own layout: XPos[Z] bit Y, YPos[Z] bit X,
 * ZPos[Y] bit X (and the negative sides), set where the neighbour's voxel occludes; zero in the Interior domain and for
 * a missing neighbour (air, as FCubicPass reads them).
 */
struct FVoxelCubicRows
{
	int32 N = 0;
	uint64 Full = 0;
	const FVoxelData* Own = nullptr;
	TArray<uint64> Solid;
	TArray<uint64> Opaque;
	uint64 XPos[64] = {};
	uint64 XNeg[64] = {};
	uint64 YPos[64] = {};
	uint64 YNeg[64] = {};
	uint64 ZPos[64] = {};
	uint64 ZNeg[64] = {};
	/** The material table's non-occluding flags by MaterialID. */
	bool NonOccluding[256] = {};
	/** The solid voxels. */
	uint64 SolidCount = 0;
	/** An X face's visible bits per row (VisXFace's), and bit S set when its slice S has a face. */
	TArray<uint64> VisX;
	uint64 VisXSlices = 0;
	int32 VisXFace = -1;

	/**
	 * The visible faces of one face direction along a row: a solid voxel whose neighbour across the face is not an
	 * occluding solid while the voxel occludes (ShouldRenderFace: a face when the neighbour is air or either side is
	 * non-occluding).
	 * @param Face Face direction (0-5)
	 * @param Y The row's Y
	 * @param Z The row's Z
	 * @return Bit X set when the voxel (X, Y, Z) shows its face
	 */
	FORCEINLINE uint64 Visible(int32 Face, int32 Y, int32 Z) const
	{
		const int32 R = Y + Z * N;
		const uint64 S = Solid[R];
		if (S == 0)
		{
			return 0;
		}
		const uint64 O = Opaque[R];
		uint64 Across;
		switch (Face)
		{
		case 0: Across = (O >> 1) | (((XPos[Z] >> Y) & 1ull) << (N - 1)); break;
		case 1: Across = ((O << 1) & Full) | ((XNeg[Z] >> Y) & 1ull); break;
		case 2: Across = (Y + 1 < N) ? Opaque[R + 1] : YPos[Z]; break;
		case 3: Across = (Y > 0) ? Opaque[R - 1] : YNeg[Z]; break;
		case 4: Across = (Z + 1 < N) ? Opaque[R + N] : ZPos[Y]; break;
		default: Across = (Z > 0) ? Opaque[R - N] : ZNeg[Y]; break;
		}
		return S & ~(O & Across);
	}

	/**
	 * The visible bits of an X face (0 or 1) for every row, and which of its slices have a face.
	 * @param Face 0 (+X) or 1 (-X)
	 */
	void PrepareXFace(int32 Face)
	{
		if (VisXFace == Face)
		{
			return;
		}
		VisXFace = Face;
		VisX.SetNumUninitialized(N * N);
		uint64 Any = 0;
		for (int32 Z = 0; Z < N; ++Z)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				const uint64 Bits = Visible(Face, Y, Z);
				VisX[Y + Z * N] = Bits;
				Any |= Bits;
			}
		}
		VisXSlices = Any;
	}
};

namespace VoxelCubicPassStats
{
	/** The passes' counters of one domain (G311): 0 Interior (the mesh jobs), 1 WholeChunk (the collision cooks), 2 seams. */
	struct FDomain
	{
		/** Passes and their cycles by path: [0] voxels, [1] rows. */
		int64 Passes[2] = {};
		uint64 Cycles[2] = {};
		/** Passes with no solid voxel, and with every voxel solid. */
		int64 Empty = 0;
		int64 AllSolid = 0;
		/** Passes that timed their stages, and the sums. */
		int64 Timed = 0;
		FVoxelCubicStageTimes Stages;
		/** voxel.Mesh.CubicRowMasksCheck's comparisons. */
		int64 Checked = 0;
		int64 Identical = 0;
	};

	static FCriticalSection Lock;
	static FDomain Domains[3];
	static const TCHAR* DomainNames[3] = { TEXT("interior (mesh jobs)"), TEXT("whole chunk (cooks)"), TEXT("face seams") };

	static void AddStages(FVoxelCubicStageTimes& Sum, const FVoxelCubicStageTimes& Add)
	{
		Sum.Rows += Add.Rows;
		for (int32 Face = 0; Face < 6; ++Face)
		{
			Sum.Mask[Face] += Add.Mask[Face];
			Sum.MaskBoundary[Face] += Add.MaskBoundary[Face];
			Sum.Merge[Face] += Add.Merge[Face];
			Sum.MergeBoundary[Face] += Add.MergeBoundary[Face];
		}
		Sum.Emit += Add.Emit;
		Sum.SolidCount += Add.SolidCount;
		Sum.SimpleLoop += Add.SimpleLoop;
		Sum.Slices += Add.Slices;
		Sum.SlicesWithFaces += Add.SlicesWithFaces;
		Sum.Quads += Add.Quads;
	}

	static void RecordPass(int32 Domain, bool bRows, uint64 Cycles, uint32 SolidVoxels, int32 ChunkSize, const FVoxelCubicStageTimes* Stages)
	{
		FScopeLock ScopeLock(&Lock);
		FDomain& D = Domains[Domain];
		++D.Passes[bRows ? 1 : 0];
		D.Cycles[bRows ? 1 : 0] += Cycles;
		D.Empty += (SolidVoxels == 0) ? 1 : 0;
		D.AllSolid += (static_cast<int64>(SolidVoxels) == static_cast<int64>(ChunkSize) * ChunkSize * ChunkSize) ? 1 : 0;
		if (Stages)
		{
			++D.Timed;
			AddStages(D.Stages, *Stages);
		}
	}

	static void RecordCheck(int32 Domain, bool bIdentical)
	{
		FScopeLock ScopeLock(&Lock);
		++Domains[Domain].Checked;
		Domains[Domain].Identical += bIdentical ? 1 : 0;
	}

	static double Ms(uint64 Cycles)
	{
		return FPlatformTime::ToMilliseconds64(Cycles);
	}

	static void Log(bool bReset)
	{
		FDomain Copy[3];
		{
			FScopeLock ScopeLock(&Lock);
			for (int32 Index = 0; Index < 3; ++Index)
			{
				Copy[Index] = Domains[Index];
				if (bReset)
				{
					Domains[Index] = FDomain();
				}
			}
		}
		for (int32 Index = 0; Index < 3; ++Index)
		{
			const FDomain& D = Copy[Index];
			const int64 Passes = D.Passes[0] + D.Passes[1];
			if (Passes == 0)
			{
				continue;
			}
			const auto PerPass = [](uint64 Cycles, int64 Count) { return Count > 0 ? Ms(Cycles) / static_cast<double>(Count) : 0.0; };
			UE_LOG(LogVoxelMeshing, Log, TEXT("voxel.Mesh.CubicStats %s: %lld passes, %.2f ms a pass, %.2f thread-seconds (rows %lld at %.2f ms, voxels %lld at %.2f ms); no solid voxel %lld, every voxel solid %lld; checked %lld, identical %lld, different %lld"),
				DomainNames[Index], Passes, PerPass(D.Cycles[0] + D.Cycles[1], Passes), Ms(D.Cycles[0] + D.Cycles[1]) / 1000.0,
				D.Passes[1], PerPass(D.Cycles[1], D.Passes[1]), D.Passes[0], PerPass(D.Cycles[0], D.Passes[0]), D.Empty, D.AllSolid,
				D.Checked, D.Identical, D.Checked - D.Identical);
			if (D.Timed > 0)
			{
				const FVoxelCubicStageTimes& S = D.Stages;
				uint64 Mask = 0, MaskB = 0, Merge = 0, MergeB = 0;
				FString PerFace;
				for (int32 Face = 0; Face < 6; ++Face)
				{
					Mask += S.Mask[Face];
					MaskB += S.MaskBoundary[Face];
					Merge += S.Merge[Face];
					MergeB += S.MergeBoundary[Face];
					static const TCHAR* FaceNames[6] = { TEXT("+X"), TEXT("-X"), TEXT("+Y"), TEXT("-Y"), TEXT("+Z"), TEXT("-Z") };
					PerFace += FString::Printf(TEXT(" %s %.2f/%.2f"), FaceNames[Face], PerPass(S.Mask[Face] + S.MaskBoundary[Face], D.Timed),
						PerPass(S.Merge[Face] + S.MergeBoundary[Face], D.Timed));
				}
				UE_LOG(LogVoxelMeshing, Log, TEXT("voxel.Mesh.CubicStats %s stages (%lld timed passes, ms a pass): rows %.3f, masks %.3f (boundary slices %.3f), merge %.3f (boundary slices %.3f; the quads' attributes %.3f), solid count %.3f, simple loop %.3f; slices %.1f, with a face %.1f; quads %.0f; masks/merge per face:%s"),
					DomainNames[Index], D.Timed, PerPass(S.Rows, D.Timed), PerPass(Mask + MaskB, D.Timed), PerPass(MaskB, D.Timed),
					PerPass(Merge + MergeB, D.Timed), PerPass(MergeB, D.Timed), PerPass(S.Emit, D.Timed), PerPass(S.SolidCount, D.Timed),
					PerPass(S.SimpleLoop, D.Timed), static_cast<double>(S.Slices) / D.Timed, static_cast<double>(S.SlicesWithFaces) / D.Timed,
					static_cast<double>(S.Quads) / D.Timed, *PerFace);
			}
		}
		if (bReset)
		{
			UE_LOG(LogVoxelMeshing, Log, TEXT("voxel.Mesh.CubicStats: reset"));
		}
	}
}

static FAutoConsoleCommand GVoxelMeshCubicStatsCmd(
	TEXT("voxel.Mesh.CubicStats"),
	TEXT("Log the cubic mesher's passes since the last reset (G311), by domain (the mesh jobs' Interior, the cooks' WholeChunk, the ")
	TEXT("face seams): passes, ms a pass and thread-seconds by mask path, the chunks with no or every voxel solid, ")
	TEXT("voxel.Mesh.CubicRowMasksCheck's comparisons, and with voxel.Mesh.CubicStageTimes 1 the stages; then reset. ")
	TEXT("Arg: keep (log without the reset)."),
	FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
	{
		VoxelCubicPassStats::Log(!(Args.Num() > 0 && Args[0].Equals(TEXT("keep"), ESearchCase::IgnoreCase)));
	}));

/** The face mask's value for a solid voxel: (MaterialID + 1) | (BiomeID << 8), 0 meaning no face. */
static FORCEINLINE uint16 PackCubicFaceMask(const FVoxelData& Voxel)
{
	return static_cast<uint16>((Voxel.MaterialID + 1) | (Voxel.BiomeID << 8));
}

// Face direction offsets: +X, -X, +Y, -Y, +Z, -Z
const FIntVector FVoxelCPUCubicMesher::FaceOffsets[6] = {
	FIntVector( 1,  0,  0),  // 0: +X (East)
	FIntVector(-1,  0,  0),  // 1: -X (West)
	FIntVector( 0,  1,  0),  // 2: +Y (North)
	FIntVector( 0, -1,  0),  // 3: -Y (South)
	FIntVector( 0,  0,  1),  // 4: +Z (Top)
	FIntVector( 0,  0, -1)   // 5: -Z (Bottom)
};

// Face normals
const FVector3f FVoxelCPUCubicMesher::FaceNormals[6] = {
	FVector3f( 1.0f,  0.0f,  0.0f),  // +X
	FVector3f(-1.0f,  0.0f,  0.0f),  // -X
	FVector3f( 0.0f,  1.0f,  0.0f),  // +Y
	FVector3f( 0.0f, -1.0f,  0.0f),  // -Y
	FVector3f( 0.0f,  0.0f,  1.0f),  // +Z
	FVector3f( 0.0f,  0.0f, -1.0f)   // -Z
};

// Quad vertex offsets for each face (CCW winding when viewed from outside)
const FVector3f FVoxelCPUCubicMesher::QuadVertices[6][4] = {
	// +X face (East)
	{
		FVector3f(1.0f, 0.0f, 0.0f),
		FVector3f(1.0f, 1.0f, 0.0f),
		FVector3f(1.0f, 1.0f, 1.0f),
		FVector3f(1.0f, 0.0f, 1.0f)
	},
	// -X face (West)
	{
		FVector3f(0.0f, 1.0f, 0.0f),
		FVector3f(0.0f, 0.0f, 0.0f),
		FVector3f(0.0f, 0.0f, 1.0f),
		FVector3f(0.0f, 1.0f, 1.0f)
	},
	// +Y face (North)
	{
		FVector3f(1.0f, 1.0f, 0.0f),
		FVector3f(0.0f, 1.0f, 0.0f),
		FVector3f(0.0f, 1.0f, 1.0f),
		FVector3f(1.0f, 1.0f, 1.0f)
	},
	// -Y face (South)
	{
		FVector3f(0.0f, 0.0f, 0.0f),
		FVector3f(1.0f, 0.0f, 0.0f),
		FVector3f(1.0f, 0.0f, 1.0f),
		FVector3f(0.0f, 0.0f, 1.0f)
	},
	// +Z face (Top)
	{
		FVector3f(0.0f, 0.0f, 1.0f),
		FVector3f(1.0f, 0.0f, 1.0f),
		FVector3f(1.0f, 1.0f, 1.0f),
		FVector3f(0.0f, 1.0f, 1.0f)
	},
	// -Z face (Bottom) - CW when viewed from below (reversed Y to match opposite normal direction)
	{
		FVector3f(0.0f, 1.0f, 0.0f),
		FVector3f(1.0f, 1.0f, 0.0f),
		FVector3f(1.0f, 0.0f, 0.0f),
		FVector3f(0.0f, 0.0f, 0.0f)
	}
};

// Per-face UV coordinates ensuring consistent texture orientation
// For each face, UVs are mapped so:
// - U increases left-to-right when viewing the face from outside the voxel
// - V=0 at TOP of face, V=1 at BOTTOM (matches texture space where V=0 is top of image)
// This ensures grass overhang textures appear at the top of side faces
const FVector2f FVoxelCPUCubicMesher::FaceUVs[6][4] = {
	// Face 0: +X (East) - viewing from +X, Y increases to the right
	// V flipped: Z=1 (top) -> V=0, Z=0 (bottom) -> V=1
	{
		FVector2f(0.0f, 1.0f),  // V0: (1,0,0) -> left-bottom (V=1)
		FVector2f(1.0f, 1.0f),  // V1: (1,1,0) -> right-bottom (V=1)
		FVector2f(1.0f, 0.0f),  // V2: (1,1,1) -> right-top (V=0)
		FVector2f(0.0f, 0.0f)   // V3: (1,0,1) -> left-top (V=0)
	},
	// Face 1: -X (West) - viewing from -X, Y increases to the right
	// V flipped: Z=1 (top) -> V=0, Z=0 (bottom) -> V=1
	{
		FVector2f(1.0f, 1.0f),  // V0: (0,1,0) -> right-bottom (V=1)
		FVector2f(0.0f, 1.0f),  // V1: (0,0,0) -> left-bottom (V=1)
		FVector2f(0.0f, 0.0f),  // V2: (0,0,1) -> left-top (V=0)
		FVector2f(1.0f, 0.0f)   // V3: (0,1,1) -> right-top (V=0)
	},
	// Face 2: +Y (North) - viewing from +Y, X decreases to the right
	// V flipped: Z=1 (top) -> V=0, Z=0 (bottom) -> V=1
	{
		FVector2f(0.0f, 1.0f),  // V0: (1,1,0) -> left-bottom (V=1)
		FVector2f(1.0f, 1.0f),  // V1: (0,1,0) -> right-bottom (V=1)
		FVector2f(1.0f, 0.0f),  // V2: (0,1,1) -> right-top (V=0)
		FVector2f(0.0f, 0.0f)   // V3: (1,1,1) -> left-top (V=0)
	},
	// Face 3: -Y (South) - viewing from -Y, X increases to the right
	// V flipped: Z=1 (top) -> V=0, Z=0 (bottom) -> V=1
	{
		FVector2f(0.0f, 1.0f),  // V0: (0,0,0) -> left-bottom (V=1)
		FVector2f(1.0f, 1.0f),  // V1: (1,0,0) -> right-bottom (V=1)
		FVector2f(1.0f, 0.0f),  // V2: (1,0,1) -> right-top (V=0)
		FVector2f(0.0f, 0.0f)   // V3: (0,0,1) -> left-top (V=0)
	},
	// Face 4: +Z (Top) - viewing from above, X increases to the right, Y increases upward
	// Top face doesn't need V flip (looking down at horizontal surface)
	{
		FVector2f(0.0f, 0.0f),  // V0: (0,0,1)
		FVector2f(1.0f, 0.0f),  // V1: (1,0,1)
		FVector2f(1.0f, 1.0f),  // V2: (1,1,1)
		FVector2f(0.0f, 1.0f)   // V3: (0,1,1)
	},
	// Face 5: -Z (Bottom) - viewing from below (vertex order reversed)
	// Bottom face doesn't need V flip (looking up at horizontal surface)
	{
		FVector2f(0.0f, 1.0f),  // V0: (0,1,0) - top-left
		FVector2f(1.0f, 1.0f),  // V1: (1,1,0) - top-right
		FVector2f(1.0f, 0.0f),  // V2: (1,0,0) - bottom-right
		FVector2f(0.0f, 0.0f)   // V3: (0,0,0) - bottom-left
	}
};

// AO neighbor offsets for each face and vertex
// AONeighborOffsets[Face][Vertex][0=Side1, 1=Side2, 2=Corner]
// For each vertex, we check two edge-adjacent neighbors and one corner neighbor
// to determine ambient occlusion level (0-3)
const FIntVector FVoxelCPUCubicMesher::AONeighborOffsets[6][4][3] = {
	// Face 0: +X
	{
		{ FIntVector(1,-1,0), FIntVector(1,0,-1), FIntVector(1,-1,-1) },
		{ FIntVector(1,1,0),  FIntVector(1,0,-1), FIntVector(1,1,-1)  },
		{ FIntVector(1,1,0),  FIntVector(1,0,1),  FIntVector(1,1,1)   },
		{ FIntVector(1,-1,0), FIntVector(1,0,1),  FIntVector(1,-1,1)  }
	},
	// Face 1: -X
	{
		{ FIntVector(-1,1,0),  FIntVector(-1,0,-1), FIntVector(-1,1,-1)  },
		{ FIntVector(-1,-1,0), FIntVector(-1,0,-1), FIntVector(-1,-1,-1) },
		{ FIntVector(-1,-1,0), FIntVector(-1,0,1),  FIntVector(-1,-1,1)  },
		{ FIntVector(-1,1,0),  FIntVector(-1,0,1),  FIntVector(-1,1,1)   }
	},
	// Face 2: +Y
	{
		{ FIntVector(1,1,0),  FIntVector(0,1,-1), FIntVector(1,1,-1)  },
		{ FIntVector(-1,1,0), FIntVector(0,1,-1), FIntVector(-1,1,-1) },
		{ FIntVector(-1,1,0), FIntVector(0,1,1),  FIntVector(-1,1,1)  },
		{ FIntVector(1,1,0),  FIntVector(0,1,1),  FIntVector(1,1,1)   }
	},
	// Face 3: -Y
	{
		{ FIntVector(-1,-1,0), FIntVector(0,-1,-1), FIntVector(-1,-1,-1) },
		{ FIntVector(1,-1,0),  FIntVector(0,-1,-1), FIntVector(1,-1,-1)  },
		{ FIntVector(1,-1,0),  FIntVector(0,-1,1),  FIntVector(1,-1,1)   },
		{ FIntVector(-1,-1,0), FIntVector(0,-1,1),  FIntVector(-1,-1,1)  }
	},
	// Face 4: +Z
	{
		{ FIntVector(-1,0,1), FIntVector(0,-1,1), FIntVector(-1,-1,1) },
		{ FIntVector(1,0,1),  FIntVector(0,-1,1), FIntVector(1,-1,1)  },
		{ FIntVector(1,0,1),  FIntVector(0,1,1),  FIntVector(1,1,1)   },
		{ FIntVector(-1,0,1), FIntVector(0,1,1),  FIntVector(-1,1,1)  }
	},
	// Face 5: -Z (vertex order reversed to match new winding)
	{
		{ FIntVector(1,0,-1),  FIntVector(0,1,-1),  FIntVector(1,1,-1)   },   // New V0 (was V3)
		{ FIntVector(-1,0,-1), FIntVector(0,1,-1),  FIntVector(-1,1,-1)  },   // New V1 (was V2)
		{ FIntVector(-1,0,-1), FIntVector(0,-1,-1), FIntVector(-1,-1,-1) },   // New V2 (was V1)
		{ FIntVector(1,0,-1),  FIntVector(0,-1,-1), FIntVector(1,-1,-1)  }    // New V3 (was V0)
	}
};

// ============================================================================
// Passes: what one meshing pass reads
// ============================================================================

FVoxelData FVoxelCPUCubicMesher::FCubicPass::GetVoxel(int32 X, int32 Y, int32 Z) const
{
	const int32 N = ChunkSize;
	if (X >= 0 && X < N && Y >= 0 && Y < N && Z >= 0 && Z < N)
	{
		return Own[X + Y * N + Z * N * N];
	}
	if (Other)
	{
		// Face seam: B follows the owner along OtherAxis. Beyond the two chunks there is nothing
		// (edge and corner neighbours are not participants), so the voxel reads as air.
		int32 C[3] = { X, Y, Z };
		C[OtherAxis] -= N;
		if (C[0] >= 0 && C[0] < N && C[1] >= 0 && C[1] < N && C[2] >= 0 && C[2] < N)
		{
			return Other[C[0] + C[1] * N + C[2] * N * N];
		}
		return FVoxelData::Air();
	}
	if (Slices)
	{
		return GetSliceVoxel(*Slices, X, Y, Z);
	}
	return FVoxelData::Air();
}

FVoxelCPUCubicMesher::FCubicPass FVoxelCPUCubicMesher::MakeChunkPass(const FVoxelMeshingRequest& Request)
{
	FCubicPass Pass;
	Pass.Own = Request.VoxelData.GetData();
	// The Interior domain is a pure function of the chunk's own voxels: it never reads neighbour data,
	// even if the request carries some, so it never needs re-meshing when a neighbour arrives.
	Pass.Slices = (Request.MeshCellDomain == EVoxelMeshCellDomain::WholeChunk) ? &Request : nullptr;
	Pass.ChunkSize = Request.ChunkSize;
	Pass.VoxelSize = Request.VoxelSize;
	return Pass;
}

bool FVoxelCPUCubicMesher::IsBoundaryFace(int32 Face, int32 X, int32 Y, int32 Z, int32 ChunkSize)
{
	switch (Face)
	{
	case 0: return X == ChunkSize - 1; // +X
	case 1: return X == 0;             // -X
	case 2: return Y == ChunkSize - 1; // +Y
	case 3: return Y == 0;             // -Y
	case 4: return Z == ChunkSize - 1; // +Z
	case 5: return Z == 0;             // -Z
	default: return false;
	}
}

FVoxelCPUCubicMesher::FVoxelCPUCubicMesher()
{
}

FVoxelCPUCubicMesher::~FVoxelCPUCubicMesher()
{
	if (bIsInitialized)
	{
		Shutdown();
	}
}

void FVoxelCPUCubicMesher::Initialize()
{
	if (bIsInitialized)
	{
		return;
	}

	bIsInitialized = true;
}

void FVoxelCPUCubicMesher::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	bIsInitialized = false;
	UE_LOG(LogVoxelMeshing, Log, TEXT("CPU Cubic Mesher shutdown"));
}

bool FVoxelCPUCubicMesher::IsInitialized() const
{
	return bIsInitialized;
}

bool FVoxelCPUCubicMesher::GenerateMeshCPU(
	const FVoxelMeshingRequest& Request,
	FChunkMeshData& OutMeshData)
{
	FVoxelMeshingStats Stats;
	return GenerateMeshCPU(Request, OutMeshData, Stats);
}

bool FVoxelCPUCubicMesher::GenerateMeshCPU(
	const FVoxelMeshingRequest& Request,
	FChunkMeshData& OutMeshData,
	FVoxelMeshingStats& OutStats)
{
	return GenerateMeshCPUWithPath(Request, OutMeshData, OutStats, EMaskPath::Default);
}

bool FVoxelCPUCubicMesher::GenerateMeshCPUWithPath(
	const FVoxelMeshingRequest& Request,
	FChunkMeshData& OutMeshData,
	FVoxelMeshingStats& OutStats,
	EMaskPath Path)
{
	if (!bIsInitialized)
	{
		UE_LOG(LogVoxelMeshing, Warning, TEXT("CPU Cubic Mesher not initialized"));
		return false;
	}

	if (!Request.IsValid())
	{
		UE_LOG(LogVoxelMeshing, Warning, TEXT("Invalid meshing request"));
		return false;
	}

	// The bit rows hold a row along X in one 64-bit word (G311); a wider chunk takes the voxel path.
	const bool bRowsPossible = Request.ChunkSize >= 1 && Request.ChunkSize <= 64;
	const bool bRows = bRowsPossible && (Path == EMaskPath::Rows
		|| (Path == EMaskPath::Default && CVarMeshCubicRowMasks.GetValueOnAnyThread() != 0));
	const int32 Domain = (Request.MeshCellDomain == EVoxelMeshCellDomain::Interior) ? 0 : 1;
	FCubicStageTimes Times;
	FCubicStageTimes* TimesPtr = (CVarMeshCubicStageTimes.GetValueOnAnyThread() != 0) ? &Times : nullptr;

	const uint64 PassStart = FPlatformTime::Cycles64();
	if (Config.bUseGreedyMeshing)
	{
		// Use greedy meshing for optimized output (40-60% fewer triangles)
		GenerateMeshGreedy(Request, OutMeshData, OutStats, bRows, TimesPtr);
	}
	else
	{
		// Use simple per-voxel meshing (useful for debugging or when per-face data needed)
		GenerateMeshSimple(Request, OutMeshData, OutStats, bRows, TimesPtr);
	}
	VoxelCubicPassStats::RecordPass(Domain, bRows, FPlatformTime::Cycles64() - PassStart, OutStats.SolidVoxelCount, Request.ChunkSize, TimesPtr);

	// The check (G311): the same request meshed the other way, compared array for array.
	if (Path == EMaskPath::Default && bRowsPossible && CVarMeshCubicRowMasksCheck.GetValueOnAnyThread() != 0)
	{
		FChunkMeshData Other;
		FVoxelMeshingStats OtherStats;
		if (Config.bUseGreedyMeshing)
		{
			GenerateMeshGreedy(Request, Other, OtherStats, !bRows, nullptr);
		}
		else
		{
			GenerateMeshSimple(Request, Other, OtherStats, !bRows, nullptr);
		}
		const bool bIdentical = AreMeshesIdentical(OutMeshData, Other)
			&& OutStats.VertexCount == OtherStats.VertexCount && OutStats.IndexCount == OtherStats.IndexCount
			&& OutStats.FaceCount == OtherStats.FaceCount && OutStats.SolidVoxelCount == OtherStats.SolidVoxelCount
			&& OutStats.CulledFaceCount == OtherStats.CulledFaceCount;
		VoxelCubicPassStats::RecordCheck(Domain, bIdentical);
		if (!bIdentical)
		{
			UE_LOG(LogVoxelMeshing, Warning, TEXT("voxel.Mesh.CubicRowMasksCheck: chunk %s (%s) meshed differently: rows %d vertices %d indices, voxels %d vertices %d indices"),
				*Request.ChunkCoord.ToString(), Domain == 0 ? TEXT("Interior") : TEXT("WholeChunk"),
				(bRows ? OutMeshData : Other).Positions.Num(), (bRows ? OutMeshData : Other).Indices.Num(),
				(bRows ? Other : OutMeshData).Positions.Num(), (bRows ? Other : OutMeshData).Indices.Num());
		}
	}

	return true;
}

bool FVoxelCPUCubicMesher::AreMeshesIdentical(const FChunkMeshData& A, const FChunkMeshData& B)
{
	const auto Same = [](const auto& X, const auto& Y)
	{
		return X.Num() == Y.Num() && (X.Num() == 0 || FMemory::Memcmp(X.GetData(), Y.GetData(), X.Num() * X.GetTypeSize()) == 0);
	};
	return Same(A.Positions, B.Positions) && Same(A.Normals, B.Normals) && Same(A.UVs, B.UVs) && Same(A.UV1s, B.UV1s)
		&& Same(A.Colors, B.Colors) && Same(A.MaterialBlends, B.MaterialBlends) && Same(A.Indices, B.Indices)
		&& A.bHasMaskedMaterial == B.bHasMaskedMaterial;
}

void FVoxelCPUCubicMesher::BuildCubicRows(const FVoxelMeshingRequest& Request, FCubicRows& OutRows) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_Rows);
	const int32 N = Request.ChunkSize;
	OutRows.N = N;
	OutRows.Full = (N >= 64) ? ~0ull : ((1ull << N) - 1ull);
	OutRows.Own = Request.VoxelData.GetData();
	const FVoxelMaterialTable& Materials = GetMaterials();
	for (int32 Material = 0; Material < 256; ++Material)
	{
		OutRows.NonOccluding[Material] = Materials.IsNonOccluding(static_cast<uint8>(Material));
	}
	const bool* NonOccluding = OutRows.NonOccluding;

	// The chunk's rows in the array's order: one read of each voxel.
	OutRows.Solid.SetNumUninitialized(N * N);
	OutRows.Opaque.SetNumUninitialized(N * N);
	uint64 SolidCount = 0;
	const FVoxelData* Voxel = OutRows.Own;
	for (int32 Row = 0; Row < N * N; ++Row)
	{
		uint64 Solid = 0;
		uint64 Opaque = 0;
		for (int32 X = 0; X < N; ++X, ++Voxel)
		{
			const uint64 bSolid = Voxel->IsAir() ? 0ull : 1ull;
			const uint64 bOccludes = NonOccluding[Voxel->MaterialID] ? 0ull : 1ull;
			Solid |= bSolid << X;
			Opaque |= (bSolid & bOccludes) << X;
		}
		OutRows.Solid[Row] = Solid;
		OutRows.Opaque[Row] = Opaque;
		SolidCount += FMath::CountBits64(Solid);
	}
	OutRows.SolidCount = SolidCount;

	// The neighbours' planes, read only by the WholeChunk domain's boundary slices (FCubicPass reads them through
	// GetSliceVoxel: a plane of another size is missing, and missing reads as air). The Interior domain reads none.
	FMemory::Memzero(OutRows.XPos);
	FMemory::Memzero(OutRows.XNeg);
	FMemory::Memzero(OutRows.YPos);
	FMemory::Memzero(OutRows.YNeg);
	FMemory::Memzero(OutRows.ZPos);
	FMemory::Memzero(OutRows.ZNeg);
	if (Request.MeshCellDomain == EVoxelMeshCellDomain::WholeChunk)
	{
		const int32 SliceSize = N * N;
		const auto Occludes = [NonOccluding](const FVoxelData& V) -> uint64
		{
			return (!V.IsAir() && !NonOccluding[V.MaterialID]) ? 1ull : 0ull;
		};
		// A plane's rows: element (A + B * N) of the plane is bit A of row B.
		const auto PlaneRows = [N, SliceSize, &Occludes](const TArray<FVoxelData>& Plane, uint64* OutPlaneRows)
		{
			if (Plane.Num() != SliceSize)
			{
				return;
			}
			const FVoxelData* P = Plane.GetData();
			for (int32 B = 0; B < N; ++B)
			{
				uint64 Bits = 0;
				for (int32 A = 0; A < N; ++A)
				{
					Bits |= Occludes(P[A + B * N]) << A;
				}
				OutPlaneRows[B] = Bits;
			}
		};
		PlaneRows(Request.NeighborXPos, OutRows.XPos); // index Y + Z * N: XPos[Z] bit Y
		PlaneRows(Request.NeighborXNeg, OutRows.XNeg);
		PlaneRows(Request.NeighborYPos, OutRows.YPos); // index X + Z * N: YPos[Z] bit X
		PlaneRows(Request.NeighborYNeg, OutRows.YNeg);
		PlaneRows(Request.NeighborZPos, OutRows.ZPos); // index X + Y * N: ZPos[Y] bit X
		PlaneRows(Request.NeighborZNeg, OutRows.ZNeg);
	}
	OutRows.VisXFace = -1;
	OutRows.VisXSlices = 0;
}

bool FVoxelCPUCubicMesher::BuildFaceMaskFromRows(int32 Face, int32 SliceIndex, const FCubicRows& Rows, TArray<uint16>& OutMask,
	uint64& OutRowsWithFaces, bool& bOutAnyNonOccluding) const
{
	const int32 N = Rows.N;
	const FVoxelData* Own = Rows.Own;
	uint16* Mask = OutMask.GetData();
	OutRowsWithFaces = 0;
	bOutAnyNonOccluding = false;

	if (Face <= 1)
	{
		// +X / -X: mask (U = Y, V = Z), so the mask's index is the row's; bit SliceIndex of each row's visible bits.
		check(Rows.VisXFace == Face);
		if (((Rows.VisXSlices >> SliceIndex) & 1ull) == 0)
		{
			return false;
		}
		FMemory::Memzero(Mask, N * N * sizeof(uint16));
		const uint64* VisX = Rows.VisX.GetData();
		for (int32 Row = 0; Row < N * N; ++Row)
		{
			if ((VisX[Row] >> SliceIndex) & 1ull)
			{
				const FVoxelData& Voxel = Own[SliceIndex + Row * N];
				Mask[Row] = PackCubicFaceMask(Voxel);
				bOutAnyNonOccluding |= Rows.NonOccluding[Voxel.MaterialID];
				OutRowsWithFaces |= 1ull << (Row / N);
			}
		}
		return true;
	}

	// +Y / -Y: mask (U = X, V = Z), the row (SliceIndex, V); +Z / -Z: mask (U = X, V = Y), the row (V, SliceIndex).
	const bool bYFace = (Face <= 3);
	uint64 Visible[64];
	uint64 Any = 0;
	for (int32 V = 0; V < N; ++V)
	{
		Visible[V] = bYFace ? Rows.Visible(Face, SliceIndex, V) : Rows.Visible(Face, V, SliceIndex);
		Any |= Visible[V];
	}
	if (Any == 0)
	{
		return false;
	}
	FMemory::Memzero(Mask, N * N * sizeof(uint16));
	for (int32 V = 0; V < N; ++V)
	{
		uint64 Bits = Visible[V];
		if (Bits == 0)
		{
			continue;
		}
		OutRowsWithFaces |= 1ull << V;
		const int32 Row = bYFace ? (SliceIndex + V * N) : (V + SliceIndex * N);
		const FVoxelData* RowVoxels = Own + Row * N;
		uint16* MaskRow = Mask + V * N;
		while (Bits)
		{
			const int32 X = static_cast<int32>(FMath::CountTrailingZeros64(Bits));
			Bits &= Bits - 1;
			const FVoxelData& Voxel = RowVoxels[X];
			MaskRow[X] = PackCubicFaceMask(Voxel);
			bOutAnyNonOccluding |= Rows.NonOccluding[Voxel.MaterialID];
		}
	}
	return true;
}

void FVoxelCPUCubicMesher::GenerateMeshGreedy(
	const FVoxelMeshingRequest& Request,
	FChunkMeshData& OutMeshData,
	FVoxelMeshingStats& OutStats,
	bool bRows,
	FCubicStageTimes* Times)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_ChunkPass);
	const double StartTime = FPlatformTime::Seconds();

	// Reset output
	OutMeshData.Reset();
	OutStats = FVoxelMeshingStats();

	// Pre-allocate arrays (greedy meshing produces fewer faces, so estimate lower)
	const int32 EstimatedFaces = Request.ChunkSize * Request.ChunkSize * 2;
	OutMeshData.Positions.Reserve(EstimatedFaces * 4);
	OutMeshData.Normals.Reserve(EstimatedFaces * 4);
	OutMeshData.UVs.Reserve(EstimatedFaces * 4);
	OutMeshData.UV1s.Reserve(EstimatedFaces * 4);
	OutMeshData.Colors.Reserve(EstimatedFaces * 4);
	OutMeshData.Indices.Reserve(EstimatedFaces * 6);

	uint32 GeneratedFaces = 0;

	const FCubicPass Pass = MakeChunkPass(Request);
	const bool bInterior = (Request.MeshCellDomain == EVoxelMeshCellDomain::Interior);
	const int32 ChunkSize = Request.ChunkSize;
	const int32 SliceSize = ChunkSize * ChunkSize;
	TArray<uint16> FaceMask;
	TArray<bool> Processed;
	FaceMask.SetNumZeroed(SliceSize);
	Processed.SetNumZeroed(SliceSize);

	// The row path (G311): the chunk's bit rows, built once.
	FCubicRows Rows;
	if (bRows)
	{
		const uint64 T0 = Times ? FPlatformTime::Cycles64() : 0;
		BuildCubicRows(Request, Rows);
		if (Times)
		{
			Times->Rows += FPlatformTime::Cycles64() - T0;
		}
	}

	// Process each face direction, slice by slice along its axis
	for (int32 Face = 0; Face < 6; Face++)
	{
		int32 PrimaryAxis, UAxis, VAxis;
		bool bPositive;
		GetFaceAxes(Face, PrimaryAxis, UAxis, VAxis, bPositive);
		// Interior domain: the slice whose faces lie on the chunk's boundary plane belongs to the face seam.
		const int32 BoundarySlice = bPositive ? ChunkSize - 1 : 0;
		if (bRows && PrimaryAxis == 0)
		{
			// An X face's visible bits for every row at once (its slices take bit SliceIndex of each).
			const uint64 T0 = Times ? FPlatformTime::Cycles64() : 0;
			Rows.PrepareXFace(Face);
			if (Times)
			{
				Times->Mask[Face] += FPlatformTime::Cycles64() - T0;
			}
		}
		for (int32 SliceIndex = 0; SliceIndex < ChunkSize; SliceIndex++)
		{
			if (bInterior && SliceIndex == BoundarySlice)
			{
				continue;
			}
			const bool bBoundarySlice = (SliceIndex == BoundarySlice);
			const uint64 T0 = Times ? FPlatformTime::Cycles64() : 0;
			uint64 RowsWithFaces = ~0ull;
			bool bAnyNonOccluding = true;
			bool bAnyFace = true;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_Mask);
				if (bRows)
				{
					bAnyFace = BuildFaceMaskFromRows(Face, SliceIndex, Rows, FaceMask, RowsWithFaces, bAnyNonOccluding);
				}
				else
				{
					BuildFaceMask(Face, SliceIndex, Pass, FaceMask);
				}
			}
			const uint64 T1 = Times ? FPlatformTime::Cycles64() : 0;
			if (bAnyFace)
			{
				// A slice with no face emits nothing: the row path skips its merge.
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_Merge);
				MergeSliceGreedy(Face, SliceIndex, Pass, FaceMask, Processed, RowsWithFaces, bAnyNonOccluding, OutMeshData, GeneratedFaces, Times);
			}
			if (Times)
			{
				const uint64 T2 = FPlatformTime::Cycles64();
				(bBoundarySlice ? Times->MaskBoundary[Face] : Times->Mask[Face]) += T1 - T0;
				(bBoundarySlice ? Times->MergeBoundary[Face] : Times->Merge[Face]) += T2 - T1;
				++Times->Slices;
				Times->SlicesWithFaces += bAnyFace ? 1 : 0;
			}
		}
	}

	// Count solid voxels for stats
	const uint64 CountStart = Times ? FPlatformTime::Cycles64() : 0;
	uint32 SolidVoxels = 0;
	if (bRows)
	{
		SolidVoxels = static_cast<uint32>(Rows.SolidCount);
	}
	else
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_SolidCount);
		for (int32 Z = 0; Z < ChunkSize; Z++)
		{
			for (int32 Y = 0; Y < ChunkSize; Y++)
			{
				for (int32 X = 0; X < ChunkSize; X++)
				{
					if (!Request.GetVoxel(X, Y, Z).IsAir())
					{
						SolidVoxels++;
					}
				}
			}
		}
	}
	if (Times)
	{
		Times->SolidCount += FPlatformTime::Cycles64() - CountStart;
		Times->Quads += GeneratedFaces;
	}

	// Calculate stats
	const double EndTime = FPlatformTime::Seconds();
	OutStats.VertexCount = OutMeshData.Positions.Num();
	OutStats.IndexCount = OutMeshData.Indices.Num();
	OutStats.FaceCount = GeneratedFaces;
	OutStats.SolidVoxelCount = SolidVoxels;
	OutStats.CulledFaceCount = 0; // Not tracked in greedy meshing
	OutStats.GenerationTimeMs = static_cast<float>((EndTime - StartTime) * 1000.0);

	UE_LOG(LogVoxelMeshing, Verbose,
		TEXT("Greedy meshing complete: %d verts, %d tris, %d merged faces, %.2fms"),
		OutStats.VertexCount, OutStats.GetTriangleCount(), GeneratedFaces,
		OutStats.GenerationTimeMs);
}

void FVoxelCPUCubicMesher::GenerateMeshSimple(
	const FVoxelMeshingRequest& Request,
	FChunkMeshData& OutMeshData,
	FVoxelMeshingStats& OutStats,
	bool bRows,
	FCubicStageTimes* Times)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCubic_ChunkPassSimple);
	const double StartTime = FPlatformTime::Seconds();

	// Reset output
	OutMeshData.Reset();
	OutStats = FVoxelMeshingStats();

	const int32 ChunkSize = Request.ChunkSize;

	// Pre-allocate arrays (estimate worst case: each voxel exposes some faces)
	const int32 EstimatedFaces = ChunkSize * ChunkSize * 6;
	OutMeshData.Positions.Reserve(EstimatedFaces * 4);
	OutMeshData.Normals.Reserve(EstimatedFaces * 4);
	OutMeshData.UVs.Reserve(EstimatedFaces * 4);
	OutMeshData.UV1s.Reserve(EstimatedFaces * 4);
	OutMeshData.Colors.Reserve(EstimatedFaces * 4);
	OutMeshData.Indices.Reserve(EstimatedFaces * 6);

	uint32 SolidVoxels = 0;
	uint32 GeneratedFaces = 0;
	uint32 CulledFaces = 0;

	const FCubicPass Pass = MakeChunkPass(Request);
	const bool bInterior = (Request.MeshCellDomain == EVoxelMeshCellDomain::Interior);

	if (bRows)
	{
		// The row path (G311): each solid voxel's six faces from its row's visible bits, in the order below.
		FCubicRows Rows;
		const uint64 T0 = Times ? FPlatformTime::Cycles64() : 0;
		BuildCubicRows(Request, Rows);
		const uint64 T1 = Times ? FPlatformTime::Cycles64() : 0;
		uint64 EmitCycles = 0;
		for (int32 Z = 0; Z < ChunkSize; Z++)
		{
			for (int32 Y = 0; Y < ChunkSize; Y++)
			{
				const int32 Row = Y + Z * ChunkSize;
				uint64 Solid = Rows.Solid[Row];
				if (Solid == 0)
				{
					continue;
				}
				uint64 Visible[6];
				for (int32 Face = 0; Face < 6; Face++)
				{
					Visible[Face] = Rows.Visible(Face, Y, Z);
				}
				while (Solid)
				{
					const int32 X = static_cast<int32>(FMath::CountTrailingZeros64(Solid));
					Solid &= Solid - 1;
					const FVoxelData& Voxel = Rows.Own[X + Row * ChunkSize];
					SolidVoxels++;
					for (int32 Face = 0; Face < 6; Face++)
					{
						if (bInterior && IsBoundaryFace(Face, X, Y, Z, ChunkSize))
						{
							continue;
						}
						if ((Visible[Face] >> X) & 1ull)
						{
							const uint64 E0 = Times ? FPlatformTime::Cycles64() : 0;
							EmitQuad(OutMeshData, Pass, X, Y, Z, Face, Voxel);
							if (Times)
							{
								EmitCycles += FPlatformTime::Cycles64() - E0;
							}
							GeneratedFaces++;
						}
						else
						{
							CulledFaces++;
						}
					}
				}
			}
		}
		if (Times)
		{
			Times->Rows += T1 - T0;
			Times->SimpleLoop += FPlatformTime::Cycles64() - T1;
			Times->Emit += EmitCycles;
			Times->Quads += GeneratedFaces;
		}
	}
	else
	{
		const uint64 T0 = Times ? FPlatformTime::Cycles64() : 0;
		uint64 EmitCycles = 0;
		// Iterate through all voxels
		for (int32 Z = 0; Z < ChunkSize; Z++)
		{
			for (int32 Y = 0; Y < ChunkSize; Y++)
			{
				for (int32 X = 0; X < ChunkSize; X++)
				{
					const FVoxelData& Voxel = Request.GetVoxel(X, Y, Z);

					// Skip air voxels
					if (Voxel.IsAir())
					{
						continue;
					}

					SolidVoxels++;

					// Check all 6 faces
					for (int32 Face = 0; Face < 6; Face++)
					{
						// Interior domain: faces on the chunk's boundary planes belong to the face seams.
						if (bInterior && IsBoundaryFace(Face, X, Y, Z, ChunkSize))
						{
							continue;
						}
						if (ShouldRenderFace(Pass, X, Y, Z, Face))
						{
							const uint64 E0 = Times ? FPlatformTime::Cycles64() : 0;
							EmitQuad(OutMeshData, Pass, X, Y, Z, Face, Voxel);
							if (Times)
							{
								EmitCycles += FPlatformTime::Cycles64() - E0;
							}
							GeneratedFaces++;
						}
						else
						{
							CulledFaces++;
						}
					}
				}
			}
		}
		if (Times)
		{
			Times->SimpleLoop += FPlatformTime::Cycles64() - T0;
			Times->Emit += EmitCycles;
			Times->Quads += GeneratedFaces;
		}
	}

	// Calculate stats
	const double EndTime = FPlatformTime::Seconds();
	OutStats.VertexCount = OutMeshData.Positions.Num();
	OutStats.IndexCount = OutMeshData.Indices.Num();
	OutStats.FaceCount = GeneratedFaces;
	OutStats.SolidVoxelCount = SolidVoxels;
	OutStats.CulledFaceCount = CulledFaces;
	OutStats.GenerationTimeMs = static_cast<float>((EndTime - StartTime) * 1000.0);

	UE_LOG(LogVoxelMeshing, Verbose,
		TEXT("Simple meshing complete: %d verts, %d tris, %d faces (culled %d), %.2fms"),
		OutStats.VertexCount, OutStats.GetTriangleCount(), GeneratedFaces, CulledFaces,
		OutStats.GenerationTimeMs);
}

void FVoxelCPUCubicMesher::GetFaceAxes(int32 Face, int32& OutPrimaryAxis, int32& OutUAxis, int32& OutVAxis, bool& OutPositive)
{
	// Face 0: +X, Face 1: -X -> Primary=X(0), U=Y(1), V=Z(2)
	// Face 2: +Y, Face 3: -Y -> Primary=Y(1), U=X(0), V=Z(2)
	// Face 4: +Z, Face 5: -Z -> Primary=Z(2), U=X(0), V=Y(1)
	switch (Face)
	{
	case 0: // +X
		OutPrimaryAxis = 0; OutUAxis = 1; OutVAxis = 2; OutPositive = true;
		break;
	case 1: // -X
		OutPrimaryAxis = 0; OutUAxis = 1; OutVAxis = 2; OutPositive = false;
		break;
	case 2: // +Y
		OutPrimaryAxis = 1; OutUAxis = 0; OutVAxis = 2; OutPositive = true;
		break;
	case 3: // -Y
		OutPrimaryAxis = 1; OutUAxis = 0; OutVAxis = 2; OutPositive = false;
		break;
	case 4: // +Z
		OutPrimaryAxis = 2; OutUAxis = 0; OutVAxis = 1; OutPositive = true;
		break;
	case 5: // -Z
	default:
		OutPrimaryAxis = 2; OutUAxis = 0; OutVAxis = 1; OutPositive = false;
		break;
	}
}

void FVoxelCPUCubicMesher::ProcessSliceGreedy(
	int32 Face,
	int32 SliceIndex,
	const FCubicPass& Pass,
	TArray<uint16>& FaceMask,
	TArray<bool>& Processed,
	FChunkMeshData& OutMeshData,
	uint32& OutGeneratedFaces) const
{
	// Build face mask for this slice
	BuildFaceMask(Face, SliceIndex, Pass, FaceMask);
	MergeSliceGreedy(Face, SliceIndex, Pass, FaceMask, Processed, ~0ull, true, OutMeshData, OutGeneratedFaces, nullptr);
}

void FVoxelCPUCubicMesher::MergeSliceGreedy(
	int32 Face,
	int32 SliceIndex,
	const FCubicPass& Pass,
	TArray<uint16>& FaceMask,
	TArray<bool>& Processed,
	uint64 RowsWithFaces,
	bool bAnyNonOccluding,
	FChunkMeshData& OutMeshData,
	uint32& OutGeneratedFaces,
	FCubicStageTimes* Times) const
{
	const int32 ChunkSize = Pass.ChunkSize;
	const int32 SliceSize = ChunkSize * ChunkSize;
	uint64 EmitCycles = 0;

	// Get axis mapping for this face
	int32 PrimaryAxis, UAxis, VAxis;
	bool bPositive;
	GetFaceAxes(Face, PrimaryAxis, UAxis, VAxis, bPositive);

	// Reset processed array
	FMemory::Memzero(Processed.GetData(), SliceSize * sizeof(bool));

	// Pre-pass: emit non-occluding faces as individual 1x1 quads (not greedy-merged).
	// These need per-voxel UV offsets for visual density, so they can't be merged.
	// Skipped when the mask holds no non-occluding face (it would find none); a row with no face holds none either.
	for (int32 V = 0; bAnyNonOccluding && V < ChunkSize; V++)
	{
		if (((RowsWithFaces >> V) & 1ull) == 0)
		{
			continue;
		}
		for (int32 U = 0; U < ChunkSize; U++)
		{
			const int32 Index = U + V * ChunkSize;
			if (FaceMask[Index] == 0)
			{
				continue;
			}

			const uint8 MatID = static_cast<uint8>((FaceMask[Index] & 0xFF) - 1);
			if (GetMaterials().IsNonOccluding(MatID))
			{
				// Recover XYZ from slice coordinates
				int32 Coords[3];
				Coords[PrimaryAxis] = SliceIndex;
				Coords[UAxis] = U;
				Coords[VAxis] = V;

				const FVoxelData Voxel = Pass.GetVoxel(Coords[0], Coords[1], Coords[2]);
				const uint64 E0 = Times ? FPlatformTime::Cycles64() : 0;
				EmitQuad(OutMeshData, Pass, Coords[0], Coords[1], Coords[2], Face, Voxel);
				if (Times)
				{
					EmitCycles += FPlatformTime::Cycles64() - E0;
				}
				OutGeneratedFaces++;

				// Remove from mask so greedy merge skips it
				FaceMask[Index] = 0;
				Processed[Index] = true;
			}
		}
	}

	// Greedy merge algorithm (a row with no face starts no quad: skipped)
	for (int32 V = 0; V < ChunkSize; V++)
	{
		if (((RowsWithFaces >> V) & 1ull) == 0)
		{
			continue;
		}
		for (int32 U = 0; U < ChunkSize; U++)
		{
			const int32 Index = U + V * ChunkSize;

			// Skip if already processed or no face needed
			if (Processed[Index] || FaceMask[Index] == 0)
			{
				continue;
			}

			const uint16 CurrentMaterial = FaceMask[Index];

			// Find maximum width (extend along U axis)
			int32 Width = 1;
			while (U + Width < ChunkSize)
			{
				const int32 NextIndex = (U + Width) + V * ChunkSize;
				if (Processed[NextIndex] || FaceMask[NextIndex] != CurrentMaterial)
				{
					break;
				}
				Width++;
			}

			// Find maximum height (extend along V axis) for this width
			int32 Height = 1;
			bool bCanExtend = true;
			while (bCanExtend && V + Height < ChunkSize)
			{
				// Check if the entire row can be extended
				for (int32 DU = 0; DU < Width; DU++)
				{
					const int32 CheckIndex = (U + DU) + (V + Height) * ChunkSize;
					if (Processed[CheckIndex] || FaceMask[CheckIndex] != CurrentMaterial)
					{
						bCanExtend = false;
						break;
					}
				}
				if (bCanExtend)
				{
					Height++;
				}
			}

			// Mark all cells in this rectangle as processed
			for (int32 DV = 0; DV < Height; DV++)
			{
				for (int32 DU = 0; DU < Width; DU++)
				{
					const int32 MarkIndex = (U + DU) + (V + DV) * ChunkSize;
					Processed[MarkIndex] = true;
				}
			}

			// Extract MaterialID and BiomeID from packed mask value
			// Lower 8 bits: MaterialID + 1, Upper 8 bits: BiomeID
			const uint8 MaterialID = static_cast<uint8>((CurrentMaterial & 0xFF) - 1);
			const uint8 BiomeID = static_cast<uint8>((CurrentMaterial >> 8) & 0xFF);
			const uint64 E0 = Times ? FPlatformTime::Cycles64() : 0;
			EmitMergedQuad(OutMeshData, Pass, Face, SliceIndex, U, V, Width, Height, MaterialID, BiomeID);
			if (Times)
			{
				EmitCycles += FPlatformTime::Cycles64() - E0;
			}
			OutGeneratedFaces++;
		}
	}
	if (Times)
	{
		Times->Emit += EmitCycles;
	}
}

void FVoxelCPUCubicMesher::ProcessSliceSimple(
	int32 Face,
	int32 SliceIndex,
	const FCubicPass& Pass,
	FChunkMeshData& OutMeshData,
	uint32& OutGeneratedFaces) const
{
	const int32 ChunkSize = Pass.ChunkSize;
	int32 PrimaryAxis, UAxis, VAxis;
	bool bPositive;
	GetFaceAxes(Face, PrimaryAxis, UAxis, VAxis, bPositive);

	for (int32 V = 0; V < ChunkSize; V++)
	{
		for (int32 U = 0; U < ChunkSize; U++)
		{
			int32 Coords[3];
			Coords[PrimaryAxis] = SliceIndex;
			Coords[UAxis] = U;
			Coords[VAxis] = V;

			const FVoxelData Voxel = Pass.GetVoxel(Coords[0], Coords[1], Coords[2]);
			if (Voxel.IsAir())
			{
				continue;
			}
			if (ShouldRenderFace(Pass, Coords[0], Coords[1], Coords[2], Face))
			{
				EmitQuad(OutMeshData, Pass, Coords[0], Coords[1], Coords[2], Face, Voxel);
				OutGeneratedFaces++;
			}
		}
	}
}

// ============================================================================
// Seam-ownership meshing
// ============================================================================

bool FVoxelCPUCubicMesher::GenerateFaceSeamMeshCPU(const FVoxelFaceSeamRequest& SeamRequest, FChunkMeshData& OutMeshData)
{
	OutMeshData.Reset();
	if (!bIsInitialized)
	{
		UE_LOG(LogVoxelMeshing, Warning, TEXT("CPU Cubic Mesher not initialized"));
		return false;
	}
	if (!SeamRequest.IsValid())
	{
		UE_LOG(LogVoxelMeshing, Warning, TEXT("Invalid cubic face seam request %s axis %d"),
			*SeamRequest.OwnerChunkCoord.ToString(), SeamRequest.Axis);
		return false;
	}

	const int32 ChunkSize = SeamRequest.ChunkSize;
	FCubicPass Pass;
	Pass.Own = SeamRequest.VoxelDataA->GetData();
	Pass.Other = SeamRequest.VoxelDataB->GetData();
	Pass.OtherAxis = SeamRequest.Axis;
	Pass.ChunkSize = ChunkSize;
	Pass.VoxelSize = SeamRequest.VoxelSize;

	// The shared plane lies at ChunkSize along Axis in the owner's frame. A's last layer (ChunkSize - 1)
	// faces +Axis across it; B's first layer (ChunkSize in the owner's frame) faces -Axis.
	const int32 PositiveFace = SeamRequest.Axis * 2;
	const int32 NegativeFace = PositiveFace + 1;
	uint32 GeneratedFaces = 0;
	const uint64 PassStart = FPlatformTime::Cycles64();
	if (Config.bUseGreedyMeshing)
	{
		TArray<uint16> FaceMask;
		TArray<bool> Processed;
		FaceMask.SetNumZeroed(ChunkSize * ChunkSize);
		Processed.SetNumZeroed(ChunkSize * ChunkSize);
		ProcessSliceGreedy(PositiveFace, ChunkSize - 1, Pass, FaceMask, Processed, OutMeshData, GeneratedFaces);
		ProcessSliceGreedy(NegativeFace, ChunkSize, Pass, FaceMask, Processed, OutMeshData, GeneratedFaces);
	}
	else
	{
		ProcessSliceSimple(PositiveFace, ChunkSize - 1, Pass, OutMeshData, GeneratedFaces);
		ProcessSliceSimple(NegativeFace, ChunkSize, Pass, OutMeshData, GeneratedFaces);
	}
	// The face seams read their two planes voxel by voxel either way (counted apart: voxel.Mesh.CubicStats).
	VoxelCubicPassStats::RecordPass(2, false, FPlatformTime::Cycles64() - PassStart, 1, ChunkSize, nullptr);
	return true;
}

bool FVoxelCPUCubicMesher::GenerateEdgeSeamMeshCPU(const FVoxelEdgeSeamRequest& SeamRequest, FChunkMeshData& OutMeshData)
{
	OutMeshData.Reset();
	return bIsInitialized;
}

bool FVoxelCPUCubicMesher::GenerateCornerSeamMeshCPU(const FVoxelCornerSeamRequest& SeamRequest, FChunkMeshData& OutMeshData)
{
	OutMeshData.Reset();
	return bIsInitialized;
}

void FVoxelCPUCubicMesher::BuildFaceMask(
	int32 Face,
	int32 SliceIndex,
	const FCubicPass& Pass,
	TArray<uint16>& OutMask) const
{
	const int32 ChunkSize = Pass.ChunkSize;

	// Get axis mapping
	int32 PrimaryAxis, UAxis, VAxis;
	bool bPositive;
	GetFaceAxes(Face, PrimaryAxis, UAxis, VAxis, bPositive);

	// Clear mask
	FMemory::Memzero(OutMask.GetData(), ChunkSize * ChunkSize * sizeof(uint16));

	// Build coordinate array for iteration
	int32 Coords[3];

	for (int32 V = 0; V < ChunkSize; V++)
	{
		for (int32 U = 0; U < ChunkSize; U++)
		{
			// Map U, V to world coordinates
			Coords[PrimaryAxis] = SliceIndex;
			Coords[UAxis] = U;
			Coords[VAxis] = V;

			const int32 X = Coords[0];
			const int32 Y = Coords[1];
			const int32 Z = Coords[2];

			const FVoxelData Voxel = Pass.GetVoxel(X, Y, Z);

			// Skip air voxels
			if (Voxel.IsAir())
			{
				continue;
			}

			// Check if face should be rendered
			if (ShouldRenderFace(Pass, X, Y, Z, Face))
			{
				// Pack MaterialID and BiomeID into uint16:
				// Lower 8 bits: MaterialID + 1 (so 0 means no face)
				// Upper 8 bits: BiomeID
				const int32 MaskIndex = U + V * ChunkSize;
				OutMask[MaskIndex] = static_cast<uint16>((Voxel.MaterialID + 1) | (Voxel.BiomeID << 8));
			}
		}
	}
}

void FVoxelCPUCubicMesher::EmitMergedQuad(
	FChunkMeshData& MeshData,
	const FCubicPass& Pass,
	int32 Face,
	int32 SliceIndex,
	int32 U, int32 V,
	int32 Width, int32 Height,
	uint8 MaterialID,
	uint8 BiomeID) const
{
	const float VoxelSize = Pass.VoxelSize;

	// Get axis mapping
	int32 PrimaryAxis, UAxis, VAxis;
	bool bPositive;
	GetFaceAxes(Face, PrimaryAxis, UAxis, VAxis, bPositive);

	// Calculate base position in local chunk coordinates (chunk offset added by scene proxy)
	FVector3f BasePos;
	int32 Coords[3];
	Coords[PrimaryAxis] = SliceIndex;
	Coords[UAxis] = U;
	Coords[VAxis] = V;
	BasePos = FVector3f(
		static_cast<float>(Coords[0]) * VoxelSize,
		static_cast<float>(Coords[1]) * VoxelSize,
		static_cast<float>(Coords[2]) * VoxelSize
	);

	// Calculate the offset for the face (positive faces are offset by 1 voxel)
	FVector3f FaceOffset = FVector3f::ZeroVector;
	if (bPositive)
	{
		FaceOffset[PrimaryAxis] = VoxelSize;
	}

	// Calculate quad size
	const float QuadWidth = Width * VoxelSize;
	const float QuadHeight = Height * VoxelSize;

	// Get the axis vectors for U and V directions
	FVector3f UDir = FVector3f::ZeroVector;
	FVector3f VDir = FVector3f::ZeroVector;
	UDir[UAxis] = VoxelSize;
	VDir[VAxis] = VoxelSize;

	const FVector3f& Normal = FaceNormals[Face];
	const uint32 BaseVertex = MeshData.Positions.Num();

	// Calculate the 4 vertices of the merged quad
	// We need to maintain correct winding order for each face direction
	TArray<FVector3f, TInlineAllocator<4>> Vertices;
	Vertices.SetNum(4);

	// The vertex order depends on the face direction to maintain correct winding
	FVector3f Corner0 = BasePos + FaceOffset;  // Base corner
	FVector3f Corner1 = Corner0 + UDir * Width;  // +U
	FVector3f Corner2 = Corner0 + UDir * Width + VDir * Height;  // +U +V
	FVector3f Corner3 = Corner0 + VDir * Height;  // +V

	// Calculate per-vertex AO at the 4 corner voxels of the merged quad
	// Corner voxel positions in 2D (U,V) space:
	// Vertex 0: (U, V)
	// Vertex 1: (U+Width-1, V)
	// Vertex 2: (U+Width-1, V+Height-1)
	// Vertex 3: (U, V+Height-1)
	uint8 VertexAO[4] = {0, 0, 0, 0};
	if (Config.bCalculateAO)
	{
		// Map 2D corner positions to 3D voxel coordinates
		int32 CornerCoords[4][3];

		// Corner 0: (U, V)
		CornerCoords[0][PrimaryAxis] = SliceIndex;
		CornerCoords[0][UAxis] = U;
		CornerCoords[0][VAxis] = V;

		// Corner 1: (U+Width-1, V)
		CornerCoords[1][PrimaryAxis] = SliceIndex;
		CornerCoords[1][UAxis] = U + Width - 1;
		CornerCoords[1][VAxis] = V;

		// Corner 2: (U+Width-1, V+Height-1)
		CornerCoords[2][PrimaryAxis] = SliceIndex;
		CornerCoords[2][UAxis] = U + Width - 1;
		CornerCoords[2][VAxis] = V + Height - 1;

		// Corner 3: (U, V+Height-1)
		CornerCoords[3][PrimaryAxis] = SliceIndex;
		CornerCoords[3][UAxis] = U;
		CornerCoords[3][VAxis] = V + Height - 1;

		// Calculate AO for each corner vertex
		VertexAO[0] = CalculateVertexAO(Pass, CornerCoords[0][0], CornerCoords[0][1], CornerCoords[0][2], Face, 0);
		VertexAO[1] = CalculateVertexAO(Pass, CornerCoords[1][0], CornerCoords[1][1], CornerCoords[1][2], Face, 1);
		VertexAO[2] = CalculateVertexAO(Pass, CornerCoords[2][0], CornerCoords[2][1], CornerCoords[2][2], Face, 2);
		VertexAO[3] = CalculateVertexAO(Pass, CornerCoords[3][0], CornerCoords[3][1], CornerCoords[3][2], Face, 3);
	}

	// Adjust winding based on face direction to match the original QuadVertices patterns
	// Also track which AO value goes with which vertex after reordering
	int32 AOMapping[4] = {0, 1, 2, 3};
	switch (Face)
	{
	case 0: // +X: Y increases left-to-right, Z increases bottom-to-top (when viewed from +X)
		Vertices[0] = Corner0;
		Vertices[1] = Corner1;
		Vertices[2] = Corner2;
		Vertices[3] = Corner3;
		AOMapping[0] = 0; AOMapping[1] = 1; AOMapping[2] = 2; AOMapping[3] = 3;
		break;
	case 1: // -X: Need to reverse winding
		Vertices[0] = Corner1;
		Vertices[1] = Corner0;
		Vertices[2] = Corner3;
		Vertices[3] = Corner2;
		AOMapping[0] = 1; AOMapping[1] = 0; AOMapping[2] = 3; AOMapping[3] = 2;
		break;
	case 2: // +Y: X increases, Z increases
		Vertices[0] = Corner1;
		Vertices[1] = Corner0;
		Vertices[2] = Corner3;
		Vertices[3] = Corner2;
		AOMapping[0] = 1; AOMapping[1] = 0; AOMapping[2] = 3; AOMapping[3] = 2;
		break;
	case 3: // -Y: Need to reverse
		Vertices[0] = Corner0;
		Vertices[1] = Corner1;
		Vertices[2] = Corner2;
		Vertices[3] = Corner3;
		AOMapping[0] = 0; AOMapping[1] = 1; AOMapping[2] = 2; AOMapping[3] = 3;
		break;
	case 4: // +Z: X increases, Y increases
		Vertices[0] = Corner0;
		Vertices[1] = Corner1;
		Vertices[2] = Corner2;
		Vertices[3] = Corner3;
		AOMapping[0] = 0; AOMapping[1] = 1; AOMapping[2] = 2; AOMapping[3] = 3;
		break;
	case 5: // -Z: Reversed winding to match corrected QuadVertices
		Vertices[0] = Corner3;  // (U, V+H) = top-left
		Vertices[1] = Corner2;  // (U+W, V+H) = top-right
		Vertices[2] = Corner1;  // (U+W, V) = bottom-right
		Vertices[3] = Corner0;  // (U, V) = bottom-left
		AOMapping[0] = 3; AOMapping[1] = 2; AOMapping[2] = 1; AOMapping[3] = 0;
		break;
	}

	// UV coordinates scaled by quad size for proper texture tiling
	// For side faces (0-3), V is flipped so V=0 is at top, V=1 at bottom
	// This matches texture space where V=0 is top of image (grass overhang)
	const float ScaledWidth = Width * Config.UVScale;
	const float ScaledHeight = Height * Config.UVScale;

	// Determine if this is a side face that needs V flipping
	const bool bIsSideFace = (Face >= 0 && Face <= 3);

	FVector2f CornerUV0, CornerUV1, CornerUV2, CornerUV3;
	if (bIsSideFace)
	{
		// Side faces: V flipped (V=0 at top of face, V=1 at bottom)
		// Corner0 = (U, V) at bottom -> UV = (0, Height)
		// Corner1 = (U+Width, V) at bottom -> UV = (Width, Height)
		// Corner2 = (U+Width, V+Height) at top -> UV = (Width, 0)
		// Corner3 = (U, V+Height) at top -> UV = (0, 0)
		CornerUV0 = FVector2f(0.0f, ScaledHeight);
		CornerUV1 = FVector2f(ScaledWidth, ScaledHeight);
		CornerUV2 = FVector2f(ScaledWidth, 0.0f);
		CornerUV3 = FVector2f(0.0f, 0.0f);
	}
	else
	{
		// Top/Bottom faces: standard UV mapping
		// Corner0 = (U, V) -> UV = (0, 0)
		// Corner1 = (U+Width, V) -> UV = (Width, 0)
		// Corner2 = (U+Width, V+Height) -> UV = (Width, Height)
		// Corner3 = (U, V+Height) -> UV = (0, Height)
		CornerUV0 = FVector2f(0.0f, 0.0f);
		CornerUV1 = FVector2f(ScaledWidth, 0.0f);
		CornerUV2 = FVector2f(ScaledWidth, ScaledHeight);
		CornerUV3 = FVector2f(0.0f, ScaledHeight);
	}

	// Reorder UVs to match vertex reordering (same mapping as vertices)
	TArray<FVector2f, TInlineAllocator<4>> UVs;
	UVs.SetNum(4);
	switch (Face)
	{
	case 0: // +X: Vertices[0]=Corner0, [1]=Corner1, [2]=Corner2, [3]=Corner3
		UVs[0] = CornerUV0; UVs[1] = CornerUV1; UVs[2] = CornerUV2; UVs[3] = CornerUV3;
		break;
	case 1: // -X: Vertices[0]=Corner1, [1]=Corner0, [2]=Corner3, [3]=Corner2
		UVs[0] = CornerUV1; UVs[1] = CornerUV0; UVs[2] = CornerUV3; UVs[3] = CornerUV2;
		break;
	case 2: // +Y: Vertices[0]=Corner1, [1]=Corner0, [2]=Corner3, [3]=Corner2
		UVs[0] = CornerUV1; UVs[1] = CornerUV0; UVs[2] = CornerUV3; UVs[3] = CornerUV2;
		break;
	case 3: // -Y: Vertices[0]=Corner0, [1]=Corner1, [2]=Corner2, [3]=Corner3
		UVs[0] = CornerUV0; UVs[1] = CornerUV1; UVs[2] = CornerUV2; UVs[3] = CornerUV3;
		break;
	case 4: // +Z: Vertices[0]=Corner0, [1]=Corner1, [2]=Corner2, [3]=Corner3
		UVs[0] = CornerUV0; UVs[1] = CornerUV1; UVs[2] = CornerUV2; UVs[3] = CornerUV3;
		break;
	case 5: // -Z: Vertices[0]=Corner3, [1]=Corner2, [2]=Corner1, [3]=Corner0
		UVs[0] = CornerUV3; UVs[1] = CornerUV2; UVs[2] = CornerUV1; UVs[3] = CornerUV0;
		break;
	default:
		UVs[0] = CornerUV0; UVs[1] = CornerUV1; UVs[2] = CornerUV2; UVs[3] = CornerUV3;
		break;
	}

	// Convert 6-face index to 3-face type: 0-3=sides(1), 4=top(0), 5=bottom(2)
	const uint8 FaceType = (Face == 4) ? 0 : ((Face == 5) ? 2 : 1);

	// Emit 4 vertices with per-vertex AO and correctly mapped UVs
	for (int32 i = 0; i < 4; i++)
	{
		MeshData.Positions.Add(Vertices[i]);
		MeshData.Normals.Add(Normal);

		// Add UV0 (face UVs for texture tiling)
		if (Config.bGenerateUVs)
		{
			MeshData.UVs.Add(UVs[i]);
		}
		else
		{
			MeshData.UVs.Add(FVector2f::ZeroVector);
		}

		// Add UV1 (MaterialID and FaceType as floats - avoids sRGB conversion issues)
		// These are constant across the entire face, so no interpolation problems
		MeshData.UV1s.Add(FVector2f(static_cast<float>(MaterialID), static_cast<float>(FaceType)));

		// Encode vertex data in color channels for custom vertex factory path:
		// R = MaterialID (legacy, kept for compatibility)
		// G = BiomeID (0-255)
		// B = AO in top 2 bits (0-3 << 6) - varies per vertex
		// A = 255 (unused, alpha channel not reliably passed)
		const uint8 AOValue = Config.bCalculateAO ? VertexAO[AOMapping[i]] : 0;
		const FColor VertexColor(
			MaterialID,      // R: MaterialID (legacy)
			BiomeID,         // G: BiomeID
			AOValue << 6,    // B: AO in top 2 bits
			255
		);
		MeshData.Colors.Add(VertexColor);
	}

	// Emit 6 indices (2 triangles, CW winding)
	MeshData.Indices.Add(BaseVertex + 0);
	MeshData.Indices.Add(BaseVertex + 2);
	MeshData.Indices.Add(BaseVertex + 1);
	MeshData.Indices.Add(BaseVertex + 0);
	MeshData.Indices.Add(BaseVertex + 3);
	MeshData.Indices.Add(BaseVertex + 2);
}

const FVoxelMaterialTable& FVoxelCPUCubicMesher::GetMaterials() const
{
	return Config.Materials.IsValid() ? *Config.Materials : FVoxelMaterialTable::Defaults();
}

bool FVoxelCPUCubicMesher::ShouldRenderFace(
	const FCubicPass& Pass,
	int32 X, int32 Y, int32 Z,
	int32 Face) const
{
	const FIntVector& Offset = FaceOffsets[Face];
	const int32 NX = X + Offset.X;
	const int32 NY = Y + Offset.Y;
	const int32 NZ = Z + Offset.Z;

	// Get neighbor voxel (handles chunk boundaries)
	const FVoxelData Neighbor = Pass.GetVoxel(NX, NY, NZ);

	// Always render face if neighbor is air
	if (Neighbor.IsAir())
	{
		return true;
	}

	// Non-occluding materials (e.g., leaves, glass): render face if EITHER side
	// is non-occluding. This ensures:
	// - Leaf renders all its own faces (internal density)
	// - Neighbors render their face toward leaves (no void through alpha holes)
	const FVoxelData Voxel = Pass.GetVoxel(X, Y, Z);
	const FVoxelMaterialTable& Materials = GetMaterials();
	if (Materials.IsNonOccluding(Voxel.MaterialID) || Materials.IsNonOccluding(Neighbor.MaterialID))
	{
		return true;
	}

	return false;
}

FVoxelData FVoxelCPUCubicMesher::GetSliceVoxel(
	const FVoxelMeshingRequest& Request,
	int32 X, int32 Y, int32 Z)
{
	const int32 ChunkSize = Request.ChunkSize;

	// Handle neighbor chunk lookups
	// Note: For AO calculations, we may need diagonal neighbors that span multiple chunks.
	// We only have face-adjacent neighbor data, so diagonal lookups return air.
	const int32 SliceSize = ChunkSize * ChunkSize;

	// +X neighbor (requires Y and Z to be in bounds)
	if (X >= ChunkSize && X < ChunkSize + 1 && Y >= 0 && Y < ChunkSize && Z >= 0 && Z < ChunkSize)
	{
		if (Request.NeighborXPos.Num() == SliceSize)
		{
			const int32 Index = Y + Z * ChunkSize;
			return Request.NeighborXPos[Index];
		}
		return FVoxelData::Air();
	}

	// -X neighbor (requires Y and Z to be in bounds)
	if (X < 0 && X >= -1 && Y >= 0 && Y < ChunkSize && Z >= 0 && Z < ChunkSize)
	{
		if (Request.NeighborXNeg.Num() == SliceSize)
		{
			const int32 Index = Y + Z * ChunkSize;
			return Request.NeighborXNeg[Index];
		}
		return FVoxelData::Air();
	}

	// +Y neighbor (requires X and Z to be in bounds)
	if (Y >= ChunkSize && Y < ChunkSize + 1 && X >= 0 && X < ChunkSize && Z >= 0 && Z < ChunkSize)
	{
		if (Request.NeighborYPos.Num() == SliceSize)
		{
			const int32 Index = X + Z * ChunkSize;
			return Request.NeighborYPos[Index];
		}
		return FVoxelData::Air();
	}

	// -Y neighbor (requires X and Z to be in bounds)
	if (Y < 0 && Y >= -1 && X >= 0 && X < ChunkSize && Z >= 0 && Z < ChunkSize)
	{
		if (Request.NeighborYNeg.Num() == SliceSize)
		{
			const int32 Index = X + Z * ChunkSize;
			return Request.NeighborYNeg[Index];
		}
		return FVoxelData::Air();
	}

	// +Z neighbor (requires X and Y to be in bounds)
	if (Z >= ChunkSize && Z < ChunkSize + 1 && X >= 0 && X < ChunkSize && Y >= 0 && Y < ChunkSize)
	{
		if (Request.NeighborZPos.Num() == SliceSize)
		{
			const int32 Index = X + Y * ChunkSize;
			return Request.NeighborZPos[Index];
		}
		return FVoxelData::Air();
	}

	// -Z neighbor (requires X and Y to be in bounds)
	if (Z < 0 && Z >= -1 && X >= 0 && X < ChunkSize && Y >= 0 && Y < ChunkSize)
	{
		if (Request.NeighborZNeg.Num() == SliceSize)
		{
			const int32 Index = X + Y * ChunkSize;
			return Request.NeighborZNeg[Index];
		}
		return FVoxelData::Air();
	}

	// Out of bounds in multiple directions (diagonal) or too far out - treat as air
	return FVoxelData::Air();
}

uint8 FVoxelCPUCubicMesher::CalculateVertexAO(
	const FCubicPass& Pass,
	int32 X, int32 Y, int32 Z,
	int32 Face, int32 VertexIndex) const
{
	const FIntVector& Side1 = AONeighborOffsets[Face][VertexIndex][0];
	const FIntVector& Side2 = AONeighborOffsets[Face][VertexIndex][1];
	const FIntVector& Corner = AONeighborOffsets[Face][VertexIndex][2];

	const bool bSide1 = !Pass.GetVoxel(X + Side1.X, Y + Side1.Y, Z + Side1.Z).IsAir();
	const bool bSide2 = !Pass.GetVoxel(X + Side2.X, Y + Side2.Y, Z + Side2.Z).IsAir();
	const bool bCorner = !Pass.GetVoxel(X + Corner.X, Y + Corner.Y, Z + Corner.Z).IsAir();

	// Standard voxel AO formula: if both sides are solid, corner is fully occluded
	if (bSide1 && bSide2)
	{
		return 3;
	}
	return static_cast<uint8>(bSide1 + bSide2 + bCorner);
}

void FVoxelCPUCubicMesher::CalculateFaceAO(
	const FCubicPass& Pass,
	int32 X, int32 Y, int32 Z,
	int32 Face, uint8 OutAO[4]) const
{
	for (int32 V = 0; V < 4; V++)
	{
		OutAO[V] = CalculateVertexAO(Pass, X, Y, Z, Face, V);
	}
}

void FVoxelCPUCubicMesher::EmitQuad(
	FChunkMeshData& MeshData,
	const FCubicPass& Pass,
	int32 X, int32 Y, int32 Z,
	int32 Face,
	const FVoxelData& Voxel) const
{
	const float VoxelSize = Pass.VoxelSize;
	// Calculate local voxel position within chunk (chunk offset added by scene proxy)
	const FVector3f VoxelPos = FVector3f(
		static_cast<float>(X) * VoxelSize,
		static_cast<float>(Y) * VoxelSize,
		static_cast<float>(Z) * VoxelSize
	);

	const FVector3f& Normal = FaceNormals[Face];
	const uint32 BaseVertex = MeshData.Positions.Num();

	// Calculate per-vertex AO if enabled
	uint8 VertexAO[4] = {0, 0, 0, 0};
	if (Config.bCalculateAO)
	{
		CalculateFaceAO(Pass, X, Y, Z, Face, VertexAO);
	}

	// Convert 6-face index to 3-face type: 0-3=sides(1), 4=top(0), 5=bottom(2)
	const uint8 FaceType = (Face == 4) ? 0 : ((Face == 5) ? 2 : 1);

	// Emit 4 vertices
	for (int32 V = 0; V < 4; V++)
	{
		const FVector3f Position = VoxelPos + QuadVertices[Face][V] * VoxelSize;
		MeshData.Positions.Add(Position);
		MeshData.Normals.Add(Normal);

		// Add UV0 (face UVs for texture tiling)
		if (Config.bGenerateUVs)
		{
			MeshData.UVs.Add(FaceUVs[Face][V] * Config.UVScale);
		}
		else
		{
			MeshData.UVs.Add(FVector2f::ZeroVector);
		}

		// Add UV1 (MaterialID and FaceType as floats - avoids sRGB conversion issues)
		// These are constant across the entire face, so no interpolation problems
		MeshData.UV1s.Add(FVector2f(static_cast<float>(Voxel.MaterialID), static_cast<float>(FaceType)));

		// Encode vertex data in color channels for custom vertex factory path:
		// R = MaterialID (legacy, kept for compatibility)
		// G = BiomeID (0-255)
		// B = AO in top 2 bits (0-3 << 6) - varies per vertex
		// A = 255 (unused, alpha channel not reliably passed)
		const uint8 AOValue = Config.bCalculateAO ? VertexAO[V] : 0;
		MeshData.Colors.Add(FColor(
			Voxel.MaterialID,    // R: MaterialID (legacy)
			Voxel.BiomeID,       // G: BiomeID
			AOValue << 6,        // B: AO in top 2 bits
			255));
	}

	// Emit 6 indices (2 triangles, CW winding for Unreal's left-handed coordinate system)
	MeshData.Indices.Add(BaseVertex + 0);
	MeshData.Indices.Add(BaseVertex + 2);
	MeshData.Indices.Add(BaseVertex + 1);
	MeshData.Indices.Add(BaseVertex + 0);
	MeshData.Indices.Add(BaseVertex + 3);
	MeshData.Indices.Add(BaseVertex + 2);
}

// ============================================================================
// Configuration
// ============================================================================

void FVoxelCPUCubicMesher::SetConfig(const FVoxelMeshingConfig& InConfig)
{
	Config = InConfig;
}

const FVoxelMeshingConfig& FVoxelCPUCubicMesher::GetConfig() const
{
	return Config;
}
