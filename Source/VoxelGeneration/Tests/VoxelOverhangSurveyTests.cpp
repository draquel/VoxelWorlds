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
//   high side within 2000 uu of the low; a step of 2900 none; 3100 falling evenly over 2500 uu none; two steps 6000 uu
//   apart two cliffs, the greater drop first; the step with no foot on its low side none.
// - Overhangs.WalkUnder: a flat floor and a wall with a ledge whose underside is 300 uu over the floor, 600 uu deep: a walk
//   from open ground ends 200 uu or more in under the ledge, its first cell under the sky, its falls 4 cells or fewer.
//   Not found: the underside at 150 uu (the capsule does not fit), the ledge 100 uu deep, a hollow sealed in rock, the
//   floor under the ledge 300 uu under the start with no ramp. MaxNodes 10: capped.
// - Overhangs.Heightfield: an open rule made from a height function with a 3100 uu wall (no open cell under a closed
//   one): one cliff on its lattice, and no walk under from its foot.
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

#endif // WITH_DEV_AUTOMATION_TESTS
