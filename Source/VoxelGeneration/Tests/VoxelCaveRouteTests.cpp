// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveRoute.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The cave route search (FVoxelCaveRoute, the core of voxel.World.Caves.Route), each test on a field of open cells
// written here.
//
// - Caves.Route.Corridor: a bent corridor three cells wide down to a one-cell dead end: the path ends at the lowest
//   cell, every step a face neighbour, the path the shortest (its length the Manhattan distance), each cell asked once.
// - Caves.Route.Clearance: a shaft three cells wide with one squeeze a single cell wide: Clearance 0 passes it to the
//   bottom, Clearance 1 ends above it; OpenCube gives 0 in the squeeze, 1 beside it and -1 in rock.
// - Caves.Route.Start: a start in rock two cells from open air is snapped onto it; one six cells away gives bStartFound
//   false and an empty path.
// - Caves.Route.Rise: the lowest cell lies beyond a shaft of five cells up: reached with MaxRiseCells 0 and 5, not 4; a
//   stair of single upward steps with level steps between passes with 1.
// - Caves.Route.Cap: a large open box with MaxNodes 1000: bCapped, 1000 cells popped.
// - Caves.Route.Goal: a goal that accepts cells ten or more under the start ends the search at the first such cell with
//   bGoalReached and fewer cells popped than without it; a goal nothing meets gives the deepest cell and false.
// - Caves.Route.Box: open cells outside the box are never asked.
// - Caves.Route.Sky: open air over a surface that IsOpen refuses: nothing over the surface is reached.
// - Caves.Route.Same: two runs give equal results.
//
// The support rule (SupportCells over 0: a step down always, a level or upward step onto a grounded cell, a level step
// also from a grounded cell to step off an edge; the search ends on a grounded cell), each on a field one cell across:
// - Caves.Route.Support.Grounded: IsGrounded with the floor directly under the clearance cube, one lower, three lower.
// - Caves.Route.Support.Bridge: a corridor meets a cavern twenty cells deep; its line runs on level across the cavern's
//   air to a far corridor and a stair down to the lowest cell; the cavern's floor reaches the stair by a longer tunnel.
//   Without the rule the path crosses in the air; with SupportCells 2 it steps off the edge, drops twenty cells, walks
//   the floor and the tunnel, and reaches the lowest cell, every step allowed by the rule.
// - Caves.Route.Support.Pit: a pit three cells across whose only exit is its own shaft of six: the search drops in and
//   ends on the pit's floor; the shaft's top and a deeper well past the pit are not reached.
// - Caves.Route.Support.Stair: a stair of one-cell risers walked down and up; one of two-cell risers down, not up.
// - Caves.Route.Support.Fall: a shaft of ten cells from the start to a floor: LongestFallCells 10; MaxFallCells 5 does
//   not reach the floor, 10 does.
// - Caves.Route.Support.Off: on the bridge field, SupportCells 0 and MaxFallCells 0 written out give the result of the
//   default parameters, the crossing in the air, which SupportCells 2 does not take.
// - Caves.Route.Support.Deepest: a floor with a column open to the box's bottom: Deepest is the lowest grounded cell.
// - Caves.Route.Support.Gap: a floor broken by a gap two cells across over a pit, a deeper well past it: MaxGapCells 1
//   drops into the pit; 2 strides the gap and reaches the well, each level step over air within two of a grounded cell.
// - Caves.Route.Support.OneCell: SupportCells 1 allows no climb (a cell one up has its own source cell under it, open):
//   the stair of one-cell risers is walked down, not up.
// - Caves.Route.Support.PathObeys: a corridor broken by a pit two cells across, a well past it; the rule's way round is a
//   detour, the reached cells (every open cell, the pit's top cells among them) also admit the straight crossing over the
//   pit, shorter and against the rule: the path is the detour.
// - Caves.Route.Support.GoalGrounded: a shaft open from the start to a floor ten cells down, a goal five or more down: the
//   goal is taken only at a grounded cell, the floor, not at the first cell five down.
// - Caves.Route.Support.DropKeepsGap: a floor stepped off onto a cell over a pit, then down one cell, then level towards a
//   lower floor: the step down keeps the gap count, so MaxGapCells 1 ends in the pit and 2 reaches the well past it.
// - Caves.Route.Support.UngroundedStart: a start over a column open to the box's bottom beside another such column, a
//   floor past them: the start's gap count is full, so no level step over air is taken from it and nothing is grounded;
//   with the start grounded the floor and the well past it are reached.
//
// The pawn's shape, the fall since the ground and the starts:
// - Caves.Route.Capsule: CapsuleCells against the analytic capsule (radius 34, half height 88) at grids 25, 50 and 75:
//   every returned centre inside it, every centre of the box about it left out outside it, 35, 4 and 2 cells. At grid 25
//   a corridor 0.75 m wide and 2 m high is passed end to end with the capsule; one 0.5 m wide or 1.5 m high is not.
// - Caves.Route.FallSinceGrounded: with bFallSinceGrounded and MaxFallCells 4, a drop of 4 is taken and one of 5 is not;
//   a drop of 2, a level stride over air and 2 more down is a fall of 4, taken; with 3 more down it is 5, not taken, which
//   the rule without the flag (a level step ends the run) takes; a long stair of one-cell steps is walked down.
// - Caves.Route.TubeStart: a tube 4 m across falling at 30 degrees, at grids 25, 50, 60 and 75 with the capsule, the
//   reference line's support, gap and fall in metres: SearchFromStarts from points one cell over the tube's floor leaves
//   its start by 2 m at every grid, and from points on the tube's axis too. The cube search (one cell each way, the fall
//   a run in a row) from the axis also leaves at every grid with a fall of 1 m in cells or none; with a fall of one cell
//   (G420 (b)) it does not at grid 25. This straight tube does not reproduce G420 (d).
//
// The hold rule set (D254: StandCells, EdgeColumns, EdgeDepthCells), with the capsule at grid 25 on fields whose floor is
// every cell under Z 0; hold is SupportCells 5, StandCells 2, MaxGapCells 2, MaxFallCells 4 since the ground, old is
// SupportCells 6, MaxGapCells 6 and the same fall; the goal a stood cell at X 30 or more:
// - Caves.Route.Hold.Stand: a trench across the way, X 10 to 17, 4 cells deep: old walks over it level; hold steps down
//   into it and climbs out, falling at most 4, never more than 2 cells in a row over it at Z 0. 5 cells deep: old walks
//   over it, hold does not reach the goal (the climb out is over 4 cells).
// - Caves.Route.Hold.Gap: a slot 40 cells deep: 2 cells wide hold strides it, 3 cells wide hold does not and old does.
// - Caves.Route.Hold.Edge: a ledge along X between a wall and a drop, with the 21 edge columns of 68 uu and EdgeDepthCells
//   6: 3 cells wide beside a drop of 20 not walked (walked without the edge columns); 7 wide walked by the wall, off the
//   two rows nearest the drop; 3 wide beside a drop of 4 walked.
// - Caves.Route.Hold.Climb: a step up across the way: 4 cells high climbed, 5 not.
// - Caves.Route.Hold.Off: on every field above, old with StandCells 6 gives the path of StandCells 0.
// - Caves.Route.Hold.Check: CheckPath finds no break in hold's paths; old's level path over the deep trench breaks with
//   Gap at its third cell over the trench; old's path on the narrow ledge breaks with Gap under the edge rule and counts
//   cells exposed; a path with a jump breaks with NotAStep; an empty path breaks nowhere.
// - Caves.Route.Hold.Columns: MakeEdgeColumns gives 21 columns for 68 uu at grid 25, (0,0) first, and 5 for 34 uu.
// - Caves.Route.Hold.Stencil: CapsuleCellsTouched (the hold rule set's stencil, G456) at grid 25 holds every cell of
//   CapsuleCells and the four diagonal columns, the same lowest layer, and exactly the cubes the capsule's inside reaches
//   (sampled); a shaft whose centre and axis columns are open and one diagonal column rock is gone down with CapsuleCells
//   and not with CapsuleCellsTouched (with every column open, with both); a passage 7 cells high (175 uu, under the
//   capsule's 176) passes with CapsuleCells and not with CapsuleCellsTouched, one 8 cells high (200 uu) with both.
// - Caves.Route.Hold.StepCells: CapsuleCellsTouched with the pawn's step height of 50 is the touched cells less exactly
//   the diagonal cells at Z 0 and 1 (56 cells), every cell of CapsuleCells kept, the same lowest layer; a step of 0 or 10
//   leaves out nothing, one of 25 only Z 0 of the diagonals.
// - Caves.Route.Hold.StepLip: a bend three cells wide whose outer corner holds a lip of 25 or 50 uu: passed with the
//   step-50 stencil (and CapsuleCells), not with the step-0 one.
// - Caves.Route.Hold.StepWall: rock at Z 2 on that corner, and the measured place (a shaft whose diagonal column holds
//   rock two cells high): refused with the step-50 stencil as with the step-0 one; CapsuleCells goes down the shaft.
// ---------------------------------------------------------------------------

namespace VoxelCaveRouteTests
{
	/** An open set of cells, with every ask counted */
	struct FRouteField
	{
		TSet<FIntVector> Open;
		TMap<FIntVector, int32> Asks;

		/** Opens every cell of an inclusive box */
		void AddBox(const FIntVector& Min, const FIntVector& Max)
		{
			for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
			{
				for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
				{
					for (int32 X = Min.X; X <= Max.X; ++X)
					{
						Open.Add(FIntVector(X, Y, Z));
					}
				}
			}
		}

		/** Closes every cell of an inclusive box */
		void RemoveBox(const FIntVector& Min, const FIntVector& Max)
		{
			for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
			{
				for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
				{
					for (int32 X = Min.X; X <= Max.X; ++X)
					{
						Open.Remove(FIntVector(X, Y, Z));
					}
				}
			}
		}

		/** @return Whether a cell is open; counts the ask */
		bool IsOpen(const FIntVector& Cell)
		{
			++Asks.FindOrAdd(Cell);
			return Open.Contains(Cell);
		}
	};

	/** @return A small box about the origin, for the tests whose fields are small */
	FVoxelCaveRouteParams SmallParams(int32 Clearance)
	{
		FVoxelCaveRouteParams Params;
		Params.Clearance = Clearance;
		Params.BoxMin = FIntVector(-40, -40, -40);
		Params.BoxMax = FIntVector(40, 40, 40);
		return Params;
	}

	/** @return Whether every step of a path is to a face neighbour */
	bool FaceSteps(const TArray<FIntVector>& Path)
	{
		for (int32 Index = 1; Index < Path.Num(); ++Index)
		{
			const FIntVector D = Path[Index] - Path[Index - 1];
			if (FMath::Abs(D.X) + FMath::Abs(D.Y) + FMath::Abs(D.Z) != 1)
			{
				return false;
			}
		}
		return true;
	}

	/** @return Whether every cell of a path is in a set of open cells */
	bool AllIn(const TArray<FIntVector>& Path, const TSet<FIntVector>& Open)
	{
		for (const FIntVector& Cell : Path)
		{
			if (!Open.Contains(Cell))
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * The bent corridor: three cells wide (Y and Z) along +X from the start to X 10, down to Z -12, along +Y to Y 8, and a
	 * one-cell dead end under it at (10, 8, -13), the field's one lowest cell.
	 */
	FRouteField MakeCorridor()
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-1, -1, -1), FIntVector(11, 1, 1));
		Field.AddBox(FIntVector(9, -1, -12), FIntVector(11, 1, 1));
		Field.AddBox(FIntVector(9, -1, -12), FIntVector(11, 9, -10));
		Field.Open.Add(FIntVector(10, 8, -13));
		return Field;
	}

	/** A vertical shaft three cells wide from Z 1 down to Z -30 */
	FRouteField MakeShaft()
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-1, -1, -30), FIntVector(1, 1, 1));
		return Field;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteCorridorTest, "VoxelWorlds.Generation.Caves.Route.Corridor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteCorridorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FRouteField Field = MakeCorridor();
	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(SmallParams(0), [&Field](const FIntVector& C) { return Field.IsOpen(C); });

	TestTrue(TEXT("the start is found"), Result.bStartFound);
	TestEqual(TEXT("the start is the start cell"), Result.Start, FIntVector::ZeroValue);
	TestFalse(TEXT("not capped"), Result.bCapped);
	TestFalse(TEXT("no goal"), Result.bGoalReached);
	TestEqual(TEXT("the deepest cell is the dead end"), Result.Deepest, FIntVector(10, 8, -13));
	TestEqual(TEXT("every open cell is reached"), Result.Reached, Field.Open.Num());
	TestTrue(TEXT("the path is not empty"), Result.Path.Num() > 0);
	if (Result.Path.Num() > 0)
	{
		TestEqual(TEXT("the path starts at the start"), Result.Path[0], FIntVector::ZeroValue);
		TestEqual(TEXT("the path ends at the dead end"), Result.Path.Last(), FIntVector(10, 8, -13));
	}
	TestTrue(TEXT("every step is a face neighbour"), FaceSteps(Result.Path));
	TestTrue(TEXT("every path cell is open"), AllIn(Result.Path, Field.Open));
	// The corridor holds a path of Manhattan length: 10 + 8 + 13 steps
	TestEqual(TEXT("the path is the shortest"), Result.Path.Num(), 10 + 8 + 13 + 1);
	int32 MostAsks = 0;
	for (const TPair<FIntVector, int32>& Ask : Field.Asks)
	{
		MostAsks = FMath::Max(MostAsks, Ask.Value);
	}
	TestEqual(TEXT("each cell is asked at most once"), MostAsks, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteClearanceTest, "VoxelWorlds.Generation.Caves.Route.Clearance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteClearanceTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// The shaft, its Z -10 layer closed but the middle cell: a squeeze one cell wide
	FRouteField Field = MakeShaft();
	Field.RemoveBox(FIntVector(-1, -1, -10), FIntVector(1, 1, -10));
	Field.Open.Add(FIntVector(0, 0, -10));

	// The start at Z -1, so a clearance of 1 finds its cube open (the shaft's top is Z 1)
	auto Open = [&Field](const FIntVector& C) { return Field.IsOpen(C + FIntVector(0, 0, -1)); };
	const FVoxelCaveRouteResult Loose = FVoxelCaveRoute::Search(SmallParams(0), Open);
	TestTrue(TEXT("clearance 0: the start is found"), Loose.bStartFound);
	TestEqual(TEXT("clearance 0: the squeeze is passed to the bottom"), Loose.Deepest.Z + -1, -30);

	const FVoxelCaveRouteResult Tight = FVoxelCaveRoute::Search(SmallParams(1), Open);
	TestTrue(TEXT("clearance 1: the start is found"), Tight.bStartFound);
	// The lowest cell whose 3x3x3 cube is open above the squeeze is Z -8 (its cube reaches Z -9)
	TestEqual(TEXT("clearance 1: the search ends above the squeeze"), Tight.Deepest.Z + -1, -8);
	TestTrue(TEXT("clearance 1: every step is a face neighbour"), FaceSteps(Tight.Path));

	auto Raw = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	TestEqual(TEXT("OpenCube in the squeeze"), FVoxelCaveRoute::OpenCube(FIntVector(0, 0, -10), 4, Raw), 0);
	TestEqual(TEXT("OpenCube beside the squeeze"), FVoxelCaveRoute::OpenCube(FIntVector(0, 0, -8), 4, Raw), 1);
	TestEqual(TEXT("OpenCube in rock"), FVoxelCaveRoute::OpenCube(FIntVector(5, 0, -8), 4, Raw), -1);
	TestEqual(TEXT("OpenCube in the open shaft stops at its walls"), FVoxelCaveRoute::OpenCube(FIntVector(0, 0, -20), 4, Raw), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteStartTest, "VoxelWorlds.Generation.Caves.Route.Start",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteStartTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	{
		// Open air from X 2: the start in rock two cells from it
		FRouteField Field;
		Field.AddBox(FIntVector(2, -2, -6), FIntVector(8, 2, 2));
		const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(SmallParams(0), [&Field](const FIntVector& C) { return Field.IsOpen(C); });
		TestTrue(TEXT("two cells away: the start is found"), Result.bStartFound);
		TestEqual(TEXT("two cells away: the start is the nearest open cell"), Result.Start, FIntVector(2, 0, 0));
		TestTrue(TEXT("two cells away: the path starts at the snapped start"), Result.Path.Num() > 0 && Result.Path[0] == FIntVector(2, 0, 0));
		TestEqual(TEXT("two cells away: the deepest cell is on the box's floor"), Result.Deepest.Z, -6);
	}
	{
		// Open air from X 6: beyond the snap of 4
		FRouteField Field;
		Field.AddBox(FIntVector(6, -2, -6), FIntVector(12, 2, 2));
		const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(SmallParams(0), [&Field](const FIntVector& C) { return Field.IsOpen(C); });
		TestFalse(TEXT("six cells away: no start"), Result.bStartFound);
		TestEqual(TEXT("six cells away: an empty path"), Result.Path.Num(), 0);
		TestEqual(TEXT("six cells away: nothing reached"), Result.Reached, 0);
		TestEqual(TEXT("six cells away: nothing popped"), Result.NodesPopped, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteRiseTest, "VoxelWorlds.Generation.Caves.Route.Rise",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteRiseTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	{
		// A floor at Z 0 from X 0 to 3, a shaft one cell across at X 4 from Z 0 up to Z 5, a ledge at Z 5 from X 4 to 6,
		// and a drop at X 7 from Z 5 down to Z -3: the lowest cell (7, 0, -3) lies beyond five steps up
		FRouteField Field;
		Field.AddBox(FIntVector(0, 0, 0), FIntVector(4, 0, 0));
		Field.AddBox(FIntVector(4, 0, 0), FIntVector(4, 0, 5));
		Field.AddBox(FIntVector(4, 0, 5), FIntVector(7, 0, 5));
		Field.AddBox(FIntVector(7, 0, -3), FIntVector(7, 0, 5));
		const FIntVector Lowest(7, 0, -3);
		for (const int32 Rise : { 0, 5, 4 })
		{
			FVoxelCaveRouteParams Params = SmallParams(0);
			Params.MaxRiseCells = Rise;
			const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [&Field](const FIntVector& C) { return Field.IsOpen(C); });
			const bool bReached = Result.Deepest == Lowest;
			TestTrue(*FString::Printf(TEXT("the shaft of five, MaxRiseCells %d: the lowest cell reached unless the limit is 4"), Rise), bReached == (Rise != 4));
			if (bReached)
			{
				TestTrue(*FString::Printf(TEXT("MaxRiseCells %d: every step a face neighbour"), Rise), FaceSteps(Result.Path));
				TestTrue(*FString::Printf(TEXT("MaxRiseCells %d: the path ends at the lowest cell"), Rise), Result.Path.Num() > 0 && Result.Path.Last() == Lowest);
			}
			else
			{
				TestEqual(TEXT("MaxRiseCells 4: the deepest cell is on the first floor"), Result.Deepest.Z, 0);
			}
		}
	}
	{
		// A stair: from (0,0,0) one step up, one level step, one up... to Z 4 at X 8, then a drop at X 9 to Z -2
		FRouteField Field;
		for (int32 Step = 0; Step < 4; ++Step)
		{
			Field.Open.Add(FIntVector(2 * Step, 0, Step));
			Field.Open.Add(FIntVector(2 * Step, 0, Step + 1));
			Field.Open.Add(FIntVector(2 * Step + 1, 0, Step + 1));
		}
		Field.Open.Add(FIntVector(8, 0, 4));
		Field.AddBox(FIntVector(9, 0, -2), FIntVector(9, 0, 4));
		FVoxelCaveRouteParams Params = SmallParams(0);
		Params.MaxRiseCells = 1;
		const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [&Field](const FIntVector& C) { return Field.IsOpen(C); });
		TestEqual(TEXT("the stair passes with MaxRiseCells 1"), Result.Deepest, FIntVector(9, 0, -2));
		int32 Run = 0, LongestRun = 0;
		for (int32 Index = 1; Index < Result.Path.Num(); ++Index)
		{
			Run = Result.Path[Index].Z > Result.Path[Index - 1].Z ? Run + 1 : 0;
			LongestRun = FMath::Max(LongestRun, Run);
		}
		TestEqual(TEXT("the stair's path holds no two steps up in a row"), LongestRun, 1);
		TestTrue(TEXT("the stair's path steps to face neighbours"), FaceSteps(Result.Path));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteCapTest, "VoxelWorlds.Generation.Caves.Route.Cap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteCapTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.BoxMin = FIntVector(-20, -20, -20);
	Params.BoxMax = FIntVector(20, 20, 20);
	Params.MaxNodes = 1000;
	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [](const FIntVector&) { return true; });
	TestTrue(TEXT("capped"), Result.bCapped);
	TestEqual(TEXT("1000 cells popped"), Result.NodesPopped, 1000);
	TestFalse(TEXT("no goal"), Result.bGoalReached);
	TestTrue(TEXT("a path to the deepest cell reached"), Result.Path.Num() > 0 && Result.Path.Last() == Result.Deepest);

	Params.MaxNodes = 4000000;
	Params.BoxMin = FIntVector(-3, -3, -3);
	Params.BoxMax = FIntVector(3, 3, 3);
	const FVoxelCaveRouteResult Whole = FVoxelCaveRoute::Search(Params, [](const FIntVector&) { return true; });
	TestFalse(TEXT("a box flooded whole is not capped"), Whole.bCapped);
	TestEqual(TEXT("a box flooded whole reaches every cell"), Whole.Reached, 7 * 7 * 7);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteGoalTest, "VoxelWorlds.Generation.Caves.Route.Goal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteGoalTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FRouteField Field = MakeShaft();
	auto Open = [&Field](const FIntVector& C) { return Field.IsOpen(C); };
	const FVoxelCaveRouteResult Without = FVoxelCaveRoute::Search(SmallParams(0), Open);
	const FVoxelCaveRouteResult With = FVoxelCaveRoute::Search(SmallParams(0), Open, [](const FIntVector& C) { return C.Z <= -10; });
	TestTrue(TEXT("the goal is reached"), With.bGoalReached);
	TestEqual(TEXT("the search ends at the first cell ten under the start"), With.Deepest.Z, -10);
	TestTrue(TEXT("the path ends at the goal's cell"), With.Path.Num() > 0 && With.Path.Last() == With.Deepest);
	TestEqual(TEXT("the path to the goal is the shortest"), With.Path.Num(), 11);
	TestTrue(TEXT("fewer cells popped with the goal"), With.NodesPopped < Without.NodesPopped);
	TestFalse(TEXT("a goal reached is not capped"), With.bCapped);

	const FVoxelCaveRouteResult Never = FVoxelCaveRoute::Search(SmallParams(0), Open, [](const FIntVector& C) { return C.Z <= -100; });
	TestFalse(TEXT("a goal nothing meets is not reached"), Never.bGoalReached);
	TestEqual(TEXT("a goal nothing meets gives the deepest cell"), Never.Deepest.Z, -30);
	TestEqual(TEXT("a goal nothing meets gives the run without one"), Never.Deepest, Without.Deepest);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteBoxTest, "VoxelWorlds.Generation.Caves.Route.Box",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteBoxTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FVoxelCaveRouteParams Params;
	Params.Clearance = 1;
	Params.BoxMin = FIntVector(-5, -4, -6);
	Params.BoxMax = FIntVector(6, 3, 2);
	TArray<FIntVector> Outside;
	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [&Params, &Outside](const FIntVector& C)
	{
		if (C.X < Params.BoxMin.X || C.Y < Params.BoxMin.Y || C.Z < Params.BoxMin.Z || C.X > Params.BoxMax.X || C.Y > Params.BoxMax.Y || C.Z > Params.BoxMax.Z)
		{
			Outside.Add(C);
		}
		return true;
	});
	TestTrue(TEXT("the start is found"), Result.bStartFound);
	TestEqual(TEXT("no cell outside the box is asked"), Outside.Num(), 0);
	// With the cells outside closed, a passable cell at clearance 1 stands one cell in from every face
	TestEqual(TEXT("the deepest cell stands one cell over the box's floor"), Result.Deepest.Z, Params.BoxMin.Z + 1);
	TestEqual(TEXT("the passable cells reached"), Result.Reached, 10 * 6 * 7);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSkyTest, "VoxelWorlds.Generation.Caves.Route.Sky",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSkyTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A surface at Z 0 over X in [-40, 40]: everything over it is air, which the open rule refuses (no cell over the
	// surface is open). Under it a cave from the start: a chamber and a passage that climbs to the surface's underside
	// and runs along it to the box's edge.
	constexpr int32 SurfaceZ = 0;
	FRouteField Caves;
	Caves.AddBox(FIntVector(-2, -2, -8), FIntVector(2, 2, -4));
	Caves.AddBox(FIntVector(0, 0, -4), FIntVector(0, 0, -1));
	Caves.AddBox(FIntVector(0, 0, -1), FIntVector(40, 0, -1));
	int32 AskedOver = 0;
	auto Open = [&Caves, &AskedOver](const FIntVector& C)
	{
		if (C.Z > SurfaceZ - 1)
		{
			++AskedOver;
			return false;
		}
		return Caves.Open.Contains(C);
	};
	// The start in the chamber
	auto OpenFromChamber = [&Open](const FIntVector& C) { return Open(C + FIntVector(0, 0, -6)); };
	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(SmallParams(0), OpenFromChamber);
	TestTrue(TEXT("the start is found"), Result.bStartFound);
	TestEqual(TEXT("only the cave's cells are reached"), Result.Reached, Caves.Open.Num());
	TestEqual(TEXT("the deepest cell is the chamber's floor"), Result.Deepest.Z - 6, -8);
	for (const FIntVector& Cell : Result.Path)
	{
		if (Cell.Z - 6 > SurfaceZ - 1)
		{
			AddError(FString::Printf(TEXT("a path cell over the surface: (%d, %d, %d)"), Cell.X, Cell.Y, Cell.Z - 6));
		}
	}
	TestTrue(TEXT("cells over the surface were asked and refused"), AskedOver > 0);
	TestFalse(TEXT("not capped"), Result.bCapped);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSameTest, "VoxelWorlds.Generation.Caves.Route.Same",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A cave with many cells of equal Z: ties the flood's order breaks
	auto Open = [](const FIntVector& C)
	{
		const uint32 Hash = HashCombine(GetTypeHash(C.X * 73856093), HashCombine(GetTypeHash(C.Y * 19349663), GetTypeHash(C.Z * 83492791)));
		return (Hash % 10) < 6 || (C.Z == 0 && FMath::Abs(C.X) <= 1 && FMath::Abs(C.Y) <= 1);
	};
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.BoxMin = FIntVector(-15, -15, -15);
	Params.BoxMax = FIntVector(15, 15, 5);
	Params.MaxRiseCells = 2;
	const FVoxelCaveRouteResult A = FVoxelCaveRoute::Search(Params, Open, [](const FIntVector& C) { return C.Z <= -12; });
	const FVoxelCaveRouteResult B = FVoxelCaveRoute::Search(Params, Open, [](const FIntVector& C) { return C.Z <= -12; });
	TestTrue(TEXT("the field reaches somewhere"), A.Reached > 1);
	TestTrue(TEXT("start found"), A.bStartFound == B.bStartFound);
	TestTrue(TEXT("capped"), A.bCapped == B.bCapped);
	TestTrue(TEXT("goal"), A.bGoalReached == B.bGoalReached);
	TestEqual(TEXT("nodes"), A.NodesPopped, B.NodesPopped);
	TestEqual(TEXT("reached"), A.Reached, B.Reached);
	TestEqual(TEXT("start"), A.Start, B.Start);
	TestEqual(TEXT("deepest"), A.Deepest, B.Deepest);
	TestTrue(TEXT("path"), A.Path == B.Path);
	return true;
}

namespace VoxelCaveRouteTests
{
	/** Opens every cell of a line in X at one Z (Y 0), inclusive */
	void AddRow(FRouteField& Field, int32 X0, int32 X1, int32 Z)
	{
		Field.AddBox(FIntVector(X0, 0, Z), FIntVector(X1, 0, Z));
	}

	/**
	 * Whether every step of a path is one the support rule allows: down always; level or up onto a grounded cell; level
	 * from a grounded cell onto one that is not (an edge stepped off). Notes the first step that is not in OutWhy.
	 */
	bool FollowsSupport(const TArray<FIntVector>& Path, int32 Clearance, int32 Support, TFunctionRef<bool(const FIntVector&)> IsOpen, FString& OutWhy,
		int32 MaxGap = 1)
	{
		// Level steps over cells that are not grounded since the last grounded cell; a start that is not grounded may only drop
		int32 Gap = Path.Num() > 0 && FVoxelCaveRoute::IsGrounded(Path[0], Clearance, Support, IsOpen) ? 0 : MaxGap;
		for (int32 Index = 1; Index < Path.Num(); ++Index)
		{
			const FIntVector Step = Path[Index] - Path[Index - 1];
			if (FVoxelCaveRoute::IsGrounded(Path[Index], Clearance, Support, IsOpen))
			{
				Gap = 0;
				continue;
			}
			Gap += Step.Z == 0 ? 1 : 0;
			if (Step.Z > 0 || Gap > MaxGap)
			{
				OutWhy = FString::Printf(TEXT("step %d to (%d, %d, %d)"), Index, Path[Index].X, Path[Index].Y, Path[Index].Z);
				return false;
			}
		}
		return true;
	}

	/**
	 * The bridge field (one cell across, Y 0): a corridor at Z 0 from X 0 to 9 with rock under it; a cavern X 10 to 19,
	 * Z -20 to 0; a far corridor X 20 to 30 at Z 0; a stair down from X 31 (a level and a down step each, to (55, 0, -25),
	 * the lowest cell); a tunnel at Z -20 from the cavern's floor to the stair at X 50, with a bump up one cell at X 35 so
	 * its way is longer than the crossing's.
	 */
	FRouteField MakeBridge()
	{
		FRouteField Field;
		AddRow(Field, 0, 9, 0);
		Field.AddBox(FIntVector(10, 0, -20), FIntVector(19, 0, 0));
		AddRow(Field, 20, 30, 0);
		for (int32 S = 1; S <= 25; ++S)
		{
			Field.Open.Add(FIntVector(30 + S, 0, 1 - S));
			Field.Open.Add(FIntVector(30 + S, 0, -S));
		}
		AddRow(Field, 20, 49, -20);
		Field.Open.Remove(FIntVector(35, 0, -20));
		AddRow(Field, 34, 36, -19);
		return Field;
	}

	/**
	 * A stair of N steps rising from (0, 0, 0): step s has a tread of two cells at Z s x Riser (X 2s and 2s+1) and a
	 * riser of Riser cells over X 2s+1. Past the top tread a well at X 2N+2 drops from the top's Z to Z -5.
	 */
	FRouteField MakeStair(int32 Steps, int32 Riser)
	{
		FRouteField Field;
		for (int32 S = 0; S <= Steps; ++S)
		{
			AddRow(Field, 2 * S, 2 * S + 1, S * Riser);
			if (S < Steps)
			{
				Field.AddBox(FIntVector(2 * S + 1, 0, S * Riser), FIntVector(2 * S + 1, 0, S * Riser + Riser));
			}
		}
		Field.AddBox(FIntVector(2 * Steps + 2, 0, -5), FIntVector(2 * Steps + 2, 0, Steps * Riser));
		return Field;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportGroundedTest, "VoxelWorlds.Generation.Caves.Route.Support.Grounded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportGroundedTest::RunTest(const FString& Parameters)
{
	// Open everywhere over a floor; the cell at Z 0 with clearance 1 has its cube's lowest cells at Z -1
	auto Over = [](int32 FloorTopZ) { return [FloorTopZ](const FIntVector& C) { return C.Z > FloorTopZ; }; };
	const FIntVector Cell(0, 0, 0);
	auto Directly = Over(-2);
	auto OneLower = Over(-3);
	auto ThreeLower = Over(-5);
	TestTrue(TEXT("the floor directly under the cube, support 1"), FVoxelCaveRoute::IsGrounded(Cell, 1, 1, Directly));
	TestTrue(TEXT("the floor directly under the cube, support 2"), FVoxelCaveRoute::IsGrounded(Cell, 1, 2, Directly));
	TestFalse(TEXT("the floor one lower, support 1"), FVoxelCaveRoute::IsGrounded(Cell, 1, 1, OneLower));
	TestTrue(TEXT("the floor one lower, support 2"), FVoxelCaveRoute::IsGrounded(Cell, 1, 2, OneLower));
	TestFalse(TEXT("the floor three lower, support 2"), FVoxelCaveRoute::IsGrounded(Cell, 1, 2, ThreeLower));
	TestFalse(TEXT("support 0 grounds nothing"), FVoxelCaveRoute::IsGrounded(Cell, 1, 0, Directly));
	TestTrue(TEXT("clearance 0: the floor right under the cell"), FVoxelCaveRoute::IsGrounded(Cell, 0, 1, Over(-1)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportBridgeTest, "VoxelWorlds.Generation.Caves.Route.Support.Bridge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportBridgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FRouteField Field = MakeBridge();
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.BoxMin = FIntVector(-10, -10, -40);
	Params.BoxMax = FIntVector(70, 10, 10);
	const FIntVector Lowest(55, 0, -25);

	const FVoxelCaveRouteResult Free = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("without the rule: the lowest cell"), Free.Deepest, Lowest);
	TestTrue(TEXT("without the rule: the path crosses the cavern in the air"), Free.Path.Contains(FIntVector(15, 0, 0)));
	TestEqual(TEXT("without the rule: the shortest path"), Free.Path.Num(), 55 + 25 + 1);

	Params.SupportCells = 2;
	const FVoxelCaveRouteResult Held = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("with the rule: the lowest cell is reached"), Held.Deepest, Lowest);
	TestTrue(TEXT("with the rule: the path ends at it"), Held.Path.Num() > 0 && Held.Path.Last() == Lowest);
	TestFalse(TEXT("with the rule: no level step over the cavern's air"), Held.Path.Contains(FIntVector(11, 0, 0)) || Held.Path.Contains(FIntVector(15, 0, 0)));
	// The floor's cells at Z -20 and the ones over them at Z -19 are both grounded (SupportCells 2): either may be walked
	TestTrue(TEXT("with the rule: the path walks the cavern's floor"), Held.Path.Contains(FIntVector(15, 0, -20)) || Held.Path.Contains(FIntVector(15, 0, -19)));
	TestTrue(TEXT("with the rule: the path takes the tunnel's bump"), Held.Path.Contains(FIntVector(35, 0, -19)));
	TestTrue(TEXT("with the rule: every step a face neighbour"), FaceSteps(Held.Path));
	FString Why;
	TestTrue(TEXT("with the rule: every level or upward step lands on a grounded cell or steps off one"), FollowsSupport(Held.Path, 0, 2, Open, Why));
	if (!Why.IsEmpty())
	{
		AddError(Why);
	}
	TestTrue(TEXT("with the rule: the drop into the cavern (to Z -19 or -20) is the longest fall"), Held.LongestFallCells == 19 || Held.LongestFallCells == 20);
	TestTrue(TEXT("with the rule: grounded cells counted"), Held.Grounded > 0 && Held.Grounded < Held.Reached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportPitTest, "VoxelWorlds.Generation.Caves.Route.Support.Pit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportPitTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A corridor X 0 to 5 at Z 0; a pit X 6 to 8 from Z 0 down to its floor at Z -6; past it a corridor X 9 to 14 at Z 0
	// and a well at X 15 down to Z -10: the deepest place, reachable only by climbing out of the pit
	FRouteField Field;
	AddRow(Field, 0, 5, 0);
	Field.AddBox(FIntVector(6, 0, -6), FIntVector(8, 0, 0));
	AddRow(Field, 9, 14, 0);
	Field.AddBox(FIntVector(15, 0, -10), FIntVector(15, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.BoxMin = FIntVector(-10, -10, -20);
	Params.BoxMax = FIntVector(30, 10, 10);

	const FVoxelCaveRouteResult Free = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("without the rule: the well's bottom"), Free.Deepest, FIntVector(15, 0, -10));

	Params.SupportCells = 2;
	const FVoxelCaveRouteResult Held = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("with the rule: the pit's floor is the deepest"), Held.Deepest.Z, -6);
	TestTrue(TEXT("with the rule: the deepest cell is in the pit"), Held.Deepest.X >= 6 && Held.Deepest.X <= 8);
	FString Why;
	TestTrue(TEXT("with the rule: the path follows it"), FollowsSupport(Held.Path, 0, 2, Open, Why));
	const FVoxelCaveRouteResult Top = FVoxelCaveRoute::Search(Params, Open, [](const FIntVector& C) { return C == FIntVector(8, 0, 0); });
	TestFalse(TEXT("with the rule: the shaft's far top is not reached"), Top.bGoalReached);
	const FVoxelCaveRouteResult Far = FVoxelCaveRoute::Search(Params, Open, [](const FIntVector& C) { return C.X >= 9; });
	TestFalse(TEXT("with the rule: nothing past the pit is reached"), Far.bGoalReached);
	Params.SupportCells = 0;
	const FVoxelCaveRouteResult FreeTop = FVoxelCaveRoute::Search(Params, Open, [](const FIntVector& C) { return C == FIntVector(8, 0, 0); });
	TestTrue(TEXT("without the rule: the shaft's far top is reached"), FreeTop.bGoalReached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportStairTest, "VoxelWorlds.Generation.Caves.Route.Support.Stair",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportStairTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 2;
	Params.BoxMin = FIntVector(-20, -10, -30);
	Params.BoxMax = FIntVector(40, 10, 30);
	for (const int32 Riser : { 1, 2 })
	{
		constexpr int32 Steps = 5;
		FRouteField Field = MakeStair(Steps, Riser);
		const FIntVector Top(2 * Steps + 1, 0, Steps * Riser);
		// Up: from the bottom tread, over the top and down the well past it
		auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
		const FVoxelCaveRouteResult Up = FVoxelCaveRoute::Search(Params, Open);
		const bool bUp = Up.Deepest == FIntVector(2 * Steps + 2, 0, -5);
		TestTrue(*FString::Printf(TEXT("risers of %d: walked up %s"), Riser, Riser == 1 ? TEXT("to the well") : TEXT("not")), bUp == (Riser == 1));
		FString Why;
		TestTrue(*FString::Printf(TEXT("risers of %d: the way up follows the rule"), Riser), FollowsSupport(Up.Path, 0, 2, Open, Why));
		// Down: from the top tread to the bottom, the well closed off
		FRouteField Down = Field;
		Down.RemoveBox(FIntVector(2 * Steps + 2, 0, -5), FIntVector(2 * Steps + 2, 0, Steps * Riser));
		auto OpenDown = [&Down, Top](const FIntVector& C) { return Down.Open.Contains(C + Top); };
		const FVoxelCaveRouteResult Walked = FVoxelCaveRoute::Search(Params, OpenDown);
		TestEqual(*FString::Printf(TEXT("risers of %d: walked down to the bottom tread"), Riser), (Walked.Deepest + Top).Z, 0);
		TestTrue(*FString::Printf(TEXT("risers of %d: the way down follows the rule"), Riser), FollowsSupport(Walked.Path, 0, 2, OpenDown, Why));
		if (Riser == 1)
		{
			TestEqual(TEXT("risers of 1: a stair walked down is no fall"), Walked.LongestFallCells, 0);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportFallTest, "VoxelWorlds.Generation.Caves.Route.Support.Fall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportFallTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// The start at the top of a shaft of ten cells down to a floor (the cell at Z -10 stands on rock at Z -11)
	FRouteField Field;
	Field.AddBox(FIntVector(0, 0, -10), FIntVector(0, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.SupportCells = 2;
	const FVoxelCaveRouteResult All = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("no limit: the floor"), All.Deepest.Z, -10);
	TestEqual(TEXT("no limit: a fall of ten"), All.LongestFallCells, 10);
	Params.MaxFallCells = 5;
	const FVoxelCaveRouteResult Five = FVoxelCaveRoute::Search(Params, Open);
	TestTrue(TEXT("MaxFallCells 5: the floor is not reached"), Five.Deepest.Z > -10);
	TestTrue(TEXT("MaxFallCells 5: the path falls at most five"), Five.LongestFallCells <= 5);
	Params.MaxFallCells = 10;
	const FVoxelCaveRouteResult Ten = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("MaxFallCells 10: the floor"), Ten.Deepest.Z, -10);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportOffTest, "VoxelWorlds.Generation.Caves.Route.Support.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// The bridge field, where the rule changes the answer: without it the path crosses the cavern in the air
	FRouteField A = MakeBridge();
	FRouteField B = MakeBridge();
	FVoxelCaveRouteParams Defaults;
	Defaults.Clearance = 0;
	Defaults.BoxMin = FIntVector(-10, -10, -40);
	Defaults.BoxMax = FIntVector(70, 10, 10);
	const FVoxelCaveRouteResult Default = FVoxelCaveRoute::Search(Defaults, [&A](const FIntVector& C) { return A.IsOpen(C); });
	FVoxelCaveRouteParams Params = Defaults;
	Params.SupportCells = 0;
	Params.MaxFallCells = 0;
	const FVoxelCaveRouteResult Off = FVoxelCaveRoute::Search(Params, [&B](const FIntVector& C) { return B.IsOpen(C); });
	TestEqual(TEXT("deepest"), Off.Deepest, FIntVector(55, 0, -25));
	TestTrue(TEXT("SupportCells 0: the path crosses the cavern in the air"), Off.Path.Contains(FIntVector(15, 0, 0)));
	TestEqual(TEXT("SupportCells 0: the shortest path"), Off.Path.Num(), 55 + 25 + 1);
	TestTrue(TEXT("the same path as the defaults"), Off.Path == Default.Path);
	TestEqual(TEXT("the same nodes"), Off.NodesPopped, Default.NodesPopped);
	TestEqual(TEXT("the same reached"), Off.Reached, Default.Reached);
	TestEqual(TEXT("the same cells asked"), A.Asks.Num(), B.Asks.Num());
	TestEqual(TEXT("no grounded count without the rule"), Off.Grounded, 0);

	// The rule on: another answer on the same field, so the two runs above are the rule off and not a field it leaves alone
	FRouteField C = MakeBridge();
	Params.SupportCells = 2;
	const FVoxelCaveRouteResult On = FVoxelCaveRoute::Search(Params, [&C](const FIntVector& Cell) { return C.IsOpen(Cell); });
	TestFalse(TEXT("SupportCells 2: no crossing in the air"), On.Path.Contains(FIntVector(15, 0, 0)));
	TestTrue(TEXT("SupportCells 2: another path"), On.Path != Off.Path);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportDeepestTest, "VoxelWorlds.Generation.Caves.Route.Support.Deepest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportDeepestTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A floor at Z 0 from X -5 to 5 whose centre column (X 0) is open to the box's bottom (Z -40), and a dip past X 5
	// (X 6 open down to Z -2 on rock): the lowest reached cells are in the column, not grounded; the dip's bottom is
	FRouteField Field;
	AddRow(Field, -5, 5, 0);
	Field.AddBox(FIntVector(0, 0, -40), FIntVector(0, 0, 0));
	Field.AddBox(FIntVector(6, 0, -2), FIntVector(6, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C + FIntVector(-5, 0, 0)); };
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.SupportCells = 2;
	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("the deepest grounded cell"), Result.Deepest + FIntVector(-5, 0, 0), FIntVector(6, 0, -2));
	TestTrue(TEXT("the column's cells are reached too"), Result.Reached > 40);
	TestTrue(TEXT("the path ends at the deepest cell"), Result.Path.Num() > 0 && Result.Path.Last() == Result.Deepest);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportGapTest, "VoxelWorlds.Generation.Caves.Route.Support.Gap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportGapTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A floor at Z 0 from X 0 to 9 (rock under it); a gap X 10 and 11 open down to a pit's floor at Z -10; the floor
	// again from X 12 to 20; a well at X 21 down to Z -15, the deepest place
	FRouteField Field;
	AddRow(Field, 0, 20, 0);
	Field.AddBox(FIntVector(10, 0, -10), FIntVector(11, 0, 0));
	Field.AddBox(FIntVector(21, 0, -15), FIntVector(21, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 1;
	Params.BoxMin = FIntVector(-10, -10, -30);
	Params.BoxMax = FIntVector(40, 10, 10);
	FString Why;

	Params.MaxGapCells = 1;
	const FVoxelCaveRouteResult One = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("MaxGapCells 1: the pit's floor"), One.Deepest.Z, -10);
	TestTrue(TEXT("MaxGapCells 1: the path follows the rule"), FollowsSupport(One.Path, 0, 1, Open, Why, 1));

	Params.MaxGapCells = 2;
	const FVoxelCaveRouteResult Two = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("MaxGapCells 2: the well's bottom past the gap"), Two.Deepest, FIntVector(21, 0, -15));
	TestTrue(TEXT("MaxGapCells 2: the gap is strided at Z 0"), Two.Path.Contains(FIntVector(11, 0, 0)) && Two.Path.Contains(FIntVector(12, 0, 0)));
	TestTrue(TEXT("MaxGapCells 2: the path follows the rule"), FollowsSupport(Two.Path, 0, 1, Open, Why, 2));
	TestFalse(TEXT("MaxGapCells 2 does not follow MaxGapCells 1"), FollowsSupport(Two.Path, 0, 1, Open, Why, 1));

	// A gap three across is not strided with 2
	Field.AddBox(FIntVector(12, 0, -10), FIntVector(12, 0, 0));
	const FVoxelCaveRouteResult Wide = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("a gap of three, MaxGapCells 2: the pit's floor"), Wide.Deepest.Z, -10);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportOneCellTest, "VoxelWorlds.Generation.Caves.Route.Support.OneCell",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportOneCellTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	constexpr int32 Steps = 5;
	FRouteField Field = MakeStair(Steps, 1);
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 1;
	Params.BoxMin = FIntVector(-20, -10, -30);
	Params.BoxMax = FIntVector(40, 10, 30);

	// Up: from the bottom tread no step up is taken; the deepest grounded cell is a cell of the bottom tread
	const FVoxelCaveRouteResult Up = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("support 1: the stair is not climbed (the deepest stays on the bottom tread)"), Up.Deepest.Z, 0);
	TestTrue(TEXT("support 1: the well past the top is not reached"), !Up.Path.Contains(FIntVector(2 * Steps + 2, 0, -5)));
	bool bClimbs = false;
	for (int32 Index = 1; Index < Up.Path.Num(); ++Index)
	{
		bClimbs = bClimbs || Up.Path[Index].Z > Up.Path[Index - 1].Z;
	}
	TestFalse(TEXT("support 1: no step up on the path"), bClimbs);

	// Down: from the top tread to the bottom, the well closed off
	const FIntVector Top(2 * Steps + 1, 0, Steps);
	FRouteField Down = Field;
	Down.RemoveBox(FIntVector(2 * Steps + 2, 0, -5), FIntVector(2 * Steps + 2, 0, Steps));
	auto OpenDown = [&Down, Top](const FIntVector& C) { return Down.Open.Contains(C + Top); };
	const FVoxelCaveRouteResult Walked = FVoxelCaveRoute::Search(Params, OpenDown);
	TestEqual(TEXT("support 1: walked down to the bottom tread"), (Walked.Deepest + Top).Z, 0);
	FString Why;
	TestTrue(TEXT("support 1: the way down follows the rule"), FollowsSupport(Walked.Path, 0, 1, OpenDown, Why));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportPathObeysTest, "VoxelWorlds.Generation.Caves.Route.Support.PathObeys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportPathObeysTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A corridor at Z 0 (rock under it) from X 0 to 10 broken by a pit at X 4 and 5 down to Z -4; a well at X 10 down to
	// Z -10, the deepest place; a detour on the floor round the pit: (3, 0..8), (3..6, 8), (6, 8..0). The pit's top cells
	// are reached (stepped off from either side), so the reached cells admit the straight crossing, shorter by 16 steps,
	// which strides two cells of air
	FRouteField Field;
	AddRow(Field, 0, 10, 0);
	Field.AddBox(FIntVector(4, 0, -4), FIntVector(5, 0, 0));
	Field.AddBox(FIntVector(10, 0, -10), FIntVector(10, 0, 0));
	Field.AddBox(FIntVector(3, 0, 0), FIntVector(3, 8, 0));
	Field.AddBox(FIntVector(3, 8, 0), FIntVector(6, 8, 0));
	Field.AddBox(FIntVector(6, 0, 0), FIntVector(6, 8, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 2;
	Params.BoxMin = FIntVector(-10, -10, -20);
	Params.BoxMax = FIntVector(20, 20, 10);

	const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("the well's bottom"), Result.Deepest, FIntVector(10, 0, -10));
	// Every open cell is reached under the rule: the pit's top cells (stepped onto from the corridor, not grounded) among them
	TestEqual(TEXT("every open cell is reached, the pit's top cells among them"), Result.Reached, Field.Open.Num());
	FString Why;
	TestTrue(TEXT("the returned path obeys the rule"), FollowsSupport(Result.Path, 0, 2, Open, Why));
	if (!Why.IsEmpty())
	{
		AddError(Why);
	}
	TestEqual(TEXT("the path is the detour (36 steps)"), Result.Path.Num(), 37);
	TestFalse(TEXT("the path does not cross the pit"), Result.Path.Contains(FIntVector(4, 0, 0)) && Result.Path.Contains(FIntVector(5, 0, 0)));

	Params.SupportCells = 0;
	const FVoxelCaveRouteResult Free = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("without the rule: the straight crossing (20 steps)"), Free.Path.Num(), 21);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportGoalGroundedTest, "VoxelWorlds.Generation.Caves.Route.Support.GoalGrounded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportGoalGroundedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A shaft one cell across from the start down to Z -10 (rock at Z -11): only the bottom cell is grounded
	FRouteField Field;
	Field.AddBox(FIntVector(0, 0, -10), FIntVector(0, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.SupportCells = 1;
	auto FiveDown = [](const FIntVector& C) { return C.Z <= -5; };

	const FVoxelCaveRouteResult Held = FVoxelCaveRoute::Search(Params, Open, FiveDown);
	TestTrue(TEXT("with the rule: the goal is reached"), Held.bGoalReached);
	TestEqual(TEXT("with the rule: at the grounded floor, not the first cell five down"), Held.Deepest, FIntVector(0, 0, -10));
	TestTrue(TEXT("with the rule: the path ends there"), Held.Path.Num() > 0 && Held.Path.Last() == FIntVector(0, 0, -10));

	Params.SupportCells = 0;
	const FVoxelCaveRouteResult Free = FVoxelCaveRoute::Search(Params, Open, FiveDown);
	TestEqual(TEXT("without the rule: the first cell five down"), Free.Deepest, FIntVector(0, 0, -5));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportDropKeepsGapTest, "VoxelWorlds.Generation.Caves.Route.Support.DropKeepsGap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportDropKeepsGapTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A floor at Z 0 from X 0 to 9 (rock under it); X 10 open from Z 0 down to a pit's floor at Z -10, X 11 from Z -1
	// down to it (rock at (11, 0, 0)); a lower floor at Z -1 from X 12 to 20 (rock under it); a well at X 21 from Z -1
	// down to Z -15, the deepest place. The way to the lower floor steps off the floor onto (10, 0, 0), down to
	// (10, 0, -1) and level onto (11, 0, -1): two steps over air, one of them after a step down
	FRouteField Field;
	AddRow(Field, 0, 9, 0);
	Field.AddBox(FIntVector(10, 0, -10), FIntVector(10, 0, 0));
	Field.AddBox(FIntVector(11, 0, -10), FIntVector(11, 0, -1));
	AddRow(Field, 12, 20, -1);
	Field.AddBox(FIntVector(21, 0, -15), FIntVector(21, 0, -1));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 1;
	Params.BoxMin = FIntVector(-10, -10, -30);
	Params.BoxMax = FIntVector(40, 10, 10);
	FString Why;

	Params.MaxGapCells = 1;
	const FVoxelCaveRouteResult One = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("MaxGapCells 1: the step down keeps the count, the pit's floor"), One.Deepest.Z, -10);
	TestTrue(TEXT("MaxGapCells 1: the deepest cell is in the pit"), One.Deepest.X == 10 || One.Deepest.X == 11);
	TestTrue(TEXT("MaxGapCells 1: the path follows the rule"), FollowsSupport(One.Path, 0, 1, Open, Why, 1));

	Params.MaxGapCells = 2;
	const FVoxelCaveRouteResult Two = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("MaxGapCells 2: the well's bottom past the lower floor"), Two.Deepest, FIntVector(21, 0, -15));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteSupportUngroundedStartTest, "VoxelWorlds.Generation.Caves.Route.Support.UngroundedStart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteSupportUngroundedStartTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// Columns at X 0 (the start's) and X 1 open from Z 0 to the box's bottom (no floor the search knows: never grounded);
	// a floor at Z 0 from X 2 to 4 (rock under it); a well at X 5 from Z 0 down to Z -10. From the start the floor is a
	// level step over (1, 0, 0), air
	FRouteField Field;
	Field.AddBox(FIntVector(0, 0, -20), FIntVector(1, 0, 0));
	AddRow(Field, 2, 4, 0);
	Field.AddBox(FIntVector(5, 0, -10), FIntVector(5, 0, 0));
	auto Open = [&Field](const FIntVector& C) { return Field.Open.Contains(C); };
	FVoxelCaveRouteParams Params;
	Params.Clearance = 0;
	Params.SupportCells = 1;
	Params.MaxGapCells = 1;
	Params.BoxMin = FIntVector(-10, -10, -20);
	Params.BoxMax = FIntVector(20, 10, 10);

	const FVoxelCaveRouteResult Loose = FVoxelCaveRoute::Search(Params, Open);
	TestTrue(TEXT("an ungrounded start: found"), Loose.bStartFound);
	TestEqual(TEXT("an ungrounded start: its gap count is full, nothing grounded is reached"), Loose.Grounded, 0);
	TestEqual(TEXT("an ungrounded start: the deepest is the start"), Loose.Deepest, FIntVector::ZeroValue);
	TestFalse(TEXT("an ungrounded start: no level step over air onto (1, 0, 0)"), Loose.Path.Contains(FIntVector(1, 0, 0)));

	// The start grounded (the cell under it closed): the level step over air is taken, the floor and the well reached
	Field.Open.Remove(FIntVector(0, 0, -1));
	const FVoxelCaveRouteResult Held = FVoxelCaveRoute::Search(Params, Open);
	TestEqual(TEXT("a grounded start: the well's bottom"), Held.Deepest, FIntVector(5, 0, -10));
	return true;
}

namespace VoxelCaveRouteTests
{
	/** The pawn's capsule, in world units */
	constexpr double PawnRadius = 34.0;
	constexpr double PawnHalfHeight = 88.0;

	/**
	 * Whether a cell's centre, as an offset from cell (0,0,0), lies in the vertical capsule standing on that cell's bottom
	 * face and centred on its axis: within the radius of the segment between the two caps' centres.
	 */
	bool InCapsule(const FIntVector& Offset, double Radius, double HalfHeight, double Grid)
	{
		const double X = Offset.X * Grid;
		const double Y = Offset.Y * Grid;
		const double Z = Offset.Z * Grid;
		const double Bottom = -0.5 * Grid;
		const FVector3d Low(0.0, 0.0, Bottom + Radius);
		const FVector3d High(0.0, 0.0, Bottom + 2.0 * HalfHeight - Radius);
		const FVector3d Point(X, Y, Z);
		// Within the radius of the cylinder's axis between the caps, or of either cap's centre
		const bool bInCylinder = Z >= Low.Z && Z <= High.Z && X * X + Y * Y <= Radius * Radius;
		return bInCylinder || FVector3d::DistSquared(Point, Low) <= Radius * Radius || FVector3d::DistSquared(Point, High) <= Radius * Radius;
	}

	/** @return The search's parameters in cells for a grid: the capsule, the support and gap of 1.5 m and a fall of 1 m counted since the ground */
	FVoxelCaveRouteParams PawnParams(double Grid, int32 BoxCells)
	{
		auto Cells = [Grid](double Metres) { return FMath::Max(1, FMath::RoundToInt(Metres * 100.0 / Grid)); };
		FVoxelCaveRouteParams Params;
		Params.Clearance = 0;
		Params.ClearanceCells = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, Grid);
		Params.BoxMin = FIntVector(-BoxCells, -BoxCells, -BoxCells);
		Params.BoxMax = FIntVector(BoxCells, BoxCells, BoxCells);
		// A support of one cell allows no climb: the console raises it to two, as here
		Params.SupportCells = FMath::Max(2, Cells(1.5));
		Params.MaxGapCells = Cells(1.5);
		Params.MaxFallCells = Cells(1.0);
		Params.bFallSinceGrounded = true;
		return Params;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteCapsuleTest, "VoxelWorlds.Generation.Caves.Route.Capsule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteCapsuleTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// The cells by the definition: at grid 25 five columns ((0,0), (+-1,0), (0,+-1); (1,1) lies 35.4 off the axis) of seven
	// cells (centres 0 to 150 over a bottom face at -12.5; the top is at 163.5); at grid 50 one column of four (the top at
	// 151, the centre at 150 inside); at grid 75 one column of two (the top at 138.5, the centre at 150 outside)
	const TPair<double, int32> Expected[] = { { 25.0, 35 }, { 50.0, 4 }, { 75.0, 2 } };
	for (const TPair<double, int32>& Grid : Expected)
	{
		const TArray<FIntVector> Cells = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, Grid.Key);
		TestEqual(*FString::Printf(TEXT("grid %.0f: the cell count"), Grid.Key), Cells.Num(), Grid.Value);
		TestTrue(*FString::Printf(TEXT("grid %.0f: the cell itself is included"), Grid.Key), Cells.Contains(FIntVector::ZeroValue));
		const TSet<FIntVector> Set(Cells);
		TestEqual(*FString::Printf(TEXT("grid %.0f: no cell twice"), Grid.Key), Set.Num(), Cells.Num());
		// The box about the capsule, one cell wider each way than it reaches
		const int32 Side = FMath::CeilToInt(PawnRadius / Grid.Key) + 1;
		const int32 Top = FMath::CeilToInt(2.0 * PawnHalfHeight / Grid.Key) + 1;
		int32 Wrong = 0;
		for (int32 Z = -2; Z <= Top; ++Z)
		{
			for (int32 Y = -Side; Y <= Side; ++Y)
			{
				for (int32 X = -Side; X <= Side; ++X)
				{
					const FIntVector Offset(X, Y, Z);
					if (Set.Contains(Offset) != InCapsule(Offset, PawnRadius, PawnHalfHeight, Grid.Key))
					{
						++Wrong;
						AddError(FString::Printf(TEXT("grid %.0f: (%d, %d, %d) %s"), Grid.Key, X, Y, Z,
							Set.Contains(Offset) ? TEXT("returned, its centre outside the capsule") : TEXT("left out, its centre inside the capsule")));
					}
				}
			}
		}
		TestEqual(*FString::Printf(TEXT("grid %.0f: the cells are those whose centres lie in the capsule"), Grid.Key), Wrong, 0);
	}

	// Corridors along X at grid 25 over a rock floor (the cells at Z 0 stand on it): Y from -1 for Width cells, Z from 0
	// for Height cells
	auto Corridor = [](int32 Width, int32 Height)
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-2, -1, 0), FIntVector(30, -1 + Width - 1, Height - 1));
		FVoxelCaveRouteParams Params = SmallParams(0);
		Params.ClearanceCells = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, 25.0);
		Params.SupportCells = 6;
		return FVoxelCaveRoute::Search(Params, [&Field](const FIntVector& C) { return Field.IsOpen(C); },
			[](const FIntVector& C) { return C.X >= 28; });
	};
	const FVoxelCaveRouteResult Wide = Corridor(3, 8);
	TestTrue(TEXT("0.75 m wide, 2 m high: the start is found"), Wide.bStartFound);
	TestTrue(TEXT("0.75 m wide, 2 m high: passed end to end"), Wide.bGoalReached);
	TestTrue(TEXT("0.75 m wide, 2 m high: the path ends at the far end"), Wide.Path.Num() > 0 && Wide.Path.Last().X >= 28);
	TestFalse(TEXT("0.5 m wide: not passed"), Corridor(2, 8).bGoalReached);
	TestFalse(TEXT("1.5 m high: not passed"), Corridor(3, 6).bGoalReached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteFallSinceGroundedTest, "VoxelWorlds.Generation.Caves.Route.FallSinceGrounded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteFallSinceGroundedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FVoxelCaveRouteParams Params = SmallParams(0);
	Params.SupportCells = 1;
	Params.MaxGapCells = 2;
	Params.MaxFallCells = 4;
	Params.bFallSinceGrounded = true;
	auto Reaches = [&Params](const FRouteField& Field, const FIntVector& Goal, int32* OutLongestFall = nullptr)
	{
		const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [&Field](const FIntVector& C) { return Field.Open.Contains(C); },
			[Goal](const FIntVector& C) { return C == Goal; });
		if (OutLongestFall)
		{
			*OutLongestFall = Result.LongestFallCells;
		}
		return Result.bGoalReached;
	};

	// A floor at Z 0 from X 0 to 4 (rock under it), and at X 5 a drop to a floor Drop cells down
	for (const int32 Drop : { 4, 5 })
	{
		FRouteField Field;
		AddRow(Field, 0, 4, 0);
		Field.AddBox(FIntVector(5, 0, -Drop), FIntVector(5, 0, 0));
		TestTrue(*FString::Printf(TEXT("a drop of %d: taken only within 4"), Drop), Reaches(Field, FIntVector(5, 0, -Drop)) == (Drop <= 4));
	}

	// The floor at Z 0, then at X 5 a column open to the box's bottom (no floor the search knows), and at X 6 a column from
	// Z -2 down to a floor Lower cells further: off the edge, 2 down, a level stride over air onto X 6, and Lower down
	for (const int32 Lower : { 2, 3 })
	{
		FRouteField Field;
		AddRow(Field, 0, 4, 0);
		Field.AddBox(FIntVector(5, 0, -40), FIntVector(5, 0, 0));
		Field.AddBox(FIntVector(6, 0, -2 - Lower), FIntVector(6, 0, -2));
		const FIntVector Floor(6, 0, -2 - Lower);
		int32 Longest = 0;
		Params.bFallSinceGrounded = true;
		const bool bSince = Reaches(Field, Floor, &Longest);
		TestTrue(*FString::Printf(TEXT("2 down, a stride, %d down: a fall of %d since the ground, taken only within 4"), Lower, 2 + Lower), bSince == (2 + Lower <= 4));
		if (bSince)
		{
			TestEqual(TEXT("2 down, a stride, 2 down: the longest fall since the ground is 4"), Longest, 4);
		}
		Params.bFallSinceGrounded = false;
		TestTrue(*FString::Printf(TEXT("2 down, a stride, %d down: without the flag the level step ends the run, taken"), Lower), Reaches(Field, Floor));
		Params.bFallSinceGrounded = true;
	}

	// A stair of twelve one-cell risers walked down from its top tread, each step onto a grounded cell, with a fall of 1
	{
		constexpr int32 Steps = 12;
		FRouteField Field = MakeStair(Steps, 1);
		const FIntVector Top(2 * Steps + 1, 0, Steps);
		Field.RemoveBox(FIntVector(2 * Steps + 2, 0, -5), FIntVector(2 * Steps + 2, 0, Steps));
		FVoxelCaveRouteParams StairParams = Params;
		StairParams.MaxFallCells = 1;
		StairParams.MaxGapCells = 1;
		const FVoxelCaveRouteResult Walked = FVoxelCaveRoute::Search(StairParams, [&Field, Top](const FIntVector& C) { return Field.Open.Contains(C + Top); });
		TestEqual(TEXT("a stair of twelve: walked down to the bottom tread"), (Walked.Deepest + Top).Z, 0);
		TestTrue(TEXT("a stair of twelve: no fall over 1"), Walked.LongestFallCells <= 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteTubeStartTest, "VoxelWorlds.Generation.Caves.Route.TubeStart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteTubeStartTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// A tube 4 m across from the origin along +X, falling at the entrances' default descent of 30 degrees, 25 m long: a
	// point is open within its radius of the axis segment. Cells are the grid's lattice in world units from the origin
	constexpr double Radius = 200.0;
	constexpr double Length = 2500.0;
	const double Angle = FMath::DegreesToRadians(30.0);
	const FVector3d Direction(FMath::Cos(Angle), 0.0, -FMath::Sin(Angle));
	auto AxisAt = [&Direction](double T) { return Direction * T; };
	auto InTube = [&Direction, Length](const FVector3d& Point)
	{
		const double T = FMath::Clamp(FVector3d::DotProduct(Point, Direction), 0.0, Length);
		return FVector3d::DistSquared(Point, Direction * T) <= Radius * Radius;
	};
	const double Along[] = { 200.0, 400.0, 600.0 };

	for (const double Grid : { 25.0, 50.0, 60.0, 75.0 })
	{
		auto CellOf = [Grid](const FVector3d& Point)
		{
			return FIntVector(FMath::RoundToInt(Point.X / Grid), FMath::RoundToInt(Point.Y / Grid), FMath::RoundToInt(Point.Z / Grid));
		};
		auto IsOpen = [&InTube, Grid](const FIntVector& C) { return InTube(FVector3d(C) * Grid); };
		const FVoxelCaveRouteParams Params = PawnParams(Grid, FMath::CeilToInt(3000.0 / Grid));
		const int32 LeaveCells = FMath::CeilToInt(200.0 / Grid);

		// On the floor (the axis less the radius) plus one cell, and on the axis
		TArray<FIntVector> FloorStarts;
		TArray<FIntVector> AxisStarts;
		for (const double T : Along)
		{
			FloorStarts.Add(CellOf(AxisAt(T) - FVector3d(0.0, 0.0, Radius)) + FIntVector(0, 0, 1));
			AxisStarts.Add(CellOf(AxisAt(T)));
		}
		int32 FloorIndex = INDEX_NONE;
		const FVoxelCaveRouteResult Floor = FVoxelCaveRoute::SearchFromStarts(Params, FloorStarts, LeaveCells, IsOpen,
			[](const FIntVector&) { return false; }, FloorIndex);
		const bool bFloorLeaves = Floor.bStartFound && Floor.Start.Z - Floor.Deepest.Z >= LeaveCells;
		TestTrue(*FString::Printf(TEXT("grid %.0f: from the floor the route leaves its start by 2 m (start %s, deepest %s)"), Grid,
			*Floor.Start.ToString(), *Floor.Deepest.ToString()), bFloorLeaves);
		TestTrue(*FString::Printf(TEXT("grid %.0f: the start index names a start"), Grid), FloorStarts.IsValidIndex(FloorIndex));
		TestTrue(*FString::Printf(TEXT("grid %.0f: the path starts at the start taken"), Grid), Floor.Path.Num() > 0 && Floor.Path[0] == Floor.Start);

		int32 AxisIndex = INDEX_NONE;
		const FVoxelCaveRouteResult Axis = FVoxelCaveRoute::SearchFromStarts(Params, AxisStarts, LeaveCells, IsOpen,
			[](const FIntVector&) { return false; }, AxisIndex);
		const bool bAxisLeaves = Axis.bStartFound && Axis.Start.Z - Axis.Deepest.Z >= LeaveCells;
		TestTrue(*FString::Printf(TEXT("grid %.0f: from the axis the capsule's route leaves its start by 2 m too (start %s, deepest %s)"), Grid,
			*Axis.Start.ToString(), *Axis.Deepest.ToString()), bAxisLeaves);

		// The cube search (one cell each way, the fall a run in a row, as before the capsule) from the axis points, with a
		// fall of 1 m in cells, with none, and with one cell (the console's old fall=1, G420 (b)). On this straight tube the
		// cube and the axis start alone do not hold the search: with an honest fall it leaves at every grid. Only the fall
		// of one cell, 0.25 m at grid 25, holds it there (the start drops one cell and is left over air). This tube does not
		// reproduce G420 (d), seen at a 0.6 m grid on a relief tube (i=101) whose shape this one lacks
		const TPair<const TCHAR*, int32> Falls[] = { { TEXT("1 m"), FMath::Max(1, FMath::RoundToInt(100.0 / Grid)) }, { TEXT("no limit"), 0 }, { TEXT("one cell"), 1 } };
		for (const TPair<const TCHAR*, int32>& Fall : Falls)
		{
			FVoxelCaveRouteParams Cube = Params;
			Cube.ClearanceCells.Reset();
			Cube.Clearance = 1;
			Cube.MaxFallCells = Fall.Value;
			Cube.bFallSinceGrounded = false;
			int32 CubeIndex = INDEX_NONE;
			const FVoxelCaveRouteResult Old = FVoxelCaveRoute::SearchFromStarts(Cube, AxisStarts, LeaveCells, IsOpen,
				[](const FIntVector&) { return false; }, CubeIndex);
			const bool bOldLeaves = Old.bStartFound && Old.Start.Z - Old.Deepest.Z >= LeaveCells;
			const bool bOneCellFall = Fall.Value == 1 && FMath::RoundToInt(100.0 / Grid) > 1;
			AddInfo(FString::Printf(TEXT("grid %.0f: the cube from the axis, a fall of %s (%d cells): %s (start %s, deepest %s)"), Grid, Fall.Key, Fall.Value,
				bOldLeaves ? TEXT("leaves") : TEXT("does not leave"), *Old.Start.ToString(), *Old.Deepest.ToString()));
			if (!bOneCellFall)
			{
				TestTrue(*FString::Printf(TEXT("grid %.0f: the cube from the axis with a fall of %s leaves its start by 2 m (the cube and the axis start do not hold it)"),
					Grid, Fall.Key), bOldLeaves);
			}
			else if (Grid == 25.0)
			{
				TestFalse(TEXT("grid 25: the cube from the axis with a fall of one cell (0.25 m, G420 (b)) does not leave: the fall in cells holds it, not the cube"), bOldLeaves);
			}
		}
	}
	return true;
}

namespace VoxelCaveRouteTests
{
	/** The hold fields' extent: X from HoldMinX to HoldMaxX, Y each way HoldHalfY (the ledges their own), Z up to HoldTopZ */
	constexpr int32 HoldMinX = -4;
	constexpr int32 HoldMaxX = 36;
	constexpr int32 HoldHalfY = 5;
	constexpr int32 HoldTopZ = 12;
	/** A path's goal: a cell at this X or more */
	constexpr int32 HoldGoalX = 30;

	/**
	 * A field for the hold rule set, in its own frame: its open cells, the box they lie in (every cell of the field outside
	 * them closed), the start cell and the goal's row
	 */
	struct FHoldField
	{
		FString Name;
		FRouteField Field;
		FIntVector BoxMin = FIntVector::ZeroValue;
		FIntVector BoxMax = FIntVector::ZeroValue;
		FIntVector Start = FIntVector::ZeroValue;
		/** The row the goal must lie in; INDEX_NONE: any */
		int32 GoalY = INDEX_NONE;

		/** @return Whether a cell of the field's frame is open */
		bool IsOpen(const FIntVector& Cell) const { return Field.Open.Contains(Cell); }
	};

	/** @return A field open from Z 0 up over the whole box, closed under it: a flat floor, the box's bottom at MinZ */
	FHoldField MakeGround(const FString& Name, int32 MinZ)
	{
		FHoldField Hold;
		Hold.Name = Name;
		Hold.BoxMin = FIntVector(HoldMinX, -HoldHalfY, MinZ);
		Hold.BoxMax = FIntVector(HoldMaxX, HoldHalfY, HoldTopZ);
		Hold.Field.AddBox(FIntVector(HoldMinX, -HoldHalfY, 0), Hold.BoxMax);
		return Hold;
	}

	/** @return The flat floor with a trench across the way (every Y), X 10 to 17, Depth cells deep: its floor at Z -Depth - 1 */
	FHoldField MakeTrench(int32 Depth)
	{
		FHoldField Hold = MakeGround(FString::Printf(TEXT("a trench %d deep"), Depth), -Depth - 6);
		Hold.Field.AddBox(FIntVector(10, -HoldHalfY, -Depth), FIntVector(17, HoldHalfY, -1));
		return Hold;
	}

	/** @return The flat floor with a slot across the way from X 10, Width cells wide, 40 deep: its floor at Z -41 */
	FHoldField MakeSlot(int32 Width)
	{
		FHoldField Hold = MakeGround(FString::Printf(TEXT("a slot %d wide"), Width), -50);
		Hold.Field.AddBox(FIntVector(10, -HoldHalfY, -40), FIntVector(9 + Width, HoldHalfY, -1));
		return Hold;
	}

	/** @return The flat floor with a step up across the way at X 10, Height cells high: the floor from X 10 on at Z Height - 1 */
	FHoldField MakeStep(int32 Height)
	{
		FHoldField Hold = MakeGround(FString::Printf(TEXT("a step %d high"), Height), -4);
		Hold.Field.RemoveBox(FIntVector(10, -HoldHalfY, 0), FIntVector(HoldMaxX, HoldHalfY, Height - 1));
		return Hold;
	}

	/**
	 * @return A ledge along X: a wall at Y -1 (closed at every Z, the box's lowest row), the ledge Y 0 to Width - 1 with its
	 *         floor under Z 0, past it a drop six rows wide whose floor lies under Z -Drop. The start at (0, 1, 0), the
	 *         capsule's row nearest the wall
	 */
	FHoldField MakeLedge(int32 Width, int32 Drop)
	{
		FHoldField Hold;
		Hold.Name = FString::Printf(TEXT("a ledge %d wide over a drop of %d"), Width, Drop);
		Hold.BoxMin = FIntVector(HoldMinX, -1, -Drop - 4);
		Hold.BoxMax = FIntVector(HoldMaxX, Width + 5, HoldTopZ);
		Hold.Field.AddBox(FIntVector(HoldMinX, 0, 0), Hold.BoxMax);
		Hold.Field.AddBox(FIntVector(HoldMinX, Width, -Drop), FIntVector(HoldMaxX, Width + 5, -1));
		Hold.Start = FIntVector(0, 1, 0);
		return Hold;
	}

	/** @return The hold rule set at grid 25 with the pawn's capsule, no edge columns */
	FVoxelCaveRouteParams HoldRules()
	{
		FVoxelCaveRouteParams Params;
		Params.Clearance = 0;
		Params.ClearanceCells = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, 25.0);
		Params.SupportCells = 5;
		Params.StandCells = 2;
		Params.MaxGapCells = 2;
		Params.MaxFallCells = 4;
		Params.bFallSinceGrounded = true;
		return Params;
	}

	/** @return The hold rule set with the edge rule: the columns within 68 uu, an edge column's floor within 6 cells */
	FVoxelCaveRouteParams EdgeRules()
	{
		FVoxelCaveRouteParams Params = HoldRules();
		Params.EdgeColumns = FVoxelCaveRoute::MakeEdgeColumns(68.0, 25.0);
		Params.EdgeDepthCells = 6;
		return Params;
	}

	/** @return The reference line's rules at grid 25: support and gap of 6 cells, the same capsule and fall */
	FVoxelCaveRouteParams OldRules()
	{
		FVoxelCaveRouteParams Params = HoldRules();
		Params.SupportCells = 6;
		Params.StandCells = 0;
		Params.MaxGapCells = 6;
		return Params;
	}

	/** @return The search of a hold field from its start to its goal, the box the field's, every cell of the result in the field's frame */
	FVoxelCaveRouteResult SearchHold(const FHoldField& Hold, const FVoxelCaveRouteParams& Rules)
	{
		FVoxelCaveRouteParams Params = Rules;
		const FIntVector Origin = Hold.Start;
		Params.BoxMin = Hold.BoxMin - Origin;
		Params.BoxMax = Hold.BoxMax - Origin;
		const int32 GoalY = Hold.GoalY;
		FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params, [&Hold, Origin](const FIntVector& C) { return Hold.IsOpen(C + Origin); },
			[Origin, GoalY](const FIntVector& C)
			{
				const FIntVector Cell = C + Origin;
				return Cell.X >= HoldGoalX && (GoalY == INDEX_NONE || Cell.Y == GoalY);
			});
		Result.Start += Origin;
		Result.Deepest += Origin;
		for (FIntVector& Cell : Result.Path)
		{
			Cell += Origin;
		}
		return Result;
	}

	/** @return CheckPath of a path in a hold field's frame under a rule set */
	FVoxelCaveRouteCheck CheckHold(const FHoldField& Hold, const FVoxelCaveRouteParams& Rules, const TArray<FIntVector>& Path)
	{
		return FVoxelCaveRoute::CheckPath(Rules, Path, [&Hold](const FIntVector& C) { return Hold.IsOpen(C); });
	}

	/** @return A break's name, for messages */
	const TCHAR* BreakName(EVoxelCaveRouteBreak Why)
	{
		switch (Why)
		{
		case EVoxelCaveRouteBreak::None: return TEXT("None");
		case EVoxelCaveRouteBreak::NotAStep: return TEXT("NotAStep");
		case EVoxelCaveRouteBreak::NotPassable: return TEXT("NotPassable");
		case EVoxelCaveRouteBreak::Climb: return TEXT("Climb");
		case EVoxelCaveRouteBreak::Gap: return TEXT("Gap");
		case EVoxelCaveRouteBreak::Fall: return TEXT("Fall");
		case EVoxelCaveRouteBreak::Rise: return TEXT("Rise");
		case EVoxelCaveRouteBreak::EndNotStood: return TEXT("EndNotStood");
		}
		return TEXT("?");
	}

	/** @return Whether a path is not empty and every cell of it lies at a Z */
	bool AllAtZ(const TArray<FIntVector>& Path, int32 Z)
	{
		return Path.Num() > 0 && !Path.ContainsByPredicate([Z](const FIntVector& Cell) { return Cell.Z != Z; });
	}

	/** @return Whether a cell lies over the trench (X 10 to 17) at the ground's height, Z 0 */
	bool OverTrench(const FIntVector& Cell)
	{
		return Cell.X >= 10 && Cell.X <= 17 && Cell.Z == 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldStandTest, "VoxelWorlds.Generation.Caves.Route.Hold.Stand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldStandTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	{
		const FHoldField Trench = MakeTrench(4);
		const FVoxelCaveRouteResult Level = SearchHold(Trench, OldRules());
		TestTrue(TEXT("4 deep, old: the goal is reached"), Level.bGoalReached);
		TestTrue(TEXT("4 deep, old: every path cell at Z 0 (over the trench, level)"), AllAtZ(Level.Path, 0));

		const FVoxelCaveRouteResult Hold = SearchHold(Trench, HoldRules());
		TestTrue(TEXT("4 deep, hold: the goal is reached"), Hold.bGoalReached);
		TestTrue(TEXT("4 deep, hold: every step a face neighbour"), FaceSteps(Hold.Path));
		int32 LeastZ = MAX_int32;
		int32 Run = 0;
		int32 LongestOver = 0;
		for (const FIntVector& Cell : Hold.Path)
		{
			LeastZ = FMath::Min(LeastZ, Cell.Z);
			Run = OverTrench(Cell) ? Run + 1 : 0;
			LongestOver = FMath::Max(LongestOver, Run);
		}
		TestTrue(*FString::Printf(TEXT("4 deep, hold: the path goes down into the trench (least Z %d)"), LeastZ), Hold.Path.Num() > 0 && LeastZ < 0);
		TestTrue(*FString::Printf(TEXT("4 deep, hold: the longest fall is 4 or less (%d)"), Hold.LongestFallCells), Hold.LongestFallCells <= 4);
		TestTrue(*FString::Printf(TEXT("4 deep, hold: at most 2 cells in a row over the trench at Z 0 (%d)"), LongestOver), LongestOver <= 2);
	}
	{
		const FHoldField Trench = MakeTrench(5);
		const FVoxelCaveRouteResult Level = SearchHold(Trench, OldRules());
		TestTrue(TEXT("5 deep, old: the goal is reached"), Level.bGoalReached);
		TestTrue(TEXT("5 deep, old: every path cell at Z 0"), AllAtZ(Level.Path, 0));
		TestFalse(TEXT("5 deep, hold: the goal is not reached (the climb out is over 4 cells)"), SearchHold(Trench, HoldRules()).bGoalReached);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldGapTest, "VoxelWorlds.Generation.Caves.Route.Hold.Gap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldGapTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	TestTrue(TEXT("2 wide, hold: strided, the goal reached"), SearchHold(MakeSlot(2), HoldRules()).bGoalReached);
	const FHoldField Wide = MakeSlot(3);
	TestFalse(TEXT("3 wide, hold: not strided"), SearchHold(Wide, HoldRules()).bGoalReached);
	TestTrue(TEXT("3 wide, old: strided"), SearchHold(Wide, OldRules()).bGoalReached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldEdgeTest, "VoxelWorlds.Generation.Caves.Route.Hold.Edge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldEdgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	{
		const FHoldField Narrow = MakeLedge(3, 20);
		TestFalse(TEXT("3 wide over 20: with the edge rule the goal is not reached"), SearchHold(Narrow, EdgeRules()).bGoalReached);
		TestTrue(TEXT("3 wide over 20: without edge columns the goal is reached"), SearchHold(Narrow, HoldRules()).bGoalReached);
	}
	{
		FHoldField Wide = MakeLedge(7, 20);
		Wide.GoalY = 1;
		const FVoxelCaveRouteResult Result = SearchHold(Wide, EdgeRules());
		TestTrue(TEXT("7 wide over 20: the goal by the wall is reached"), Result.bGoalReached);
		TestTrue(TEXT("7 wide over 20: every step a face neighbour"), FaceSteps(Result.Path));
		TestFalse(TEXT("7 wide over 20: no path cell in the two rows nearest the drop (Y 5 and 6) or past them"),
			Result.Path.ContainsByPredicate([](const FIntVector& Cell) { return Cell.Y >= 5; }));
		TestEqual(TEXT("7 wide over 20: no path cell exposed"), Result.ExposedPathCells, 0);
	}
	TestTrue(TEXT("3 wide over 4: with the edge rule the goal is reached"), SearchHold(MakeLedge(3, 4), EdgeRules()).bGoalReached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldClimbTest, "VoxelWorlds.Generation.Caves.Route.Hold.Climb",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldClimbTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	TestTrue(TEXT("a step 4 high, hold: climbed, the goal reached"), SearchHold(MakeStep(4), HoldRules()).bGoalReached);
	TestFalse(TEXT("a step 5 high, hold: not climbed"), SearchHold(MakeStep(5), HoldRules()).bGoalReached);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldOffTest, "VoxelWorlds.Generation.Caves.Route.Hold.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	FHoldField WideLedge = MakeLedge(7, 20);
	WideLedge.GoalY = 1;
	const FHoldField Fields[] = { MakeTrench(4), MakeTrench(5), MakeSlot(2), MakeSlot(3), MakeStep(4), MakeStep(5),
		MakeLedge(3, 20), WideLedge, MakeLedge(3, 4) };
	FVoxelCaveRouteParams Six = OldRules();
	Six.StandCells = 6;
	for (const FHoldField& Hold : Fields)
	{
		const FVoxelCaveRouteResult Zero = SearchHold(Hold, OldRules());
		const FVoxelCaveRouteResult Same = SearchHold(Hold, Six);
		TestEqual(*FString::Printf(TEXT("%s: StandCells 6 with SupportCells 6, the same goal"), *Hold.Name), Same.bGoalReached, Zero.bGoalReached);
		TestTrue(*FString::Printf(TEXT("%s: StandCells 6 with SupportCells 6, the same path"), *Hold.Name), Same.Path == Zero.Path);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldCheckTest, "VoxelWorlds.Generation.Caves.Route.Hold.Check",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldCheckTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	// Every path the search finds under a rule set checks clean under it, the goal reached or not
	{
		FHoldField WideLedge = MakeLedge(7, 20);
		WideLedge.GoalY = 1;
		const TPair<FHoldField, FVoxelCaveRouteParams> Cases[] = {
			{ MakeTrench(4), HoldRules() }, { MakeTrench(5), HoldRules() }, { MakeSlot(2), HoldRules() }, { MakeSlot(3), HoldRules() },
			{ MakeStep(4), HoldRules() }, { MakeStep(5), HoldRules() }, { MakeLedge(3, 20), HoldRules() }, { WideLedge, EdgeRules() },
			{ MakeLedge(3, 4), EdgeRules() } };
		for (const TPair<FHoldField, FVoxelCaveRouteParams>& Case : Cases)
		{
			const FVoxelCaveRouteResult Result = SearchHold(Case.Key, Case.Value);
			const FVoxelCaveRouteCheck Check = CheckHold(Case.Key, Case.Value, Result.Path);
			TestTrue(*FString::Printf(TEXT("%s: a path is found"), *Case.Key.Name), Result.Path.Num() > 0);
			TestTrue(*FString::Printf(TEXT("%s: the search's path checks clean (got %s at %d)"), *Case.Key.Name, BreakName(Check.Why), Check.Index),
				Check.Index == INDEX_NONE && Check.Why == EVoxelCaveRouteBreak::None);
			TestTrue(*FString::Printf(TEXT("%s: the path's cells stood on (%d) and exposed (%d) number at most its cells"), *Case.Key.Name,
				Check.Stood, Check.Exposed), Check.Stood + Check.Exposed <= Result.Path.Num());
		}
	}
	// The narrow ledge over the drop under the edge rule: nothing is stood on, the path is the start alone, which no one stands on
	{
		const FHoldField Narrow = MakeLedge(3, 20);
		const FVoxelCaveRouteResult Result = SearchHold(Narrow, EdgeRules());
		const FVoxelCaveRouteCheck Check = CheckHold(Narrow, EdgeRules(), Result.Path);
		TestEqual(TEXT("3 wide over 20, the edge rule: the path is the start alone"), Result.Path.Num(), 1);
		TestTrue(*FString::Printf(TEXT("3 wide over 20, the edge rule: it ends where nothing is stood on (got %s at %d)"), BreakName(Check.Why), Check.Index),
			Check.Index == 0 && Check.Why == EVoxelCaveRouteBreak::EndNotStood);
	}
	// Old's level path over the trench 5 deep, under hold: the third cell over the trench is the third level step over air
	{
		const FHoldField Trench = MakeTrench(5);
		const FVoxelCaveRouteResult Level = SearchHold(Trench, OldRules());
		int32 Third = INDEX_NONE;
		for (int32 Index = 0, Over = 0; Index < Level.Path.Num(); ++Index)
		{
			if (OverTrench(Level.Path[Index]) && ++Over == 3)
			{
				Third = Index;
				break;
			}
		}
		TestTrue(TEXT("5 deep: old's path has three cells over the trench"), Third != INDEX_NONE);
		const FVoxelCaveRouteCheck Check = CheckHold(Trench, HoldRules(), Level.Path);
		TestTrue(*FString::Printf(TEXT("5 deep: old's path under hold breaks with Gap at its third cell over the trench, %d (got %s at %d)"), Third,
			BreakName(Check.Why), Check.Index), Check.Why == EVoxelCaveRouteBreak::Gap && Check.Index == Third);
		const FVoxelCaveRouteCheck Same = CheckHold(Trench, OldRules(), Level.Path);
		TestTrue(*FString::Printf(TEXT("5 deep: old's path under old checks clean (got %s at %d)"), BreakName(Same.Why), Same.Index), Same.Index == INDEX_NONE);
	}
	// Old's path along the narrow ledge, under hold with the edge rule: no cell of it is stood on
	{
		const FHoldField Narrow = MakeLedge(3, 20);
		const FVoxelCaveRouteResult Old = SearchHold(Narrow, OldRules());
		TestTrue(TEXT("3 wide over 20: old reaches the goal"), Old.bGoalReached);
		const FVoxelCaveRouteCheck Check = CheckHold(Narrow, EdgeRules(), Old.Path);
		TestTrue(*FString::Printf(TEXT("3 wide over 20: old's path under the edge rule breaks with Gap by its third cell (got %s at %d)"),
			BreakName(Check.Why), Check.Index), Check.Why == EVoxelCaveRouteBreak::Gap && Check.Index >= 0 && Check.Index <= 2);
		TestTrue(*FString::Printf(TEXT("3 wide over 20: cells exposed by the edge rule are counted (%d)"), Check.Exposed), Check.Exposed > 0);
		TestEqual(TEXT("3 wide over 20: none stood on"), Check.Stood, 0);
	}
	// A jump and an empty path
	{
		const FHoldField Trench = MakeTrench(4);
		const TArray<FIntVector> Jump = { FIntVector(0, 0, 0), FIntVector(2, 0, 0) };
		const FVoxelCaveRouteCheck Check = CheckHold(Trench, HoldRules(), Jump);
		TestTrue(*FString::Printf(TEXT("a jump of two cells breaks with NotAStep at the second (got %s at %d)"), BreakName(Check.Why), Check.Index),
			Check.Why == EVoxelCaveRouteBreak::NotAStep && Check.Index == 1);
		const FVoxelCaveRouteCheck Empty = CheckHold(Trench, HoldRules(), TArray<FIntVector>());
		TestTrue(TEXT("an empty path: no break"), Empty.Index == INDEX_NONE && Empty.Why == EVoxelCaveRouteBreak::None);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldColumnsTest, "VoxelWorlds.Generation.Caves.Route.Hold.Columns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldColumnsTest::RunTest(const FString& Parameters)
{
	const TArray<FIntPoint> Wide = FVoxelCaveRoute::MakeEdgeColumns(68.0, 25.0);
	TestEqual(TEXT("68 uu at grid 25: 21 columns"), Wide.Num(), 21);
	TestTrue(TEXT("68 uu at grid 25: (0,0) first"), Wide.Num() > 0 && Wide[0] == FIntPoint(0, 0));
	bool bOrdered = true;
	for (int32 Index = 1; Index < Wide.Num(); ++Index)
	{
		const FIntPoint& A = Wide[Index - 1];
		const FIntPoint& B = Wide[Index];
		const int32 DA = A.X * A.X + A.Y * A.Y;
		const int32 DB = B.X * B.X + B.Y * B.Y;
		bOrdered = bOrdered && (DA < DB || (DA == DB && (A.Y < B.Y || (A.Y == B.Y && A.X < B.X))));
	}
	TestTrue(TEXT("68 uu at grid 25: by distance, ties by Y then X"), bOrdered);
	TestEqual(TEXT("34 uu at grid 25: 5 columns"), FVoxelCaveRoute::MakeEdgeColumns(34.0, 25.0).Num(), 5);
	return true;
}

namespace VoxelCaveRouteTests
{
	/**
	 * Whether a point (an offset from cell (0,0,0)'s centre, uu) lies strictly inside the vertical capsule standing on that
	 * cell's bottom face and centred on its axis: nearer than the radius to the segment between the caps' centres.
	 */
	bool PointInCapsule(const FVector3d& Point, double Radius, double HalfHeight, double Grid)
	{
		const double Bottom = -0.5 * Grid;
		const double LowZ = Bottom + Radius;
		const double HighZ = Bottom + 2.0 * HalfHeight - Radius;
		const FVector3d Nearest(0.0, 0.0, FMath::Clamp(Point.Z, LowZ, HighZ));
		return FVector3d::DistSquared(Point, Nearest) < Radius * Radius;
	}

	/** Whether any point of a lattice of 21 per axis over a cell's cube (its faces included) lies inside the capsule */
	bool CubeTouchesCapsule(const FIntVector& Offset, double Radius, double HalfHeight, double Grid)
	{
		constexpr int32 Steps = 20;
		for (int32 K = 0; K <= Steps; ++K)
		{
			for (int32 J = 0; J <= Steps; ++J)
			{
				for (int32 I = 0; I <= Steps; ++I)
				{
					const FVector3d Point = FVector3d(Offset) * Grid + FVector3d(I, J, K) * (Grid / Steps) - FVector3d(0.5 * Grid);
					if (PointInCapsule(Point, Radius, HalfHeight, Grid))
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	/** @return The lowest Z of a stencil */
	int32 LowestZ(const TArray<FIntVector>& Cells)
	{
		int32 Lowest = MAX_int32;
		for (const FIntVector& Cell : Cells)
		{
			Lowest = FMath::Min(Lowest, Cell.Z);
		}
		return Lowest;
	}

	/** @return The highest Z of a stencil */
	int32 HighestZ(const TArray<FIntVector>& Cells)
	{
		int32 Highest = MIN_int32;
		for (const FIntVector& Cell : Cells)
		{
			Highest = FMath::Max(Highest, Cell.Z);
		}
		return Highest;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldStencilTest, "VoxelWorlds.Generation.Caves.Route.Hold.Stencil",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldStencilTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	constexpr double Grid = 25.0;
	const TArray<FIntVector> Centres = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, Grid);
	const TArray<FIntVector> Touched = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid);
	const TSet<FIntVector> TouchedSet(Touched);

	// (a) The cells: every cell of CapsuleCells, the four diagonal columns it lacks, the same lowest layer, and exactly the
	// cubes the capsule's inside reaches (sampled over each cube of a box wider than the capsule)
	TestTrue(TEXT("(0,0,0) first"), Touched.Num() > 0 && Touched[0] == FIntVector::ZeroValue);
	TestEqual(TEXT("no cell twice"), TouchedSet.Num(), Touched.Num());
	int32 Missing = 0;
	for (const FIntVector& Cell : Centres)
	{
		Missing += TouchedSet.Contains(Cell) ? 0 : 1;
	}
	TestEqual(TEXT("every cell of CapsuleCells is touched"), Missing, 0);
	for (const FIntPoint& Diagonal : { FIntPoint(1, 1), FIntPoint(-1, 1), FIntPoint(1, -1), FIntPoint(-1, -1) })
	{
		bool bColumn = true;
		for (int32 Z = 0; Z <= HighestZ(Centres); ++Z)
		{
			bColumn = bColumn && TouchedSet.Contains(FIntVector(Diagonal.X, Diagonal.Y, Z)) && !Centres.Contains(FIntVector(Diagonal.X, Diagonal.Y, Z));
		}
		TestTrue(*FString::Printf(TEXT("the diagonal column (%d, %d) from Z 0 to %d, which CapsuleCells lacks"), Diagonal.X, Diagonal.Y, HighestZ(Centres)), bColumn);
	}
	TestEqual(TEXT("the same lowest layer as CapsuleCells"), LowestZ(Touched), LowestZ(Centres));
	int32 Wrong = 0;
	for (int32 Z = -2; Z <= 10; ++Z)
	{
		for (int32 Y = -3; Y <= 3; ++Y)
		{
			for (int32 X = -3; X <= 3; ++X)
			{
				const FIntVector Offset(X, Y, Z);
				if (TouchedSet.Contains(Offset) != CubeTouchesCapsule(Offset, PawnRadius, PawnHalfHeight, Grid))
				{
					++Wrong;
					AddError(FString::Printf(TEXT("(%d, %d, %d) %s"), X, Y, Z,
						TouchedSet.Contains(Offset) ? TEXT("returned, its cube not reaching the capsule's inside") : TEXT("left out, its cube reaching the capsule's inside")));
				}
			}
		}
	}
	TestEqual(TEXT("the cells are those whose cubes the capsule's inside reaches"), Wrong, 0);
	bool bOrdered = true;
	for (int32 Index = 2; Index < Touched.Num(); ++Index)
	{
		const FIntVector& A = Touched[Index - 1];
		const FIntVector& B = Touched[Index];
		bOrdered = bOrdered && (A.Z < B.Z || (A.Z == B.Z && (A.Y < B.Y || (A.Y == B.Y && A.X < B.X))));
	}
	TestTrue(TEXT("after (0,0,0), by Z, then Y, then X"), bOrdered);

	auto Params = [](const TArray<FIntVector>& Stencil)
	{
		FVoxelCaveRouteParams Out = SmallParams(0);
		Out.ClearanceCells = Stencil;
		Out.SupportCells = 6;
		return Out;
	};

	// (b) The way down measured at relief mouth 53 (G456): a room over a shaft three cells across whose centre column and
	// four axis columns are open and one diagonal column is rock, a room under it; the goal the lower room's floor
	auto Shaft = [](bool bDiagonalRock)
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-6, -6, 0), FIntVector(6, 6, 9));
		Field.AddBox(FIntVector(-1, -1, -20), FIntVector(1, 1, -1));
		Field.AddBox(FIntVector(-6, -6, -30), FIntVector(6, 6, -21));
		if (bDiagonalRock)
		{
			Field.RemoveBox(FIntVector(-1, -1, -20), FIntVector(-1, -1, -1));
		}
		return Field;
	};
	auto GoesDown = [&Params](const FRouteField& Field, const TArray<FIntVector>& Stencil, TArray<FIntVector>* OutPath = nullptr)
	{
		const FVoxelCaveRouteResult Result = FVoxelCaveRoute::Search(Params(Stencil), [&Field](const FIntVector& C) { return Field.Open.Contains(C); },
			[](const FIntVector& C) { return C.Z <= -28; });
		if (OutPath)
		{
			*OutPath = Result.Path;
		}
		return Result.bGoalReached;
	};
	const FRouteField Narrow = Shaft(true);
	TArray<FIntVector> CentresPath;
	TestTrue(TEXT("a diagonal column of rock: CapsuleCells goes down the shaft"), GoesDown(Narrow, Centres, &CentresPath));
	bool bThroughRock = false;
	for (const FIntVector& Cell : CentresPath)
	{
		for (const FIntVector& Offset : Touched)
		{
			bThroughRock = bThroughRock || !Narrow.Open.Contains(Cell + Offset);
		}
	}
	TestTrue(TEXT("a diagonal column of rock: CapsuleCells' path holds a cell whose touched cells meet the rock"), bThroughRock);
	TestFalse(TEXT("a diagonal column of rock: CapsuleCellsTouched does not go down"), GoesDown(Narrow, Touched));
	TestTrue(TEXT("every column open: CapsuleCellsTouched goes down"), GoesDown(Shaft(false), Touched));

	// (c) A level passage three cells wide over a rock floor: the headroom each stencil needs is its highest layer plus one
	// cell over the floor (the cell's bottom face): CapsuleCells 7 cells (175 uu), under the capsule's 176; CapsuleCellsTouched
	// 8 cells (200 uu)
	TestEqual(TEXT("CapsuleCells needs 7 cells of headroom"), HighestZ(Centres) + 1, 7);
	TestEqual(TEXT("CapsuleCellsTouched needs 8 cells of headroom"), HighestZ(Touched) + 1, 8);
	auto Passes = [&Params](int32 Height, const TArray<FIntVector>& Stencil)
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-2, -1, 0), FIntVector(30, 1, Height - 1));
		return FVoxelCaveRoute::Search(Params(Stencil), [&Field](const FIntVector& C) { return Field.Open.Contains(C); },
			[](const FIntVector& C) { return C.X >= 28; }).bGoalReached;
	};
	TestTrue(TEXT("7 cells high (175 uu): CapsuleCells passes"), Passes(7, Centres));
	TestFalse(TEXT("7 cells high (175 uu): CapsuleCellsTouched does not"), Passes(7, Touched));
	TestTrue(TEXT("8 cells high (200 uu): CapsuleCells passes"), Passes(8, Centres));
	TestTrue(TEXT("8 cells high (200 uu): CapsuleCellsTouched passes"), Passes(8, Touched));
	return true;
}

namespace VoxelCaveRouteTests
{
	/** The pawn's step height, uu: the hold rule set's stencil leaves out the touched cells at or under it */
	constexpr double PawnStep = 50.0;

	/** @return The search's parameters with a stencil, on the open fields of the step tests: the support rule at 6 cells */
	FVoxelCaveRouteParams StepParams(const TArray<FIntVector>& Stencil)
	{
		FVoxelCaveRouteParams Params = SmallParams(0);
		Params.ClearanceCells = Stencil;
		Params.SupportCells = 6;
		return Params;
	}

	/**
	 * An L-shaped corridor three cells wide over a rock floor (the cells at Z 0 stand on it), 8 cells high (Z 0 to 7, what
	 * the touched stencil needs, so no cell one up is passable): along +X at Y -1 to 1 from X -2 to 11, then along +Y at X 9
	 * to 11 to Y 30. The capsule passes the bend only on its centre line, so the corner cell (10, 0, 0) is on every way
	 * through, and the bend's outer corner (11, -1) is its diagonal and no other path cell's stencil cell along the axes
	 */
	FRouteField MakeBend()
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-2, -1, 0), FIntVector(11, 1, 7));
		Field.AddBox(FIntVector(9, -1, 0), FIntVector(11, 30, 7));
		return Field;
	}

	/** @return Whether the search from the start passes a field to a cell at Y 28 or more */
	bool PassesBend(const FRouteField& Field, const TArray<FIntVector>& Stencil)
	{
		return FVoxelCaveRoute::Search(StepParams(Stencil), [&Field](const FIntVector& C) { return Field.Open.Contains(C); },
			[](const FIntVector& C) { return C.Y >= 28; }).bGoalReached;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldStepCellsTest, "VoxelWorlds.Generation.Caves.Route.Hold.StepCells",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldStepCellsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	constexpr double Grid = 25.0;
	const TArray<FIntVector> Touched = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid);
	const TArray<FIntVector> Stepped = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid, PawnStep);
	const TArray<FIntVector> Centres = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, Grid);

	// Step 50: the touched cells less exactly the eight diagonal cells at Z 0 and 1, in the same order
	TArray<FIntVector> Expected;
	for (const FIntVector& Cell : Touched)
	{
		const bool bDiagonal = FMath::Abs(Cell.X) == 1 && FMath::Abs(Cell.Y) == 1;
		if (!(bDiagonal && (Cell.Z == 0 || Cell.Z == 1)))
		{
			Expected.Add(Cell);
		}
	}
	TestEqual(TEXT("step 50: eight cells left out"), Touched.Num() - Expected.Num(), 8);
	TestEqual(TEXT("step 50: 56 cells"), Stepped.Num(), 56);
	TestTrue(TEXT("step 50: the touched cells less the diagonals at Z 0 and 1, in order"), Stepped == Expected);
	int32 Missing = 0;
	for (const FIntVector& Cell : Centres)
	{
		Missing += Stepped.Contains(Cell) ? 0 : 1;
	}
	TestEqual(TEXT("step 50: every cell of CapsuleCells stays"), Missing, 0);
	TestEqual(TEXT("step 50: the same lowest layer"), LowestZ(Stepped), LowestZ(Centres));
	TestTrue(TEXT("step 50: (0,0,0) first"), Stepped.Num() > 0 && Stepped[0] == FIntVector::ZeroValue);

	// A step of 0 or under one cell leaves out nothing; one of a cell leaves out only Z 0 of the diagonals
	TestTrue(TEXT("step 0: every touched cell"), FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid, 0.0) == Touched);
	TestTrue(TEXT("step 10: every touched cell"), FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid, 10.0) == Touched);
	const TArray<FIntVector> OneCell = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, Grid, 25.0);
	TArray<FIntVector> ExpectedOne;
	for (const FIntVector& Cell : Touched)
	{
		if (!(FMath::Abs(Cell.X) == 1 && FMath::Abs(Cell.Y) == 1 && Cell.Z == 0))
		{
			ExpectedOne.Add(Cell);
		}
	}
	TestEqual(TEXT("step 25: 60 cells"), OneCell.Num(), 60);
	TestTrue(TEXT("step 25: the touched cells less the diagonals at Z 0"), OneCell == ExpectedOne);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldStepLipTest, "VoxelWorlds.Generation.Caves.Route.Hold.StepLip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldStepLipTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	const TArray<FIntVector> Stepped = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, 25.0, PawnStep);
	const TArray<FIntVector> Touched = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, 25.0);
	const TArray<FIntVector> Centres = FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, 25.0);

	TestTrue(TEXT("the open bend: the step-0 stencil passes"), PassesBend(MakeBend(), Touched));

	// A lip of one cell (25 uu) on the bend's outer corner, the corner cell's diagonal at Z 0
	FRouteField Lip = MakeBend();
	Lip.Open.Remove(FIntVector(11, -1, 0));
	TestTrue(TEXT("a lip of 25 uu: CapsuleCells passes"), PassesBend(Lip, Centres));
	TestTrue(TEXT("a lip of 25 uu: the step-50 stencil passes"), PassesBend(Lip, Stepped));
	TestFalse(TEXT("a lip of 25 uu: the step-0 stencil does not"), PassesBend(Lip, Touched));

	// A lip of two cells (50 uu, the step height), Z 0 and 1
	FRouteField Lip2 = MakeBend();
	Lip2.Open.Remove(FIntVector(11, -1, 0));
	Lip2.Open.Remove(FIntVector(11, -1, 1));
	TestTrue(TEXT("a lip of 50 uu: the step-50 stencil passes"), PassesBend(Lip2, Stepped));
	TestFalse(TEXT("a lip of 50 uu: the step-0 stencil does not"), PassesBend(Lip2, Touched));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveRouteHoldStepWallTest, "VoxelWorlds.Generation.Caves.Route.Hold.StepWall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveRouteHoldStepWallTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRouteTests;
	const TArray<FIntVector> Stepped = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, 25.0, PawnStep);
	const TArray<FIntVector> Touched = FVoxelCaveRoute::CapsuleCellsTouched(PawnRadius, PawnHalfHeight, 25.0);

	// Rock just over the step height on the bend's outer corner: the corner cell's diagonal at Z 2 (50 to 75 uu up)
	FRouteField Wall = MakeBend();
	Wall.Open.Remove(FIntVector(11, -1, 2));
	TestFalse(TEXT("rock at Z 2: the step-50 stencil refuses"), PassesBend(Wall, Stepped));
	TestFalse(TEXT("rock at Z 2: the step-0 stencil refuses"), PassesBend(Wall, Touched));

	// The measured place (relief mouth 53, G456): a shaft three cells across between two rooms, open in its centre and
	// axis columns, rock in one diagonal column at two cells; every cell going down the shaft sees it at offsets 5 and 6
	// from some cell, over the step height
	auto Shaft = []()
	{
		FRouteField Field;
		Field.AddBox(FIntVector(-6, -6, 0), FIntVector(6, 6, 9));
		Field.AddBox(FIntVector(-1, -1, -20), FIntVector(1, 1, -1));
		Field.AddBox(FIntVector(-6, -6, -30), FIntVector(6, 6, -21));
		Field.RemoveBox(FIntVector(-1, -1, -12), FIntVector(-1, -1, -11));
		return Field;
	};
	const FRouteField Measured = Shaft();
	auto GoesDown = [&Measured](const TArray<FIntVector>& Stencil)
	{
		return FVoxelCaveRoute::Search(StepParams(Stencil), [&Measured](const FIntVector& C) { return Measured.Open.Contains(C); },
			[](const FIntVector& C) { return C.Z <= -28; }).bGoalReached;
	};
	TestTrue(TEXT("the measured place: CapsuleCells goes down"), GoesDown(FVoxelCaveRoute::CapsuleCells(PawnRadius, PawnHalfHeight, 25.0)));
	TestFalse(TEXT("the measured place: the step-50 stencil refuses"), GoesDown(Stepped));
	TestFalse(TEXT("the measured place: the step-0 stencil refuses"), GoesDown(Touched));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
