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
//   floors under the reach are not flagged.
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

		/**
		 * @param Base A plane request (its terrain, biomes, conditioning and caves)
		 * @param Bias The relief's bias; the rest is the relief plane's relief (MakeReliefPlane)
		 */
		FReliefWorld(const FVoxelNoiseGenerationRequest& Base, float Bias)
		{
			Request = Base;
			Request.Relief3D = Requests::MakeReliefPlane().Relief3D;
			Request.Relief3D.Bias = Bias;
			Request.bSlopeCorrectedDensity = true;
			Mode = MakeShared<FInfinitePlaneWorldMode>(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
			Mode->SetBiomeContext(Request.BiomeConfiguration);
			Mode->SetSlopeCorrectedDensity(true);
			Mode->SetRelief3D(Request.Relief3D);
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
	};

	/**
	 * Generates the chunk columns X, Y 0..Columns - 1 of a world, every layer from the lowest height less the relief's reach under it
	 * (and ExtraLayersBelow more) to the highest plus the reach over it, and extracts each at a point a voxel.
	 * @param World The world
	 * @param Columns The chunk columns along X and along Y
	 * @param ExtraLayersBelow Chunk layers added under the lowest
	 * @param Out The points
	 * @return Whether every chunk generated
	 */
	bool ExtractChunks(const FReliefWorld& World, int32 Columns, int32 ExtraLayersBelow, TArray<FExtracted>& Out)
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
				for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
				{
					Request.ChunkCoord.Z = CZ;
					TArray<FVoxelData> Voxels;
					bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
					if (Voxels.Num() != N * N * N)
					{
						bGenerated = false;
						continue;
					}
					const FVector Origin = Request.GetChunkWorldPosition();
					FChunkSurfaceData Surface;
					UVoxelScatterManager::ExtractChunkSurfacePoints(false, Voxels, Request.ChunkCoord, Origin, N, VoxelSize, VoxelSize, {},
						World.Context, Surface);
					for (const FVoxelSurfacePoint& Point : Surface.SurfacePoints)
					{
						FExtracted& E = Out.AddDefaulted_GetRef();
						E.Point = Point;
						E.ChunkTop = static_cast<float>(Origin.Z + N * VoxelSize);
						E.Height = World.Context.GetGeneratedTerrainHeight(Point.Position.X, Point.Position.Y);
						E.Reach = World.ReachBelow(Point.Position.X, Point.Position.Y);
					}
				}
			}
		}
		Generator.Shutdown();
		return bGenerated;
	}

	/** @return A point's column, in voxels */
	FIntPoint ColumnOf(const FVoxelSurfacePoint& Point, float VoxelSize)
	{
		return FIntPoint(FMath::RoundToInt32(Point.Position.X / VoxelSize), FMath::RoundToInt32(Point.Position.Y / VoxelSize));
	}

	/** @return Each column's topmost point (an index into Points) */
	TMap<FIntPoint, int32> TopmostByColumn(const TArray<FExtracted>& Points, float VoxelSize)
	{
		TMap<FIntPoint, int32> Tops;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			int32& Top = Tops.FindOrAdd(ColumnOf(Points[Index].Point, VoxelSize), INDEX_NONE);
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
		const bool bGenerated = ExtractChunks(World, RoofChunkColumns, 0, Points);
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

#endif // WITH_DEV_AUTOMATION_TESTS
