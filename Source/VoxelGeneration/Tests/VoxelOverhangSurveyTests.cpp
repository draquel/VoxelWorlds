// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveRoute.h"
#include "VoxelOverhangSurvey.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The cliff and overhang survey (FVoxelOverhangSurvey, the core of voxel.World.Relief.Overhangs), each test on a field
// written here, with the default parameters (a lattice of 300 uu, a cliff 3000 uu over a foot within 2000 uu, the walk's
// grid 25 uu, a roof within 1500 uu over the capsule's top, every column within 200 uu of the goal under it).
//
// - Overhangs.Cliffs: a step of 3100 uu is one cliff, its drop 3100, its foot on the low side, its columns those of the
//   high side within 2000 uu of the low, its pair the lowest index's (the top at X 10, Y 0) and its nearest foot (X 9);
//   equal drops ordered by the foot's X, then its Y; a step of 2900 none; 3100 falling evenly over 2500 uu none; two steps 6000 uu
//   apart two cliffs, the greater drop first; the step with no foot on its low side none.
// - Overhangs.WalkUnder: a flat floor and a wall with a ledge whose underside is 300 uu over the floor, 600 uu deep: a walk
//   from open ground ends 200 uu or more in under the ledge, its first cell under the sky, its falls 4 cells or fewer.
//   Not found: the underside at 150 uu (the capsule does not fit), the ledge 100 uu deep, a hollow sealed in rock, the
//   floor under the ledge 300 uu under the start with no ramp, a band of water closed by the test's own open rule (the
//   console passes water apart, as IsWet) between the start and the ledge. No start: every cell within the snap under the ledge.
//   MaxNodes 10: capped.
//   With water given as water (FindWalkUnder's IsWet: neither open nor a floor): a pit at floor level full of water
//   between the start and the ledge, 11 cells wide: no walk, wet cells refused; the same with no water: found.
// - Overhangs.Heightfield: an open rule made from a height function with a 3100 uu wall (no open cell under a closed
//   one): one cliff on its lattice, and no walk under from its foot.
// - Overhangs.Starts: a cliff along Y over 20700 uu is one cliff with a start in each 6000 uu tile it crosses (4), each
//   start's top and foot inside its tile and its top the tile's greatest drop, the starts by drop, then the foot's X and
//   Y; the same starts in the world from a lattice begun 2100 uu lower in Y; two tiles whose tops share one foot: one
//   start; a start tile of 0: one start, the cliff's.
// - Overhangs.Ledge: the ledge's roof behind a chasm 20 cells deep (X 8 to 30) crossed only by a ledge along X: 3 cells
//   wide, the reference rules find the walk and the hold rule set (bHold, D254) none, the edge rule keeping every ledge
//   cell from being stood on; 7 cells wide, the hold rule set finds it, its path checked clean (CheckPath). The hold rule
//   set's stencil is CapsuleCellsTouched with the step height of 50 uu, the reference rules' CapsuleCells (G456).
// ---------------------------------------------------------------------------

namespace VoxelOverhangSurveyTests
{
	/** The walk tests' box about the start, cells */
	const FIntVector BoxMin(-20, -40, -20);
	const FIntVector BoxMax(70, 40, 60);
	/** Cells over the start's capsule that must be open */
	constexpr int32 SkyCells = 80;
	/** The walk's node cap */
	constexpr int32 MaxNodes = 8000000;

	/**
	 * A floor (closed at Z -1 and under), a wall closed from X = WallX on, and a ledge closed from X = WallX - Depth on at
	 * Z = Under and over: a rock face whose overhang's underside lies Under cells over the floor's feet cells.
	 */
	struct FLedge
	{
		int32 WallX = 40;
		int32 Depth = 24;
		int32 Under = 12;
		/** X from which the floor lies Drop cells lower (0: one floor) */
		int32 DropFromX = 0;
		int32 Drop = 0;

		bool IsOpen(const FIntVector& C) const
		{
			const int32 FloorTop = Drop > 0 && C.X >= DropFromX ? -1 - Drop : -1;
			if (C.Z <= FloorTop || C.X >= WallX)
			{
				return false;
			}
			const int32 Underside = (Drop > 0 && C.X >= DropFromX ? -Drop : 0) + Under;
			return !(C.X >= WallX - Depth && C.Z >= Underside);
		}
	};

	/**
	 * The ledge's roof (WallX 60: the overhang from X 36 on) behind a chasm across the box from X FromX to ToX, its floor's
	 * top Drop cells under the start's floor, crossed only by a ledge at the start's floor along X, HalfWidth cells each
	 * side of Y 0
	 */
	struct FChasm
	{
		FLedge Roof;
		int32 FromX = 8;
		int32 ToX = 30;
		int32 HalfWidth = 1;
		int32 Drop = 20;

		FChasm()
		{
			Roof.WallX = 60;
		}

		bool IsOpen(const FIntVector& C) const
		{
			if (C.X >= FromX && C.X <= ToX && FMath::Abs(C.Y) > HalfWidth)
			{
				return C.Z > -1 - Drop;
			}
			return Roof.IsOpen(C);
		}
	};

	/** @return The walk under a ledge from the start (0,0,0), with the defaults */
	FVoxelCaveRouteResult WalkUnder(const FLedge& Ledge, int32 Nodes = MaxNodes)
	{
		const FVoxelOverhangParams Params;
		return FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, Nodes,
			[&Ledge](const FIntVector& C) { return Ledge.IsOpen(C); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOverhangCliffsTest, "VoxelWorlds.Generation.Overhangs.Cliffs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelOverhangCliffsTest::RunTest(const FString& Parameters)
{
	const FVoxelOverhangParams Params;
	auto AnyFoot = [](const FIntPoint&) { return true; };

	// A step of 3100 uu at X = 10: the high columns within 2000 uu (6 lattice cells) of the low side, X 10 to 15
	{
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 3100.0f : 0.0f; };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 12), Top, AnyFoot);
		if (TestEqual(TEXT("a step of 3100 uu: one cliff"), Cliffs.Num(), 1))
		{
			const FVoxelCliff& Cliff = Cliffs[0];
			TestEqual(TEXT("its drop is 3100"), Cliff.Drop(), 3100.0f);
			TestTrue(TEXT("its foot on the low side"), Cliff.Low.X < 10 && Cliff.LowZ == 0.0f);
			TestTrue(TEXT("its top on the high side"), Cliff.High.X >= 10 && Cliff.HighZ == 3100.0f);
			TestEqual(TEXT("its columns from X 10"), Cliff.Min.X, 10);
			TestEqual(TEXT("its columns to X 15 (2000 uu from X 9)"), Cliff.Max.X, 15);
			TestEqual(TEXT("its columns over the whole lattice in Y"), Cliff.Min.Y == 0 && Cliff.Max.Y == 11, true);
			TestEqual(TEXT("6 x 12 columns"), Cliff.Columns, 72);
			TestEqual(TEXT("equal drops: the top of the lowest index"), Cliff.High, FIntPoint(10, 0));
			TestEqual(TEXT("equal drops: the nearest foot"), Cliff.Low, FIntPoint(9, 0));
		}
	}

	// Two cliffs of equal drop, apart in Y: the one met second (its step at X 10, rows 10 to 14, its foot the column under its
	// top in Y, X 10) has the lesser foot X than the first's (its step at X 20, its foot X 19)
	{
		auto Top = [](const FIntPoint& C)
		{
			const bool bFirst = C.Y <= 4 && C.X >= 20;
			const bool bSecond = C.Y >= 10 && C.Y <= 14 && C.X >= 10;
			return bFirst || bSecond ? 3100.0f : 0.0f;
		};
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(30, 15), Top, AnyFoot);
		if (TestEqual(TEXT("equal drops apart: two cliffs"), Cliffs.Num(), 2))
		{
			TestEqual(TEXT("equal drops: the lesser foot X first"), Cliffs[0].Low, FIntPoint(10, 9));
			TestEqual(TEXT("equal drops: the greater foot X second"), Cliffs[1].Low, FIntPoint(19, 0));
		}
	}

	// Two cliffs of equal drop and equal foot X (rows 5 to 9 at 1000 uu, no foot for the second's top): the lesser foot Y first
	{
		auto Top = [](const FIntPoint& C)
		{
			if (C.Y >= 5 && C.Y <= 9)
			{
				return 1000.0f;
			}
			return C.Y <= 14 && C.X >= 10 ? 3100.0f : 0.0f;
		};
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 15), Top, AnyFoot);
		if (TestEqual(TEXT("equal drops, equal foot X: two cliffs"), Cliffs.Num(), 2))
		{
			TestEqual(TEXT("equal foot X: the lesser foot Y first"), Cliffs[0].Low, FIntPoint(9, 0));
			TestEqual(TEXT("equal foot X: the greater foot Y second"), Cliffs[1].Low, FIntPoint(9, 10));
		}
	}

	// A step of 2900 uu: under the height
	{
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 2900.0f : 0.0f; };
		TestEqual(TEXT("a step of 2900 uu: none"), FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 12), Top, AnyFoot).Num(), 0);
	}

	// 3100 uu falling evenly over 2500 uu: within 2000 uu at most 2480
	{
		auto Top = [](const FIntPoint& C) { return 3100.0f * FMath::Clamp((C.X * 300.0f - 3000.0f) / 2500.0f, 0.0f, 1.0f); };
		TestEqual(TEXT("3100 uu over 2500 uu: none"), FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(30, 12), Top, AnyFoot).Num(), 0);
	}

	// Two steps 6000 uu (20 cells) apart: 3100 at X = 10, 3500 more at X = 30
	{
		auto Top = [](const FIntPoint& C) { return C.X < 10 ? 0.0f : C.X < 30 ? 3100.0f : 6600.0f; };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(40, 12), Top, AnyFoot);
		if (TestEqual(TEXT("two steps: two cliffs"), Cliffs.Num(), 2))
		{
			TestEqual(TEXT("the greater drop first"), Cliffs[0].Drop(), 3500.0f);
			TestTrue(TEXT("the first is the second step's"), Cliffs[0].High.X >= 30 && Cliffs[0].Low.X < 30 && Cliffs[0].Low.X >= 10);
			TestEqual(TEXT("then the lesser"), Cliffs[1].Drop(), 3100.0f);
			TestTrue(TEXT("the second is the first step's"), Cliffs[1].High.X >= 10 && Cliffs[1].High.X < 30 && Cliffs[1].Low.X < 10);
		}
	}

	// The step with no foot on its low side (water stands there)
	{
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 3100.0f : 0.0f; };
		auto Dry = [](const FIntPoint& C) { return C.X >= 10; };
		TestEqual(TEXT("no foot on the low side: none"), FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 12), Top, Dry).Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOverhangWalkUnderTest, "VoxelWorlds.Generation.Overhangs.WalkUnder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelOverhangWalkUnderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelOverhangSurveyTests;
	const FVoxelOverhangParams Params;

	// The ledge: underside 300 uu over the floor (Z 12), 600 uu deep (X 16 to 39), the wall from X 40
	{
		const FLedge Ledge;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge);
		TestTrue(TEXT("the ledge: a start"), Result.bStartFound);
		if (TestTrue(TEXT("the ledge: found"), Result.bGoalReached && Result.Path.Num() > 0))
		{
			const int32 EdgeX = Ledge.WallX - Ledge.Depth;
			TestTrue(FString::Printf(TEXT("the goal (X %d) 200 uu or more in from the ledge's edge (X %d)"), Result.Deepest.X, EdgeX),
				(Result.Deepest.X - EdgeX) * Params.Grid >= 200.0);
			TestEqual(TEXT("the path ends at the goal"), Result.Path.Last(), Result.Deepest);
			TestTrue(TEXT("the goal is under the roof"), FVoxelOverhangSurvey::IsUnderRoof(Params, Result.Deepest,
				[&Ledge](const FIntVector& C) { return Ledge.IsOpen(C); }));
			TestTrue(TEXT("the path's first cell is under the sky"), FVoxelOverhangSurvey::IsUnderSky(Params, Result.Path[0], SkyCells,
				[&Ledge](const FIntVector& C) { return Ledge.IsOpen(C); }));
			TestTrue(FString::Printf(TEXT("the longest fall (%d cells) is 4 or fewer"), Result.LongestFallCells), Result.LongestFallCells <= 4);
		}
		TestFalse(TEXT("the ledge: not capped"), Result.bCapped);
	}

	// The underside at 150 uu (Z 6): the capsule (cells Z 0 to 6) does not fit under it
	{
		FLedge Ledge;
		Ledge.Under = 6;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge);
		TestTrue(TEXT("the underside at 150 uu: a start"), Result.bStartFound);
		TestFalse(TEXT("the underside at 150 uu: not found"), Result.bGoalReached);
		TestFalse(TEXT("the underside at 150 uu: not capped"), Result.bCapped);
	}

	// The ledge 100 uu deep (X 36 to 39): no cell has every column within 200 uu under it
	{
		FLedge Ledge;
		Ledge.Depth = 4;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge);
		TestFalse(TEXT("the ledge 100 uu deep: not found"), Result.bGoalReached);
		TestFalse(TEXT("the ledge 100 uu deep: not capped"), Result.bCapped);
	}

	// A hollow sealed in a block of rock on the floor, room in it for the capsule
	{
		auto IsOpen = [](const FIntVector& C)
		{
			if (C.Z <= -1)
			{
				return false;
			}
			const bool bInBlock = C.X >= 20 && C.X <= 50 && C.Y >= -20 && C.Y <= 20 && C.Z <= 40;
			const bool bInHollow = C.X >= 30 && C.X <= 40 && C.Y >= -5 && C.Y <= 5 && C.Z <= 15;
			return !bInBlock || bInHollow;
		};
		const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpen);
		TestTrue(TEXT("the hollow: a start"), Result.bStartFound);
		TestTrue(TEXT("the hollow itself is a place under a roof"), FVoxelOverhangSurvey::IsUnderRoof(Params, FIntVector(35, 0, 0), IsOpen));
		TestFalse(TEXT("the hollow: not found"), Result.bGoalReached);
		TestFalse(TEXT("the hollow: not capped"), Result.bCapped);
	}

	// The floor from X 10 on 300 uu (12 cells) under the start's, the ledge over it, no ramp down
	{
		FLedge Ledge;
		Ledge.DropFromX = 10;
		Ledge.Drop = 12;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge);
		TestTrue(TEXT("the floor 300 uu down: a start"), Result.bStartFound);
		TestFalse(TEXT("the floor 300 uu down: not found"), Result.bGoalReached);
		TestFalse(TEXT("the floor 300 uu down: not capped"), Result.bCapped);
	}

	// A band of water across the box between the start and the ledge (X 4 to 12), its surface at Z 20: this test's own open
	// rule closes a cell whose centre lies under a water surface (the console passes water apart, as IsWet), so the band
	// is a wall of 21 cells
	{
		const FLedge Ledge;
		auto IsOpen = [&Ledge](const FIntVector& C)
		{
			const bool bWet = C.X >= 4 && C.X <= 12 && C.Z < 20;
			return Ledge.IsOpen(C) && !bWet;
		};
		const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpen);
		TestTrue(TEXT("the wet band: a start"), Result.bStartFound);
		TestFalse(TEXT("the wet band: not found"), Result.bGoalReached);
		TestFalse(TEXT("the wet band: not capped"), Result.bCapped);
	}

	// A pit at floor level between the start and the ledge (X 4 to 14, its floor at Z -9) full of water to the floor's
	// level (Z -8 to -1 wet), given to the search as the console gives it: neither open nor a floor. The water's surface
	// is 11 cells wide, over the gap of 6, so the only way to the roof is on the water: no walk
	{
		const FLedge Ledge;
		auto InPit = [](const FIntVector& C) { return C.X >= 4 && C.X <= 14; };
		auto IsOpen = [&Ledge, &InPit](const FIntVector& C)
		{
			return InPit(C) ? C.Z >= -8 && Ledge.IsOpen(FIntVector(C.X, C.Y, FMath::Max(C.Z, 0))) : Ledge.IsOpen(C);
		};
		auto IsWet = [&InPit](const FIntVector& C) { return InPit(C) && C.Z >= -8 && C.Z <= -1; };
		int32 WetRefused = 0;
		const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpen, IsWet, &WetRefused);
		TestTrue(TEXT("the water at floor level: a start"), Result.bStartFound);
		TestFalse(TEXT("the water at floor level: no walk on the water"), Result.bGoalReached);
		TestFalse(TEXT("the water at floor level: not capped"), Result.bCapped);
		TestTrue(FString::Printf(TEXT("the water at floor level: wet cells refused (%d)"), WetRefused), WetRefused > 0);
		// The same ledge with no pit and no water: found, so the water alone stops the walk above
		auto IsOpenFilled = [&Ledge](const FIntVector& C) { return Ledge.IsOpen(C); };
		auto NoWater = [](const FIntVector&) { return false; };
		const FVoxelCaveRouteResult Dry = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpenFilled, NoWater, nullptr);
		TestTrue(TEXT("no water and the floor whole: found"), Dry.bGoalReached);
	}

	// The start under the ledge (its edge at X -10): no cell within the snap (4 cells) is under the sky
	{
		FLedge Ledge;
		Ledge.Depth = 50;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge);
		TestFalse(TEXT("the start under the ledge: no start"), Result.bStartFound);
		TestFalse(TEXT("the start under the ledge: not found"), Result.bGoalReached);
	}

	// The node cap
	{
		const FLedge Ledge;
		const FVoxelCaveRouteResult Result = WalkUnder(Ledge, 10);
		TestTrue(TEXT("MaxNodes 10: capped"), Result.bCapped);
		TestFalse(TEXT("MaxNodes 10: not found"), Result.bGoalReached);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOverhangHeightfieldTest, "VoxelWorlds.Generation.Overhangs.Heightfield",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelOverhangHeightfieldTest::RunTest(const FString& Parameters)
{
	const FVoxelOverhangParams Params;
	// The ground's height at a world X: a wall of 3100 uu at X 3000 (lattice cell 10)
	auto Height = [](double X) { return X >= 3000.0 ? 3100.0 : 0.0; };
	auto Top = [&Params, &Height](const FIntPoint& C) { return static_cast<float>(Height(C.X * Params.ColumnStep)); };
	const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 12), Top, [](const FIntPoint&) { return true; });
	if (!TestEqual(TEXT("the wall: one cliff"), Cliffs.Num(), 1))
	{
		return true;
	}
	// The walk from the foot: a cell (relative to the foot's feet cell) is open when its bottom face lies at or over the ground
	const FVector Foot(Cliffs[0].Low.X * Params.ColumnStep, Cliffs[0].Low.Y * Params.ColumnStep, Cliffs[0].LowZ + 0.5 * Params.Grid);
	auto IsOpen = [&Params, &Height, Foot](const FIntVector& C)
	{
		const double X = Foot.X + C.X * Params.Grid;
		const double Z = Foot.Z + C.Z * Params.Grid;
		return Z - 0.5 * Params.Grid >= Height(X);
	};
	const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, FIntVector(-80, -80, -40), FIntVector(80, 80, 130),
		VoxelOverhangSurveyTests::SkyCells, VoxelOverhangSurveyTests::MaxNodes, IsOpen);
	TestTrue(TEXT("the heightfield: a start at the foot"), Result.bStartFound);
	TestFalse(TEXT("the heightfield: no walk under"), Result.bGoalReached);
	TestFalse(TEXT("the heightfield: not capped"), Result.bCapped);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOverhangStartsTest, "VoxelWorlds.Generation.Overhangs.Starts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelOverhangStartsTest::RunTest(const FString& Parameters)
{
	FVoxelOverhangParams Params;
	auto AnyFoot = [](const FIntPoint&) { return true; };
	// The cliff along Y in world units: a step at X 3000, its top rising 10 uu a lattice row (100 uu in 3000 uu of Y), so
	// each tile's greatest drop is its last row; nothing under world Y 0
	auto WorldTop = [](double X, double Y) { return Y >= 0.0 && X >= 3000.0 ? static_cast<float>(3100.0 + Y / 30.0) : 0.0f; };
	auto TileY = [&Params](const FIntPoint& C) { return FMath::FloorToInt32((Params.LatticeOrigin.Y + C.Y * Params.ColumnStep) / Params.StartTile + 1.0e-9); };
	auto TileX = [&Params](const FIntPoint& C) { return FMath::FloorToInt32((Params.LatticeOrigin.X + C.X * Params.ColumnStep) / Params.StartTile + 1.0e-9); };

	// The lattice from the world origin: 20 x 70 columns, Y 0 to 20700 uu, tiles 0 to 3 in Y
	TArray<FVector2D> FromOrigin;
	{
		auto Top = [&WorldTop, &Params](const FIntPoint& C) { return WorldTop(C.X * Params.ColumnStep, C.Y * Params.ColumnStep); };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 70), Top, AnyFoot);
		if (!TestEqual(TEXT("the long cliff: one cliff"), Cliffs.Num(), 1))
		{
			return true;
		}
		const FVoxelCliff& Cliff = Cliffs[0];
		if (!TestEqual(TEXT("the long cliff: a start in each of the 4 tiles it crosses"), Cliff.Starts.Num(), 4))
		{
			return true;
		}
		const int32 LastRows[4] = { 69, 59, 39, 19 };
		for (int32 S = 0; S < Cliff.Starts.Num(); ++S)
		{
			const FVoxelCliffStart& Start = Cliff.Starts[S];
			TestTrue(FString::Printf(TEXT("start %d: its top and foot in one tile"), S),
				TileY(Start.High) == TileY(Start.Low) && TileX(Start.High) == TileX(Start.Low));
			TestEqual(FString::Printf(TEXT("start %d: its tile's greatest drop, the tile's last row"), S), Start.High.Y, LastRows[S]);
			TestEqual(FString::Printf(TEXT("start %d: the nearest foot"), S), Start.Low, FIntPoint(9, LastRows[S]));
			if (S > 0)
			{
				TestTrue(FString::Printf(TEXT("start %d: after a greater drop"), S), Cliff.Starts[S - 1].Drop() > Start.Drop());
			}
			FromOrigin.Add(FVector2D(Start.Low.X * Params.ColumnStep, Start.Low.Y * Params.ColumnStep));
		}
		TestEqual(TEXT("the cliff's pair is its first start's"), Cliff.High, Cliff.Starts[0].High);
	}

	// The same world from a lattice begun 2100 uu lower in Y (7 rows more, flat): the same starts in the world
	{
		Params.LatticeOrigin = FVector2D(0.0, -2100.0);
		auto Top = [&WorldTop, &Params](const FIntPoint& C)
		{
			return WorldTop(Params.LatticeOrigin.X + C.X * Params.ColumnStep, Params.LatticeOrigin.Y + C.Y * Params.ColumnStep);
		};
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 77), Top, AnyFoot);
		if (TestEqual(TEXT("from Y -2100: one cliff"), Cliffs.Num(), 1) && TestEqual(TEXT("from Y -2100: 4 starts"), Cliffs[0].Starts.Num(), 4))
		{
			for (int32 S = 0; S < 4; ++S)
			{
				const FIntPoint Low = Cliffs[0].Starts[S].Low;
				const FVector2D World(Params.LatticeOrigin.X + Low.X * Params.ColumnStep, Params.LatticeOrigin.Y + Low.Y * Params.ColumnStep);
				TestEqual(FString::Printf(TEXT("from Y -2100: start %d at the same place"), S), World, FromOrigin[S]);
			}
		}
		Params.LatticeOrigin = FVector2D::ZeroVector;
	}

	// Equal drops in every tile: the starts by the foot's Y
	{
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 3100.0f : 0.0f; };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 70), Top, AnyFoot);
		if (TestEqual(TEXT("equal drops: one cliff"), Cliffs.Num(), 1) && TestEqual(TEXT("equal drops: 4 starts"), Cliffs[0].Starts.Num(), 4))
		{
			const int32 FirstRows[4] = { 0, 20, 40, 60 };
			for (int32 S = 0; S < 4; ++S)
			{
				TestEqual(FString::Printf(TEXT("equal drops: start %d the tile's lowest index, by the foot's Y"), S),
					Cliffs[0].Starts[S].High, FIntPoint(10, FirstRows[S]));
			}
		}
	}

	// One foot for two tiles: the only foot column (9, 19) under tops in rows 13 to 25, across the tile edge at row 20.
	// Each tile's best top has that foot: one start is kept, the one of greater drop (equal here: the first in order)
	{
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 3100.0f : 0.0f; };
		auto OneFoot = [](const FIntPoint& C) { return C.X >= 10 || C == FIntPoint(9, 19); };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 40), Top, OneFoot);
		if (TestEqual(TEXT("one foot: one cliff"), Cliffs.Num(), 1))
		{
			TestEqual(TEXT("one foot for two tiles: one start"), Cliffs[0].Starts.Num(), 1);
			TestEqual(TEXT("one foot for two tiles: that foot"), Cliffs[0].Starts[0].Low, FIntPoint(9, 19));
		}
	}

	// A start tile of 0: one start, the cliff's own pair
	{
		Params.StartTile = 0.0;
		auto Top = [](const FIntPoint& C) { return C.X >= 10 ? 3100.0f : 0.0f; };
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, FIntPoint(20, 70), Top, AnyFoot);
		if (TestEqual(TEXT("no tiles: one cliff"), Cliffs.Num(), 1) && TestEqual(TEXT("no tiles: one start"), Cliffs[0].Starts.Num(), 1))
		{
			TestEqual(TEXT("no tiles: the cliff's top"), Cliffs[0].Starts[0].High, Cliffs[0].High);
			TestEqual(TEXT("no tiles: the cliff's foot"), Cliffs[0].Starts[0].Low, Cliffs[0].Low);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelOverhangLedgeTest, "VoxelWorlds.Generation.Overhangs.Ledge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelOverhangLedgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelOverhangSurveyTests;
	// The box reaches under the chasm's floor (Z -21), so the drop is the chasm's and not the box's
	const FIntVector ChasmBoxMin(-20, -40, -30);
	auto Walk = [&ChasmBoxMin](const FChasm& Chasm, bool bHold)
	{
		FVoxelOverhangParams Params;
		Params.bHold = bHold;
		return FVoxelOverhangSurvey::FindWalkUnder(Params, ChasmBoxMin, BoxMax, SkyCells, MaxNodes,
			[&Chasm](const FIntVector& C) { return Chasm.IsOpen(C); });
	};

	// A ledge 3 cells wide (Y -1 to 1): every ledge cell has the chasm within the capsule's radius and the margin (68 uu,
	// 2 cells), so the hold rule set stands on none of its 23 cells, over its gap of 2
	{
		const FChasm Chasm;
		const FVoxelCaveRouteResult Reference = Walk(Chasm, false);
		TestTrue(TEXT("a ledge 3 cells wide, the reference rules: found"), Reference.bGoalReached && Reference.Path.Num() > 0);
		const FVoxelCaveRouteResult Hold = Walk(Chasm, true);
		TestTrue(TEXT("a ledge 3 cells wide, the hold rule set: a start"), Hold.bStartFound);
		TestFalse(TEXT("a ledge 3 cells wide, the hold rule set: not found"), Hold.bGoalReached);
		TestFalse(TEXT("a ledge 3 cells wide, the hold rule set: not capped"), Hold.bCapped);
		if (Reference.Path.Num() > 0)
		{
			// The reference path replayed under the hold rule set breaks on the ledge
			FVoxelOverhangParams HoldParams;
			HoldParams.bHold = true;
			const FVoxelCaveRouteCheck Check = FVoxelCaveRoute::CheckPath(FVoxelOverhangSurvey::MakeWalkParams(HoldParams), Reference.Path,
				[&Chasm](const FIntVector& C) { return Chasm.IsOpen(C); });
			TestTrue(FString::Printf(TEXT("the reference path under the hold rule set: a break (at %d)"), Check.Index), Check.Index != INDEX_NONE);
		}
	}

	// A ledge 7 cells wide (Y -3 to 3): its cells Y -1 to 1 are stood on, and the hold rule set finds the walk
	{
		FChasm Chasm;
		Chasm.HalfWidth = 3;
		const FVoxelCaveRouteResult Hold = Walk(Chasm, true);
		if (TestTrue(TEXT("a ledge 7 cells wide, the hold rule set: found"), Hold.bGoalReached && Hold.Path.Num() > 0))
		{
			FVoxelOverhangParams HoldParams;
			HoldParams.bHold = true;
			const FVoxelCaveRouteCheck Check = FVoxelCaveRoute::CheckPath(FVoxelOverhangSurvey::MakeWalkParams(HoldParams), Hold.Path,
				[&Chasm](const FIntVector& C) { return Chasm.IsOpen(C); });
			TestEqual(TEXT("a ledge 7 cells wide: its path checks clean under the hold rule set"), Check.Index, static_cast<int32>(INDEX_NONE));
		}
	}

	// The stencils: the hold rule set's every cell the capsule touches, the reference rules' the cells whose centres it holds
	{
		FVoxelOverhangParams Params;
		TestTrue(TEXT("the reference rules' stencil is CapsuleCells"), FVoxelOverhangSurvey::MakeWalkParams(Params).ClearanceCells
			== FVoxelCaveRoute::CapsuleCells(Params.CapsuleRadius, Params.CapsuleHalfHeight, Params.Grid));
		Params.bHold = true;
		TestEqual(TEXT("the hold rule set's step height is the pawn's 50 uu"), Params.HoldStepHeight, 50.0);
		TestTrue(TEXT("the hold rule set's stencil is CapsuleCellsTouched with the step height"), FVoxelOverhangSurvey::MakeWalkParams(Params).ClearanceCells
			== FVoxelCaveRoute::CapsuleCellsTouched(Params.CapsuleRadius, Params.CapsuleHalfHeight, Params.Grid, Params.HoldStepHeight));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
