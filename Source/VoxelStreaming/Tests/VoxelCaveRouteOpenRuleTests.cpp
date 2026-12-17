// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "IVoxelWorldMode.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The open rule voxel.World.Caves.Route searches with (VoxelCaveRouteConsole::FReader), cell by cell on the entrance
// tests' plane (MakeEntranceWorld(): the deep draft's caves) with an underground depth of 200 m, on the voxels' own
// lattice:
// - Streaming.CaveRoute.OpenRule: a cell in the sky over a column's ground (air, but over the ground) is closed; a cell
//   half a voxel under the ground is closed; a cell 30 m under the ground where the reader finds rock is closed; a cave
//   cell (found by scanning columns from 15 m to 150 m down for a cell the reader finds air in) is open; a cell under the
//   world's floor is closed, and a reader whose floor lies over the cave cell closes it.
// ---------------------------------------------------------------------------

namespace VoxelCaveRouteOpenRuleTests
{
	/**
	 * A reader as voxel.World.Caves.Route fills one, with no conditioning and no cave entrances' tunnels (none in the window).
	 * @param WorldMode The world's mode
	 * @param Config The world
	 * @param FloorZ The floor the reader keeps (the world's floor, or a very low value for none)
	 * @return The reader, on the voxels' lattice from the world's origin
	 */
	VoxelCaveRouteConsole::FReader MakeReader(const IVoxelWorldMode& WorldMode, const UVoxelWorldConfiguration& Config, double FloorZ)
	{
		VoxelCaveRouteConsole::FReader Reader(WorldMode);
		Reader.Noise = Config.GetNoiseParams();
		Reader.VoxelSize = Config.VoxelSize;
		Reader.bEnableBiomes = Config.bEnableBiomes;
		Reader.Caves = Config.bEnableCaves ? Config.CaveConfiguration.Get() : nullptr;
		Reader.Water = FVoxelWaterLevels::FromConfig(Config);
		Reader.Origin = Config.WorldOrigin;
		Reader.Grid = Config.VoxelSize;
		Reader.FloorZ = FloorZ;
		Reader.bDry = true;
		return Reader;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteOpenRuleTest, "VoxelWorlds.Streaming.CaveRoute.OpenRule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteOpenRuleTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteOpenRuleTests;
	using namespace VoxelGenerationTestRequests;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelWorldConfiguration& Config = *Held.Config;
	Config.UndergroundDepth = 200.0f;
	const TSharedRef<IVoxelWorldMode> WorldMode = FVoxelWorldModeFactory::Create(Config);
	if (!TestTrue(TEXT("the plane has an underground depth (non-vacuous)"), WorldMode->GetUndergroundDepth() > 0.0))
	{
		return false;
	}
	const double FloorZ = WorldMode->GetFloorZ();
	VoxelCaveRouteConsole::FReader Reader = MakeReader(*WorldMode, Config, FloorZ);
	const double Voxel = Config.VoxelSize;
	const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(Config);
	auto IsAir = [&](const FVector& At)
	{
		return !FVoxelSurfaceQuery::GenerateVoxelAt(*WorldMode, At, Config.VoxelSize, Config.GetNoiseParams(), nullptr,
			Config.CaveConfiguration.Get(), Water, Config.bEnableBiomes).IsSolid();
	};

	// A dry column: the first along +X from the world's origin whose ground stands over the sea
	FIntVector Column = Reader.CellOf(Config.WorldOrigin);
	bool bDry = false;
	for (int32 Step = 0; Step < 400 && !bDry; ++Step)
	{
		Column = Reader.CellOf(Config.WorldOrigin + FVector(Step * 500.0, 0.0, 0.0));
		bDry = !Reader.ColumnOf(Column).bWet;
	}
	if (!TestTrue(TEXT("a dry column"), bDry))
	{
		return false;
	}
	const double Ground = Reader.ColumnOf(Column).Ground;
	auto CellAt = [&Reader, &Column](double Z)
	{
		const FVector At = Reader.PositionOf(Column);
		return Reader.CellOf(FVector(At.X, At.Y, Z));
	};

	// The sky: air, but over the ground
	const FIntVector Sky = CellAt(Ground + 10.0 * Voxel);
	TestTrue(TEXT("the sky cell is air (non-vacuous)"), IsAir(Reader.PositionOf(Sky)));
	TestFalse(TEXT("the sky cell is closed"), Reader.IsOpen(Sky));

	// Within one voxel under the ground
	const FIntVector JustUnder = CellAt(Ground - 0.5 * Voxel);
	TestTrue(TEXT("the cell just under the ground lies within a voxel of it"), Reader.PositionOf(JustUnder).Z > Ground - Voxel);
	TestFalse(TEXT("the cell within a voxel under the ground is closed"), Reader.IsOpen(JustUnder));

	// Rock, and a cave: scanned in columns along +X from 15 m to 150 m under the ground, the first cells the reader finds solid
	// and air
	bool bRock = false, bCave = false;
	FIntVector Rock, Cave;
	for (int32 Step = 0; Step < 200 && !(bRock && bCave); ++Step)
	{
		const FIntVector Scan = Reader.CellOf(Config.WorldOrigin + FVector(Step * 600.0, 0.0, 0.0));
		if (Reader.ColumnOf(Scan).bWet)
		{
			continue;
		}
		const double ScanGround = Reader.ColumnOf(Scan).Ground;
		const FVector Top = Reader.PositionOf(Scan);
		for (double Depth = 1500.0; Depth <= 15000.0 && !(bRock && bCave); Depth += Voxel)
		{
			const FIntVector Cell = Reader.CellOf(FVector(Top.X, Top.Y, ScanGround - Depth));
			if (!bRock && Depth >= 3000.0 && !IsAir(Reader.PositionOf(Cell)))
			{
				Rock = Cell;
				bRock = true;
			}
			if (!bCave && IsAir(Reader.PositionOf(Cell)))
			{
				Cave = Cell;
				bCave = true;
			}
		}
	}
	if (TestTrue(TEXT("a rock cell 30 m or more under the ground"), bRock))
	{
		TestFalse(TEXT("the rock cell is closed"), Reader.IsOpen(Rock));
	}
	if (!TestTrue(TEXT("a cave cell (the deep draft's caves)"), bCave))
	{
		return false;
	}
	TestTrue(TEXT("the cave cell is open"), Reader.IsOpen(Cave));
	AddInfo(FString::Printf(TEXT("the cave cell at %s, %.1f m under its ground; the floor at %.0f"), *Reader.PositionOf(Cave).ToString(),
		Reader.DepthOf(Cave), FloorZ));

	// Under the world's floor
	const FIntVector UnderFloor = CellAt(FloorZ - 2.0 * Voxel);
	TestFalse(TEXT("a cell under the world's floor is closed"), Reader.IsOpen(UnderFloor));

	// A floor over the cave cell closes it
	VoxelCaveRouteConsole::FReader Floored = MakeReader(*WorldMode, Config, Reader.PositionOf(Cave).Z + Voxel);
	TestFalse(TEXT("a reader whose floor lies over the cave cell closes it"), Floored.IsOpen(Cave));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
