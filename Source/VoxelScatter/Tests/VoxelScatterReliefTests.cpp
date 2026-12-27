// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "VoxelScatterExtraction.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelCPUNoiseGenerator.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelSurfaceQuery.h"
// The generation suite's requests (header only): the relief plane's relief and the parity requests
#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

// ---------------------------------------------------------------------------
// Scatter on a world with the 3D relief (the terrain variety plan). The relief puts the ground up to its reach under or
// over the terrain height and can overhang; the extraction's buried-chunk test and classes take it into account.
//
// - Scatter.Relief3D.TopsAreSurface: plane_biomes with the relief plane's relief carving (bias -0.5), the chunks its
//   surface crosses in X, Y 0..1: of the columns' topmost points, at least 95 % are not underground. The control, the
//   buried-chunk test as it was without the relief's reach (the chunk's top under the height less 1.5 voxels), worked out
//   from the same extraction: under 80 %.
// - Scatter.Relief3D.NothingUnderARoof: at bias 0, the chunk columns X, Y 0..3 (TopsAreSurface's 2 x 2 hold 23): at least 50 points are underground within their
//   column's relief reach of the height; every one is flagged under the relief and refused by a definition whose mask is
//   Underground (which takes the same point without the flag) and by one whose mask is Surface. On plane_caves with the
//   relief and every cave layer from 40 voxels, over the chunk columns X, Y 0..1 down to six layers under the band, the cave
//   floors under the reach are not flagged. By brute force over the generated voxels (and those of the layer over the
//   band): every point within the reach with solid ground over it up to the column's height plus its reach above is
//   flagged, its roof in its own chunk or past its top face (at least 10 of these); no point under open sky is.
// - Scatter.Relief.BlockLoweredGround (a block world, the block relief plane, D435): at a bias of -0.5 the relief lowers the
//   ground more than 1.5 voxels under the height in whole chunks; every such point under open sky (brute force) is
//   surface, not underground.
// - Scatter.Relief.BlockUnderARoof: the block relief plane at bias 0: every point under a roof the relief made (brute force),
//   its roof in its own chunk or past its top face, is underground and flagged under the relief; no point under open sky is.
// - Scatter.Relief.BlockOffIsIdentical: the block relief plane and plane_caves as a block world, both with the relief off,
//   extract, by count and by hash, what they did before the block extractor read the relief.
// Pure: the extractor on chunks generated on the CPU.
// ---------------------------------------------------------------------------

namespace VoxelScatterReliefTestUtils
{
	namespace Requests = VoxelGenerationTestRequests;

	/** TopsAreSurface's chunk columns: X and Y from 0 to ChunkColumns - 1 */
	constexpr int32 ChunkColumns = 2;
	/** NothingUnderARoof's at bias 0: X and Y 0..3, as the 2 x 2 hold 23 points under a roof the relief made */
	constexpr int32 RoofChunkColumns = 4;

	/** A relief world: the request generation takes, the world mode and the extraction context made from it */
	struct FReliefWorld
	{
		FVoxelNoiseGenerationRequest Request;
		TSharedPtr<FInfinitePlaneWorldMode> Mode;
		FScatterExtractionContext Context;
		/** A block world: extracted by block top, without the steep-face density (D263 (4)) */
		bool bBlocks = false;

		/**
		 * @param Base A plane request (its terrain, biomes, conditioning and caves)
		 * @param Bias The relief's bias; the rest is the relief plane's relief (MakeReliefPlane)
		 * @param bInBlocks A block world
		 * @param bRelief Whether the relief is on
		 */
		FReliefWorld(const FVoxelNoiseGenerationRequest& Base, float Bias, bool bInBlocks = false, bool bRelief = true)
		{
			bBlocks = bInBlocks;
			Request = Base;
			Request.Relief3D = bRelief ? Requests::MakeReliefPlane().Relief3D : FVoxelRelief3DParams();
			Request.Relief3D.Bias = bRelief ? Bias : 0.0f;
			Request.bSlopeCorrectedDensity = bRelief && !bBlocks;
			Mode = MakeShared<FInfinitePlaneWorldMode>(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
			Mode->SetBiomeContext(Request.BiomeConfiguration);
			Mode->SetSlopeCorrectedDensity(Request.bSlopeCorrectedDensity);
			if (bRelief)
			{
				Mode->SetRelief3D(Request.Relief3D);
			}
			Context.WorldMode = Mode.Get();
			Context.NoiseParams = Request.NoiseParams;
			Context.Conditioning = MakeShared<const FVoxelConditioning>(Request.Conditioning);
			Context.CaveConfiguration = Request.bEnableCaves ? Request.CaveConfiguration : nullptr;
			Context.bEnableBiomes = Request.bEnableBiomes;
		}

		/** @return The column's reach under the height, from the relief's own functions (not the context's) */
		float ReachBelow(double X, double Y) const
		{
			return FVoxelRelief3D::Reach(Request.Relief3D, FVoxelRelief3D::AmplitudeBoundAt(*Mode, X, Y, &Request.Conditioning, Context.Water));
		}
	};

	/** @return The XY a point's column is sampled at: the point's own, or its block's corner on a block world */
	FVector2D SampleAt(const FVoxelSurfacePoint& Point, float VoxelSize, bool bBlocks)
	{
		const double Back = bBlocks ? 0.5 * VoxelSize : 0.0;
		return FVector2D(Point.Position.X - Back, Point.Position.Y - Back);
	}

	/** An extracted point with what its column was judged by */
	struct FExtracted
	{
		FVoxelSurfacePoint Point;
		/** World Z of its chunk's top */
		float ChunkTop = 0.0f;
		/** Its column's generated height */
		float Height = 0.0f;
		/** Its column's reach under the height */
		float Reach = 0.0f;
		/** Its chunk's layer */
		int32 ChunkZ = 0;
	};

	/** What ExtractChunks keeps besides the points */
	struct FExtraction
	{
		/** Every chunk's voxels, and those of the layer over the highest, by chunk coordinate */
		TMap<FIntVector, TArray<FVoxelData>> Voxels;
	};

	/**
	 * Generates the chunk columns X, Y 0..Columns - 1 of a world, every layer from the lowest height less the relief's reach under it
	 * (and ExtraLayersBelow more) to the highest plus the reach over it, and extracts each at a point a voxel.
	 * @param World The world
	 * @param Columns The chunk columns along X and along Y
	 * @param ExtraLayersBelow Chunk layers added under the lowest
	 * @param Out The points
	 * @param OutExtraction Optional: the voxels (the layer over the highest generated too, not extracted)
	 * @return Whether every chunk generated
	 */
	bool ExtractChunks(const FReliefWorld& World, int32 Columns, int32 ExtraLayersBelow, TArray<FExtracted>& Out, FExtraction* OutExtraction = nullptr)
	{
		const int32 N = World.Request.ChunkSize;
		const float VoxelSize = World.Request.VoxelSize;
		const double ChunkWorldSize = N * VoxelSize;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		bool bGenerated = true;
		for (int32 CY = 0; CY < Columns; ++CY)
		{
			for (int32 CX = 0; CX < Columns; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = World.Request;
				Request.ChunkCoord = FIntVector(CX, CY, 0);
				const FVector ColumnOrigin = Request.GetChunkWorldPosition();
				float Low = TNumericLimits<float>::Max();
				float High = TNumericLimits<float>::Lowest();
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const float Height = World.Context.GetGeneratedTerrainHeight(ColumnOrigin.X + X * VoxelSize, ColumnOrigin.Y + Y * VoxelSize);
						Low = FMath::Min(Low, Height);
						High = FMath::Max(High, Height);
					}
				}
				const int32 MinZ = FMath::FloorToInt32((Low - World.Request.Relief3D.ReachBelow() - ColumnOrigin.Z) / ChunkWorldSize) - ExtraLayersBelow;
				const int32 MaxZ = FMath::FloorToInt32((High + World.Request.Relief3D.ReachAbove() - ColumnOrigin.Z) / ChunkWorldSize);
				for (int32 CZ = MinZ; CZ <= MaxZ + (OutExtraction ? 1 : 0); ++CZ)
				{
					Request.ChunkCoord.Z = CZ;
					TArray<FVoxelData> Voxels;
					bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
					if (Voxels.Num() != N * N * N)
					{
						bGenerated = false;
						continue;
					}
					if (OutExtraction)
					{
						OutExtraction->Voxels.Add(Request.ChunkCoord, Voxels);
						if (CZ > MaxZ)
						{
							continue; // the brute force's layer over the band
						}
					}
					const FVector Origin = Request.GetChunkWorldPosition();
					FChunkSurfaceData Surface;
					UVoxelScatterManager::ExtractChunkSurfacePoints(World.bBlocks, Voxels, Request.ChunkCoord, Origin, N, VoxelSize, VoxelSize, {},
						World.Context, Surface);
					for (const FVoxelSurfacePoint& Point : Surface.SurfacePoints)
					{
						FExtracted& E = Out.AddDefaulted_GetRef();
						E.Point = Point;
						E.ChunkTop = static_cast<float>(Origin.Z + N * VoxelSize);
						const FVector2D At = SampleAt(Point, VoxelSize, World.bBlocks);
						E.Height = World.Context.GetGeneratedTerrainHeight(At.X, At.Y);
						E.Reach = World.ReachBelow(At.X, At.Y);
						E.ChunkZ = CZ;
					}
				}
			}
		}
		Generator.Shutdown();
		return bGenerated;
	}

	/** @return A point's column, in voxels */
	FIntPoint ColumnOf(const FVoxelSurfacePoint& Point, float VoxelSize, bool bBlocks = false)
	{
		const FVector2D At = SampleAt(Point, VoxelSize, bBlocks);
		return FIntPoint(FMath::RoundToInt32(At.X / VoxelSize), FMath::RoundToInt32(At.Y / VoxelSize));
	}

	/** @return Each column's topmost point (an index into Points) */
	TMap<FIntPoint, int32> TopmostByColumn(const TArray<FExtracted>& Points, float VoxelSize, bool bBlocks = false)
	{
		TMap<FIntPoint, int32> Tops;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			int32& Top = Tops.FindOrAdd(ColumnOf(Points[Index].Point, VoxelSize, bBlocks), INDEX_NONE);
			if (Top == INDEX_NONE || Points[Index].Point.Position.Z > Points[Top].Point.Position.Z)
			{
				Top = Index;
			}
		}
		return Tops;
	}

	/** @return Whether a point lies within its column's reach of the height: the reach under it, the reach over AboveHeightPull over it, a voxel more */
	bool InReach(const FExtracted& E, const FVoxelRelief3DParams& Relief, float VoxelSize)
	{
		const double Z = E.Point.Position.Z;
		return E.Reach > 0.0f && Z >= E.Height - E.Reach - VoxelSize && Z <= E.Height + E.Reach / Relief.AboveHeightPull + VoxelSize;
	}

	/** Where FindRoof found solid ground over a point */
	enum class ERoof : uint8
	{
		/** None up to the column's height plus its reach above, a voxel more: open sky */
		None,
		/** In the point's own chunk */
		OwnChunk,
		/** In a chunk above it, past its top face */
		PastFace,
		/** A voxel needed was not generated */
		Unknown
	};

	/** @return A floor division */
	int32 FloorDiv(int32 A, int32 B)
	{
		return FMath::FloorToInt32(static_cast<float>(A) / static_cast<float>(B));
	}

	/**
	 * By brute force over the generated chunks' voxels: solid ground over a point in its column, from the voxel over its
	 * crossing up to the column's height plus its reach above (the reach under it over AboveHeightPull), a voxel more.
	 * @param E The point
	 * @param Extraction The generated voxels
	 * @param Relief The relief (AboveHeightPull)
	 * @param N The chunk size
	 * @param VoxelSize The voxel size
	 * @return Where the first solid voxel lies
	 */
	ERoof FindRoof(const FExtracted& E, const FExtraction& Extraction, const FVoxelRelief3DParams& Relief, int32 N, float VoxelSize,
		bool bBlocks = false)
	{
		const double ScanTop = E.Height + E.Reach / Relief.AboveHeightPull + VoxelSize;
		const FIntPoint Column = ColumnOf(E.Point, VoxelSize, bBlocks);
		const int32 GX = Column.X;
		const int32 GY = Column.Y;
		// A block's point lies on its top face, the sample of the voxel over it; a crossing lies under the voxel over it
		const int32 FirstZ = bBlocks ? FMath::RoundToInt32(E.Point.Position.Z / VoxelSize) : FMath::FloorToInt32(E.Point.Position.Z / VoxelSize) + 1;
		for (int32 GZ = FirstZ; static_cast<double>(GZ) * VoxelSize <= ScanTop; ++GZ)
		{
			const FIntVector Chunk(FloorDiv(GX, N), FloorDiv(GY, N), FloorDiv(GZ, N));
			const TArray<FVoxelData>* Voxels = Extraction.Voxels.Find(Chunk);
			if (!Voxels)
			{
				return ERoof::Unknown;
			}
			const int32 Index = (GX - Chunk.X * N) + (GY - Chunk.Y * N) * N + (GZ - Chunk.Z * N) * N * N;
			if ((*Voxels)[Index].IsSolid())
			{
				return Chunk.Z == E.ChunkZ ? ERoof::OwnChunk : ERoof::PastFace;
			}
		}
		return ERoof::None;
	}

	/** A definition that takes any point of the given locations: every face, every slope, any material and biome */
	FScatterDefinition MakeDefinition(EScatterSurfaceLocationFlags Mask)
	{
		FScatterDefinition Definition;
		Definition.bEnabled = true;
		Definition.bTopFacesOnly = false;
		Definition.MinSlopeDegrees = 0.0f;
		Definition.MaxSlopeDegrees = 180.0f;
		Definition.bAvoidShadowedAreas = false;
		Definition.SurfaceLocationMask = static_cast<int32>(Mask);
		return Definition;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefTopsAreSurfaceTest,
	"VoxelWorlds.Scatter.Relief3D.TopsAreSurface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefTopsAreSurfaceTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	const Requests::FHeldRequest Held = Requests::MakePlaneBiomes();
	const FReliefWorld World(Held.Request, -0.5f);
	const float VoxelSize = World.Request.VoxelSize;
	TArray<FExtracted> Points;
	const bool bGenerated = ExtractChunks(World, ChunkColumns, 0, Points);
	TestTrue(TEXT("generation succeeds"), bGenerated);

	const TMap<FIntPoint, int32> Tops = TopmostByColumn(Points, VoxelSize);
	// The control: the buried-chunk test without the reach, the chunk's top under the height less 1.5 voxels, as the
	// extraction compares them. Only that test changes with the reach, so a top it buries is underground in the control.
	const float CoverThreshold = VoxelSize * 1.5f;
	int32 TopsOpen = 0, ControlOpen = 0;
	for (const TPair<FIntPoint, int32>& Top : Tops)
	{
		const FExtracted& E = Points[Top.Value];
		TopsOpen += E.Point.bIsUnderground ? 0 : 1;
		ControlOpen += (!E.Point.bIsUnderground && !(E.ChunkTop < E.Height - CoverThreshold)) ? 1 : 0;
	}
	// Not a column's topmost point, yet not underground: under ground the relief made in the chunk above, which this
	// chunk's extraction cannot see (info only)
	int32 OpenUnderAnother = 0;
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		const int32* Top = Tops.Find(ColumnOf(Points[Index].Point, VoxelSize));
		OpenUnderAnother += (Top && *Top != Index && !Points[Index].Point.bIsUnderground) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d points, %d columns; topmost points not underground: %d; the control (the buried test without the reach): %d; points under another of their column not underground: %d"),
		Points.Num(), Tops.Num(), TopsOpen, ControlOpen, OpenUnderAnother));
	const int32 Columns = ChunkColumns * ChunkColumns * World.Request.ChunkSize * World.Request.ChunkSize;
	TestTrue(FString::Printf(TEXT("every column has a topmost point (%d of %d)"), Tops.Num(), Columns), Tops.Num() == Columns);
	TestTrue(FString::Printf(TEXT("at least 95 %% of the topmost points are not underground (%d of %d)"), TopsOpen, Tops.Num()), TopsOpen * 100 >= Tops.Num() * 95);
	TestTrue(FString::Printf(TEXT("control: with the buried test as it was, under 80 %% (%d of %d)"), ControlOpen, Tops.Num()), ControlOpen * 100 < Tops.Num() * 80);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefNothingUnderARoofTest,
	"VoxelWorlds.Scatter.Relief3D.NothingUnderARoof",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefNothingUnderARoofTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	const FScatterDefinition Underground = MakeDefinition(EScatterSurfaceLocationFlags::Underground);
	const FScatterDefinition Surface = MakeDefinition(EScatterSurfaceLocationFlags::Surface);

	// The relief plane's relief at bias 0 on plane_biomes, TopsAreSurface's chunks and the ones beside them (X, Y 0..3)
	{
		const Requests::FHeldRequest Held = Requests::MakePlaneBiomes();
		const FReliefWorld World(Held.Request, 0.0f);
		const float VoxelSize = World.Request.VoxelSize;
		TArray<FExtracted> Points;
		FExtraction Extraction;
		const bool bGenerated = ExtractChunks(World, RoofChunkColumns, 0, Points, &Extraction);
		TestTrue(TEXT("generation succeeds"), bGenerated);

		int32 UndergroundInReach = 0, Flagged = 0, FlaggedElsewhere = 0, Unflagged = 0, UndergroundTakes = 0, SurfaceTakes = 0;
		int32 TakenWithoutFlag = 0, ReachDiffers = 0;
		for (const FExtracted& E : Points)
		{
			const FVoxelSurfacePoint& Point = E.Point;
			ReachDiffers += World.Context.GetReliefReachBelow(Point.Position.X, Point.Position.Y) != E.Reach ? 1 : 0;
			Flagged += Point.bIsUnderRelief ? 1 : 0;
			const bool bUnderRoof = Point.bIsUnderground && InReach(E, World.Request.Relief3D, VoxelSize);
			FlaggedElsewhere += (Point.bIsUnderRelief && !bUnderRoof) ? 1 : 0;
			if (!bUnderRoof)
			{
				continue;
			}
			++UndergroundInReach;
			Unflagged += Point.bIsUnderRelief ? 0 : 1;
			UndergroundTakes += Underground.CanSpawnAt(Point) ? 1 : 0;
			SurfaceTakes += Surface.CanSpawnAt(Point) ? 1 : 0;
			// The same point without the flag: the Underground definition takes it, so the flag is what refuses it
			FVoxelSurfacePoint Unmarked = Point;
			Unmarked.bIsUnderRelief = false;
			TakenWithoutFlag += Underground.CanSpawnAt(Unmarked) ? 1 : 0;
		}
		// Not a column's topmost point, yet not underground: under ground the relief made in the chunk above, which this
		// chunk's extraction cannot see (info only)
		const TMap<FIntPoint, int32> Tops = TopmostByColumn(Points, VoxelSize);
		int32 OpenUnderAnother = 0;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const int32* Top = Tops.Find(ColumnOf(Points[Index].Point, VoxelSize));
			OpenUnderAnother += (Top && *Top != Index && !Points[Index].Point.bIsUnderground) ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("bias 0: %d points, %d columns; %d underground in the reach, %d of them unflagged; %d flagged, %d of them elsewhere; taken by Underground %d, by Surface %d; without the flag Underground takes %d; the context's reach differs from the relief's at %d; points under another of their column not underground: %d"),
			Points.Num(), Tops.Num(), UndergroundInReach, Unflagged, Flagged, FlaggedElsewhere, UndergroundTakes, SurfaceTakes, TakenWithoutFlag, ReachDiffers, OpenUnderAnother));
		TestTrue(FString::Printf(TEXT("at least 50 points underground in the relief's reach (%d)"), UndergroundInReach), UndergroundInReach >= 50);
		TestEqual(TEXT("every one is flagged under the relief"), Unflagged, 0);
		TestEqual(TEXT("no other point is flagged"), FlaggedElsewhere, 0);
		TestEqual(TEXT("a definition whose mask is Underground refuses every one"), UndergroundTakes, 0);
		TestEqual(TEXT("a definition whose mask is Surface refuses every one"), SurfaceTakes, 0);
		TestEqual(TEXT("without the flag the Underground definition takes every one"), TakenWithoutFlag, UndergroundInReach);
		TestEqual(TEXT("the context's reach is the relief's AmplitudeBoundAt * (1 + |Bias|)"), ReachDiffers, 0);

		// By brute force over the generated voxels: a point within the reach with ground over it within the reach above
		// is under a roof the relief made, whether the roof is in its own chunk or past its top face; a point with none
		// is under open sky
		const int32 N = World.Request.ChunkSize;
		int32 Roofed = 0, RoofedUnflagged = 0, PastFace = 0, PastFaceFlagged = 0, OpenSky = 0, OpenSkyFlagged = 0, OpenSkyTops = 0, Unknown = 0;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FExtracted& E = Points[Index];
			const ERoof Roof = FindRoof(E, Extraction, World.Request.Relief3D, N, VoxelSize);
			Unknown += Roof == ERoof::Unknown ? 1 : 0;
			if (Roof == ERoof::None)
			{
				++OpenSky;
				OpenSkyFlagged += E.Point.bIsUnderRelief ? 1 : 0;
				const int32* Top = Tops.Find(ColumnOf(E.Point, VoxelSize));
				OpenSkyTops += (Top && *Top == Index) ? 1 : 0;
				continue;
			}
			if ((Roof != ERoof::OwnChunk && Roof != ERoof::PastFace) || !InReach(E, World.Request.Relief3D, VoxelSize))
			{
				continue;
			}
			++Roofed;
			RoofedUnflagged += E.Point.bIsUnderRelief ? 0 : 1;
			if (Roof == ERoof::PastFace)
			{
				++PastFace;
				PastFaceFlagged += E.Point.bIsUnderRelief ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("bias 0, brute force: %d points in the reach under a roof (%d unflagged), %d of them with the roof past their chunk's top face (%d flagged); %d under open sky (%d of them their column's topmost point), %d flagged; %d not decided (a voxel not generated)"),
			Roofed, RoofedUnflagged, PastFace, PastFaceFlagged, OpenSky, OpenSkyTops, OpenSkyFlagged, Unknown));
		TestEqual(TEXT("every point in the reach under a roof the relief made is flagged, its roof in its chunk or past its top face"), RoofedUnflagged, 0);
		TestTrue(FString::Printf(TEXT("at least 10 of them have their roof past their chunk's top face (%d)"), PastFace), PastFace >= 10);
		TestEqual(TEXT("no point under open sky is flagged"), OpenSkyFlagged, 0);
		TestEqual(TEXT("every point's column is decided"), Unknown, 0);
	}

	// Cave floors under the reach: plane_caves with the relief at bias 0 and every layer from 40 voxels, so a cave lies at
	// least 40 voxels under the lowest ground the relief can make; the chunks down to six layers under the lowest
	{
		constexpr int32 ExtraLayersBelow = 6;
		Requests::FHeldRequest Held = Requests::MakePlaneCaves();
		if (!TestNotNull(TEXT("the caves request carries a cave configuration"), Held.Request.CaveConfiguration))
		{
			return false;
		}
		for (FCaveLayerConfig& Layer : Held.Request.CaveConfiguration->CaveLayers)
		{
			Layer.MinDepth = 40.0f;
		}
		const FReliefWorld World(Held.Request, 0.0f);
		const float VoxelSize = World.Request.VoxelSize;
		TArray<FExtracted> Points;
		const bool bGenerated = ExtractChunks(World, ChunkColumns, ExtraLayersBelow, Points);
		TestTrue(TEXT("caves: generation succeeds"), bGenerated);
		int32 Floors = 0, FloorsFlagged = 0;
		for (const FExtracted& E : Points)
		{
			if (E.Point.bIsUnderground && E.Point.Position.Z < E.Height - E.Reach - VoxelSize)
			{
				++Floors;
				FloorsFlagged += E.Point.bIsUnderRelief ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("caves: %d points; %d underground under the reach, %d of them flagged"), Points.Num(), Floors, FloorsFlagged));
		TestTrue(FString::Printf(TEXT("caves: points underground under the reach (cave floors) exist (%d)"), Floors), Floors >= 20);
		TestEqual(TEXT("caves: no cave floor is flagged under the relief"), FloorsFlagged, 0);
	}
	return true;
}

// ---------------------------------------------------------------------------
// Scatter.Relief3D.PlantsOnFaces (a pin from the diagnosis of D233 reader 6): the extraction keeps its slope and face tests on
// the density, and the relief's faces are steep. For a 2 x 2 x 3 block of chunks on each of the four sites with the
// strongest relief (mean amplitude; 8 chunks apart) of a plane, the extracted points whose face is Top and slope under 45
// degrees are compared with the slope of the field's zero set there (central differences of the field itself a quarter
// voxel either way, the column's amplitude and height included) and with the slope the field's gradient gives
// (FVoxelRelief3D::FieldGradient, which leaves the amplitude's own gradient out, as GetReliefTop's normal does). The
// settings are the candidate T2_Relief48's (amplitude 4800, wavelength 6700, region mask, no slope weight) and the default's
// (1800, 3300, the slope weight with its floor at 0.5), each on the demo's height noise (scale 8000, 6e-6, 5 octaves) and on
// the steep plane's (scale 600). Measured, summed over the four blocks (about 17,000 points each): the count the extraction
// calls Top under 45 where the true slope is over 60 is 0, 1, 1, 16 (the field gradient's: 0, 1, 0, 44, which overstates
// the steepness where the amplitude changes fast), and the points a plant of the demo's (Top, open, under 35 degrees)
// takes where the true slope is over 60 are 0, 0, 0, 2 of about 6,000. The test asserts they stay at or under those.
// ---------------------------------------------------------------------------
namespace VoxelScatterReliefTestUtils
{
	/** A relief setting the plants-on-a-face count runs at */
	struct FReliefSetting
	{
		float Amplitude = 4800.0f;
		float Wavelength = 6700.0f;
		bool bSlopeWeight = false;
		float MinSlopeWeight = 0.25f;
		bool bDemoTerrain = true;
	};

	/** The relief's field slope (degrees from up) at a point, from the field's gradient as GetReliefTop makes its normal */
	float FieldSlopeDegrees(const FReliefWorld& World, const FVector& P, float& OutAmplitude)
	{
		const float VoxelSize = World.Request.VoxelSize;
		float Height = 0.0f;
		FVector2f HeightGradient = FVector2f::ZeroVector;
		OutAmplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*World.Mode, P.X, P.Y, VoxelSize, World.Request.NoiseParams,
			&World.Request.Conditioning, World.Context.Water, &Height, &HeightGradient);
		FVector3f Normal;
		if (OutAmplitude <= 0.0f)
		{
			Normal = FVector3f(-HeightGradient.X, -HeightGradient.Y, 1.0f).GetSafeNormal();
		}
		else
		{
			const FVoxelRelief3DParams& Relief = World.Request.Relief3D;
			const FVector Origin(P.X, P.Y, static_cast<double>(Height));
			const float Offset = static_cast<float>(P.Z - Height);
			auto NoiseAt = [&](float DX, float DY, float DZ) { return FVoxelRelief3D::Noise(Relief, Origin, FVector3f(DX, DY, Offset + DZ)); };
			const float Step = 2.0f * VoxelSize;
			const FVector3f NoiseGradient((NoiseAt(VoxelSize, 0, 0) - NoiseAt(-VoxelSize, 0, 0)) / Step,
				(NoiseAt(0, VoxelSize, 0) - NoiseAt(0, -VoxelSize, 0)) / Step, (NoiseAt(0, 0, VoxelSize) - NoiseAt(0, 0, -VoxelSize)) / Step);
			const FVector3f Gradient = FVoxelRelief3D::FieldGradient(Relief, Height, static_cast<float>(P.Z), OutAmplitude, HeightGradient, NoiseGradient);
			const float Length = Gradient.Size();
			Normal = Length >= VOXELGEN_RELIEF_MIN_GRADIENT ? -Gradient / Length : FVector3f::UpVector;
		}
		return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Normal.Z, -1.0f, 1.0f)));
	}

	/** The slope of the field's zero set at a point: central differences of the field itself (its column's amplitude and height included) a quarter voxel either way */
	float TrueSlopeDegrees(const FReliefWorld& World, const FVector& P)
	{
		const float VoxelSize = World.Request.VoxelSize;
		auto FieldAt = [&](double X, double Y, double Z)
		{
			float Height = 0.0f;
			const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*World.Mode, X, Y, VoxelSize, World.Request.NoiseParams,
				&World.Request.Conditioning, World.Context.Water, &Height, nullptr);
			const FVector Origin(X, Y, static_cast<double>(Height));
			return FVoxelRelief3D::Field(World.Request.Relief3D, Height, static_cast<float>(Z), Amplitude,
				FVoxelRelief3D::Noise(World.Request.Relief3D, Origin, FVector3f(0.0f, 0.0f, static_cast<float>(Z - Height))));
		};
		const double H = 0.25 * VoxelSize;
		const FVector3d G((FieldAt(P.X + H, P.Y, P.Z) - FieldAt(P.X - H, P.Y, P.Z)) / (2 * H), (FieldAt(P.X, P.Y + H, P.Z) - FieldAt(P.X, P.Y - H, P.Z)) / (2 * H),
			(FieldAt(P.X, P.Y, P.Z + H) - FieldAt(P.X, P.Y, P.Z - H)) / (2 * H));
		const double Length = G.Size();
		return Length > 1e-6 ? FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(-G.Z / Length, -1.0, 1.0))) : 0.0f;
	}

	/** A relief world of a setting: the request, the mode and the context */
	TSharedPtr<FReliefWorld> MakeSettingWorld(const Requests::FHeldRequest& Held, const FReliefSetting& Setting)
	{
		FVoxelNoiseGenerationRequest Base = Held.Request;
		Base.bEnableBiomes = false;
		Base.bEnableCaves = false;
		Base.BiomeConfiguration = nullptr;
		Base.CaveConfiguration = nullptr;
		if (Setting.bDemoTerrain)
		{
			Base.HeightScale = 8000.0f;
			Base.NoiseParams.Frequency = 6e-6f;
			Base.NoiseParams.Octaves = 5;
		}
		else
		{
			Base.HeightScale = 600.0f;
			Base.NoiseParams.Frequency = 0.0004f;
			Base.NoiseParams.Octaves = 3;
		}
		Base.VoxelSize = 75.0f;
		Base.ChunkSize = 32;
		TSharedPtr<FReliefWorld> World = MakeShared<FReliefWorld>(Base, 0.0f);
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Asset->Settings.Relief3D.bEnabled = true;
		Asset->Settings.Relief3D.Amplitude = Setting.Amplitude;
		Asset->Settings.Relief3D.Wavelength = Setting.Wavelength;
		Asset->Settings.Relief3D.Octaves = 3;
		Asset->Settings.Relief3D.bRegionMask = true;
		Asset->Settings.Relief3D.bSlopeWeight = Setting.bSlopeWeight;
		Asset->Settings.Relief3D.MinSlopeWeight = Setting.MinSlopeWeight;
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->TerrainShapeConfiguration = Asset;
		Config->NoiseParams = Base.NoiseParams;
		Config->SeaLevel = Base.SeaLevel;
		Config->HeightScale = Base.HeightScale;
		Config->BaseHeight = Base.BaseHeight;
		Config->ChunkSize = Base.ChunkSize;
		Config->VoxelSize = Base.VoxelSize;
		World->Request.Relief3D = FVoxelRelief3D::MakeParams(*Config);
		World->Mode->SetRelief3D(World->Request.Relief3D);
		return World;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefPlantsOnFacesTest,
	"VoxelWorlds.Scatter.Relief3D.PlantsOnFaces",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefPlantsOnFacesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	const Requests::FHeldRequest Held = Requests::MakePlaneBiomes();
	struct FCase
	{
		const TCHAR* Name;
		FReliefSetting Setting;
		/** The bounds, the measured counts over the four blocks: Top under 45 with the field gradient's slope over 60, with the zero set's, and plant-accepted with the zero set's */
		int32 MaxBriefField, MaxBriefTrue, MaxPlantTrue;
	};
	TArray<FCase> Cases;
	{ FCase C; C.Name = TEXT("Relief48 demo height noise"); C.MaxBriefField = 0; C.MaxBriefTrue = 0; C.MaxPlantTrue = 0; Cases.Add(C); }
	{ FCase C; C.Name = TEXT("Relief48 steep plane"); C.Setting.bDemoTerrain = false; C.MaxBriefField = 1; C.MaxBriefTrue = 1; C.MaxPlantTrue = 0; Cases.Add(C); }
	{ FCase C; C.Name = TEXT("default demo height noise"); C.Setting.Amplitude = 1800.0f; C.Setting.Wavelength = 3300.0f; C.Setting.bSlopeWeight = true; C.Setting.MinSlopeWeight = 0.5f; C.MaxBriefField = 0; C.MaxBriefTrue = 1; C.MaxPlantTrue = 0; Cases.Add(C); }
	{ FCase C; C.Name = TEXT("default steep plane"); C.Setting.Amplitude = 1800.0f; C.Setting.Wavelength = 3300.0f; C.Setting.bSlopeWeight = true; C.Setting.MinSlopeWeight = 0.5f; C.Setting.bDemoTerrain = false; C.MaxBriefField = 44; C.MaxBriefTrue = 16; C.MaxPlantTrue = 2; Cases.Add(C); }
	for (const FCase& Case : Cases)
	{
		const TSharedPtr<FReliefWorld> WorldPtr = MakeSettingWorld(Held, Case.Setting);
		const FReliefWorld& World = *WorldPtr;
		const int32 N = World.Request.ChunkSize;
		const float VS = World.Request.VoxelSize;
		const double ChunkWorld = N * VS;
		// The sites: blocks of 2 x 2 chunks scored by their mean amplitude, the best four at least 8 chunks apart
		struct FBlock { FIntPoint At; double Mean; double Height; };
		TArray<FBlock> Blocks;
		for (int32 CY = -40; CY < 40; CY += 2)
		{
			for (int32 CX = -40; CX < 40; CX += 2)
			{
				double Sum = 0.0, HeightSum = 0.0;
				int32 Count = 0;
				for (int32 SY = 0; SY < 2 * N; SY += 4)
				{
					for (int32 SX = 0; SX < 2 * N; SX += 4)
					{
						float Height = 0.0f;
						Sum += FVoxelSurfaceQuery::GetReliefColumnAmplitude(*World.Mode, (CX * N + SX) * VS, (CY * N + SY) * VS, VS, World.Request.NoiseParams,
							&World.Request.Conditioning, World.Context.Water, &Height, nullptr);
						HeightSum += Height;
						++Count;
					}
				}
				Blocks.Add({ FIntPoint(CX, CY), Sum / Count, HeightSum / Count });
			}
		}
		Blocks.Sort([](const FBlock& A, const FBlock& B) { return A.Mean > B.Mean; });
		TArray<FBlock> Chosen;
		for (const FBlock& Candidate : Blocks)
		{
			bool bApart = true;
			for (const FBlock& Taken : Chosen)
			{
				bApart &= FMath::Max(FMath::Abs(Candidate.At.X - Taken.At.X), FMath::Abs(Candidate.At.Y - Taken.At.Y)) >= 8;
			}
			if (bApart)
			{
				Chosen.Add(Candidate);
			}
			if (Chosen.Num() == 4)
			{
				break;
			}
		}
		TestEqual(FString::Printf(TEXT("%s: four sites"), Case.Name), Chosen.Num(), 4);

		int32 Points = 0, Tops = 0, BriefField = 0, BriefTrue = 0, Plants = 0, PlantTrue = 0;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		for (const FBlock& Block : Chosen)
		{
			// Three layers, the one holding the block's mean height in the middle; each chunk is extracted on its own voxels
			const int32 MidLayer = FMath::FloorToInt32(Block.Height / ChunkWorld);
			TMap<FIntVector, TArray<FVoxelData>> Voxels;
			for (int32 DZ = -1; DZ <= 1; ++DZ) for (int32 DY = 0; DY < 2; ++DY) for (int32 DX = 0; DX < 2; ++DX)
			{
				FVoxelNoiseGenerationRequest Request = World.Request;
				Request.ChunkCoord = FIntVector(Block.At.X + DX, Block.At.Y + DY, MidLayer + DZ);
				TArray<FVoxelData>& Chunk = Voxels.Add(Request.ChunkCoord);
				TestTrue(TEXT("generation succeeds"), Generator.GenerateChunkCPU(Request, Chunk));
			}
			for (int32 DZ = -1; DZ <= 1; ++DZ) for (int32 DY = 0; DY < 2; ++DY) for (int32 DX = 0; DX < 2; ++DX)
			{
				FVoxelNoiseGenerationRequest Request = World.Request;
				Request.ChunkCoord = FIntVector(Block.At.X + DX, Block.At.Y + DY, MidLayer + DZ);
				FChunkSurfaceData Surface;
				UVoxelScatterManager::ExtractChunkSurfacePoints(false, Voxels[Request.ChunkCoord], Request.ChunkCoord, Request.GetChunkWorldPosition(), N, VS, VS, {},
					World.Context, Surface);
				for (const FVoxelSurfacePoint& Point : Surface.SurfacePoints)
				{
					++Points;
					if (Point.FaceType != EVoxelFaceType::Top)
					{
						continue;
					}
					++Tops;
					float Amplitude = 0.0f;
					// 45 degrees: a scatter definition's default slope limit (FScatterDefinition::MaxSlopeDegrees)
					const bool bGentle = Point.SlopeAngle < 45.0f;
					const bool bFieldSteep = bGentle && FieldSlopeDegrees(World, Point.Position, Amplitude) > 60.0f;
					const bool bTrueSteep = bGentle && TrueSlopeDegrees(World, Point.Position) > 60.0f;
					BriefField += bFieldSteep;
					BriefTrue += bTrueSteep;
					// A plant of the demo's: open ground, under the steepest of its slope limits (grass 35: the max_slope of
					// Tools/SmoothTerrain/smooth_terrain.json's flora_kinds, copied here)
					if (!Point.bIsUnderground && !Point.bIsUnderwater && !Point.bIsUnderRelief && Point.SlopeAngle <= 35.0f)
					{
						++Plants;
						PlantTrue += bTrueSteep;
					}
				}
			}
		}
		Generator.Shutdown();
		AddInfo(FString::Printf(TEXT("%s: %d points, %d top faces; Top under 45 degrees with a field-gradient slope over 60: %d, with the zero set's: %d; %d plant-accepted points (Top, open, under 35), %d of them on a zero-set slope over 60"),
			Case.Name, Points, Tops, BriefField, BriefTrue, Plants, PlantTrue));
		TestTrue(FString::Printf(TEXT("%s: points were extracted (%d)"), Case.Name, Points), Points > 10000);
		TestTrue(FString::Printf(TEXT("%s: Top under 45 degrees on a field-gradient slope over 60: %d, at most %d"), Case.Name, BriefField, Case.MaxBriefField), BriefField <= Case.MaxBriefField);
		TestTrue(FString::Printf(TEXT("%s: Top under 45 degrees on a zero-set slope over 60: %d, at most %d"), Case.Name, BriefTrue, Case.MaxBriefTrue), BriefTrue <= Case.MaxBriefTrue);
		TestTrue(FString::Printf(TEXT("%s: plant-accepted points on a zero-set slope over 60: %d, at most %d"), Case.Name, PlantTrue, Case.MaxPlantTrue), PlantTrue <= Case.MaxPlantTrue);
	}
	return true;
}

// ---------------------------------------------------------------------------
// Block worlds (D435): the block extractor reads the relief at the block's corner, where the block's voxel is sampled.
// ---------------------------------------------------------------------------
namespace VoxelScatterReliefTestUtils
{
	/** @return A CRC of everything an extraction says about its points, in order */
	uint32 HashPoints(const TArray<FExtracted>& Points)
	{
		uint32 Crc = 0u;
		for (const FExtracted& E : Points)
		{
			const FVoxelSurfacePoint& P = E.Point;
			const int32 Key[16] = {
				FMath::RoundToInt32(P.Position.X * 10.0), FMath::RoundToInt32(P.Position.Y * 10.0), FMath::RoundToInt32(P.Position.Z * 10.0),
				FMath::RoundToInt32(P.Normal.X * 10000.0), FMath::RoundToInt32(P.Normal.Y * 10000.0), FMath::RoundToInt32(P.Normal.Z * 10000.0),
				P.MaterialID, P.BiomeID, static_cast<int32>(P.FaceType), P.AmbientOcclusion, FMath::RoundToInt32(P.SlopeAngle * 100.0f),
				P.bIsUnderground, P.bIsUnderwater, P.bIsUnderRelief, FMath::RoundToInt32(P.SpawnWeight * 1000.0f), E.ChunkZ };
			Crc = FCrc::MemCrc32(Key, sizeof(Key), Crc);
		}
		return Crc;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefBlockLoweredGroundTest,
	"VoxelWorlds.Scatter.Relief.BlockLoweredGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefBlockLoweredGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	const FReliefWorld World(Requests::MakeReliefBlockPlane(), -0.5f, true);
	const float VoxelSize = World.Request.VoxelSize;
	TArray<FExtracted> Points;
	FExtraction Extraction;
	TestTrue(TEXT("generation succeeds"), ExtractChunks(World, RoofChunkColumns, 0, Points, &Extraction));

	// The points of chunks the buried test without the reach buries: the chunk's top under the column's height less 1.5
	// voxels. Those under open sky are the ground the relief lowered into the chunk.
	const float CoverThreshold = VoxelSize * 1.5f;
	int32 Lowered = 0, LoweredUnderground = 0, Undecided = 0;
	for (const FExtracted& E : Points)
	{
		if (!(E.ChunkTop < E.Height - CoverThreshold))
		{
			continue;
		}
		const ERoof Roof = FindRoof(E, Extraction, World.Request.Relief3D, World.Request.ChunkSize, VoxelSize, true);
		Undecided += Roof == ERoof::Unknown ? 1 : 0;
		if (Roof == ERoof::None)
		{
			++Lowered;
			LoweredUnderground += E.Point.bIsUnderground ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("%d points; %d under open sky in a chunk more than 1.5 voxels under the height, %d of them underground; %d not decided"),
		Points.Num(), Lowered, LoweredUnderground, Undecided));
	TestTrue(FString::Printf(TEXT("the relief lowered ground into chunks under the height (%d)"), Lowered), Lowered >= 50);
	TestEqual(TEXT("none of it is classed underground"), LoweredUnderground, 0);
	TestEqual(TEXT("every point's column is decided"), Undecided, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefBlockUnderARoofTest,
	"VoxelWorlds.Scatter.Relief.BlockUnderARoof",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefBlockUnderARoofTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	const FScatterDefinition Surface = MakeDefinition(EScatterSurfaceLocationFlags::Surface);
	const FScatterDefinition Underground = MakeDefinition(EScatterSurfaceLocationFlags::Underground);
	const FReliefWorld World(Requests::MakeReliefBlockPlane(), 0.0f, true);
	const float VoxelSize = World.Request.VoxelSize;
	TArray<FExtracted> Points;
	FExtraction Extraction;
	TestTrue(TEXT("generation succeeds"), ExtractChunks(World, RoofChunkColumns, 0, Points, &Extraction));

	int32 Roofed = 0, RoofedOpen = 0, RoofedUnflagged = 0, PastFace = 0, Taken = 0;
	int32 OpenSky = 0, OpenSkyUnderground = 0, OpenSkyFlagged = 0, Undecided = 0;
	for (const FExtracted& E : Points)
	{
		const ERoof Roof = FindRoof(E, Extraction, World.Request.Relief3D, World.Request.ChunkSize, VoxelSize, true);
		if (Roof == ERoof::Unknown)
		{
			++Undecided;
		}
		else if (Roof == ERoof::None)
		{
			++OpenSky;
			OpenSkyUnderground += E.Point.bIsUnderground ? 1 : 0;
			OpenSkyFlagged += E.Point.bIsUnderRelief ? 1 : 0;
		}
		else
		{
			++Roofed;
			PastFace += Roof == ERoof::PastFace ? 1 : 0;
			RoofedOpen += E.Point.bIsUnderground ? 0 : 1;
			RoofedUnflagged += E.Point.bIsUnderRelief ? 0 : 1;
			Taken += (Surface.CanSpawnAt(E.Point) || Underground.CanSpawnAt(E.Point)) ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("%d points; %d under a roof the relief made (%d of them past their chunk's top face): %d open, %d unflagged, %d taken by a definition; %d under open sky: %d underground, %d flagged; %d not decided"),
		Points.Num(), Roofed, PastFace, RoofedOpen, RoofedUnflagged, Taken, OpenSky, OpenSkyUnderground, OpenSkyFlagged, Undecided));
	TestTrue(FString::Printf(TEXT("at least 50 points under a roof the relief made (%d)"), Roofed), Roofed >= 50);
	TestTrue(FString::Printf(TEXT("at least 10 of them have their roof past their chunk's top face (%d)"), PastFace), PastFace >= 10);
	TestEqual(TEXT("no point under a roof is open surface"), RoofedOpen, 0);
	TestEqual(TEXT("every point under a roof is flagged under the relief"), RoofedUnflagged, 0);
	TestEqual(TEXT("no surface or underground definition takes one"), Taken, 0);
	TestEqual(TEXT("no point under open sky is underground"), OpenSkyUnderground, 0);
	TestEqual(TEXT("no point under open sky is flagged"), OpenSkyFlagged, 0);
	TestEqual(TEXT("every point's column is decided"), Undecided, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterReliefBlockOffIsIdenticalTest,
	"VoxelWorlds.Scatter.Relief.BlockOffIsIdentical",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterReliefBlockOffIsIdenticalTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterReliefTestUtils;
	// The block relief plane (open ground only) and plane_caves as a block world (cave floors and roofs, so the
	// underground class is held too), both with the relief off. The counts and hashes were recorded from the block
	// extractor before it read the relief (VoxelWorlds 9f25199).
	const Requests::FHeldRequest Caves = Requests::MakePlaneCaves();
	const FVoxelNoiseGenerationRequest Plane = Requests::MakeReliefBlockPlane();
	struct FCase
	{
		const TCHAR* Name;
		const FVoxelNoiseGenerationRequest& Base;
		int32 Columns, ExtraLayersBelow, Points, Underground;
		uint32 Hash;
	};
	const FCase Cases[] = {
		{ TEXT("block relief plane"), Plane, RoofChunkColumns, 2, 16384, 0, 0xf8948540u },
		{ TEXT("plane_caves"), Caves.Request, ChunkColumns, 6, 32483, 31590, 0xdf75cfa1u } };
	for (const FCase& Case : Cases)
	{
		const FReliefWorld World(Case.Base, 0.0f, true, false);
		TArray<FExtracted> Points;
		TestTrue(TEXT("generation succeeds"), ExtractChunks(World, Case.Columns, Case.ExtraLayersBelow, Points));
		int32 Underground = 0;
		for (const FExtracted& E : Points)
		{
			Underground += E.Point.bIsUnderground ? 1 : 0;
		}
		const uint32 Hash = HashPoints(Points);
		AddInfo(FString::Printf(TEXT("%s, relief off: %d points, %d underground, hash %08x"), Case.Name, Points.Num(), Underground, Hash));
		TestEqual(FString::Printf(TEXT("%s: the points' count"), Case.Name), Points.Num(), Case.Points);
		TestEqual(FString::Printf(TEXT("%s: the underground points' count"), Case.Name), Underground, Case.Underground);
		TestEqual(FString::Printf(TEXT("%s: the points' hash"), Case.Name), Hash, Case.Hash);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
