// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Diagnostics/VoxelHydrologyRavineSurvey.h"

// ---------------------------------------------------------------------------
// Streaming.Hydrology.RavineSurvey: the hydrology survey's ravine numbers (D238) on descents made by hand, as TraceSpring
// records a descent on a ravine's line (RavineOf, RavineArc, Ravines): each run counted by where it came onto the line
// (the head, the side, the mouth) and by how it ended (the ravine's end, the sea, a valley river, the cap, a lower ravine,
// otherwise); a descent with no ravine, and a ravine followed with no cell on its line, counted nowhere.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavineSurveyTest,
	"VoxelWorlds.Streaming.Hydrology.RavineSurvey",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

namespace VoxelHydrologyRavineSurveyTests
{
	/** A descent along X from cell (0, 0), one cell a step, with each cell's ravine index and arc */
	struct FDescent
	{
		FVoxelHydrologyTrace Trace;

		FDescent(EVoxelHydrologyEnd End, TArray<FIntPoint> Seeds)
		{
			Trace.End = End;
			Trace.Ravines = MoveTemp(Seeds);
		}

		/** Adds a cell: on the ravine of that index at that arc, or off any (INDEX_NONE) */
		FDescent& Cell(int32 Ravine, double Arc = 0.0)
		{
			Trace.Cells.Add(FIntPoint(Trace.Cells.Num(), 0));
			Trace.LakeOf.Add(INDEX_NONE);
			Trace.RavineOf.Add(Ravine);
			Trace.RavineArc.Add(Ravine == INDEX_NONE ? 0.0 : Arc);
			return *this;
		}
	};
}

bool FVoxelHydrologyRavineSurveyTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineSurveyTests;
	using namespace VoxelHydrologyRavineSurvey;

	// Two ravines: A 10000 uu long, its rim 1000 uu out, its end in cell (10, 0); B 8000 uu, 800 uu, its end in cell (20, 0)
	const FIntPoint SeedA(1, 1), SeedB(2, 2), SeedUnknown(9, 9);
	const auto Facts = [&](const FIntPoint& Seed, FRavineFacts& Out) -> bool
	{
		if (Seed == SeedA)
		{
			Out.Length = 10000.0;
			Out.OuterHalfWidth = 1000.0;
			Out.LastCell = FIntPoint(10, 0);
			return true;
		}
		if (Seed == SeedB)
		{
			Out.Length = 8000.0;
			Out.OuterHalfWidth = 800.0;
			Out.LastCell = FIntPoint(20, 0);
			return true;
		}
		return false;
	};
	FRavineDescentCounts Counts;

	// A descent that met no ravine: nothing
	{
		FDescent D(EVoxelHydrologyEnd::Sea, {});
		D.Trace.Cells = { FIntPoint(0, 0), FIntPoint(1, 0) };
		D.Trace.LakeOf = { INDEX_NONE, INDEX_NONE };
		Counts.Add(D.Trace, Facts);
	}
	TestEqual(TEXT("a descent with no ravine counts nowhere"), Counts.Descents, 0);

	// A ravine followed with no cell kept on its line: nothing
	{
		FDescent D(EVoxelHydrologyEnd::TooLong, { SeedA });
		D.Cell(INDEX_NONE).Cell(INDEX_NONE);
		Counts.Add(D.Trace, Facts);
	}
	TestEqual(TEXT("a ravine followed with no cell on its line counts nowhere"), Counts.Descents, 0);

	// At A's head (arc 500, under the rim's 1000), down to its end's cell (10, 0), the descent going on to a closed lake
	{
		FDescent D(EVoxelHydrologyEnd::ClosedLake, { SeedA });
		D.Cell(INDEX_NONE);
		for (int32 K = 1; K <= 10; ++K)
		{
			D.Cell(0, 500.0 + 900.0 * (K - 1));
		}
		D.Cell(INDEX_NONE).Cell(INDEX_NONE);
		Counts.Add(D.Trace, Facts);
	}
	// From A's side (arc 5000), ending in the sea on the line
	{
		FDescent D(EVoxelHydrologyEnd::Sea, { SeedA });
		D.Cell(INDEX_NONE).Cell(0, 5000.0).Cell(0, 5900.0);
		Counts.Add(D.Trace, Facts);
	}
	// At A's mouth (arc 9500: 500 from its end), ending at the cap on the line
	{
		FDescent D(EVoxelHydrologyEnd::TooLong, { SeedA });
		D.Cell(INDEX_NONE).Cell(0, 9500.0);
		Counts.Add(D.Trace, Facts);
	}
	// From A's side (arc 3000) onto a lower ravine B across its line: the cell it came onto B at off B's line, then B's
	// line from its head (arc 100) to a valley river
	{
		FDescent D(EVoxelHydrologyEnd::ValleyRiver, { SeedA, SeedB });
		D.Cell(INDEX_NONE).Cell(0, 3000.0).Cell(0, 3900.0).Cell(INDEX_NONE).Cell(1, 100.0).Cell(1, 1000.0);
		Counts.Add(D.Trace, Facts);
	}
	// From A's side (arc 4000) to A's end, where B's line starts (the end's cell (10, 0) the first of B's run), B from its
	// head (arc 0) to the sea
	{
		FDescent D(EVoxelHydrologyEnd::Sea, { SeedA, SeedB });
		D.Cell(INDEX_NONE);
		for (int32 K = 1; K <= 9; ++K)
		{
			D.Cell(0, 4000.0 + 600.0 * (K - 1));
		}
		D.Cell(1, 0.0).Cell(1, 900.0);
		Counts.Add(D.Trace, Facts);
	}
	// A ravine the survey cannot read: its run counted as ended otherwise, its entry nowhere
	{
		FDescent D(EVoxelHydrologyEnd::Sea, { SeedUnknown });
		D.Cell(INDEX_NONE).Cell(0, 2000.0);
		Counts.Add(D.Trace, Facts);
	}

	TestEqual(TEXT("descents that came onto a ravine's line"), Counts.Descents, 6);
	TestEqual(TEXT("runs come onto a line at the head"), Counts.Head, 3);
	TestEqual(TEXT("runs come onto a line from the side"), Counts.Side, 3);
	TestEqual(TEXT("runs come onto a line at the mouth"), Counts.Mouth, 1);
	TestEqual(TEXT("runs ended at the ravine's end"), Counts.EndedAtEnd, 2);
	TestEqual(TEXT("runs ended in the sea"), Counts.EndedInSea, 2);
	TestEqual(TEXT("runs ended in a valley river"), Counts.EndedInValleyRiver, 1);
	TestEqual(TEXT("runs ended at the cap"), Counts.EndedAtCap, 1);
	TestEqual(TEXT("runs ended onto a lower ravine"), Counts.EndedOntoRavine, 1);
	TestEqual(TEXT("runs ended otherwise (the unread ravine)"), Counts.EndedOtherwise, 1);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
