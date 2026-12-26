// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "DistanceBandLODStrategy.h"
#include "IVoxelWorldMode.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelTerrainShapeConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The streaming window (WORLD_MODES_REVIEW_PLAN.md D8, WM-S1 and WM-S2). Pure logic, runs headless.
//
// Heightmap worlds (InfinitePlane, IslandBowl) used to stream the viewer's layer -2..+8 (island +4), so a viewer above
// layer 0 lost the ground below it (G13) and islands kept every layer of every column (no slab, KI5). Now every column
// streams its own surface slab at every distance (the world mode's surface ± 1.5 chunks, up to the water plane), plus
// the viewer's layer ± 2 in the columns near the viewer; the horizon is horizontal, so altitude never removes the
// ground. LOD distance is 3D in every mode (islands were 2D, KI13). The planet's window is its shell crossing
// (PlanetShellWindowTests.cpp, spherical SP-C1).
// ---------------------------------------------------------------------------

namespace VerticalWindowTestHelpers
{
	/** Exposes the window and the bounds for the tests. */
	class FProbeStrategy : public FDistanceBandLODStrategy
	{
	public:
		using FDistanceBandLODStrategy::GetColumnLayerRange;
		using FDistanceBandLODStrategy::TerrainMinHeight;
		using FDistanceBandLODStrategy::TerrainMaxHeight;
	};

	constexpr float ChunkWorldSize = 4800.0f;

	/**
	 * The demo's chunk geometry, bands and water, with real terrain noise; an island far larger than the view, centred
	 * on the viewer's column, so only the window decides.
	 */
	UVoxelWorldConfiguration* MakeConfig(EWorldMode WorldMode, bool bSlab = true)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = WorldMode;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->bEnableLOD = true;
		Config->VoxelSize = 75.0f;
		Config->ChunkSize = 64;
		Config->ViewDistance = 40000.0f;
		Config->LODBands = {
			FLODBand(0.0f, 7000.0f, 0, 1),
			FLODBand(7000.0f, 14000.0f, 1, 2),
			FLODBand(14000.0f, 40000.0f, 2, 4) };
		Config->SeaLevel = 0.0f;
		Config->BaseHeight = 0.0f;
		Config->HeightScale = 8000.0f;
		Config->NoiseParams.Seed = 1337;
		Config->NoiseParams.Frequency = 0.00005f;
		Config->bEnableWaterLevel = true;
		Config->WaterLevel = -1500.0f;
		Config->bSurfaceSlabCulling = bSlab;
		Config->bEnableFrustumCulling = false;
		Config->IslandRadius = 1.0e6f;
		Config->IslandFalloffWidth = 1000.0f;
		Config->IslandCenterX = 0.0f;
		Config->IslandCenterY = 0.0f;
		return Config;
	}

	/** Viewer above the centre of column (0, 0), in the middle of chunk layer Layer. */
	FLODQueryContext MakeContext(EWorldMode WorldMode, int32 Layer, const FVector2D& XY = FVector2D(2400.0, 2400.0))
	{
		FLODQueryContext Context;
		Context.ViewerPosition = FVector(XY.X, XY.Y, Layer * ChunkWorldSize + 2400.0f);
		Context.WorldMode = WorldMode;
		return Context;
	}

	/** Layers overlapping [Lo, Hi] (touching counts), as the strategy defines them. */
	void Layers(double Lo, double Hi, int32& OutMin, int32& OutMax)
	{
		OutMin = FMath::CeilToInt32(Lo / ChunkWorldSize) - 1;
		OutMax = FMath::FloorToInt32(Hi / ChunkWorldSize);
	}

	TSet<FIntVector> Visible(FDistanceBandLODStrategy& Strategy, const FLODQueryContext& Context)
	{
		Strategy.Update(Context, 1.0f / 60.0f);
		TSet<FIntVector> Result;
		for (const FChunkLODRequest& Request : Strategy.GetVisibleChunks(Context))
		{
			Result.Add(Request.ChunkCoord);
		}
		return Result;
	}

	double ColumnDistance(int32 X, int32 Y, const FVector& Viewer)
	{
		return FVector2D::Distance(FVector2D((X + 0.5) * ChunkWorldSize, (Y + 0.5) * ChunkWorldSize), FVector2D(Viewer.X, Viewer.Y));
	}

	/**
	 * The terrain window, computed independently of the strategy: every column within the horizon gets its own surface
	 * slab (the world mode's surface range ± 1.5 chunks, up to the water), and the columns within band 0 plus two chunks
	 * also get the viewer's layer ± 2; both clipped to the layers BoundsMin..BoundsMax.
	 * @param Config The world's configuration
	 * @param World The world's mode
	 * @param Viewer The viewer's position
	 * @param BoundsMin The lowest layer the bounds allow
	 * @param BoundsMax The highest layer the bounds allow
	 * @param bColumnAbove Also the column above a viewer under the slab: in the nine columns about the viewer's (within
	 *        ColumnAboveRadiusChunks, and near), the layers from the near layers' top up to the slab's bottom
	 * @return The chunks the window holds
	 */
	TSet<FIntVector> ExpectedWindow(const UVoxelWorldConfiguration& Config, const IVoxelWorldMode& World, const FVector& Viewer,
		int32 BoundsMin, int32 BoundsMax, bool bColumnAbove = false)
	{
		const float NearRadius = 7000.0f + 2.0f * ChunkWorldSize;
		const double Slack = 1.5 * ChunkWorldSize;
		const int32 Layer = FMath::FloorToInt32(Viewer.Z / ChunkWorldSize);
		const int32 ViewerX = FMath::FloorToInt32(Viewer.X / ChunkWorldSize);
		const int32 ViewerY = FMath::FloorToInt32(Viewer.Y / ChunkWorldSize);
		const int32 Near = FDistanceBandLODStrategy::NearLayers;
		const int32 Radius = FDistanceBandLODStrategy::ColumnAboveRadiusChunks;
		const bool bNearLayersInBounds = Layer + Near >= BoundsMin && Layer - Near <= BoundsMax;
		TSet<FIntVector> Expected;
		for (int32 X = ViewerX - 10; X <= ViewerX + 10; ++X)
		{
			for (int32 Y = ViewerY - 10; Y <= ViewerY + 10; ++Y)
			{
				const double Distance = ColumnDistance(X, Y, Viewer);
				if (Distance > 40000.0)
				{
					continue;
				}
				const FFloatInterval Surface = World.GetSurfaceRange(
					FVector2D(X * ChunkWorldSize, Y * ChunkWorldSize), FVector2D((X + 1) * ChunkWorldSize, (Y + 1) * ChunkWorldSize), Config.NoiseParams);
				int32 SlabMin = 0, SlabMax = -1;
				Layers(Surface.Min - Slack, FMath::Max(Surface.Max, Config.WaterLevel) + Slack, SlabMin, SlabMax);
				for (int32 Z = FMath::Max(SlabMin, BoundsMin); Z <= FMath::Min(SlabMax, BoundsMax); ++Z)
				{
					Expected.Add(FIntVector(X, Y, Z));
				}
				if (Distance <= NearRadius)
				{
					for (int32 Z = FMath::Max(Layer - Near, BoundsMin); Z <= FMath::Min(Layer + Near, BoundsMax); ++Z)
					{
						Expected.Add(FIntVector(X, Y, Z));
					}
					if (bColumnAbove && bNearLayersInBounds && FMath::Abs(X - ViewerX) <= Radius && FMath::Abs(Y - ViewerY) <= Radius)
					{
						for (int32 Z = FMath::Max(Layer + Near + 1, BoundsMin); Z <= FMath::Min(FMath::Max(SlabMin, BoundsMin) - 1, BoundsMax); ++Z)
						{
							Expected.Add(FIntVector(X, Y, Z));
						}
					}
				}
			}
		}
		return Expected;
	}

	/**
	 * One column's surface slab, computed as ExpectedWindow does (the world mode's surface range ± 1.5 chunks, up to the
	 * water) and clipped to the bounds.
	 * @param Config The world's configuration
	 * @param World The world's mode
	 * @param X The column's chunk X
	 * @param Y The column's chunk Y
	 * @param BoundsMin The lowest layer the bounds allow
	 * @param BoundsMax The highest layer the bounds allow
	 * @param OutMin The slab's lowest layer
	 * @param OutMax The slab's highest layer
	 */
	void ColumnSlab(const UVoxelWorldConfiguration& Config, const IVoxelWorldMode& World, int32 X, int32 Y,
		int32 BoundsMin, int32 BoundsMax, int32& OutMin, int32& OutMax)
	{
		const FFloatInterval Surface = World.GetSurfaceRange(
			FVector2D(X * ChunkWorldSize, Y * ChunkWorldSize), FVector2D((X + 1) * ChunkWorldSize, (Y + 1) * ChunkWorldSize), Config.NoiseParams);
		const double Slack = 1.5 * ChunkWorldSize;
		Layers(Surface.Min - Slack, FMath::Max(Surface.Max, Config.WaterLevel) + Slack, OutMin, OutMax);
		OutMin = FMath::Max(OutMin, BoundsMin);
		OutMax = FMath::Min(OutMax, BoundsMax);
	}

	/**
	 * The chunks in one set and not in the other, both ways.
	 * @param A One set of chunks
	 * @param B The other set
	 * @return The count of chunks of A not in B plus the count of chunks of B not in A
	 */
	int32 CountDiffering(const TSet<FIntVector>& A, const TSet<FIntVector>& B)
	{
		int32 Differ = 0;
		for (const FIntVector& C : A) { Differ += B.Contains(C) ? 0 : 1; }
		for (const FIntVector& C : B) { Differ += A.Contains(C) ? 0 : 1; }
		return Differ;
	}
}

/**
 * The candidates are exactly the terrain window, at every viewer altitude: every column within the horizon gets its own
 * surface slab (computed here from the world mode, independently of the strategy), and the columns within band 0 plus
 * two chunks also get the viewer's layer ± 2; both clipped to the terrain's height bounds. A viewer 48,000 uu up still
 * streams the ground (G13).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowFromTerrainTest,
	"VoxelWorlds.LOD.VerticalWindow.FromTerrain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowFromTerrainTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	const EWorldMode Modes[] = { EWorldMode::InfinitePlane, EWorldMode::IslandBowl };
	const int32 ViewerLayers[] = { 0, -3, -1, 1, 10 }; // layer 0 first: the baseline for the far columns
	const float NearRadius = 7000.0f + 2.0f * ChunkWorldSize;

	for (const EWorldMode Mode : Modes)
	{
		const TCHAR* ModeName = (Mode == EWorldMode::IslandBowl) ? TEXT("IslandBowl") : TEXT("InfinitePlane");
		UVoxelWorldConfiguration* Config = MakeConfig(Mode);
		FProbeStrategy Strategy;
		Strategy.Initialize(Config);
		const TSharedRef<IVoxelWorldMode> World = FVoxelWorldModeFactory::Create(*Config);

		int32 BoundsMin = 0, BoundsMax = -1;
		Layers(Strategy.TerrainMinHeight, Strategy.TerrainMaxHeight, BoundsMin, BoundsMax);
		TestTrue(*FString::Printf(TEXT("%s: the height bounds span several layers (%d..%d)"), ModeName, BoundsMin, BoundsMax), BoundsMax - BoundsMin >= 4);

		TSet<FIntVector> FarAtLayer0;
		for (const int32 Layer : ViewerLayers)
		{
			const FLODQueryContext Context = MakeContext(Mode, Layer);
			const TSet<FIntVector> Got = Visible(Strategy, Context);

			const TSet<FIntVector> Expected = ExpectedWindow(*Config, *World, Context.ViewerPosition, BoundsMin, BoundsMax);

			int32 Missing = 0, Extra = 0;
			for (const FIntVector& C : Expected) { Missing += Got.Contains(C) ? 0 : 1; }
			for (const FIntVector& C : Got) { Extra += Expected.Contains(C) ? 0 : 1; }
			TestEqual(*FString::Printf(TEXT("%s, viewer on layer %d: window chunks not streamed"), ModeName, Layer), Missing, 0);
			TestEqual(*FString::Printf(TEXT("%s, viewer on layer %d: chunks streamed outside the window"), ModeName, Layer), Extra, 0);
			// Non-vacuous: the slabs of the ~550 columns within the horizon (about two layers each with MP4's noise, whose
			// per-column ranges are tighter than the table noise's were) plus the near layers where it lies within the bounds.
			AddInfo(FString::Printf(TEXT("%s, viewer on layer %d: %d chunks streamed, %d expected"), ModeName, Layer, Got.Num(), Expected.Num()));
			TestTrue(*FString::Printf(TEXT("%s, viewer on layer %d: candidates (%d)"), ModeName, Layer, Got.Num()), Got.Num() > 500);

			// What the far columns stream does not depend on the viewer's altitude at all.
			TSet<FIntVector> Far;
			for (const FIntVector& C : Got)
			{
				if (ColumnDistance(C.X, C.Y, Context.ViewerPosition) > NearRadius)
				{
					Far.Add(C);
				}
			}
			if (Layer == 0)
			{
				FarAtLayer0 = Far;
			}
			else
			{
				int32 FarDiffers = 0;
				for (const FIntVector& C : Far) { FarDiffers += FarAtLayer0.Contains(C) ? 0 : 1; }
				FarDiffers += FMath::Abs(FarAtLayer0.Num() - Far.Num());
				TestEqual(*FString::Printf(TEXT("%s, viewer on layer %d: far chunks that differ from a viewer on layer 0"), ModeName, Layer), FarDiffers, 0);
			}
		}
	}
	return true;
}

/**
 * The keep window: what the near window loaded stays while the viewer changes layer (walking across a layer boundary,
 * flying up), and goes once its column leaves the near radius; slab chunks within the horizon never unload. With the slab off every column keeps its whole height range.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowKeepTest,
	"VoxelWorlds.LOD.VerticalWindow.KeepWindow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowKeepTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::InfinitePlane);
	FProbeStrategy Strategy;
	Strategy.Initialize(Config);
	const float NearRadius = Strategy.GetNearLayersRadius();
	TestEqual(TEXT("Near radius: band 0 plus two chunks"), NearRadius, 7000.0f + 2.0f * ChunkWorldSize);

	const FLODQueryContext Ground = MakeContext(EWorldMode::InfinitePlane, 0);
	const TSet<FIntVector> Loaded = Visible(Strategy, Ground);

	auto UnloadCandidates = [&Strategy, &Loaded](const FLODQueryContext& Context)
	{
		Strategy.Update(Context, 1.0f / 60.0f);
		TArray<FIntVector> Candidates;
		Strategy.GetChunksToUnload(Candidates, Loaded, Context);
		return TSet<FIntVector>(Candidates);
	};

	TestEqual(TEXT("Nothing the viewer just loaded is an unload candidate"), UnloadCandidates(Ground).Num(), 0);
	TestEqual(TEXT("Viewer one layer up: nothing unloads"), UnloadCandidates(MakeContext(EWorldMode::InfinitePlane, 1)).Num(), 0);
	TestEqual(TEXT("Viewer one layer down: nothing unloads"), UnloadCandidates(MakeContext(EWorldMode::InfinitePlane, -1)).Num(), 0);
	TestEqual(TEXT("Viewer 48,000 uu up: nothing unloads"), UnloadCandidates(MakeContext(EWorldMode::InfinitePlane, 10)).Num(), 0);

	// Move 20,000 uu along X: the old near columns are now far, so their chunks outside the slab go; nothing else does.
	const FLODQueryContext Moved = MakeContext(EWorldMode::InfinitePlane, 0, FVector2D(22400.0, 2400.0));
	const TSet<FIntVector> Gone = UnloadCandidates(Moved);
	int32 WrongStays = 0, WrongGoes = 0, NearChunksGone = 0;
	for (const FIntVector& C : Loaded)
	{
		const FProbeStrategy::FColumnLayerRange Slab = Strategy.GetColumnLayerRange(C.X, C.Y, Moved, FProbeStrategy::EWindowUse::Load);
		const double Distance = ColumnDistance(C.X, C.Y, Moved.ViewerPosition);
		const bool bInSlab = C.Z >= Slab.SlabMinZ && C.Z <= Slab.SlabMaxZ;
		const bool bShouldGo = Distance > 48000.0 || (Distance > NearRadius && !bInSlab);
		WrongStays += (bShouldGo && !Gone.Contains(C)) ? 1 : 0;
		WrongGoes += (!bShouldGo && Gone.Contains(C)) ? 1 : 0;
		NearChunksGone += (bShouldGo && Distance <= 48000.0) ? 1 : 0;
	}
	TestEqual(TEXT("After moving: chunks outside the keep window that stay"), WrongStays, 0);
	TestEqual(TEXT("After moving: chunks inside the keep window that go"), WrongGoes, 0);
	TestTrue(TEXT("After moving: the near window's extra layers behind the viewer go"), NearChunksGone > 0);

	// Slab off: whole columns everywhere, whatever the viewer's layer.
	UVoxelWorldConfiguration* NoSlab = MakeConfig(EWorldMode::InfinitePlane, false);
	FProbeStrategy Whole;
	Whole.Initialize(NoSlab);
	int32 BoundsMin = 0, BoundsMax = -1;
	Layers(Whole.TerrainMinHeight, Whole.TerrainMaxHeight, BoundsMin, BoundsMax);
	const FProbeStrategy::FColumnLayerRange Far = Whole.GetColumnLayerRange(8, 0, MakeContext(EWorldMode::InfinitePlane, 5), FProbeStrategy::EWindowUse::Load);
	TestEqual(TEXT("Slab off: a far column's window starts at the bounds"), Far.SlabMinZ, BoundsMin);
	TestEqual(TEXT("Slab off: a far column's window ends at the bounds"), Far.SlabMaxZ, BoundsMax);
	return true;
}

/**
 * The horizon is horizontal in heightmap worlds and along the ground from the viewer's ground point on a planet
 * (spherical Phase 6, WM-BP8; 3D until then).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODHorizonDistanceTest,
	"VoxelWorlds.LOD.VerticalWindow.HorizonDistance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODHorizonDistanceTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	const FVector Viewer(0.0f, 0.0f, 48000.0f);
	const FVector Chunk(30000.0f, 0.0f, 2400.0f);
	for (const EWorldMode Mode : { EWorldMode::InfinitePlane, EWorldMode::IslandBowl })
	{
		FDistanceBandLODStrategy Strategy;
		Strategy.Initialize(MakeConfig(Mode));
		TestEqual(TEXT("Heightmap world: horizon distance is horizontal"), Strategy.GetStreamingHorizon(Chunk, Viewer), 30000.0f, 0.5f);
	}

	UVoxelWorldConfiguration* Planet = MakeConfig(EWorldMode::SphericalPlanet);
	Planet->WorldRadius = 250000.0f;
	FProbeStrategy Strategy;
	Strategy.Initialize(Planet);
	// The arc between the two directions from the centre at the radius of the terrain under the viewer, whatever either's
	// altitude: a viewer 48,000 uu over the north pole, a chunk 30,000 uu along the ground and one straight under it.
	const FVector High(0.0, 0.0, 250000.0 + 48000.0);
	const double GroundRadius = Strategy.GetPlanetGroundRadius(High);
	const double Angle = 30000.0 / 250000.0;
	const FVector Along = FVector(FMath::Sin(Angle), 0.0, FMath::Cos(Angle)) * (250000.0 + 2400.0);
	TestTrue(TEXT("Planet: the ground point is on the terrain under the viewer"),
		GroundRadius >= 250000.0 - Planet->PlanetMaxTerrainDepth && GroundRadius <= 250000.0 + Planet->PlanetMaxTerrainHeight);
	TestEqual(TEXT("Planet: horizon distance is along the ground from the ground point"), Strategy.GetStreamingHorizon(Along, High),
		static_cast<float>(GroundRadius * Angle), 0.5f);
	TestEqual(TEXT("Planet: a chunk straight under the viewer is at 0, however deep"), Strategy.GetStreamingHorizon(FVector(0.0, 0.0, 240000.0), High), 0.0f, 0.5f);
	return true;
}

/**
 * WM-S2: islands measure LOD distance in 3D like InfinitePlane, so a chunk deep below a viewer is coarser than the one
 * beside it (it was LOD 0 with the island's 2D distance, KI13), and an island viewer far above its terrain streams the
 * island's ground, coarse.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODIslandDistance3DTest,
	"VoxelWorlds.LOD.VerticalWindow.IslandLODDistance3D",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODIslandDistance3DTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::IslandBowl);
	Config->HeightScale = 20000.0f; // height bounds well below layer -3
	FProbeStrategy Strategy;
	Strategy.Initialize(Config);
	const FLODQueryContext Context = MakeContext(EWorldMode::IslandBowl, 0);
	Strategy.Update(Context, 1.0f / 60.0f);

	TestEqual(TEXT("Beside the viewer (4,800 uu): LOD 0"), Strategy.GetLODForChunk(FIntVector(1, 0, 0), Context), 0);
	TestEqual(TEXT("One layer down (6,788 uu in 3D): LOD 0"), Strategy.GetLODForChunk(FIntVector(1, 0, -1), Context), 0);
	TestEqual(TEXT("Two layers down (10,733 uu in 3D): LOD 1"), Strategy.GetLODForChunk(FIntVector(1, 0, -2), Context), 1);
	TestEqual(TEXT("Three layers down (15,179 uu in 3D): LOD 2"), Strategy.GetLODForChunk(FIntVector(1, 0, -3), Context), 2);

	// A small island (R + F = 40,000) and a viewer 48,000 uu above its centre: every island column streams.
	UVoxelWorldConfiguration* Small = MakeConfig(EWorldMode::IslandBowl);
	Small->IslandRadius = 30000.0f;
	Small->IslandFalloffWidth = 10000.0f;
	FProbeStrategy SmallStrategy;
	SmallStrategy.Initialize(Small);
	const FLODQueryContext High = MakeContext(EWorldMode::IslandBowl, 10);
	SmallStrategy.Update(High, 1.0f / 60.0f);
	TSet<FIntPoint> Columns;
	int32 NotCoarsest = 0;
	for (const FChunkLODRequest& Request : SmallStrategy.GetVisibleChunks(High))
	{
		Columns.Add(FIntPoint(Request.ChunkCoord.X, Request.ChunkCoord.Y));
		NotCoarsest += (Request.LODLevel == 2) ? 0 : 1;
	}
	int32 IslandColumns = 0;
	for (int32 X = -10; X <= 10; ++X)
	{
		for (int32 Y = -10; Y <= 10; ++Y)
		{
			IslandColumns += (ColumnDistance(X, Y, FVector::ZeroVector) <= 36000.0) ? 1 : 0;
		}
	}
	int32 Covered = 0;
	for (int32 X = -10; X <= 10; ++X)
	{
		for (int32 Y = -10; Y <= 10; ++Y)
		{
			Covered += (ColumnDistance(X, Y, FVector::ZeroVector) <= 36000.0 && Columns.Contains(FIntPoint(X, Y))) ? 1 : 0;
		}
	}
	TestEqual(TEXT("Viewer 48,000 uu up: island columns within 36,000 uu that stream"), Covered, IslandColumns);
	TestEqual(TEXT("Viewer 48,000 uu up: every chunk at the coarsest band"), NotCoarsest, 0);
	return true;
}

/**
 * G19 (WORLD_MODES_REVIEW_PLAN.md §14.1): a column under the sea streams up to the water plane generation floods, which
 * is WaterLevel itself wherever WorldOrigin puts the chunk grid (the terrain's heights are absolute too). Every far
 * column's slab must be its surface ± the slack, raised to the water plane, in the grid's layers. With the origin 20,000
 * uu down and the sea at 6,000 a deep column has to keep the layer the water's surface is in; with it 9,000 up and the sea
 * at 1,000, a column under it no layer above the one its slack reaches.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowWaterPlaneWithOriginTest,
	"VoxelWorlds.LOD.VerticalWindow.WaterPlaneWithOrigin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowWaterPlaneWithOriginTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	const double Slack = 1.5 * ChunkWorldSize;
	struct FCase { double OriginZ; float WaterLevel; };
	for (const FCase& Case : { FCase{ -20000.0, 6000.0f }, FCase{ 9000.0, 1000.0f } })
	{
		UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::InfinitePlane);
		Config->WorldOrigin = FVector(0.0, 0.0, Case.OriginZ);
		Config->WaterLevel = Case.WaterLevel;
		FProbeStrategy Strategy;
		Strategy.Initialize(Config);
		const TSharedRef<IVoxelWorldMode> World = FVoxelWorldModeFactory::Create(*Config);

		FLODQueryContext Context = MakeContext(EWorldMode::InfinitePlane, 0);
		Context.WorldOrigin = Config->WorldOrigin;
		Context.ViewerPosition.Z += Case.OriginZ;
		// Layers of the grid: layer L spans [OriginZ + L * ChunkWorldSize, OriginZ + (L + 1) * ChunkWorldSize).
		auto GridLayers = [&Case](double Lo, double Hi, int32& OutMin, int32& OutMax)
		{
			Layers(Lo - Case.OriginZ, Hi - Case.OriginZ, OutMin, OutMax);
		};
		int32 BoundsMin = 0, BoundsMax = -1;
		GridLayers(Strategy.TerrainMinHeight, Strategy.TerrainMaxHeight, BoundsMin, BoundsMax);

		int32 Columns = 0, UnderSea = 0, Raised = 0, Wrong = 0;
		for (int32 X = -8; X <= 8; ++X)
		{
			for (int32 Y = -8; Y <= 8; ++Y)
			{
				if (ColumnDistance(X, Y, Context.ViewerPosition) <= Strategy.GetNearLayersRadius())
				{
					continue; // far columns only: the slab alone decides there
				}
				const FFloatInterval Surface = World->GetSurfaceRange(FVector2D(X * ChunkWorldSize, Y * ChunkWorldSize),
					FVector2D((X + 1) * ChunkWorldSize, (Y + 1) * ChunkWorldSize), Config->NoiseParams);
				int32 GroundMin = 0, GroundMax = -1, SlabMin = 0, SlabMax = -1;
				GridLayers(Surface.Min - Slack, Surface.Max + Slack, GroundMin, GroundMax);
				GridLayers(Surface.Min - Slack, FMath::Max(Surface.Max, Config->WaterLevel) + Slack, SlabMin, SlabMax);
				SlabMin = FMath::Max(SlabMin, BoundsMin);
				SlabMax = FMath::Min(SlabMax, BoundsMax);
				++Columns;
				UnderSea += (Surface.Max < Config->WaterLevel) ? 1 : 0;
				Raised += (FMath::Min(SlabMax, BoundsMax) > FMath::Min(GroundMax, BoundsMax)) ? 1 : 0;
				const FProbeStrategy::FColumnLayerRange Window = Strategy.GetColumnLayerRange(X, Y, Context, FProbeStrategy::EWindowUse::Load);
				Wrong += (Window.SlabMinZ != SlabMin || Window.SlabMaxZ != SlabMax) ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("WorldOrigin.Z %.0f, WaterLevel %.0f: %d far columns, %d under the sea, %d raised to its plane by a layer or more"),
			Case.OriginZ, Case.WaterLevel, Columns, UnderSea, Raised));
		TestTrue(*FString::Printf(TEXT("WorldOrigin.Z %.0f: columns under the sea (non-vacuous)"), Case.OriginZ), UnderSea >= 5);
		TestEqual(*FString::Printf(TEXT("WorldOrigin.Z %.0f: every far column's slab reaches the water plane, and no further"), Case.OriginZ), Wrong, 0);
	}
	return true;
}

/**
 * A world with the 3D relief: its ground lies up to the reach under and over the height, and the column's slab holds every
 * layer the widened surface range crosses (the plain world's slab does not).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowReliefTest,
	"VoxelWorlds.LOD.VerticalWindow.Relief",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowReliefTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	const EWorldMode Modes[] = { EWorldMode::InfinitePlane, EWorldMode::IslandBowl };
	const double Slack = 1.5 * ChunkWorldSize;
	for (const EWorldMode Mode : Modes)
	{
		const TCHAR* ModeName = (Mode == EWorldMode::IslandBowl) ? TEXT("IslandBowl") : TEXT("InfinitePlane");
		UVoxelWorldConfiguration* Plain = MakeConfig(Mode);
		UVoxelWorldConfiguration* Relief = MakeConfig(Mode);
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Asset->Settings.Relief3D.bEnabled = true;
		Asset->Settings.Relief3D.Amplitude = 1800.0f;
		Asset->Settings.Relief3D.Bias = 0.0f;
		Asset->Settings.Relief3D.AboveHeightPull = 1.5f;
		Asset->Settings.Relief3D.bSlopeWeight = false;
		Asset->Settings.Relief3D.MinSlopeWeight = 0.25f;
		Relief->TerrainShapeConfiguration = Asset;

		FProbeStrategy PlainStrategy;
		PlainStrategy.Initialize(Plain);
		FProbeStrategy ReliefStrategy;
		ReliefStrategy.Initialize(Relief);
		const TSharedRef<IVoxelWorldMode> World = FVoxelWorldModeFactory::Create(*Relief);

		TestEqual(*FString::Printf(TEXT("%s: the height bounds' minimum falls by the reach under"), ModeName),
			ReliefStrategy.TerrainMinHeight, PlainStrategy.TerrainMinHeight - 1800.0f, 0.5f);
		TestEqual(*FString::Printf(TEXT("%s: the height bounds' maximum rises by the reach over"), ModeName),
			ReliefStrategy.TerrainMaxHeight, PlainStrategy.TerrainMaxHeight + 1200.0f, 0.5f);

		int32 BoundsMin = 0, BoundsMax = -1;
		Layers(ReliefStrategy.TerrainMinHeight, ReliefStrategy.TerrainMaxHeight, BoundsMin, BoundsMax);
		int32 Checked = 0, Missing = 0, PlainMissing = 0;
		const FLODQueryContext Context = MakeContext(Mode, 0);
		const TSet<FIntVector> Got = Visible(ReliefStrategy, Context);
		const TSet<FIntVector> PlainGot = Visible(PlainStrategy, Context);
		for (int32 X = -10; X <= 10; ++X)
		{
			for (int32 Y = -10; Y <= 10; ++Y)
			{
				if (ColumnDistance(X, Y, Context.ViewerPosition) > 40000.0)
				{
					continue;
				}
				const FFloatInterval Surface = World->GetSurfaceRange(
					FVector2D(X * ChunkWorldSize, Y * ChunkWorldSize), FVector2D((X + 1) * ChunkWorldSize, (Y + 1) * ChunkWorldSize), Relief->NoiseParams);
				int32 SlabMin = 0, SlabMax = -1;
				Layers(Surface.Min - Slack, FMath::Max(Surface.Max, Relief->WaterLevel) + Slack, SlabMin, SlabMax);
				for (int32 Z = FMath::Max(SlabMin, BoundsMin); Z <= FMath::Min(SlabMax, BoundsMax); ++Z)
				{
					++Checked;
					Missing += Got.Contains(FIntVector(X, Y, Z)) ? 0 : 1;
					PlainMissing += PlainGot.Contains(FIntVector(X, Y, Z)) ? 0 : 1;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d slab layers checked, %d missing with the relief, %d missing from the plain world's window"), ModeName, Checked, Missing, PlainMissing));
		TestTrue(*FString::Printf(TEXT("%s: layers checked"), ModeName), Checked > 0);
		TestEqual(*FString::Printf(TEXT("%s: the relief world's window holds every layer its widened range crosses"), ModeName), Missing, 0);
		TestTrue(*FString::Printf(TEXT("%s: the plain world's window does not (the test is not vacuous)"), ModeName), PlainMissing > 0);
	}
	return true;
}

/**
 * A world's underground depth (D228) lowers the bounds, and the window's clip follows them with no change to the strategy.
 * A viewer 110 m under the depth-0 world's bound (three chunk heights under it where 110 m is still in the depth-0
 * window): at a depth of 0 the layer holding the viewer is not streamed; at 200 m it is, with the layer under it, and the
 * whole window is the terrain window clipped to the lowered bounds, with the column above the viewer (ColumnAbove). At a
 * depth set to 0 the window is the one FromTerrain expects, for the same viewers. On the plane and the island meshed
 * smooth, and on a block plane (cubic meshing).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowFloorTest,
	"VoxelWorlds.LOD.VerticalWindow.Floor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowFloorTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;

	struct FCase
	{
		const TCHAR* Name;
		EWorldMode Mode;
		EMeshingMode Meshing;
	};
	const FCase Cases[] = {
		{ TEXT("InfinitePlane"), EWorldMode::InfinitePlane, EMeshingMode::DualContouring },
		{ TEXT("IslandBowl"), EWorldMode::IslandBowl, EMeshingMode::DualContouring },
		{ TEXT("InfinitePlane blocks"), EWorldMode::InfinitePlane, EMeshingMode::Cubic } };
	for (const FCase& Case : Cases)
	{
		const EWorldMode Mode = Case.Mode;
		const TCHAR* ModeName = Case.Name;

		// The depth-0 world, its depth set to 0 on the asset
		UVoxelWorldConfiguration* Zero = MakeConfig(Mode);
		Zero->MeshingMode = Case.Meshing;
		Zero->UndergroundDepth = 0.0f;
		FProbeStrategy ZeroStrategy;
		ZeroStrategy.Initialize(Zero);
		const TSharedRef<IVoxelWorldMode> ZeroWorld = FVoxelWorldModeFactory::Create(*Zero);
		int32 ZeroMin = 0, ZeroMax = -1;
		Layers(ZeroStrategy.TerrainMinHeight, ZeroStrategy.TerrainMaxHeight, ZeroMin, ZeroMax);

		// At 0 the window is the one FromTerrain expects, for its viewers on layers 0 and -3
		for (const int32 Layer : { 0, -3 })
		{
			const FLODQueryContext Context = MakeContext(Mode, Layer);
			const TSet<FIntVector> Got = Visible(ZeroStrategy, Context);
			const TSet<FIntVector> Expected = ExpectedWindow(*Zero, *ZeroWorld, Context.ViewerPosition, ZeroMin, ZeroMax);
			const int32 Differ = CountDiffering(Expected, Got);
			TestEqual(*FString::Printf(TEXT("%s at 0 m, viewer on layer %d: chunks that differ from FromTerrain's window"), ModeName, Layer), Differ, 0);
			TestTrue(*FString::Printf(TEXT("%s at 0 m, viewer on layer %d: candidates (%d)"), ModeName, Layer, Got.Num()), Got.Num() > 500);
		}

		// The viewer: 110 m under the depth-0 bound, or three chunk heights under it where 110 m is still streamed at 0
		const double ZeroMinZ = ZeroWorld->GetWorldBounds().MinZ;
		FLODQueryContext Deep = MakeContext(Mode, 0);
		Deep.ViewerPosition.Z = ZeroMinZ - 11000.0;
		int32 ViewerLayer = FMath::FloorToInt32(Deep.ViewerPosition.Z / ChunkWorldSize);
		TSet<FIntVector> AtZero = Visible(ZeroStrategy, Deep);
		if (AtZero.Contains(FIntVector(0, 0, ViewerLayer)))
		{
			Deep.ViewerPosition.Z = ZeroMinZ - 3.0 * ChunkWorldSize;
			ViewerLayer = FMath::FloorToInt32(Deep.ViewerPosition.Z / ChunkWorldSize);
			AtZero = Visible(ZeroStrategy, Deep);
			AddInfo(FString::Printf(TEXT("%s: a viewer 110 m under is streamed at 0; placed three chunk heights under instead"), ModeName));
		}
		AddInfo(FString::Printf(TEXT("%s: the depth-0 bound %.0f, its window's layers %d..%d; the viewer at Z %.0f on layer %d"),
			ModeName, ZeroMinZ, ZeroMin, ZeroMax, Deep.ViewerPosition.Z, ViewerLayer));
		TestFalse(*FString::Printf(TEXT("%s at 0 m: the viewer's layer is not streamed (the precondition)"), ModeName),
			AtZero.Contains(FIntVector(0, 0, ViewerLayer)));

		// At 200 m the bound is 20,000 uu lower, and the window holds the viewer's layer and the one under it
		UVoxelWorldConfiguration* Floor = MakeConfig(Mode);
		Floor->MeshingMode = Case.Meshing;
		Floor->UndergroundDepth = 200.0f;
		FProbeStrategy FloorStrategy;
		FloorStrategy.Initialize(Floor);
		const TSharedRef<IVoxelWorldMode> FloorWorld = FVoxelWorldModeFactory::Create(*Floor);
		TestEqual(*FString::Printf(TEXT("%s at 200 m: the clip falls by the depth"), ModeName),
			FloorStrategy.TerrainMinHeight, ZeroStrategy.TerrainMinHeight - 20000.0f, 0.5f);
		TestEqual(*FString::Printf(TEXT("%s at 200 m: the top of the window does not move"), ModeName),
			FloorStrategy.TerrainMaxHeight, ZeroStrategy.TerrainMaxHeight);
		int32 FloorMin = 0, FloorMax = -1;
		Layers(FloorStrategy.TerrainMinHeight, FloorStrategy.TerrainMaxHeight, FloorMin, FloorMax);
		const TSet<FIntVector> AtFloor = Visible(FloorStrategy, Deep);
		TestTrue(*FString::Printf(TEXT("%s at 200 m: the viewer's layer %d is streamed"), ModeName, ViewerLayer),
			AtFloor.Contains(FIntVector(0, 0, ViewerLayer)));
		TestTrue(*FString::Printf(TEXT("%s at 200 m: the layer under the viewer is streamed"), ModeName),
			AtFloor.Contains(FIntVector(0, 0, ViewerLayer - 1)));
		const TSet<FIntVector> Expected = ExpectedWindow(*Floor, *FloorWorld, Deep.ViewerPosition, FloorMin, FloorMax, true);
		const int32 Differ = CountDiffering(Expected, AtFloor);
		AddInfo(FString::Printf(TEXT("%s at 200 m: layers %d..%d, %d chunks streamed, %d expected"), ModeName, FloorMin, FloorMax, AtFloor.Num(), Expected.Num()));
		TestEqual(*FString::Printf(TEXT("%s at 200 m: chunks that differ from the terrain window clipped to the lowered bounds, with the column above"), ModeName), Differ, 0);
	}
	return true;
}

/**
 * The column above a viewer under the slab (D228's underground viewer): on a world 400 m deep, a viewer half a chunk over
 * its floor has a gap between its near layers and its columns' slabs. The Load window of the nine columns about it
 * (ColumnAboveRadiusChunks) runs from the near layers up to the slab's bottom with no gap; a near column two chunks away
 * keeps today's range (the gap stays there); the Keep window unloads none of what the rule loaded. A viewer in the slab
 * (layer 0) or over it (layer 10) has today's ranges in every column; so does a viewer on a world at a depth of 0 that
 * is not under the slab (FromTerrain's viewers), and that world's windows are FromTerrain's.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowColumnAboveTest,
	"VoxelWorlds.LOD.VerticalWindow.ColumnAbove",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowColumnAboveTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;
	using EUse = FProbeStrategy::EWindowUse;

	const EWorldMode Modes[] = { EWorldMode::InfinitePlane, EWorldMode::IslandBowl };
	for (const EWorldMode Mode : Modes)
	{
		const TCHAR* ModeName = (Mode == EWorldMode::IslandBowl) ? TEXT("IslandBowl") : TEXT("InfinitePlane");

		UVoxelWorldConfiguration* Zero = MakeConfig(Mode);
		const TSharedRef<IVoxelWorldMode> ZeroWorld = FVoxelWorldModeFactory::Create(*Zero);
		UVoxelWorldConfiguration* Floor = MakeConfig(Mode);
		Floor->UndergroundDepth = 400.0f;
		FProbeStrategy Strategy;
		Strategy.Initialize(Floor);
		const TSharedRef<IVoxelWorldMode> FloorWorld = FVoxelWorldModeFactory::Create(*Floor);
		int32 BoundsMin = 0, BoundsMax = -1;
		Layers(Strategy.TerrainMinHeight, Strategy.TerrainMaxHeight, BoundsMin, BoundsMax);

		// The viewer half a chunk over the floor, in column (0, 0)
		FLODQueryContext Deep = MakeContext(Mode, 0);
		Deep.ViewerPosition.Z = FloorWorld->GetWorldBounds().MinZ + 0.5 * ChunkWorldSize;
		const int32 ViewerLayer = FMath::FloorToInt32(Deep.ViewerPosition.Z / ChunkWorldSize);
		Strategy.Update(Deep, 1.0f / 60.0f);

		// The nine columns: the near layers reach the slab's bottom, and there was a gap to fill (non-vacuous)
		int32 Columns = 0, Filled = 0, Gaps = 0;
		for (int32 X = -1; X <= 1; ++X)
		{
			for (int32 Y = -1; Y <= 1; ++Y)
			{
				const FProbeStrategy::FColumnLayerRange Window = Strategy.GetColumnLayerRange(X, Y, Deep, EUse::Load);
				++Columns;
				const int32 TodayNearMax = FMath::Min(ViewerLayer + FDistanceBandLODStrategy::NearLayers, BoundsMax);
				Filled += (TodayNearMax < Window.SlabMinZ - 1) ? 1 : 0;
				TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): the near layers start where they did"), ModeName, X, Y),
					Window.NearMinZ, FMath::Max(ViewerLayer - FDistanceBandLODStrategy::NearLayers, BoundsMin));
				TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): the near layers reach the slab's bottom"), ModeName, X, Y),
					Window.NearMaxZ, FMath::Max(TodayNearMax, Window.SlabMinZ - 1));
				// Every layer from the near layers' bottom to the slab's top, once
				TSet<int32> Seen;
				Window.ForEachLayer([&Seen](int32 Z) { Seen.Add(Z); });
				for (int32 Z = Window.NearMinZ; Z <= Window.SlabMaxZ; ++Z)
				{
					Gaps += Seen.Contains(Z) ? 0 : 1;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: viewer on layer %d, bounds %d..%d; %d of %d columns had a gap under the slab"), ModeName, ViewerLayer, BoundsMin, BoundsMax, Filled, Columns));
		TestEqual(*FString::Printf(TEXT("%s: every one of the nine columns had a gap to fill (non-vacuous)"), ModeName), Filled, Columns);
		TestEqual(*FString::Printf(TEXT("%s: layers missing between the near layers and the slab's top in the nine columns"), ModeName), Gaps, 0);

		// A near column two chunks away keeps today's range, gap included
		TestTrue(*FString::Printf(TEXT("%s: column (2, 0) is near"), ModeName), ColumnDistance(2, 0, Deep.ViewerPosition) <= Strategy.GetNearLayersRadius());
		const FProbeStrategy::FColumnLayerRange Beside = Strategy.GetColumnLayerRange(2, 0, Deep, EUse::Load);
		TestEqual(TEXT("Column (2, 0): today's near top"), Beside.NearMaxZ, FMath::Min(ViewerLayer + FDistanceBandLODStrategy::NearLayers, BoundsMax));
		TestTrue(TEXT("Column (2, 0): the gap under its slab stays"), Beside.NearMaxZ < Beside.SlabMinZ - 1);

		// The whole window is the terrain window with the column above, and the Keep window unloads none of it
		const TSet<FIntVector> Got = Visible(Strategy, Deep);
		const TSet<FIntVector> Expected = ExpectedWindow(*Floor, *FloorWorld, Deep.ViewerPosition, BoundsMin, BoundsMax, true);
		const TSet<FIntVector> Today = ExpectedWindow(*Floor, *FloorWorld, Deep.ViewerPosition, BoundsMin, BoundsMax, false);
		const int32 Differ = CountDiffering(Expected, Got);
		AddInfo(FString::Printf(TEXT("%s: %d chunks streamed with the rule, %d without"), ModeName, Got.Num(), Today.Num()));
		TestEqual(*FString::Printf(TEXT("%s: chunks that differ from the terrain window with the column above"), ModeName), Differ, 0);
		TestTrue(*FString::Printf(TEXT("%s: the rule adds chunks"), ModeName), Got.Num() > Today.Num());
		TArray<FIntVector> Unload;
		Strategy.GetChunksToUnload(Unload, Got, Deep);
		TestEqual(*FString::Printf(TEXT("%s: unload candidates among the chunks the rule loads"), ModeName), Unload.Num(), 0);

		// A viewer in the slab (layer 0) or over it (layer 10): today's ranges
		for (const int32 Layer : { 0, 10 })
		{
			const FLODQueryContext Context = MakeContext(Mode, Layer);
			const TSet<FIntVector> AtLayer = Visible(Strategy, Context);
			const TSet<FIntVector> TodayAtLayer = ExpectedWindow(*Floor, *FloorWorld, Context.ViewerPosition, BoundsMin, BoundsMax, false);
			const int32 LayerDiffer = CountDiffering(TodayAtLayer, AtLayer);
			TestEqual(*FString::Printf(TEXT("%s at 400 m, viewer on layer %d: chunks that differ from today's window"), ModeName, Layer), LayerDiffer, 0);
		}

		// A world at a depth of 0 whose viewer is not under the slab: FromTerrain's viewers, today's window
		FProbeStrategy ZeroStrategy;
		ZeroStrategy.Initialize(Zero);
		int32 ZeroMin = 0, ZeroMax = -1;
		Layers(ZeroStrategy.TerrainMinHeight, ZeroStrategy.TerrainMaxHeight, ZeroMin, ZeroMax);
		for (const int32 Layer : { 0, -3, -1, 1, 10 })
		{
			const FLODQueryContext Context = MakeContext(Mode, Layer);
			const TSet<FIntVector> AtLayer = Visible(ZeroStrategy, Context);
			const TSet<FIntVector> TodayAtLayer = ExpectedWindow(*Zero, *ZeroWorld, Context.ViewerPosition, ZeroMin, ZeroMax, false);
			const int32 LayerDiffer = CountDiffering(TodayAtLayer, AtLayer);
			TestEqual(*FString::Printf(TEXT("%s at 0 m, viewer on layer %d: chunks that differ from today's window"), ModeName, Layer), LayerDiffer, 0);
		}
	}
	return true;
}

/**
 * The column above on a world with no floor (an underground depth of 0): the rule applies at every depth. On tall, uneven
 * terrain a viewer inside the world's bounds (a digger, or a cave under a hill) can lie four or more layers under the
 * slab's bottom of some of the nine columns about it and in or next to the slab of others. The columns with a gap load
 * it with no gap; a column whose slab already touches the near layers has exactly today's range; a near column two
 * chunks away keeps today's range, gap included; the Keep window unloads none of what the rule adds. Plane, island and
 * a block world (cubic meshing on the plane), whose window the strategy builds the same way.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FLODVerticalWindowColumnAboveWithoutFloorTest,
	"VoxelWorlds.LOD.VerticalWindow.ColumnAboveWithoutFloor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLODVerticalWindowColumnAboveWithoutFloorTest::RunTest(const FString& Parameters)
{
	using namespace VerticalWindowTestHelpers;
	using EUse = FProbeStrategy::EWindowUse;

	struct FCase
	{
		EWorldMode Mode;
		EMeshingMode Meshing;
		const TCHAR* Name;
	};
	const FCase Cases[] = {
		{ EWorldMode::InfinitePlane, EMeshingMode::DualContouring, TEXT("InfinitePlane") },
		{ EWorldMode::IslandBowl, EMeshingMode::DualContouring, TEXT("IslandBowl") },
		{ EWorldMode::InfinitePlane, EMeshingMode::Cubic, TEXT("InfinitePlane, cubic") } };
	const int32 Near = FDistanceBandLODStrategy::NearLayers;
	const int32 Radius = FDistanceBandLODStrategy::ColumnAboveRadiusChunks;

	for (const FCase& Case : Cases)
	{
		const TCHAR* ModeName = Case.Name;
		// Tall terrain: neighbouring columns' surfaces lie several layers apart
		UVoxelWorldConfiguration* Config = MakeConfig(Case.Mode);
		Config->MeshingMode = Case.Meshing;
		Config->UndergroundDepth = 0.0f;
		Config->HeightScale = 80000.0f;
		Config->NoiseParams.Frequency = 0.0001f;
		FProbeStrategy Strategy;
		Strategy.Initialize(Config);
		const TSharedRef<IVoxelWorldMode> World = FVoxelWorldModeFactory::Create(*Config);
		int32 BoundsMin = 0, BoundsMax = -1;
		Layers(Strategy.TerrainMinHeight, Strategy.TerrainMaxHeight, BoundsMin, BoundsMax);

		// The viewer: the first column and layer inside the bounds where some of the nine columns have a gap under their
		// slab and some have none, and a near column two chunks away has a gap too
		auto HasGap = [&](int32 X, int32 Y, int32 Layer)
		{
			int32 SlabMin = 0, SlabMax = -1;
			ColumnSlab(*Config, *World, X, Y, BoundsMin, BoundsMax, SlabMin, SlabMax);
			return SlabMin <= SlabMax && FMath::Min(Layer + Near, BoundsMax) < SlabMin - 1;
		};
		bool bFound = false;
		FIntVector Viewer(0, 0, 0);
		FIntPoint Beside(0, 0);
		for (int32 VX = -2; VX <= 2 && !bFound; ++VX)
		{
			for (int32 VY = -2; VY <= 2 && !bFound; ++VY)
			{
				for (int32 Layer = BoundsMin; Layer <= BoundsMax && !bFound; ++Layer)
				{
					int32 WithGap = 0, Without = 0;
					for (int32 X = VX - Radius; X <= VX + Radius; ++X)
					{
						for (int32 Y = VY - Radius; Y <= VY + Radius; ++Y)
						{
							(HasGap(X, Y, Layer) ? WithGap : Without) += 1;
						}
					}
					if (WithGap == 0 || Without == 0)
					{
						continue;
					}
					const FIntPoint Ring[] = { { VX + 2, VY }, { VX - 2, VY }, { VX, VY + 2 }, { VX, VY - 2 } };
					for (const FIntPoint& R : Ring)
					{
						if (HasGap(R.X, R.Y, Layer))
						{
							bFound = true;
							Viewer = FIntVector(VX, VY, Layer);
							Beside = R;
							break;
						}
					}
				}
			}
		}
		TestTrue(*FString::Printf(TEXT("%s: a viewer inside the bounds %d..%d with and without a gap among its nine columns"), ModeName, BoundsMin, BoundsMax), bFound);
		if (!bFound)
		{
			continue;
		}

		FLODQueryContext Context = MakeContext(Case.Mode, Viewer.Z,
			FVector2D((Viewer.X + 0.5) * ChunkWorldSize, (Viewer.Y + 0.5) * ChunkWorldSize));
		Strategy.Update(Context, 1.0f / 60.0f);
		const int32 TodayNearMin = FMath::Max(Viewer.Z - Near, BoundsMin);
		const int32 TodayNearMax = FMath::Min(Viewer.Z + Near, BoundsMax);

		// The nine columns: those with a gap load it with no gap; those without have exactly today's range
		int32 WithGap = 0, Without = 0, Gaps = 0;
		for (int32 X = Viewer.X - Radius; X <= Viewer.X + Radius; ++X)
		{
			for (int32 Y = Viewer.Y - Radius; Y <= Viewer.Y + Radius; ++Y)
			{
				int32 SlabMin = 0, SlabMax = -1;
				ColumnSlab(*Config, *World, X, Y, BoundsMin, BoundsMax, SlabMin, SlabMax);
				const FProbeStrategy::FColumnLayerRange Window = Strategy.GetColumnLayerRange(X, Y, Context, EUse::Load);
				TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): the slab's bottom"), ModeName, X, Y), Window.SlabMinZ, SlabMin);
				TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): the near layers start where they did"), ModeName, X, Y), Window.NearMinZ, TodayNearMin);
				if (TodayNearMax < SlabMin - 1)
				{
					++WithGap;
					TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): the near layers reach the slab's bottom"), ModeName, X, Y), Window.NearMaxZ, SlabMin - 1);
					TSet<int32> Seen;
					Window.ForEachLayer([&Seen](int32 Z) { Seen.Add(Z); });
					for (int32 Z = Window.NearMinZ; Z <= Window.SlabMaxZ; ++Z)
					{
						Gaps += Seen.Contains(Z) ? 0 : 1;
					}
				}
				else
				{
					++Without;
					TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): no gap, today's near top"), ModeName, X, Y), Window.NearMaxZ, TodayNearMax);
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s at 0 m: viewer in column (%d, %d) on layer %d, bounds %d..%d; %d of the nine columns had a gap, %d had none"),
			ModeName, Viewer.X, Viewer.Y, Viewer.Z, BoundsMin, BoundsMax, WithGap, Without));
		TestTrue(*FString::Printf(TEXT("%s: at least one of the nine had a gap (non-vacuous)"), ModeName), WithGap > 0);
		TestTrue(*FString::Printf(TEXT("%s: at least one of the nine had none (non-vacuous)"), ModeName), Without > 0);
		TestEqual(*FString::Printf(TEXT("%s: layers missing between the near layers and the slab's top in the columns with a gap"), ModeName), Gaps, 0);

		// A near column two chunks away keeps today's range, gap included
		TestTrue(*FString::Printf(TEXT("%s: column (%d, %d) is near"), ModeName, Beside.X, Beside.Y),
			ColumnDistance(Beside.X, Beside.Y, Context.ViewerPosition) <= Strategy.GetNearLayersRadius());
		const FProbeStrategy::FColumnLayerRange Two = Strategy.GetColumnLayerRange(Beside.X, Beside.Y, Context, EUse::Load);
		TestEqual(*FString::Printf(TEXT("%s, column (%d, %d): today's near top"), ModeName, Beside.X, Beside.Y), Two.NearMaxZ, TodayNearMax);
		TestTrue(*FString::Printf(TEXT("%s, column (%d, %d): the gap under its slab stays"), ModeName, Beside.X, Beside.Y), Two.NearMaxZ < Two.SlabMinZ - 1);

		// The whole window is the terrain window with the column above, and the Keep window unloads none of it
		const TSet<FIntVector> Got = Visible(Strategy, Context);
		const TSet<FIntVector> Expected = ExpectedWindow(*Config, *World, Context.ViewerPosition, BoundsMin, BoundsMax, true);
		const TSet<FIntVector> Today = ExpectedWindow(*Config, *World, Context.ViewerPosition, BoundsMin, BoundsMax, false);
		const int32 Differ = CountDiffering(Expected, Got);
		AddInfo(FString::Printf(TEXT("%s at 0 m: %d chunks streamed with the rule, %d without"), ModeName, Got.Num(), Today.Num()));
		TestEqual(*FString::Printf(TEXT("%s: chunks that differ from the terrain window with the column above"), ModeName), Differ, 0);
		TestTrue(*FString::Printf(TEXT("%s: the rule adds chunks"), ModeName), Got.Num() > Today.Num());
		TArray<FIntVector> Unload;
		Strategy.GetChunksToUnload(Unload, Got, Context);
		TestEqual(*FString::Printf(TEXT("%s: unload candidates among the chunks the rule loads"), ModeName), Unload.Num(), 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
