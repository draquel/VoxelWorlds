// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "IVoxelWorldMode.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelData.h"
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
// - Streaming.CaveRoute.WetRule: the wet test per cell (FReader::IsWetCell) with the sea raised 5 m over the ground of a
//   column with a cave cell 40 m or more under it: the cave cell is open with dry=1 and not wet (the fill keeps caves
//   dry); a cell of the sea over the ground is wet and closed; a cell over the sea's level is dry. Then the water pull's
//   rule on hand-written chunks: dry air beside water across a chunk face is wet (the pull floods it), dry air beside
//   water in its own chunk is not; a flood a cap stops reads its air as dry, counted once.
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

	/**
	 * Gives a reader the world's chunks as the streaming's request makes them (the CPU generator, the water fill
	 * included), read at the call: a change to the world's water after this reaches the chunks generated after it.
	 * @param Reader The reader
	 * @param Config The world, alive while the reader is
	 * @param Generator An initialised CPU generator, alive while the reader is
	 */
	void SetWorldChunks(VoxelCaveRouteConsole::FReader& Reader, const UVoxelWorldConfiguration& Config, FVoxelCPUNoiseGenerator& Generator)
	{
		Reader.ChunkSize = Config.ChunkSize;
		Reader.GenerateChunk = [&Config, &Generator](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
		{
			return Generator.GenerateChunkCPU(VoxelGenerationTestRequests::MakeWorldRequest(Config, Chunk), OutVoxels);
		};
	}

	/**
	 * Gives a reader hand-written chunks of ChunkSize 4: solid everywhere but a row of air along X through Base, from
	 * Base.X + AirFrom to Base.X + AirTo, of which the voxels from Base.X + WetFrom to Base.X + WetTo hold the water flag.
	 * @param Reader The reader
	 * @param Base The row's voxel at X offset 0 (grid voxel indices from the reader's origin)
	 * @return Nothing; the generator is set on the reader
	 */
	void SetRowChunks(VoxelCaveRouteConsole::FReader& Reader, const FIntVector& Base, int32 AirFrom, int32 AirTo, int32 WetFrom, int32 WetTo)
	{
		Reader.ChunkSize = 4;
		Reader.GenerateChunk = [Base, AirFrom, AirTo, WetFrom, WetTo](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
		{
			OutVoxels.SetNum(64);
			for (int32 Index = 0; Index < 64; ++Index)
			{
				const FIntVector D = Chunk * 4 + FIntVector(Index % 4, (Index / 4) % 4, Index / 16) - Base;
				const bool bAir = D.Y == 0 && D.Z == 0 && D.X >= AirFrom && D.X <= AirTo;
				const bool bWet = bAir && D.X >= WetFrom && D.X <= WetTo;
				OutVoxels[Index] = bWet ? FVoxelData::Water() : bAir ? FVoxelData::Air() : FVoxelData::Solid(1);
			}
			return true;
		};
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteWetRuleTest, "VoxelWorlds.Streaming.CaveRoute.WetRule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteWetRuleTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteOpenRuleTests;
	using namespace VoxelGenerationTestRequests;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelWorldConfiguration& Config = *Held.Config;
	const TSharedRef<IVoxelWorldMode> WorldMode = FVoxelWorldModeFactory::Create(Config);
	const double Voxel = Config.VoxelSize;
	const double NoFloor = -TNumericLimits<double>::Max();

	// A cave cell 40 m to 150 m under a dry column of the world as it is, scanned along +X as OpenRule scans
	bool bCave = false;
	FIntVector Cave;
	{
		VoxelCaveRouteConsole::FReader Scan = MakeReader(*WorldMode, Config, NoFloor);
		for (int32 Step = 0; Step < 200 && !bCave; ++Step)
		{
			const FIntVector Column = Scan.CellOf(Config.WorldOrigin + FVector(Step * 600.0, 0.0, 0.0));
			if (Scan.ColumnOf(Column).bWet)
			{
				continue;
			}
			const double Ground = Scan.ColumnOf(Column).Ground;
			const FVector Top = Scan.PositionOf(Column);
			for (double Depth = 4000.0; Depth <= 15000.0 && !bCave; Depth += Voxel)
			{
				const FIntVector Cell = Scan.CellOf(FVector(Top.X, Top.Y, Ground - Depth));
				if (Scan.IsOpen(Cell))
				{
					Cave = Cell;
					bCave = true;
				}
			}
		}
	}
	if (!TestTrue(TEXT("a cave cell 40 m or more under a dry column (the deep draft's caves)"), bCave))
	{
		return false;
	}

	// The sea raised 5 m over that column's ground
	VoxelCaveRouteConsole::FReader Probe = MakeReader(*WorldMode, Config, NoFloor);
	const double Ground = Probe.ColumnOf(Cave).Ground;
	Config.bEnableWaterLevel = true;
	Config.WaterLevel = Ground + 500.0;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	ON_SCOPE_EXIT { Generator.Shutdown(); };
	VoxelCaveRouteConsole::FReader Reader = MakeReader(*WorldMode, Config, NoFloor);
	SetWorldChunks(Reader, Config, Generator);
	const FVector CaveAt = Reader.PositionOf(Cave);
	AddInfo(FString::Printf(TEXT("the cave cell at %s, %.1f m under its ground; the sea at %.0f"), *CaveAt.ToString(), Reader.DepthOf(Cave), Config.WaterLevel));
	TestTrue(TEXT("the cave's column is under the sea (the column's rule would close it)"), Reader.ColumnOf(Cave).bWet);
	TestTrue(TEXT("the cave cell lies under the sea's level"), CaveAt.Z < Config.WaterLevel);
	TestFalse(TEXT("the cave cell is not wet (the fill keeps caves dry)"), Reader.IsWetCell(CaveAt));
	TestTrue(TEXT("the cave cell is open with dry=1"), Reader.IsOpen(Cave));
	// The deep draft's caves under a sea are one large network: the pull's flood from the cave cell may stop at a cap, and
	// then the cell's dry is the fill's answer (the chunk's own flag), counted in WetUnresolved
	AddInfo(FString::Printf(TEXT("the cave's flood read %d chunks, %d floods stopped by a cap"), Reader.WetChunks.Num(), Reader.WetUnresolved));

	// The sea itself, 2.5 m over the ground, and the air 10 m over it
	const FVector SeaAt(CaveAt.X, CaveAt.Y, Ground + 250.0);
	TestTrue(TEXT("a cell of the sea over the ground is wet"), Reader.IsWetCell(SeaAt));
	TestFalse(TEXT("a cell of the sea over the ground is closed"), Reader.IsOpen(Reader.CellOf(SeaAt)));
	TestFalse(TEXT("a cell over the sea's level is dry"), Reader.IsWetCell(FVector(CaveAt.X, CaveAt.Y, Ground + 1000.0)));

	// The water pull on hand-written chunks of 4: a row of air through Base, its chunk starting at Base
	const FIntVector Base(FMath::FloorToInt32(Cave.X / 4.0) * 4, FMath::FloorToInt32(Cave.Y / 4.0) * 4, FMath::FloorToInt32(Cave.Z / 4.0) * 4);
	{
		VoxelCaveRouteConsole::FReader Across = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Across, Base, -2, 2, -2, -1);
		const FVector At = Across.Origin + FVector(Base) * Voxel;
		TestTrue(TEXT("the row's column is under the sea (non-vacuous)"), Across.ColumnOf(Across.CellOf(At)).bWet);
		TestTrue(TEXT("dry air beside water across a chunk face is wet (the pull)"), Across.IsWetCell(At));
		TestTrue(TEXT("the rest of its air is wet too"), Across.IsWetCell(At + FVector(2.0 * Voxel, 0.0, 0.0)));
	}
	{
		VoxelCaveRouteConsole::FReader Within = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Within, Base, 0, 3, 3, 3);
		const FVector At = Within.Origin + FVector(Base) * Voxel;
		TestTrue(TEXT("the water of the row is wet"), Within.IsWetCell(At + FVector(3.0 * Voxel, 0.0, 0.0)));
		TestFalse(TEXT("dry air beside water in its own chunk is dry"), Within.IsWetCell(At));
		TestEqual(TEXT("that flood ended within its caps"), Within.WetUnresolved, 0);
	}
	{
		// A row of dry air 6 chunks long with the chunk cap at 2: the flood stops, the air is read as dry and counted
		VoxelCaveRouteConsole::FReader Capped = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Capped, Base, 0, 23, 30, 30);
		Capped.WetMaxChunks = 2;
		const FVector At = Capped.Origin + FVector(Base) * Voxel;
		TestFalse(TEXT("air a capped flood holds is read as dry"), Capped.IsWetCell(At));
		TestEqual(TEXT("the capped flood is counted"), Capped.WetUnresolved, 1);
		TestFalse(TEXT("asked again, the answer is kept"), Capped.IsWetCell(At + FVector(Voxel, 0.0, 0.0)));
		TestEqual(TEXT("and not flooded again"), Capped.WetUnresolved, 1);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
