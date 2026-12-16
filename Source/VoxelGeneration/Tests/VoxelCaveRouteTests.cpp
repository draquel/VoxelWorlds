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

#endif // WITH_DEV_AUTOMATION_TESTS
