// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "IVoxelWorldMode.h"
#include "HAL/PlatformTime.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelChunkManager.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelWaterPropagation.h"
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
//   water in its own chunk is not; a flood a cap stops leaves its air not shown (Unresolved), counted once. The cave
//   cell's flood is held to the 27 chunks about it, so its dry is the pull's answer; with the chunks unbounded and the cap
//   at 8 it is Unresolved and closed with dry=1. Logs the cost of a flood from the cave cell under the land at the caps.
// - Streaming.CaveRoute.WetRuleStreamed: the small plane's sea over caves streamed and settled (the game's pulls run): every
//   air voxel of every loaded chunk, the reader's answer from fresh chunks of the loaded set against the resident water
//   flag: none differs, none is not shown, and more than 1,000 of them are voxels the pull flooded.
// - Streaming.CaveRoute.WetRule.UnresolvedOpen: the three wet rules (the route's dry=0|1|2) on WetRule's cave cell under
//   the raised sea. With the flood's chunk cap at 1 its water is not shown: closed under Closed, open under Open and
//   under Ignore; asked twice, and a third time with the answers' cache cleared (so the rule runs again), counted once in
//   UnresolvedCells under Closed and Open, never under Ignore. With every chunk it reads all water the cell is shown wet:
//   closed under Closed and Open, open under Ignore (its air is the reader's), and counted under none.
// - Streaming.CaveRoute.UnresolvedList: the route's dry= read (ParseWetRule) takes only the exact texts 0, 1 and 2 and
//   refuses fractions, signs, spaces, leading zeros, other numbers and the empty text; SortedCells orders a set X, then
//   Y, then Z ascending, keeps it whole at or under its cap (not truncated) and cuts it to the first cells of that order
//   over it (truncated); an empty set gives an empty list.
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
		Reader.WetRule = VoxelCaveRouteConsole::EWetRule::Closed;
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
	 * Holds a reader's chunks to a set: a chunk outside it does not generate (as a chunk the streaming has not loaded).
	 * @param Reader The reader, its GenerateChunk set
	 * @param Allowed The chunks it may generate
	 */
	void RestrictChunks(VoxelCaveRouteConsole::FReader& Reader, TSet<FIntVector> Allowed)
	{
		Reader.GenerateChunk = [Inner = MoveTemp(Reader.GenerateChunk), Allowed = MoveTemp(Allowed)](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
		{
			return Allowed.Contains(Chunk) && Inner(Chunk, OutVoxels);
		};
	}

	/** Tick until streaming and the water's propagation have been idle for 90 ticks and the second pulls drained (the water pull-order tests' settle). */
	bool SettleAll(VoxelTesting::FTestChunkWorld& W)
	{
		if (!W.Settle())
		{
			return false;
		}
		const UVoxelWaterPropagation* Water = W.Manager->GetWaterPropagation();
		int32 Idle = 0;
		for (int32 Tick = 0; Tick < 3000 && Idle < 90; ++Tick)
		{
			W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
			const bool bIdle = W.IsIdle() && W.Manager->GetWaterRepullStats().Pending == 0 && (!Water || !Water->HasPendingWork());
			Idle = bIdle ? Idle + 1 : 0;
			FPlatformProcess::Sleep(0.001f);
		}
		return Idle >= 90;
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

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	ON_SCOPE_EXIT { Generator.Shutdown(); };

	// The cost of asking under the world's own sea (its level over the cave): the cell lies under the water, so the pull's
	// flood runs from it at the default caps through the deep draft's network under the land
	{
		VoxelCaveRouteConsole::FReader Land = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Land, Config, Generator);
		const double T0 = FPlatformTime::Seconds();
		const VoxelCaveRouteConsole::EWet Answer = Land.WetOf(Land.PositionOf(Cave));
		AddInfo(FString::Printf(TEXT("under the land, the sea at %.0f: the cave cell's answer %d (0 dry, 1 wet, 2 not shown) in %.1f s, %d chunks generated, %d floods capped"),
			Config.WaterLevel, static_cast<int32>(Answer), FPlatformTime::Seconds() - T0, Land.WetChunks.Num(), Land.WetUnresolvedFloods));
	}

	// The sea raised 5 m over that column's ground
	VoxelCaveRouteConsole::FReader Probe = MakeReader(*WorldMode, Config, NoFloor);
	const double Ground = Probe.ColumnOf(Cave).Ground;
	Config.bEnableWaterLevel = true;
	Config.WaterLevel = Ground + 500.0;
	const FVector CaveAt = Probe.PositionOf(Cave);
	AddInfo(FString::Printf(TEXT("the cave cell at %s, %.1f m under its ground; the sea raised to %.0f"), *CaveAt.ToString(), Probe.DepthOf(Cave), Config.WaterLevel));

	// The cave under the sea, its flood held to the 27 chunks about the cave's (as a streamed region holds a bounded set):
	// the flood ends inside them, so its answer is the pull's own
	{
		VoxelCaveRouteConsole::FReader Reader = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Reader, Config, Generator);
		const FIntVector Home = Reader.ChunkOfVoxel(Reader.VoxelOf(CaveAt));
		TSet<FIntVector> Region;
		for (int32 Z = -1; Z <= 1; ++Z)
		{
			for (int32 Y = -1; Y <= 1; ++Y)
			{
				for (int32 X = -1; X <= 1; ++X)
				{
					Region.Add(Home + FIntVector(X, Y, Z));
				}
			}
		}
		RestrictChunks(Reader, MoveTemp(Region));
		TestTrue(TEXT("the cave's column is under the sea (the column's rule would close it)"), Reader.ColumnOf(Cave).bWet);
		TestTrue(TEXT("the cave cell lies under the sea's level"), CaveAt.Z < Config.WaterLevel);
		TestEqual(TEXT("the cave cell is dry by the pull's rule (the fill keeps caves dry; no water across a face reaches it)"),
			static_cast<int32>(Reader.WetOf(CaveAt)), static_cast<int32>(VoxelCaveRouteConsole::EWet::Dry));
		TestEqual(TEXT("that flood ended inside its region, not at a cap"), Reader.WetUnresolvedFloods, 0);
		TestTrue(TEXT("the cave cell is open with dry=1"), Reader.IsOpen(Cave));
		int32 Generated = 0;
		for (const TPair<FIntVector, TUniquePtr<VoxelCaveRouteConsole::FReader::FWetChunk>>& Pair : Reader.WetChunks)
		{
			Generated += Pair.Value->Voxels.Num() > 0 ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("the cave's flood reached %d chunks, %d of them in its region and generated"), Reader.WetChunks.Num(), Generated));
	}

	// The same cave with the chunks unbounded and the cap at 8 chunks: the flood stops, the cell is not shown, and dry=1 closes it
	{
		VoxelCaveRouteConsole::FReader Capped = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Capped, Config, Generator);
		Capped.WetMaxChunks = 8;
		TestEqual(TEXT("past the cap the cave cell is not shown"), static_cast<int32>(Capped.WetOf(CaveAt)),
			static_cast<int32>(VoxelCaveRouteConsole::EWet::Unresolved));
		TestEqual(TEXT("one flood capped"), Capped.WetUnresolvedFloods, 1);
		TestEqual(TEXT("one cell asked not shown"), Capped.WetUnresolvedVoxels.Num(), 1);
		TestFalse(TEXT("the cell not shown is closed with dry=1"), Capped.IsOpen(Cave));
		VoxelCaveRouteConsole::FReader Wet = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Wet, Config, Generator);
		Wet.WetMaxChunks = 8;
		Wet.WetRule = VoxelCaveRouteConsole::EWetRule::Ignore;
		TestTrue(TEXT("and open with dry=0"), Wet.IsOpen(Cave));
	}

	// The sea itself, 2.5 m over the ground, and the air 10 m over it
	{
		VoxelCaveRouteConsole::FReader Reader = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Reader, Config, Generator);
		const FVector SeaAt(CaveAt.X, CaveAt.Y, Ground + 250.0);
		TestTrue(TEXT("a cell of the sea over the ground is wet"), Reader.IsWetCell(SeaAt));
		TestFalse(TEXT("a cell of the sea over the ground is closed"), Reader.IsOpen(Reader.CellOf(SeaAt)));
		TestEqual(TEXT("a cell over the sea's level is dry"), static_cast<int32>(Reader.WetOf(FVector(CaveAt.X, CaveAt.Y, Ground + 1000.0))),
			static_cast<int32>(VoxelCaveRouteConsole::EWet::Dry));
	}

	// The water pull on hand-written chunks of 4: a row of air through Base, its chunk starting at Base
	const FIntVector Base(FMath::FloorToInt32(Cave.X / 4.0) * 4, FMath::FloorToInt32(Cave.Y / 4.0) * 4, FMath::FloorToInt32(Cave.Z / 4.0) * 4);
	{
		VoxelCaveRouteConsole::FReader Across = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Across, Base, -2, 2, -2, -1);
		const FVector At = Across.Origin + FVector(Base) * Voxel;
		TestTrue(TEXT("the row lies under the sea (non-vacuous)"), At.Z + 4.0 * Voxel < Config.WaterLevel);
		TestTrue(TEXT("dry air beside water across a chunk face is wet (the pull)"), Across.IsWetCell(At));
		TestTrue(TEXT("the rest of its air is wet too"), Across.IsWetCell(At + FVector(2.0 * Voxel, 0.0, 0.0)));
	}
	{
		VoxelCaveRouteConsole::FReader Within = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Within, Base, 0, 3, 3, 3);
		const FVector At = Within.Origin + FVector(Base) * Voxel;
		TestTrue(TEXT("the water of the row is wet"), Within.IsWetCell(At + FVector(3.0 * Voxel, 0.0, 0.0)));
		TestEqual(TEXT("dry air beside water in its own chunk is dry"), static_cast<int32>(Within.WetOf(At)), static_cast<int32>(VoxelCaveRouteConsole::EWet::Dry));
		TestEqual(TEXT("that flood ended within its caps"), Within.WetUnresolvedFloods, 0);
	}
	{
		// A row of dry air 6 chunks long with the chunk cap at 2: the flood stops, its air is not shown, counted once
		VoxelCaveRouteConsole::FReader Capped = MakeReader(*WorldMode, Config, NoFloor);
		SetRowChunks(Capped, Base, 0, 23, 30, 30);
		Capped.WetMaxChunks = 2;
		const FVector At = Capped.Origin + FVector(Base) * Voxel;
		TestEqual(TEXT("air a capped flood holds is not shown"), static_cast<int32>(Capped.WetOf(At)), static_cast<int32>(VoxelCaveRouteConsole::EWet::Unresolved));
		TestEqual(TEXT("the capped flood is counted"), Capped.WetUnresolvedFloods, 1);
		TestEqual(TEXT("asked again, the answer is kept"), static_cast<int32>(Capped.WetOf(At + FVector(Voxel, 0.0, 0.0))),
			static_cast<int32>(VoxelCaveRouteConsole::EWet::Unresolved));
		TestEqual(TEXT("and not flooded again"), Capped.WetUnresolvedFloods, 1);
		TestEqual(TEXT("two cells asked not shown"), Capped.WetUnresolvedVoxels.Num(), 2);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteWetRuleStreamedTest, "VoxelWorlds.Streaming.CaveRoute.WetRuleStreamed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteWetRuleStreamedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteOpenRuleTests;
	// The small plane's sea over caves as the water pull-order tests stream it (the default cave layers, no depth kept under
	// the water: generation leaves the caves dry and the pulls flood those a neighbour's water touches across a face)
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Caves->AddToRoot();
	ON_SCOPE_EXIT { Caves->RemoveFromRoot(); };
	Caves->bEnableCaves = true;
	Caves->UnderwaterMinDepth = 0.0f;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("CaveRouteWetRule"));
	W.ConfigureSmallPlane();
	W.Config->bEnableWaterLevel = true;
	W.Config->WaterLevel = 2900.0f;
	W.Config->bEnableCaves = true;
	W.Config->CaveConfiguration = Caves;
	W.StartManager();
	W.SetViewer(FVector(0.0, 0.0, -1200.0));
	if (!TestTrue(TEXT("the pipeline settled"), SettleAll(W)))
	{
		W.Stop();
		return false;
	}
	const UVoxelWorldConfiguration& Config = *W.Config;
	const int32 CS = Config.ChunkSize;
	TArray<FIntVector> Loaded;
	W.Manager->GetLoadedChunks(Loaded);
	TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>> Resident;
	for (const FIntVector& Coord : Loaded)
	{
		if (TSharedPtr<const TArray<FVoxelData>> Snapshot = W.Manager->GetVoxelSnapshot(Coord))
		{
			Resident.Add(Coord, Snapshot);
		}
	}

	// The reader as the console fills it, its chunks generated fresh from the streaming's requests (no pull in them), and
	// only the loaded ones: water comes from no chunk the streaming has not loaded, in the game as here
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	ON_SCOPE_EXIT { Generator.Shutdown(); };
	VoxelCaveRouteConsole::FReader Reader(*W.Manager->GetWorldMode());
	Reader.Noise = Config.GetNoiseParams();
	Reader.VoxelSize = Config.VoxelSize;
	Reader.bEnableBiomes = Config.bEnableBiomes;
	Reader.Caves = Config.CaveConfiguration.Get();
	Reader.Water = W.Manager->GetWaterLevels();
	Reader.Origin = Config.WorldOrigin;
	Reader.Grid = Config.VoxelSize;
	Reader.ChunkSize = CS;
	Reader.WetMaxChunks = Resident.Num() * 7 + 1;
	Reader.WetMaxVoxels = MAX_int32;
	UVoxelChunkManager* Manager = W.Manager;
	Reader.GenerateChunk = [Manager, &Resident, &Generator](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
	{
		if (!Resident.Contains(Chunk))
		{
			return false;
		}
		FVoxelNoiseGenerationRequest Request;
		Manager->GetGenerationRequestForChunk(Chunk, Request);
		return Generator.GenerateChunkCPU(Request, OutVoxels);
	};

	// Every air voxel of every loaded chunk: the reader's answer against the chunk's resident water flag
	int64 Asked = 0, Agree = 0, WetGameDryReader = 0, DryGameWetReader = 0, Unresolved = 0, Pulled = 0;
	TArray<FString> Lines;
	for (const TPair<FIntVector, TSharedPtr<const TArray<FVoxelData>>>& Pair : Resident)
	{
		const TArray<FVoxelData>& Voxels = *Pair.Value;
		for (int32 Index = 0; Index < Voxels.Num(); ++Index)
		{
			if (Voxels[Index].IsSolid())
			{
				continue;
			}
			const FIntVector Global = Pair.Key * CS + FIntVector(Index % CS, (Index / CS) % CS, Index / (CS * CS));
			const FVector At = Config.WorldOrigin + FVector(Global) * Config.VoxelSize;
			const VoxelCaveRouteConsole::EWet Answer = Reader.WetOf(At);
			const bool bGame = Voxels[Index].HasWaterFlag();
			++Asked;
			if (Answer == VoxelCaveRouteConsole::EWet::Unresolved)
			{
				++Unresolved;
				continue;
			}
			const bool bReader = Answer == VoxelCaveRouteConsole::EWet::Wet;
			if (bReader == bGame)
			{
				++Agree;
				if (bGame)
				{
					// Wet in the game and dry as generated: the pull flooded it, and the reader's flood found it
					const TUniquePtr<VoxelCaveRouteConsole::FReader::FWetChunk>* Held = Reader.WetChunks.Find(Pair.Key);
					const VoxelCaveRouteConsole::FReader::FWetChunk* Fresh = Held ? Held->Get() : nullptr;
					Pulled += (Fresh && Fresh->Voxels.IsValidIndex(Index) && !Fresh->Voxels[Index].HasWaterFlag()) ? 1 : 0;
				}
				continue;
			}
			(bGame ? WetGameDryReader : DryGameWetReader)++;
			if (Lines.Num() < 10)
			{
				Lines.Add(FString::Printf(TEXT("voxel %s (chunk %s): the game %d, the reader %d"), *Global.ToString(), *Pair.Key.ToString(), bGame ? 1 : 0, bReader ? 1 : 0));
			}
		}
	}
	for (const FString& Line : Lines)
	{
		AddInfo(Line);
	}
	AddInfo(FString::Printf(TEXT("%d chunks loaded, %lld air voxels asked: %lld agree (%lld of them flooded by the pull), %lld wet in the game and dry in the reader, %lld the reverse, %lld not shown; %d floods"),
		Resident.Num(), Asked, Agree, Pulled, WetGameDryReader, DryGameWetReader, Unresolved, Reader.WetUnresolvedFloods));
	TestTrue(TEXT("voxels the pull flooded were compared (non-vacuous)"), Pulled > 1000);
	TestEqual(TEXT("no voxel wet in the game reads dry"), WetGameDryReader, static_cast<int64>(0));
	TestEqual(TEXT("no voxel dry in the game reads wet"), DryGameWetReader, static_cast<int64>(0));
	TestEqual(TEXT("every voxel's water is shown (the caps are past the loaded chunks)"), Unresolved, static_cast<int64>(0));
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteUnresolvedOpenTest, "VoxelWorlds.Streaming.CaveRoute.WetRule.UnresolvedOpen",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteUnresolvedOpenTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteOpenRuleTests;
	using namespace VoxelGenerationTestRequests;
	using VoxelCaveRouteConsole::EWet;
	using VoxelCaveRouteConsole::EWetRule;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelWorldConfiguration& Config = *Held.Config;
	const TSharedRef<IVoxelWorldMode> WorldMode = FVoxelWorldModeFactory::Create(Config);
	const double Voxel = Config.VoxelSize;
	const double NoFloor = -TNumericLimits<double>::Max();

	// WetRule's cave cell: 40 m to 150 m under a dry column of the world as it is, scanned along +X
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

	// The sea raised 5 m over that column's ground: the cave cell lies under the water, so its flood runs
	{
		VoxelCaveRouteConsole::FReader Probe = MakeReader(*WorldMode, Config, NoFloor);
		Config.bEnableWaterLevel = true;
		Config.WaterLevel = Probe.ColumnOf(Cave).Ground + 500.0;
	}
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	ON_SCOPE_EXIT { Generator.Shutdown(); };
	auto Make = [&](EWetRule Rule)
	{
		VoxelCaveRouteConsole::FReader Reader = MakeReader(*WorldMode, Config, NoFloor);
		SetWorldChunks(Reader, Config, Generator);
		Reader.WetMaxChunks = 1;
		Reader.WetRule = Rule;
		return Reader;
	};
	const TCHAR* const Names[] = { TEXT("ignore"), TEXT("closed"), TEXT("open") };

	// The flood capped at one chunk: the cell's water is not shown
	for (const EWetRule Rule : { EWetRule::Ignore, EWetRule::Closed, EWetRule::Open })
	{
		VoxelCaveRouteConsole::FReader Reader = Make(Rule);
		const TCHAR* Name = Names[static_cast<int32>(Rule)];
		const bool bOpen = Reader.IsOpen(Cave);
		const bool bAgain = Reader.IsOpen(Cave);
		// The answers' cache cleared: the cell is asked through the rule again and must still be counted once
		Reader.Open.Reset();
		const bool bFresh = Reader.IsOpen(Cave);
		TestEqual(FString::Printf(TEXT("%s: asked again with the cache cleared, the same answer"), Name), bFresh, bOpen);
		TestEqual(FString::Printf(TEXT("%s: the capped cell's water is not shown (non-vacuous)"), Name), static_cast<int32>(Reader.WetOf(Reader.PositionOf(Cave))),
			static_cast<int32>(EWet::Unresolved));
		TestEqual(FString::Printf(TEXT("%s: the capped cell is open but under the closed rule"), Name), bOpen, Rule != EWetRule::Closed);
		TestEqual(FString::Printf(TEXT("%s: asked again, the same answer"), Name), bAgain, bOpen);
		TestEqual(FString::Printf(TEXT("%s: the capped cell counted once where the rule reads the water"), Name), Reader.UnresolvedCells.Num(),
			Rule == EWetRule::Ignore ? 0 : 1);
		TestTrue(FString::Printf(TEXT("%s: the counted cell is the cave cell"), Name), Rule == EWetRule::Ignore || Reader.UnresolvedCells.Contains(Cave));
	}

	// Every chunk all water: the cell is shown wet
	for (const EWetRule Rule : { EWetRule::Ignore, EWetRule::Closed, EWetRule::Open })
	{
		VoxelCaveRouteConsole::FReader Reader = Make(Rule);
		Reader.GenerateChunk = [Size = Reader.ChunkSize](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
		{
			OutVoxels.Init(FVoxelData::Water(), Size * Size * Size);
			return true;
		};
		const TCHAR* Name = Names[static_cast<int32>(Rule)];
		TestEqual(FString::Printf(TEXT("%s: the cell is shown wet (non-vacuous)"), Name), static_cast<int32>(Reader.WetOf(Reader.PositionOf(Cave))),
			static_cast<int32>(EWet::Wet));
		TestEqual(FString::Printf(TEXT("%s: the wet cell is closed but where the water is not read"), Name), Reader.IsOpen(Cave), Rule == EWetRule::Ignore);
		TestEqual(FString::Printf(TEXT("%s: a wet cell is not counted"), Name), Reader.UnresolvedCells.Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteUnresolvedListTest, "VoxelWorlds.Streaming.CaveRoute.UnresolvedList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteUnresolvedListTest::RunTest(const FString& Parameters)
{
	using VoxelCaveRouteConsole::EWetRule;
	// dry=: the exact texts alone
	const TPair<const TCHAR*, EWetRule> Taken[] = { { TEXT("0"), EWetRule::Ignore }, { TEXT("1"), EWetRule::Closed }, { TEXT("2"), EWetRule::Open } };
	for (const TPair<const TCHAR*, EWetRule>& Case : Taken)
	{
		EWetRule Rule = EWetRule::Closed;
		const bool bRead = VoxelCaveRouteConsole::ParseWetRule(Case.Key, Rule);
		TestTrue(FString::Printf(TEXT("dry=%s is read"), Case.Key), bRead);
		TestEqual(FString::Printf(TEXT("dry=%s is its rule"), Case.Key), static_cast<int32>(Rule), static_cast<int32>(Case.Value));
	}
	for (const TCHAR* Text : { TEXT("1.5"), TEXT("2.9"), TEXT("0.0"), TEXT("3"), TEXT("-1"), TEXT("+1"), TEXT("01"), TEXT(" 1"), TEXT("1 "), TEXT(""), TEXT("true"), TEXT("2e0") })
	{
		EWetRule Rule = EWetRule::Ignore;
		TestFalse(FString::Printf(TEXT("dry=%s is refused"), Text), VoxelCaveRouteConsole::ParseWetRule(Text, Rule));
	}

	// The list: X, then Y, then Z ascending; whole at or under the cap; cut over it
	TSet<FIntVector> Cells;
	Cells.Add(FIntVector(2, 0, 0));
	Cells.Add(FIntVector(-1, 5, 3));
	Cells.Add(FIntVector(-1, 5, -2));
	Cells.Add(FIntVector(-1, -4, 9));
	Cells.Add(FIntVector(0, 0, 0));
	const TArray<FIntVector> Ordered = { FIntVector(-1, -4, 9), FIntVector(-1, 5, -2), FIntVector(-1, 5, 3), FIntVector(0, 0, 0), FIntVector(2, 0, 0) };
	bool bTruncated = true;
	TestTrue(TEXT("the whole set sorted"), VoxelCaveRouteConsole::SortedCells(Cells, 5, bTruncated) == Ordered);
	TestFalse(TEXT("at the cap it is not truncated"), bTruncated);
	TestTrue(TEXT("under the cap, whole"), VoxelCaveRouteConsole::SortedCells(Cells, 4000, bTruncated) == Ordered && !bTruncated);
	const TArray<FIntVector> Cut = VoxelCaveRouteConsole::SortedCells(Cells, 3, bTruncated);
	TestTrue(TEXT("over the cap, the first three of the order"), Cut == TArray<FIntVector>({ Ordered[0], Ordered[1], Ordered[2] }));
	TestTrue(TEXT("over the cap it is truncated"), bTruncated);
	TestTrue(TEXT("an empty set gives an empty list, not truncated"), VoxelCaveRouteConsole::SortedCells(TSet<FIntVector>(), 3, bTruncated).Num() == 0 && !bTruncated);
	TestEqual(TEXT("the file's cap"), VoxelCaveRouteConsole::MaxListedUnresolvedCells, 4000);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
