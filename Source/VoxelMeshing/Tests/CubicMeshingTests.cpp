// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCPUCubicMesher.h"
#include "VoxelMeshingTypes.h"
#include "VoxelData.h"
#include "ChunkRenderData.h"
#include "VoxelMaterialRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

// ==================== Helper Functions ====================

namespace CubicMeshingTestHelpers
{
	/**
	 * Create a meshing request with all air voxels.
	 */
	FVoxelMeshingRequest CreateEmptyChunkRequest(int32 ChunkSize = 16)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = ChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = 0;

		const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
		Request.VoxelData.SetNum(TotalVoxels);

		for (int32 i = 0; i < TotalVoxels; ++i)
		{
			Request.VoxelData[i] = FVoxelData::Air();
		}

		return Request;
	}

	/**
	 * Create a meshing request with all solid voxels.
	 */
	FVoxelMeshingRequest CreateFullChunkRequest(int32 ChunkSize = 16)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = ChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = 0;

		const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
		Request.VoxelData.SetNum(TotalVoxels);

		for (int32 i = 0; i < TotalVoxels; ++i)
		{
			Request.VoxelData[i] = FVoxelData::Solid(1);
		}

		return Request;
	}

	/**
	 * Create a meshing request with a single solid voxel at center.
	 */
	FVoxelMeshingRequest CreateSingleVoxelRequest(int32 ChunkSize = 16)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = ChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = 0;

		const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
		Request.VoxelData.SetNum(TotalVoxels);

		// All air
		for (int32 i = 0; i < TotalVoxels; ++i)
		{
			Request.VoxelData[i] = FVoxelData::Air();
		}

		// Single solid at center
		const int32 Center = ChunkSize / 2;
		const int32 CenterIndex = Center + Center * ChunkSize + Center * ChunkSize * ChunkSize;
		Request.VoxelData[CenterIndex] = FVoxelData::Solid(1);

		return Request;
	}

	/**
	 * Create a meshing request with two adjacent solid voxels (to test face culling).
	 */
	FVoxelMeshingRequest CreateAdjacentVoxelsRequest(int32 ChunkSize = 16)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = ChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = 0;

		const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
		Request.VoxelData.SetNum(TotalVoxels);

		// All air
		for (int32 i = 0; i < TotalVoxels; ++i)
		{
			Request.VoxelData[i] = FVoxelData::Air();
		}

		// Two adjacent solid voxels at center
		const int32 Center = ChunkSize / 2;
		const int32 Index1 = Center + Center * ChunkSize + Center * ChunkSize * ChunkSize;
		const int32 Index2 = (Center + 1) + Center * ChunkSize + Center * ChunkSize * ChunkSize;
		Request.VoxelData[Index1] = FVoxelData::Solid(1);
		Request.VoxelData[Index2] = FVoxelData::Solid(1);

		return Request;
	}

	/**
	 * Create a meshing request with terrain-like data (half solid, half air).
	 */
	FVoxelMeshingRequest CreateTerrainLikeRequest(int32 ChunkSize = 32)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = ChunkSize;
		Request.VoxelSize = 100.0f;
		Request.LODLevel = 0;

		const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
		Request.VoxelData.SetNum(TotalVoxels);

		// Lower half solid, upper half air
		for (int32 Z = 0; Z < ChunkSize; ++Z)
		{
			for (int32 Y = 0; Y < ChunkSize; ++Y)
			{
				for (int32 X = 0; X < ChunkSize; ++X)
				{
					const int32 Index = X + Y * ChunkSize + Z * ChunkSize * ChunkSize;
					if (Z < ChunkSize / 2)
					{
						Request.VoxelData[Index] = FVoxelData::Solid(1);
					}
					else
					{
						Request.VoxelData[Index] = FVoxelData::Air();
					}
				}
			}
		}

		return Request;
	}
} // namespace CubicMeshingTestHelpers
using namespace CubicMeshingTestHelpers;

// ==================== CPU Mesher Tests ====================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingEmptyChunkTest, "VoxelWorlds.Meshing.Cubic.EmptyChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingEmptyChunkTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();

	TestTrue(TEXT("Mesher should be initialized"), Mesher.IsInitialized());

	// Create empty chunk request
	FVoxelMeshingRequest Request = CreateEmptyChunkRequest(8);

	// Generate mesh
	FChunkMeshData MeshData;
	FVoxelMeshingStats Stats;
	bool bSuccess = Mesher.GenerateMeshCPU(Request, MeshData, Stats);

	TestTrue(TEXT("Empty chunk meshing should succeed"), bSuccess);
	TestEqual(TEXT("Empty chunk should produce 0 vertices"), MeshData.GetVertexCount(), 0);
	TestEqual(TEXT("Empty chunk should produce 0 indices"), MeshData.Indices.Num(), 0);
	TestEqual(TEXT("Empty chunk should produce 0 faces"), Stats.FaceCount, 0u);

	Mesher.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingSingleVoxelTest, "VoxelWorlds.Meshing.Cubic.SingleVoxel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingSingleVoxelTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();

	// Create single voxel request
	FVoxelMeshingRequest Request = CreateSingleVoxelRequest(8);

	// Generate mesh
	FChunkMeshData MeshData;
	FVoxelMeshingStats Stats;
	bool bSuccess = Mesher.GenerateMeshCPU(Request, MeshData, Stats);

	TestTrue(TEXT("Single voxel meshing should succeed"), bSuccess);

	// Single voxel = 6 faces, 4 vertices per face, 6 indices per face
	const int32 ExpectedVertices = 6 * 4;  // 24 vertices
	const int32 ExpectedIndices = 6 * 6;   // 36 indices (6 faces * 2 triangles * 3 indices)

	TestEqual(TEXT("Single voxel should produce 24 vertices"), MeshData.GetVertexCount(), ExpectedVertices);
	TestEqual(TEXT("Single voxel should produce 36 indices"), MeshData.Indices.Num(), ExpectedIndices);
	TestEqual(TEXT("Single voxel should produce 6 faces"), Stats.FaceCount, 6u);
	TestEqual(TEXT("Single voxel should report 1 solid voxel"), Stats.SolidVoxelCount, 1u);

	// Verify normals are unit vectors
	for (int32 i = 0; i < MeshData.Normals.Num(); ++i)
	{
		float Length = MeshData.Normals[i].Size();
		TestTrue(FString::Printf(TEXT("Normal %d should be unit length"), i),
			FMath::IsNearlyEqual(Length, 1.0f, 0.01f));
	}

	Mesher.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingFaceCullingTest, "VoxelWorlds.Meshing.Cubic.FaceCulling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingFaceCullingTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();

	// Disable greedy meshing to test face culling specifically
	FVoxelMeshingConfig Config = Mesher.GetConfig();
	Config.bUseGreedyMeshing = false;
	Mesher.SetConfig(Config);

	// Create adjacent voxels request
	FVoxelMeshingRequest Request = CreateAdjacentVoxelsRequest(8);

	// Generate mesh
	FChunkMeshData MeshData;
	FVoxelMeshingStats Stats;
	bool bSuccess = Mesher.GenerateMeshCPU(Request, MeshData, Stats);

	TestTrue(TEXT("Adjacent voxels meshing should succeed"), bSuccess);

	// Two adjacent voxels should have:
	// - 2 voxels * 6 faces = 12 potential faces
	// - 2 shared faces (one between them, culled from each voxel's perspective)
	// - 12 - 2 = 10 actual faces
	const int32 ExpectedFaces = 10;
	const int32 ExpectedVertices = ExpectedFaces * 4;  // 40 vertices
	const int32 ExpectedIndices = ExpectedFaces * 6;   // 60 indices

	TestEqual(TEXT("Two adjacent voxels should produce 40 vertices"), MeshData.GetVertexCount(), ExpectedVertices);
	TestEqual(TEXT("Two adjacent voxels should produce 60 indices"), MeshData.Indices.Num(), ExpectedIndices);
	TestEqual(TEXT("Two adjacent voxels should produce 10 faces"), Stats.FaceCount, static_cast<uint32>(ExpectedFaces));
	TestEqual(TEXT("Should report 2 culled faces"), Stats.CulledFaceCount, 2u);

	Mesher.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingFullChunkTest, "VoxelWorlds.Meshing.Cubic.FullChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingFullChunkTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();

	// Disable greedy meshing to test per-face output
	FVoxelMeshingConfig Config = Mesher.GetConfig();
	Config.bUseGreedyMeshing = false;
	Mesher.SetConfig(Config);

	// Create full chunk request (small size for test)
	const int32 ChunkSize = 4;
	FVoxelMeshingRequest Request = CreateFullChunkRequest(ChunkSize);

	// Generate mesh
	FChunkMeshData MeshData;
	FVoxelMeshingStats Stats;
	bool bSuccess = Mesher.GenerateMeshCPU(Request, MeshData, Stats);

	TestTrue(TEXT("Full chunk meshing should succeed"), bSuccess);

	// Full chunk should only have exterior faces
	// For a 4^3 chunk, that's 6 faces * 4^2 = 96 faces
	const int32 ExpectedFaces = 6 * ChunkSize * ChunkSize;  // 96
	const int32 ExpectedVertices = ExpectedFaces * 4;       // 384
	const int32 ExpectedIndices = ExpectedFaces * 6;        // 576

	TestEqual(TEXT("Full chunk should produce exterior faces only"), Stats.FaceCount, static_cast<uint32>(ExpectedFaces));
	TestEqual(TEXT("Full chunk vertices"), MeshData.GetVertexCount(), ExpectedVertices);

	// Verify all interior faces were culled
	const int32 TotalSolidVoxels = ChunkSize * ChunkSize * ChunkSize;
	const int32 TotalPotentialFaces = TotalSolidVoxels * 6;
	TestEqual(TEXT("Culled faces should be total - exterior"),
		Stats.CulledFaceCount, static_cast<uint32>(TotalPotentialFaces - ExpectedFaces));

	Mesher.Shutdown();
	return true;
}

// ==================== Performance Test ====================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingPerformanceTest, "VoxelWorlds.Meshing.Cubic.Performance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::MediumPriority)

bool FCubicMeshingPerformanceTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher CPUMesher;
	CPUMesher.Initialize();

	// Create 32^3 terrain request (standard chunk size)
	FVoxelMeshingRequest Request = CreateTerrainLikeRequest(32);

	const int32 NumIterations = 5;

	// Benchmark CPU meshing
	double CPUTotalTime = 0.0;
	for (int32 i = 0; i < NumIterations; ++i)
	{
		Request.ChunkCoord = FIntVector(i, 0, 0);
		FChunkMeshData MeshData;
		FVoxelMeshingStats Stats;

		double StartTime = FPlatformTime::Seconds();
		CPUMesher.GenerateMeshCPU(Request, MeshData, Stats);
		CPUTotalTime += FPlatformTime::Seconds() - StartTime;
	}
	double CPUAvgMs = (CPUTotalTime / NumIterations) * 1000.0;

	AddInfo(FString::Printf(TEXT("32^3 chunk meshing performance:")));
	AddInfo(FString::Printf(TEXT("  CPU average: %.2f ms"), CPUAvgMs));

	// Performance target: CPU < 50ms
	TestTrue(TEXT("CPU meshing should complete in < 50ms"), CPUAvgMs < 50.0);

	CPUMesher.Shutdown();

	return true;
}

// ==================== Boundary/Neighbor Tests ====================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingChunkBoundaryTest, "VoxelWorlds.Meshing.Cubic.ChunkBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingChunkBoundaryTest::RunTest(const FString& Parameters)
{
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();

	const int32 ChunkSize = 4;

	// Create request with solid voxels at +X edge
	FVoxelMeshingRequest Request;
	Request.ChunkCoord = FIntVector(0, 0, 0);
	Request.ChunkSize = ChunkSize;
	Request.VoxelSize = 100.0f;

	const int32 TotalVoxels = ChunkSize * ChunkSize * ChunkSize;
	Request.VoxelData.SetNum(TotalVoxels);

	// All air except for voxels at X = ChunkSize-1 edge
	for (int32 Z = 0; Z < ChunkSize; ++Z)
	{
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const int32 Index = X + Y * ChunkSize + Z * ChunkSize * ChunkSize;
				if (X == ChunkSize - 1)
				{
					Request.VoxelData[Index] = FVoxelData::Solid(1);
				}
				else
				{
					Request.VoxelData[Index] = FVoxelData::Air();
				}
			}
		}
	}

	// First, mesh without neighbor data (should render +X boundary faces)
	FChunkMeshData MeshDataNoNeighbor;
	bool bSuccess1 = Mesher.GenerateMeshCPU(Request, MeshDataNoNeighbor);
	TestTrue(TEXT("Meshing without neighbor should succeed"), bSuccess1);

	int32 FacesWithoutNeighbor = MeshDataNoNeighbor.Indices.Num() / 6;

	// Now add neighbor data showing solid voxels adjacent (should cull +X faces)
	const int32 SliceSize = ChunkSize * ChunkSize;
	Request.NeighborXPos.SetNum(SliceSize);
	for (int32 i = 0; i < SliceSize; ++i)
	{
		Request.NeighborXPos[i] = FVoxelData::Solid(1);  // Adjacent voxels are solid
	}

	FChunkMeshData MeshDataWithNeighbor;
	bool bSuccess2 = Mesher.GenerateMeshCPU(Request, MeshDataWithNeighbor);
	TestTrue(TEXT("Meshing with neighbor should succeed"), bSuccess2);

	int32 FacesWithNeighbor = MeshDataWithNeighbor.Indices.Num() / 6;

	AddInfo(FString::Printf(TEXT("Faces without neighbor: %d, with neighbor: %d"),
		FacesWithoutNeighbor, FacesWithNeighbor));

	// With neighbor data showing solid, +X faces should be culled
	// Original: each edge voxel has 5 exposed faces (not -X which faces interior)
	// With solid neighbor: each edge voxel has 4 exposed faces (+X also culled)
	TestTrue(TEXT("Neighbor data should reduce face count"),
		FacesWithNeighbor < FacesWithoutNeighbor);

	Mesher.Shutdown();
	return true;
}

// ==================== Seam ownership (world modes review WM-C1) ====================
//
// Streaming meshes a cubic chunk in the Interior domain (every face except those on its six boundary
// planes, reading nothing outside the chunk) and gives each shared plane to the pair's face seam job,
// which culls it against both chunks. These tests check the decomposition against meshing the whole
// region as one chunk: interiors + face seams must reproduce exactly the reference faces inside the
// region (none missing, none twice), for greedy and simple meshing, with non-occluding leaves.

namespace CubicSeamTestHelpers
{
	/** A unit face: (min corner of the unit square in region voxel units, Dir * 256 + MaterialID). */
	using FUnitFace = FIntVector4;

	/**
	 * Region voxel content (Size^3): terrain with a sloped heightfield, steps, a tunnel, floating
	 * blocks and a leaves blob, so faces land on every chunk plane in every direction.
	 */
	FVoxelData RegionVoxel(int32 X, int32 Y, int32 Z, int32 Size)
	{
		const int32 Height = Size / 2 + ((X * 3 + Y * 5) % 7) - 3 + ((X / 3 + Y / 2) % 2);
		if (Z <= Height)
		{
			// A tunnel along X through the middle, a few voxels under the surface.
			if (FMath::Abs(Y - Size / 2) <= 1 && Z >= Height - 4 && Z <= Height - 2)
			{
				return FVoxelData::Air();
			}
			const uint8 Mat = (Z == Height) ? EVoxelMaterial::Grass : ((Z + X) % 5 == 0 ? EVoxelMaterial::Stone : EVoxelMaterial::Dirt);
			return FVoxelData::Solid(Mat, static_cast<uint8>((X / 4) % 2));
		}
		// A leaves blob straddling the region's centre planes, and a few floating blocks.
		const FIntVector Centre(Size / 2, Size / 2, Size / 2 + 4);
		if ((FIntVector(X, Y, Z) - Centre).GetAbsMax() <= 2)
		{
			return FVoxelData::Solid(EVoxelMaterial::Leaves);
		}
		if ((X * 7 + Y * 11 + Z * 13) % 29 == 0 && Z < Size - 1)
		{
			return FVoxelData::Solid(EVoxelMaterial::Wood);
		}
		return FVoxelData::Air();
	}

	/** One chunk (N^3) of the region at chunk offset Offset (in chunks). */
	TArray<FVoxelData> ChunkOf(const FIntVector& Offset, int32 N, int32 RegionSize)
	{
		TArray<FVoxelData> Voxels;
		Voxels.SetNum(N * N * N);
		for (int32 Z = 0; Z < N; ++Z)
		for (int32 Y = 0; Y < N; ++Y)
		for (int32 X = 0; X < N; ++X)
		{
			Voxels[X + Y * N + Z * N * N] = RegionVoxel(Offset.X * N + X, Offset.Y * N + Y, Offset.Z * N + Z, RegionSize);
		}
		return Voxels;
	}

	/**
	 * Split each emitted quad (4 vertices each) into unit faces, shifted by OffsetVoxels, and count them.
	 * Returns false if a quad is not an axis-aligned rectangle on the voxel grid.
	 */
	bool CollectUnitFaces(const FChunkMeshData& Mesh, float VoxelSize, const FIntVector& OffsetVoxels, TMap<FUnitFace, int32>& OutFaces)
	{
		if (Mesh.Positions.Num() % 4 != 0)
		{
			return false;
		}
		for (int32 Base = 0; Base < Mesh.Positions.Num(); Base += 4)
		{
			FIntVector Min(INT32_MAX), Max(INT32_MIN);
			for (int32 i = 0; i < 4; ++i)
			{
				const FVector3f& P = Mesh.Positions[Base + i];
				const FIntVector V(FMath::RoundToInt(P.X / VoxelSize), FMath::RoundToInt(P.Y / VoxelSize), FMath::RoundToInt(P.Z / VoxelSize));
				Min = FIntVector(FMath::Min(Min.X, V.X), FMath::Min(Min.Y, V.Y), FMath::Min(Min.Z, V.Z));
				Max = FIntVector(FMath::Max(Max.X, V.X), FMath::Max(Max.Y, V.Y), FMath::Max(Max.Z, V.Z));
			}
			const FVector3f& Nrm = Mesh.Normals[Base];
			const int32 Axis = FMath::Abs(Nrm.X) > 0.5f ? 0 : (FMath::Abs(Nrm.Y) > 0.5f ? 1 : 2);
			const bool bPositive = Nrm[Axis] > 0.0f;
			const int32 Dir = Axis * 2 + (bPositive ? 0 : 1);
			if (Min[Axis] != Max[Axis])
			{
				return false;
			}
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			const int32 Mat = FMath::RoundToInt(Mesh.UV1s[Base].X);
			for (int32 a = Min[U]; a < Max[U]; ++a)
			for (int32 b = Min[V]; b < Max[V]; ++b)
			{
				FIntVector Cell;
				Cell[Axis] = Min[Axis];
				Cell[U] = a;
				Cell[V] = b;
				Cell += OffsetVoxels;
				OutFaces.FindOrAdd(FUnitFace(Cell.X, Cell.Y, Cell.Z, Dir * 256 + Mat))++;
			}
		}
		return true;
	}

	/** Mesh one chunk in a domain (no neighbour slices). */
	FChunkMeshData MeshChunk(FVoxelCPUCubicMesher& Mesher, TArray<FVoxelData> Voxels, int32 N, EVoxelMeshCellDomain Domain)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkSize = N;
		Request.VoxelSize = 100.0f;
		Request.VoxelData = MoveTemp(Voxels);
		Request.MeshCellDomain = Domain;
		FChunkMeshData Mesh;
		Mesher.GenerateMeshCPU(Request, Mesh);
		return Mesh;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingInteriorDomainTest, "VoxelWorlds.Meshing.Cubic.InteriorDomain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingInteriorDomainTest::RunTest(const FString& Parameters)
{
	using namespace CubicSeamTestHelpers;
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();
	const int32 N = 8;

	// A solid chunk has only boundary faces: its interior mesh is empty.
	FChunkMeshData Full = MeshChunk(Mesher, CreateFullChunkRequest(N).VoxelData, N, EVoxelMeshCellDomain::WholeChunk);
	FChunkMeshData Interior = MeshChunk(Mesher, CreateFullChunkRequest(N).VoxelData, N, EVoxelMeshCellDomain::Interior);
	TestTrue(TEXT("Solid chunk, WholeChunk domain: boundary walls"), Full.Positions.Num() > 0);
	TestEqual(TEXT("Solid chunk, Interior domain: nothing"), Interior.Positions.Num(), 0);

	// Interior = Full minus the faces on the chunk's boundary planes, and it never reads neighbour slices.
	for (const bool bGreedy : { false, true })
	{
		FVoxelMeshingConfig Config = Mesher.GetConfig();
		Config.bUseGreedyMeshing = bGreedy;
		Mesher.SetConfig(Config);

		const TArray<FVoxelData> Voxels = ChunkOf(FIntVector(0, 0, 0), N, 2 * N);
		TMap<FUnitFace, int32> FullFaces, InteriorFaces;
		TestTrue(TEXT("Full quads on grid"), CollectUnitFaces(MeshChunk(Mesher, Voxels, N, EVoxelMeshCellDomain::WholeChunk), 100.0f, FIntVector::ZeroValue, FullFaces));
		TestTrue(TEXT("Interior quads on grid"), CollectUnitFaces(MeshChunk(Mesher, Voxels, N, EVoxelMeshCellDomain::Interior), 100.0f, FIntVector::ZeroValue, InteriorFaces));

		int32 Expected = 0, Missing = 0, Extra = 0;
		for (const TPair<FUnitFace, int32>& F : FullFaces)
		{
			const int32 Dir = F.Key.W / 256;
			const int32 Axis = Dir / 2;
			const int32 Plane = FIntVector(F.Key.X, F.Key.Y, F.Key.Z)[Axis];
			if (Plane == 0 || Plane == N)
			{
				continue; // on a boundary plane: the face seam's
			}
			++Expected;
			Missing += InteriorFaces.Contains(F.Key) ? 0 : 1;
		}
		for (const TPair<FUnitFace, int32>& F : InteriorFaces)
		{
			Extra += FullFaces.Contains(F.Key) && F.Value == 1 ? 0 : 1;
		}
		TestTrue(*FString::Printf(TEXT("Interior has faces to compare (greedy=%d)"), bGreedy), Expected > 0);
		TestEqual(*FString::Printf(TEXT("Interior misses no off-boundary face (greedy=%d)"), bGreedy), Missing, 0);
		TestEqual(*FString::Printf(TEXT("Interior adds nothing (greedy=%d)"), bGreedy), Extra, 0);

		// Neighbour slices must not change the interior mesh.
		FVoxelMeshingRequest WithSlices;
		WithSlices.ChunkSize = N;
		WithSlices.VoxelSize = 100.0f;
		WithSlices.VoxelData = Voxels;
		WithSlices.MeshCellDomain = EVoxelMeshCellDomain::Interior;
		WithSlices.NeighborXPos.Init(FVoxelData::Solid(EVoxelMaterial::Stone), N * N);
		WithSlices.NeighborZPos.Init(FVoxelData::Solid(EVoxelMaterial::Stone), N * N);
		FChunkMeshData SliceMesh;
		Mesher.GenerateMeshCPU(WithSlices, SliceMesh);
		const FChunkMeshData NoSliceMesh = MeshChunk(Mesher, Voxels, N, EVoxelMeshCellDomain::Interior);
		TestTrue(*FString::Printf(TEXT("Interior ignores neighbour slices (greedy=%d)"), bGreedy),
			SliceMesh.Positions == NoSliceMesh.Positions && SliceMesh.Indices == NoSliceMesh.Indices && SliceMesh.Colors == NoSliceMesh.Colors);
	}

	// Edge and corner seams carry no cubic geometry.
	FChunkMeshData EdgeMesh, CornerMesh;
	TestTrue(TEXT("Edge seam succeeds"), Mesher.GenerateEdgeSeamMeshCPU(FVoxelEdgeSeamRequest(), EdgeMesh));
	TestTrue(TEXT("Corner seam succeeds"), Mesher.GenerateCornerSeamMeshCPU(FVoxelCornerSeamRequest(), CornerMesh));
	TestEqual(TEXT("Edge seam is empty"), EdgeMesh.Positions.Num(), 0);
	TestEqual(TEXT("Corner seam is empty"), CornerMesh.Positions.Num(), 0);

	Mesher.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingSeamClosureTest, "VoxelWorlds.Meshing.Cubic.SeamClosure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCubicMeshingSeamClosureTest::RunTest(const FString& Parameters)
{
	using namespace CubicSeamTestHelpers;
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();
	const int32 N = 8;
	const int32 R = 2 * N;
	const float VoxelSize = 100.0f;

	TArray<FVoxelData> Region;
	Region.SetNum(R * R * R);
	for (int32 Z = 0; Z < R; ++Z)
	for (int32 Y = 0; Y < R; ++Y)
	for (int32 X = 0; X < R; ++X)
	{
		Region[X + Y * R + Z * R * R] = RegionVoxel(X, Y, Z, R);
	}

	TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>> Chunks;
	for (int32 k = 0; k < 2; ++k)
	for (int32 j = 0; j < 2; ++j)
	for (int32 i = 0; i < 2; ++i)
	{
		Chunks.Add(FIntVector(i, j, k), MakeShared<const TArray<FVoxelData>>(ChunkOf(FIntVector(i, j, k), N, R)));
	}

	for (const bool bGreedy : { false, true })
	{
		FVoxelMeshingConfig Config = Mesher.GetConfig();
		Config.bUseGreedyMeshing = bGreedy;
		Mesher.SetConfig(Config);

		// Reference: the whole 2x2x2 region meshed as one chunk; keep the faces strictly inside it.
		TMap<FUnitFace, int32> Reference;
		TestTrue(TEXT("Reference quads on grid"), CollectUnitFaces(MeshChunk(Mesher, Region, R, EVoxelMeshCellDomain::WholeChunk), VoxelSize, FIntVector::ZeroValue, Reference));
		TSet<FUnitFace> Inside;
		int32 OnChunkPlanes = 0;
		for (const TPair<FUnitFace, int32>& F : Reference)
		{
			const int32 Axis = (F.Key.W / 256) / 2;
			const int32 Plane = FIntVector(F.Key.X, F.Key.Y, F.Key.Z)[Axis];
			if (Plane != 0 && Plane != R)
			{
				Inside.Add(F.Key);
				OnChunkPlanes += (Plane == N) ? 1 : 0;
			}
		}

		// Decomposed: 8 interiors + 12 face seams, each moved into the region's frame.
		TMap<FUnitFace, int32> Decomposed;
		bool bOnGrid = true;
		int32 SeamFaces = 0;
		for (const TPair<FIntVector, TSharedPtr<const TArray<FVoxelData>>>& Chunk : Chunks)
		{
			bOnGrid &= CollectUnitFaces(MeshChunk(Mesher, *Chunk.Value, N, EVoxelMeshCellDomain::Interior), VoxelSize, Chunk.Key * N, Decomposed);
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				FIntVector BCoord = Chunk.Key;
				BCoord[Axis] += 1;
				if (!Chunks.Contains(BCoord))
				{
					continue;
				}
				FVoxelFaceSeamRequest Seam;
				Seam.OwnerChunkCoord = Chunk.Key;
				Seam.Axis = static_cast<uint8>(Axis);
				Seam.ChunkSize = N;
				Seam.VoxelSize = VoxelSize;
				Seam.VoxelDataA = Chunk.Value;
				Seam.VoxelDataB = Chunks[BCoord];
				FChunkMeshData SeamMesh;
				TestTrue(TEXT("Face seam succeeds"), Mesher.GenerateFaceSeamMeshCPU(Seam, SeamMesh));
				SeamFaces += SeamMesh.Positions.Num() / 4;
				bOnGrid &= CollectUnitFaces(SeamMesh, VoxelSize, Chunk.Key * N, Decomposed);
			}
		}
		TestTrue(TEXT("Decomposed quads on grid"), bOnGrid);

		int32 Missing = 0, Extra = 0, Twice = 0;
		for (const FUnitFace& F : Inside)
		{
			Missing += Decomposed.Contains(F) ? 0 : 1;
		}
		for (const TPair<FUnitFace, int32>& F : Decomposed)
		{
			Extra += Inside.Contains(F.Key) ? 0 : 1;
			Twice += F.Value > 1 ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("greedy=%d: %d unit faces inside the region, %d on the chunk planes, %d seam quads"),
			bGreedy, Inside.Num(), OnChunkPlanes, SeamFaces));
		TestTrue(*FString::Printf(TEXT("The chunk planes carry faces to check (greedy=%d)"), bGreedy), OnChunkPlanes > 20 && SeamFaces > 0);
		TestEqual(*FString::Printf(TEXT("No face missing (greedy=%d)"), bGreedy), Missing, 0);
		TestEqual(*FString::Printf(TEXT("No extra face (greedy=%d)"), bGreedy), Extra, 0);
		TestEqual(*FString::Printf(TEXT("No face emitted twice (greedy=%d)"), bGreedy), Twice, 0);
	}

	// Seam positions are in the owner's frame: the shared plane sits at ChunkSize along the axis.
	{
		TArray<FVoxelData> A, B;
		A.Init(FVoxelData::Air(), N * N * N);
		B.Init(FVoxelData::Air(), N * N * N);
		A[(N - 1) + 2 * N + 3 * N * N] = FVoxelData::Solid(EVoxelMaterial::Stone); // touches the +X plane, B side air
		FVoxelFaceSeamRequest Seam;
		Seam.Axis = 0;
		Seam.ChunkSize = N;
		Seam.VoxelSize = VoxelSize;
		Seam.VoxelDataA = MakeShared<const TArray<FVoxelData>>(A);
		Seam.VoxelDataB = MakeShared<const TArray<FVoxelData>>(B);
		FChunkMeshData SeamMesh;
		Mesher.GenerateFaceSeamMeshCPU(Seam, SeamMesh);
		TestEqual(TEXT("One block against air across the plane: one quad"), SeamMesh.Positions.Num(), 4);
		bool bOnPlane = SeamMesh.Positions.Num() == 4;
		for (const FVector3f& P : SeamMesh.Positions)
		{
			bOnPlane &= FMath::IsNearlyEqual(P.X, N * VoxelSize);
		}
		TestTrue(TEXT("The quad lies on the shared plane in the owner's frame"), bOnPlane);
		TestTrue(TEXT("It faces +X"), SeamMesh.Normals.Num() == 4 && SeamMesh.Normals[0].X > 0.5f);

		// The same block with a solid voxel across the plane is culled; B's face toward A is not emitted.
		B[0 + 2 * N + 3 * N * N] = FVoxelData::Solid(EVoxelMaterial::Dirt);
		Seam.VoxelDataB = MakeShared<const TArray<FVoxelData>>(B);
		Mesher.GenerateFaceSeamMeshCPU(Seam, SeamMesh);
		TestEqual(TEXT("Solid against solid across the plane: no face"), SeamMesh.Positions.Num(), 0);
	}

	Mesher.Shutdown();
	return true;
}

// ==================== The row masks against the voxel masks (G311) ====================

namespace CubicRowMaskTestHelpers
{
	/** A solid voxel of a material and biome at a density at or over the surface. */
	FVoxelData SolidVoxel(uint8 Material, uint8 Biome = 0, uint8 Density = 255)
	{
		FVoxelData V = FVoxelData::Solid(Material, Biome);
		V.Density = Density;
		return V;
	}

	/** Air that still carries a material, a biome and the water flag (what a sea's voxels hold), at a density under the surface. */
	FVoxelData WaterAir(uint8 Material, uint8 Density = 0)
	{
		FVoxelData V(Material, Density, 3);
		V.SetWaterFlag(true);
		return V;
	}

	/** A block-world terrain column field with every material the cases need: grass over dirt over stone, ores, wood and leaves, water air above. */
	FVoxelData TerrainVoxel(int32 X, int32 Y, int32 Z, int32 N, const FVector& Seed)
	{
		const float Height = N * 0.5f + N * 0.2f * FMath::PerlinNoise2D(FVector2D((X + Seed.X) / 11.0, (Y + Seed.Y) / 11.0))
			+ N * 0.08f * FMath::PerlinNoise2D(FVector2D((X + Seed.X) / 4.0 + 7.0, (Y + Seed.Y) / 4.0 + 3.0));
		const uint8 Biome = static_cast<uint8>(((X + Y) / 8) & 3);
		if (Z < Height - 4)
		{
			const float Ore = FMath::PerlinNoise3D(FVector(X, Y, Z) / 3.0f + Seed);
			return SolidVoxel(static_cast<uint8>(Ore > 0.35f ? EVoxelMaterial::Iron : (Ore < -0.4f ? 255 : EVoxelMaterial::Stone)), Biome);
		}
		if (Z < Height - 1)
		{
			return SolidVoxel(EVoxelMaterial::Dirt, Biome, static_cast<uint8>(127 + (X * 7 + Y * 3 + Z) % 129));
		}
		if (Z < Height)
		{
			return SolidVoxel(EVoxelMaterial::Grass, Biome);
		}
		// A tree now and then: a wood trunk and a leaf crown.
		const bool bTrunk = ((X * 31 + Y * 17) % 23 == 0) && Z < Height + 4;
		if (bTrunk)
		{
			return SolidVoxel(EVoxelMaterial::Wood, Biome);
		}
		const bool bCrown = ((X / 3 * 31 + Y / 3 * 17) % 5 == 0) && Z >= Height + 3 && Z < Height + 6;
		if (bCrown)
		{
			return SolidVoxel(EVoxelMaterial::Leaves, Biome);
		}
		// Water air under a sea level, plain air (some at density 126: just under the surface) over it.
		return (Z < N * 0.55f) ? WaterAir(EVoxelMaterial::Sand) : FVoxelData(0, static_cast<uint8>((X + Z) % 2 ? 126 : 0), 0, 0);
	}

	FVoxelMeshingRequest MakeRequest(int32 N, TFunctionRef<FVoxelData(int32, int32, int32)> Voxel)
	{
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = FIntVector(1, -2, 3);
		Request.ChunkSize = N;
		Request.VoxelSize = 100.0f;
		Request.VoxelData.SetNum(N * N * N);
		for (int32 Z = 0; Z < N; ++Z)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					Request.VoxelData[X + Y * N + Z * N * N] = Voxel(X, Y, Z);
				}
			}
		}
		return Request;
	}

	/** A neighbour plane (N * N, the request's layout for that face) from a function of its two in-plane coordinates. */
	TArray<FVoxelData> MakePlane(int32 N, TFunctionRef<FVoxelData(int32, int32)> Voxel)
	{
		TArray<FVoxelData> Plane;
		Plane.SetNum(N * N);
		for (int32 B = 0; B < N; ++B)
		{
			for (int32 A = 0; A < N; ++A)
			{
				Plane[A + B * N] = Voxel(A, B);
			}
		}
		return Plane;
	}

	/** The six neighbour planes' arrays of a request, +X -X +Y -Y +Z -Z. */
	TArray<FVoxelData>* Planes(FVoxelMeshingRequest& Request, int32 Face)
	{
		TArray<FVoxelData>* All[6] = { &Request.NeighborXPos, &Request.NeighborXNeg, &Request.NeighborYPos,
			&Request.NeighborYNeg, &Request.NeighborZPos, &Request.NeighborZNeg };
		return All[Face];
	}

	/** The neighbour settings a case is meshed with. */
	enum class ENeighbors : uint8 { Interior, Missing, Terrain, UniformAir, UniformSolid, UniformLeaves, Mixed, WrongSize };

	const TCHAR* NeighborsName(ENeighbors N)
	{
		switch (N)
		{
		case ENeighbors::Interior: return TEXT("interior");
		case ENeighbors::Missing: return TEXT("whole, no neighbour");
		case ENeighbors::Terrain: return TEXT("whole, terrain neighbours");
		case ENeighbors::UniformAir: return TEXT("whole, uniform air neighbours");
		case ENeighbors::UniformSolid: return TEXT("whole, uniform stone neighbours");
		case ENeighbors::UniformLeaves: return TEXT("whole, uniform leaf neighbours");
		case ENeighbors::Mixed: return TEXT("whole, some missing");
		default: return TEXT("whole, a plane of the wrong size");
		}
	}

	/** The request with its domain and neighbour planes set as the setting says (the chunk's voxels kept). */
	void SetNeighbors(FVoxelMeshingRequest& Request, ENeighbors Setting, const FVector& Seed)
	{
		const int32 N = Request.ChunkSize;
		Request.MeshCellDomain = (Setting == ENeighbors::Interior) ? EVoxelMeshCellDomain::Interior : EVoxelMeshCellDomain::WholeChunk;
		for (int32 Face = 0; Face < 6; ++Face)
		{
			Planes(Request, Face)->Reset();
		}
		if (Setting == ENeighbors::Interior || Setting == ENeighbors::Missing)
		{
			return;
		}
		for (int32 Face = 0; Face < 6; ++Face)
		{
			TArray<FVoxelData>& Plane = *Planes(Request, Face);
			if (Setting == ENeighbors::Mixed && Face % 3 == 0)
			{
				continue; // +X and -Y missing
			}
			switch (Setting)
			{
			case ENeighbors::UniformAir: Plane = MakePlane(N, [](int32, int32) { return FVoxelData::Air(); }); break;
			case ENeighbors::UniformSolid: Plane = MakePlane(N, [](int32, int32) { return SolidVoxel(EVoxelMaterial::Stone); }); break;
			case ENeighbors::UniformLeaves: Plane = MakePlane(N, [](int32, int32) { return SolidVoxel(EVoxelMaterial::Leaves); }); break;
			default:
			{
				// A terrain neighbour's plane: the same field one chunk over, read along the plane's two axes.
				const int32 Axis = Face / 2;
				const int32 Fixed = (Face % 2 == 0) ? N : -1;
				Plane = MakePlane(N, [N, Axis, Fixed, &Seed](int32 A, int32 B)
				{
					int32 C[3];
					C[Axis] = Fixed;
					C[Axis == 0 ? 1 : 0] = A;
					C[Axis == 2 ? 1 : 2] = B;
					return TerrainVoxel(C[0], C[1], C[2], N, Seed);
				});
				break;
			}
			}
			if (Setting == ENeighbors::WrongSize && Face == 4)
			{
				// A deeper plane than one: the mesher reads it as missing (air), both ways.
				const TArray<FVoxelData> Copy = Plane;
				Plane.Append(Copy);
			}
		}
	}

	/**
	 * Mesh a request both ways with a config and compare the meshes array for array and the stats.
	 * @return true when the two are the same
	 */
	bool SameBothWays(FAutomationTestBase& Test, FVoxelCPUCubicMesher& Mesher, const FVoxelMeshingRequest& Request, const FString& Case,
		int32& OutFacesSeen)
	{
		FChunkMeshData Voxels, Rows;
		FVoxelMeshingStats VoxelStats, RowStats;
		Mesher.GenerateMeshCPUWithPath(Request, Voxels, VoxelStats, FVoxelCPUCubicMesher::EMaskPath::Voxels);
		Mesher.GenerateMeshCPUWithPath(Request, Rows, RowStats, FVoxelCPUCubicMesher::EMaskPath::Rows);
		const bool bSame = FVoxelCPUCubicMesher::AreMeshesIdentical(Voxels, Rows)
			&& VoxelStats.VertexCount == RowStats.VertexCount && VoxelStats.IndexCount == RowStats.IndexCount
			&& VoxelStats.FaceCount == RowStats.FaceCount && VoxelStats.SolidVoxelCount == RowStats.SolidVoxelCount
			&& VoxelStats.CulledFaceCount == RowStats.CulledFaceCount;
		if (!bSame)
		{
			Test.AddError(FString::Printf(TEXT("%s: the row masks mesh differently (voxels %d vertices %d indices %u faces %u solid, rows %d %d %u %u)"),
				*Case, Voxels.Positions.Num(), Voxels.Indices.Num(), VoxelStats.FaceCount, VoxelStats.SolidVoxelCount,
				Rows.Positions.Num(), Rows.Indices.Num(), RowStats.FaceCount, RowStats.SolidVoxelCount));
		}
		OutFacesSeen += Voxels.Positions.Num() / 4;
		return bSame;
	}

	/** The meshing configs a case is meshed with: greedy and simple, AO on and off, the default table (leaves non-occluding). */
	TArray<TPair<FString, FVoxelMeshingConfig>> Configs()
	{
		TArray<TPair<FString, FVoxelMeshingConfig>> Out;
		for (int32 Greedy = 1; Greedy >= 0; --Greedy)
		{
			for (int32 AO = 1; AO >= 0; --AO)
			{
				FVoxelMeshingConfig Config;
				Config.bUseGreedyMeshing = Greedy != 0;
				Config.bCalculateAO = AO != 0;
				Config.UVScale = Greedy ? 1.0f : 0.5f;
				Out.Emplace(FString::Printf(TEXT("%s%s"), Greedy ? TEXT("greedy") : TEXT("simple"), AO ? TEXT("+AO") : TEXT("")), Config);
			}
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingRowMasksSameTest, "VoxelWorlds.Meshing.Cubic.RowMasksSame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::MediumPriority)

bool FCubicMeshingRowMasksSameTest::RunTest(const FString& Parameters)
{
	using namespace CubicRowMaskTestHelpers;

	// The chunks (G311): every kind the masks must get right, at sizes 16, 32, 64 and an odd 7.
	struct FCase
	{
		FString Name;
		TFunction<FVoxelData(int32, int32, int32, int32)> Voxel; // X, Y, Z, N
	};
	const FVector Seed(13.0, -7.0, 5.0);
	TArray<FCase> Cases;
	Cases.Add({ TEXT("all air"), [](int32, int32, int32, int32) { return FVoxelData::Air(); } });
	Cases.Add({ TEXT("all stone"), [](int32, int32, int32, int32) { return SolidVoxel(EVoxelMaterial::Stone); } });
	Cases.Add({ TEXT("all leaves"), [](int32, int32, int32, int32) { return SolidVoxel(EVoxelMaterial::Leaves); } });
	Cases.Add({ TEXT("checkerboard of stone and leaves"), [](int32 X, int32 Y, int32 Z, int32)
	{
		return ((X + Y + Z) & 1) ? FVoxelData::Air() : SolidVoxel((X & 2) ? EVoxelMaterial::Leaves : EVoxelMaterial::Stone, static_cast<uint8>(Z & 3));
	} });
	Cases.Add({ TEXT("terrain with trees and a sea"), [&Seed](int32 X, int32 Y, int32 Z, int32 N) { return TerrainVoxel(X, Y, Z, N, Seed); } });
	Cases.Add({ TEXT("edited terrain"), [&Seed](int32 X, int32 Y, int32 Z, int32 N)
	{
		// A dug sphere and a placed box of planks (wood) and glass-like leaves, as edits leave a chunk.
		const FVector C(N * 0.4, N * 0.6, N * 0.5);
		if (FVector::DistSquared(FVector(X, Y, Z), C) < FMath::Square(N * 0.25))
		{
			return FVoxelData::Air();
		}
		if (X >= N / 2 && X < N / 2 + 3 && Y >= 1 && Y < 5 && Z >= N - 4)
		{
			return SolidVoxel((Y == 2) ? EVoxelMaterial::Leaves : EVoxelMaterial::Wood, 1);
		}
		return TerrainVoxel(X, Y, Z, N, Seed);
	} });
	Cases.Add({ TEXT("water air against stone"), [](int32 X, int32 Y, int32 Z, int32 N)
	{
		return (Z < N / 3 || (X == N / 2 && Y == N / 2)) ? SolidVoxel(EVoxelMaterial::Stone) : WaterAir(EVoxelMaterial::Sand, static_cast<uint8>((X * Y) % 127));
	} });
	Cases.Add({ TEXT("leaves inside stone and in the air"), [](int32 X, int32 Y, int32 Z, int32 N)
	{
		if (X > 1 && X < N - 2 && Y > 1 && Y < N - 2 && Z > 1 && Z < N / 2)
		{
			return SolidVoxel(EVoxelMaterial::Leaves, 2);
		}
		if (Z < N / 2 + 1)
		{
			return SolidVoxel(EVoxelMaterial::Stone, 2);
		}
		return ((X + Y) % 3 == 0) ? SolidVoxel(EVoxelMaterial::Leaves) : FVoxelData::Air();
	} });
	Cases.Add({ TEXT("densities about the surface"), [](int32 X, int32 Y, int32 Z, int32)
	{
		const uint8 Density = static_cast<uint8>(124 + (X + 2 * Y + 3 * Z) % 7); // 124..130: 127 is the first solid
		return FVoxelData(static_cast<uint8>((X * 5 + Z) % 23), Density, static_cast<uint8>(Y & 1), 0);
	} });
	Cases.Add({ TEXT("material 255 and every biome bit"), [](int32 X, int32 Y, int32 Z, int32 N)
	{
		return (Z < N / 2) ? SolidVoxel(static_cast<uint8>((X % 4 == 0) ? 255 : EVoxelMaterial::Gold), static_cast<uint8>((X * 37 + Y * 11) & 0xFF)) : FVoxelData::Air();
	} });
	// A single voxel at each corner, edge middle and face middle (each case one voxel), of stone and of leaves.
	for (int32 CX = 0; CX < 3; ++CX)
	{
		for (int32 CY = 0; CY < 3; ++CY)
		{
			for (int32 CZ = 0; CZ < 3; ++CZ)
			{
				const int32 Ends = (CX != 1) + (CY != 1) + (CZ != 1);
				if (Ends == 0)
				{
					continue; // the centre: SingleVoxel's case
				}
				for (int32 Leaf = 0; Leaf < 2; ++Leaf)
				{
					Cases.Add({ FString::Printf(TEXT("single %s voxel at %s (%d,%d,%d)"), Leaf ? TEXT("leaf") : TEXT("stone"),
						Ends == 3 ? TEXT("a corner") : (Ends == 2 ? TEXT("an edge") : TEXT("a face")), CX, CY, CZ),
						[CX, CY, CZ, Leaf](int32 X, int32 Y, int32 Z, int32 N)
					{
						const auto At = [N](int32 C) { return C == 0 ? 0 : (C == 1 ? N / 2 : N - 1); };
						return (X == At(CX) && Y == At(CY) && Z == At(CZ))
							? SolidVoxel(Leaf ? EVoxelMaterial::Leaves : EVoxelMaterial::Stone) : FVoxelData::Air();
					} });
				}
			}
		}
	}

	const ENeighbors Settings[] = { ENeighbors::Interior, ENeighbors::Missing, ENeighbors::Terrain, ENeighbors::UniformAir,
		ENeighbors::UniformSolid, ENeighbors::UniformLeaves, ENeighbors::Mixed, ENeighbors::WrongSize };
	const int32 Sizes[] = { 16, 32, 64, 7 };
	int32 Compared = 0;
	int32 Different = 0;
	int32 FacesSeen = 0;
	for (const TPair<FString, FVoxelMeshingConfig>& Config : Configs())
	{
		FVoxelCPUCubicMesher Mesher;
		Mesher.Initialize();
		Mesher.SetConfig(Config.Value);
		for (const int32 N : Sizes)
		{
			// The big chunks with every case and setting would be slow on the voxel path: 64 takes the main cases.
			for (int32 CaseIndex = 0; CaseIndex < Cases.Num(); ++CaseIndex)
			{
				const FCase& Case = Cases[CaseIndex];
				if (N == 64 && Case.Name.StartsWith(TEXT("single")) && !Case.Name.Contains(TEXT("a corner")))
				{
					continue;
				}
				FVoxelMeshingRequest Request = MakeRequest(N, [&Case, N](int32 X, int32 Y, int32 Z) { return Case.Voxel(X, Y, Z, N); });
				for (const ENeighbors Setting : Settings)
				{
					if (N == 64 && Setting != ENeighbors::Interior && Setting != ENeighbors::Terrain && Setting != ENeighbors::Mixed)
					{
						continue;
					}
					SetNeighbors(Request, Setting, Seed);
					// Cubic meshes at full resolution whatever the LOD (D7): a request's LOD changes nothing either way.
					Request.LODLevel = (CaseIndex % 3);
					++Compared;
					Different += SameBothWays(*this, Mesher, Request, FString::Printf(TEXT("%s, size %d, %s, %s, LOD %d"), *Case.Name, N,
						NeighborsName(Setting), *Config.Key, Request.LODLevel), FacesSeen) ? 0 : 1;
				}
			}
		}
		Mesher.Shutdown();
	}
	AddInfo(FString::Printf(TEXT("%d meshes compared both ways (%d faces on the voxel path), %d different"), Compared, FacesSeen, Different));
	TestTrue(TEXT("The cases make faces"), FacesSeen > 0);
	TestEqual(TEXT("Every mesh the same both ways"), Different, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCubicMeshingRowMasksBenchTest, "VoxelWorlds.Meshing.Cubic.RowMasksBench",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::MediumPriority)

bool FCubicMeshingRowMasksBenchTest::RunTest(const FString& Parameters)
{
	using namespace CubicRowMaskTestHelpers;

	// A 64-voxel terrain chunk (G311) meshed both ways, the Interior domain as a mesh job and the WholeChunk domain as a
	// collision cook, greedy with AO as the block world's configuration: the milliseconds a pass, the same mesh.
	const FVector Seed(3.0, 29.0, -11.0);
	const int32 N = 64;
	FVoxelMeshingRequest Request = MakeRequest(N, [N, &Seed](int32 X, int32 Y, int32 Z) { return TerrainVoxel(X, Y, Z, N, Seed); });
	FVoxelMeshingConfig Config;
	Config.bUseGreedyMeshing = true;
	Config.bCalculateAO = true;
	FVoxelCPUCubicMesher Mesher;
	Mesher.Initialize();
	Mesher.SetConfig(Config);
	const int32 Runs = 5;
	for (const ENeighbors Setting : { ENeighbors::Interior, ENeighbors::Terrain })
	{
		SetNeighbors(Request, Setting, Seed);
		double Best[2] = { 1e9, 1e9 };
		FChunkMeshData Meshes[2];
		for (int32 Run = 0; Run < Runs; ++Run)
		{
			for (int32 Path = 0; Path < 2; ++Path)
			{
				FVoxelMeshingStats Stats;
				const double T0 = FPlatformTime::Seconds();
				Mesher.GenerateMeshCPUWithPath(Request, Meshes[Path], Stats,
					Path == 0 ? FVoxelCPUCubicMesher::EMaskPath::Voxels : FVoxelCPUCubicMesher::EMaskPath::Rows);
				Best[Path] = FMath::Min(Best[Path], (FPlatformTime::Seconds() - T0) * 1000.0);
			}
		}
		AddInfo(FString::Printf(TEXT("64^3 terrain, %s: voxel masks %.2f ms, row masks %.2f ms (best of %d), %d quads"),
			NeighborsName(Setting), Best[0], Best[1], Runs, Meshes[1].Positions.Num() / 4));
		TestTrue(TEXT("The same mesh both ways"), FVoxelCPUCubicMesher::AreMeshesIdentical(Meshes[0], Meshes[1]));
		TestTrue(TEXT("The chunk has faces"), Meshes[1].Positions.Num() > 0);
	}
	// The uniform chunks a block world's mesh jobs also reach (about a third all air, a tenth all stone on Review_Cubic).
	for (int32 Uniform = 0; Uniform < 2; ++Uniform)
	{
		FVoxelMeshingRequest Flat = MakeRequest(N, [Uniform](int32, int32, int32) { return Uniform ? SolidVoxel(EVoxelMaterial::Stone) : FVoxelData::Air(); });
		SetNeighbors(Flat, ENeighbors::Interior, Seed);
		double Best[2] = { 1e9, 1e9 };
		for (int32 Run = 0; Run < Runs; ++Run)
		{
			for (int32 Path = 0; Path < 2; ++Path)
			{
				FChunkMeshData Mesh;
				FVoxelMeshingStats Stats;
				const double T0 = FPlatformTime::Seconds();
				Mesher.GenerateMeshCPUWithPath(Flat, Mesh, Stats, Path == 0 ? FVoxelCPUCubicMesher::EMaskPath::Voxels : FVoxelCPUCubicMesher::EMaskPath::Rows);
				Best[Path] = FMath::Min(Best[Path], (FPlatformTime::Seconds() - T0) * 1000.0);
				TestEqual(TEXT("A uniform chunk's Interior pass has no face"), Mesh.Positions.Num(), 0);
			}
		}
		AddInfo(FString::Printf(TEXT("64^3 %s, interior: voxel masks %.2f ms, row masks %.2f ms (best of %d)"),
			Uniform ? TEXT("all stone") : TEXT("all air"), Best[0], Best[1], Runs));
	}
	Mesher.Shutdown();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
