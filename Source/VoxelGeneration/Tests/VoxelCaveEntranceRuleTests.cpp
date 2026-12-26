// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include <cmath>
#include "IVoxelWorldMode.h"
#include "VoxelConditioningLine.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"

// ---------------------------------------------------------------------------
// Cave entrances, the rule's tests (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6; D227, D241). The settings, the
// carve, the readers, the timing and the hash are in VoxelCaveEntranceTests.cpp; the helpers both files use are in
// VoxelCaveEntranceTestHelpers.h.
//
// - Generation.CaveEntrances.Rules: every site of a window keeps the rule's invariants (its mouth's column, its walk's
//   geometry, its arrival in a cave, its place in the order); a lake, a line, a zone and a raised sea each drop a site's
//   candidate for their reason; a dense lattice and a relief world keep the invariants too.
// - Generation.CaveEntrances.ShallowSteps: every step of every site with less than 500 of cover passes the column rules,
//   probed on a 100 uu grid, beside a road and a lake.
// - Generation.CaveEntrances.Regions: a cell computed alone, after its neighbours, twice, on a worker and from a wider
//   gather gives the same result bit for bit.
// - Generation.CaveEntrances.Steepest: eight candidates put more sites on ground of 15 degrees or more than one, and a
//   site is the steepest valid candidate whose walk reached.
// - Generation.CaveEntrances.Candidate0: with one candidate a site's mouth is the first candidate's hashed point.
// - Generation.CaveEntrances.Floor: every site of the window, of the same window with the tube's sides probed and of the
//   relief world's, read again by FVoxelCaveEntrances::ProbeFloor (the single-voxel reader alone, a voxel of tolerance):
//   no opening in the tube's floor over the drop, no cave floor over the tube's by more than the drop and a voxel at a
//   centre arrival; the window holds sites that arrive through their floor and sites that arrive at their centre (D245).
//   "[EntranceFloor] ..." lines count them by kind and by heading, and the sites by what the reader's pocket fill found
//   (FVoxelCaveEntrances::IsPocket, as the survey counts them; logged, not failed: see ReachesCave): into a pocket, of each
//   kind; open; capped; and not_cave, those whose arrival's nearest voxel, where that fill starts, is not cave air (the
//   test's own read of that voxel must agree).
// - Generation.CaveEntrances.Headings: every cell of the window recomputed from FVoxelCaveEntrances::WalkCandidate on each
//   heading: the site is the deepest arriving heading that is not a pocket (FVoxelCaveEntrances::IsPocket, D247) of the
//   first candidate in the order with one, the lower heading on a tie, and the candidates before it carry Pocket (headings
//   arrived, every one a pocket), NoFloor or their first heading's reject; the window computed again in the
//   reverse order gives the same cells; with one heading every site takes heading 0 (D246). Some site keeps a deeper
//   heading than its candidate's first arriving one (deeper_than_first in the line), so keeping the first would fail.
// - Generation.CaveEntrances.ReachesCave: in the main window and the relief world's, every site's arrival (through the
//   floor, the cave's point under the opening) is cave air (the underground flag) without the tunnel, and with it a fill
//   from the arrival through the tube's air reaches cave air beyond the tube. Through the floor the arrival must also be
//   rock without the caves and air with them by the reader. A site of either kind whose chunk fill (through the tunnel's
//   air) finds no cave air beyond R + 2V of the axis is counted and logged ([EntrancePockets] pockets=, a check that the tube
//   joins air), with FVoxelCaveEntrances::IsPocket's pockets of each kind and its other states beside it. IsPocket's
//   definition is the one kept (G419) and the rule refuses its pockets (D247): no site of either window is one.
// - Generation.CaveEntrances.PocketStates: FVoxelCaveEntrances::IsPocket's four answers, on the main window computed
//   without the pocket refusal (so that it holds pockets to look at). The main window's open sites
//   asked again at a width of 1200 mostly stay open and none holds the cap (it grows with the tube); each pocket, filled
//   again by the test with no cap, reaches no cave air past R + 2V; an arrival in the open air over a mouth and one in
//   rock are not cave air; and an open site's arrival given a raster of lines filling a cube about it as its axis
//   reports capped.
// - Generation.CaveEntrances.PocketChunks: on ReachesCave's two windows computed without the pocket refusal (so that the
//   definitions are compared on pockets too), FVoxelCaveEntrances::FillPocket over the CPU
//   chunks (cave air: air in the chunk with the caves and no store, rock in the chunk without the caves) and IsPocket
//   agree site by site ([EntrancePocketDefs], naming each disagreement); FillPocket over the reader agrees with IsPocket;
//   "[EntrancePocketCost]" logs the voxels each site's fill looked at, the reader calls, and IsPocket's time a site.
// - Generation.CaveEntrances.PocketCeiling: the fill's cap is held to VoxelCaveEntranceRules::PocketFillCeiling (an all
//   cave-air fill at a width of 1600 on a 10 uu voxel answers Capped after the ceiling's voxels) and is today's formula
//   below it (575 at the defaults; the formula at 1600 on 75 uu is under the ceiling).
// - Generation.CaveEntrances.KeptRank: FVoxelCaveEntrances::GetKeptRank on hand-made cells: the site's rank among the
//   cell's valid candidates, steepest first (a candidate refused as a pocket is valid), and the steepest valid candidate's slope.
// - Generation.CaveEntrances.Pockets.Refused: the main window and the relief world's with the pocket refusal and without it
//   (D247, G418): no site is a pocket with it; a site that was a pocket without it moved to another heading or candidate or
//   went, and where it went a candidate carries Pocket; every other site stayed; ten cells computed twice and after their
//   neighbours give the same cells. "[EntrancePocketRefusal] ..." counts them.
// - Generation.CaveEntrances.BlockSites: the main window on the plane and on its block world twin (the same world meshed
//   cubic): a block world makes a store, every cell with a site on both has the same site (candidate, mouth, heading,
//   length, points, arrival), and the cells with a site on one alone are at most 1 % of the window's, each logged with
//   both sides' rejects.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRulesTest,
	"VoxelWorlds.Generation.CaveEntrances.Rules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRulesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestEqual(TEXT("the fixture's entrances are on at the defaults"), Context.Settings.Candidates, FVoxelCaveEntranceSettings().Candidates);

	// The window: every cell's invariants
	const TArray<FCellRef> Cells = MainWindowCells(*this, Context);
	const int32 Sites = CountSites(Cells);
	AddInfo(FString::Printf(TEXT("Rules: %d sites in %d cells; candidates by reject: %s"), Sites, Cells.Num(), *DescribeRejects(Cells)));
	AddInfo(FString::Printf(TEXT("Rules: %s"), *DescribeSites(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	FFailures Failures(*this);
	for (const FCellRef& Cell : Cells)
	{
		CheckCell(Failures, Context, *Cell, TEXT("window"));
	}

	// The sites in the window's order, for the cases below
	TArray<FCellRef> SiteCells;
	for (const FCellRef& Cell : Cells)
	{
		if (Cell->bHasSite)
		{
			SiteCells.Add(Cell);
		}
	}

	// A lake laid on the first site's mouth: that candidate is dropped for the water body, the cell takes another or none
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[0]->Site;
		const FVoxelWaterBody Lake = MakeTestLake(11, FVector2D(Site.Mouth.X - 750.0, Site.Mouth.Y - 750.0), 150.0, FIntPoint(10, 10), Site.Mouth.Z - 1000.0);
		const FVoxelCaveEntranceContext WithLake = MakeEntranceContext(*World.Config, FVoxelConditioning(), WithBodies(*World.Config, { Lake }));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithLake, Site.Cell);
		TestEqual(TEXT("lake: the site's candidate is dropped for the water body"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::WaterBody));
		TestTrue(TEXT("lake: the cell takes another candidate or none"), !Cell->bHasSite || Cell->Site.Candidate != Site.Candidate);
		CheckCell(Failures, WithLake, *Cell, TEXT("lake"));
	}

	// A line across another site's third step, farther than the radius and the clearance from the mouth and the first two
	// steps: the candidate is dropped at that step. The site taken is the first in its cell's order, so no earlier
	// candidate's walk can change with the line.
	{
		bool bFound = false;
		for (int32 Index = 1; Index < SiteCells.Num() && !bFound; ++Index)
		{
			const FVoxelCaveEntranceCell& Original = *SiteCells[Index];
			const FVoxelCaveEntranceSite& Site = Original.Site;
			bool bFirst = true;
			for (int32 K = 0; K < Original.CandidateRejects.Num(); ++K)
			{
				bFirst &= K == Site.Candidate || IsColumnReject(Original.CandidateRejects[K]) || Original.CandidateRejects[K] == EReject::None;
			}
			const TArray<FVector>& P = Site.Points;
			if (!bFirst || P.Num() < 6)
			{
				continue;
			}
			const double R = 0.5 * Context.Settings.Width;
			if (GroundAt(Context, P[3].X, P[3].Y) - (P[3].Z + R) >= VoxelCaveEntranceRules::ShallowCover)
			{
				continue;
			}
			const float HalfWidth = 100.0f;
			const float Falloff = 200.0f;
			const double Clear = R + VoxelCaveEntranceRules::ConditioningClearance + HalfWidth + Falloff;
			const FVector2D Mouth(Site.Mouth);
			const FVector2D Third(P[3]);
			const FVector2D Along = (Third - Mouth).GetSafeNormal();
			const FVector2D Across(-Along.Y, Along.X);
			const FVector2D Centre = Third + Along * (Clear - 50.0);
			const FVector2D A = Centre - Across * 200.0;
			const FVector2D B = Centre + Across * 200.0;
			if (DistanceToSegment2D(Mouth, A, B) < Clear + 5.0 || DistanceToSegment2D(FVector2D(P[1]), A, B) < Clear + 5.0
				|| DistanceToSegment2D(FVector2D(P[2]), A, B) < Clear + 5.0 || DistanceToSegment2D(Third, A, B) >= Clear - 5.0)
			{
				continue;
			}
			bFound = true;
			FVoxelConditioning Line;
			Line.Lines.Add(MakeTestLine(Context, A, B, HalfWidth, Falloff, 0.0f, 3));
			const FVoxelCaveEntranceContext WithLine = MakeEntranceContext(*World.Config, MoveTemp(Line), FVoxelWaterLevels::FromConfig(*World.Config));
			// The site's own heading is dropped at its third step; the candidate's other headings walk elsewhere (D246), so
			// the candidate itself may still arrive by another
			FVoxelCaveEntranceSite Walked;
			TestEqual(TEXT("line: the site's heading is dropped at its third step"),
				RejectName(FVoxelCaveEntrances::WalkCandidate(WithLine, Site.Cell, Site.Candidate, Site.Heading, Walked)), RejectName(EReject::ShallowStep));
			const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithLine, Site.Cell);
			TestTrue(TEXT("line: the cell no longer keeps the site's heading"),
				!Cell->bHasSite || Cell->Site.Candidate != Site.Candidate || Cell->Site.Heading != Site.Heading);
			CheckCell(Failures, WithLine, *Cell, TEXT("line"));
		}
		TestTrue(TEXT("line: a site with a shallow third step and four more steps to its arrival is in the window"), bFound);
	}

	// A heightmap zone over a third site's mouth: dropped for the conditioning
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[2]->Site;
		FVoxelConditioning Zone = FVoxelConditioning::OfZones({ FVoxelConditioningZone(FVector2D(Site.Mouth), 300.0f, 300.0f, static_cast<float>(Site.Mouth.Z)) });
		const FVoxelCaveEntranceContext WithZone = MakeEntranceContext(*World.Config, MoveTemp(Zone), FVoxelWaterLevels::FromConfig(*World.Config));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithZone, Site.Cell);
		TestEqual(TEXT("zone: the site's candidate is dropped for the conditioning"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::Conditioning));
		CheckCell(Failures, WithZone, *Cell, TEXT("zone"));
	}

	// The sea raised over a fourth site's mouth: dropped under the water
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[3]->Site;
		const FVoxelCaveEntranceContext WithSea = MakeEntranceContext(*World.Config, FVoxelConditioning(),
			FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(Site.Mouth.Z + 100.0)));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithSea, Site.Cell);
		TestEqual(TEXT("sea: the site's candidate is dropped under the water"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::UnderWater));
		CheckCell(Failures, WithSea, *Cell, TEXT("sea"));
	}

	// Dense: cells of 5000 at probability 1 over 1 by 1 km
	{
		FVoxelCaveEntranceContext Dense = Context;
		Dense.Settings.CellSize = 5000.0f;
		Dense.Settings.Probability = 1.0f;
		const TArray<FCellRef> DenseCells = ComputeWindow(Dense, FIntPoint(-10, -10), 20, 20);
		const int32 DenseSites = CountSites(DenseCells);
		AddInfo(FString::Printf(TEXT("dense: %d sites in %d cells; candidates by reject: %s"), DenseSites, DenseCells.Num(), *DescribeRejects(DenseCells)));
		TestTrue(TEXT("dense: not vacuous"), DenseSites >= MinSites);
		for (const FCellRef& Cell : DenseCells)
		{
			CheckCell(Failures, Dense, *Cell, TEXT("dense"));
		}
	}

	// Relief: 3 by 3 km of the relief world, and a mouth on a column with relief
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		TestNotNull(TEXT("relief: the world mode has the relief"), ReliefContext.WorldMode->GetRelief3D());
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		const int32 ReliefSites = CountSites(ReliefCells);
		int32 OnRelief = 0;
		for (const FCellRef& Cell : ReliefCells)
		{
			CheckCell(Failures, ReliefContext, *Cell, TEXT("relief"));
			if (Cell->bHasSite && FVoxelSurfaceQuery::GetReliefColumnAmplitude(*ReliefContext.WorldMode, Cell->Site.Mouth.X, Cell->Site.Mouth.Y,
				ReliefContext.VoxelSize, ReliefContext.Noise, nullptr, ReliefContext.Water) > 0.0f)
			{
				++OnRelief;
			}
		}
		AddInfo(FString::Printf(TEXT("relief: %d sites in %d cells, %d on relief columns; candidates by reject: %s"), ReliefSites, ReliefCells.Num(), OnRelief,
			*DescribeRejects(ReliefCells)));
		AddInfo(FString::Printf(TEXT("relief: %s"), *DescribeSites(ReliefCells)));
		TestTrue(TEXT("relief: not vacuous"), ReliefSites >= MinSites);
		TestTrue(TEXT("relief: a mouth stands on a column with relief"), OnRelief > 0);
	}

	// One entry a candidate on every path: a cell with no world mode (every candidate None, no site, one warning) and a
	// cell the probability leaves empty (every candidate Probability)
	{
		FVoxelCaveEntranceContext NoMode = Context;
		NoMode.WorldMode.Reset();
		AddExpectedMessagePlain(TEXT("asked for with no world mode"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(NoMode, FIntPoint(0, 0));
		TestFalse(TEXT("no world mode: no site"), Cell->bHasSite);
		TestEqual(TEXT("no world mode: one reject a candidate"), Cell->CandidateRejects.Num(), Context.Settings.Candidates);
		TestEqual(TEXT("no world mode: one slope a candidate"), Cell->CandidateSlopes.Num(), Context.Settings.Candidates);
		TestTrue(TEXT("no world mode: every candidate None"), !Cell->CandidateRejects.ContainsByPredicate([](EReject Reject) { return Reject != EReject::None; }));

		FVoxelCaveEntranceContext Never = Context;
		Never.Settings.Probability = 0.0f;
		const TSharedRef<const FVoxelCaveEntranceCell> Empty = FVoxelCaveEntrances::ComputeCell(Never, FIntPoint(0, 0));
		TestFalse(TEXT("probability 0: no site"), Empty->bHasSite);
		TestEqual(TEXT("probability 0: one reject a candidate"), Empty->CandidateRejects.Num(), Context.Settings.Candidates);
		TestEqual(TEXT("probability 0: one slope a candidate"), Empty->CandidateSlopes.Num(), Context.Settings.Candidates);
		TestTrue(TEXT("probability 0: every candidate Probability"),
			!Empty->CandidateRejects.ContainsByPredicate([](EReject Reject) { return Reject != EReject::Probability; }));
	}

	TestEqual(TEXT("invariants broken"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceShallowStepsTest,
	"VoxelWorlds.Generation.CaveEntrances.ShallowSteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceShallowStepsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FRoadAndLake Fixture = MakeRoadAndLake(*World.Config);
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, Fixture.Conditioning, WithBodies(*World.Config, Fixture.Bodies));
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	int32 Dropped[3] = {};
	for (const FCellRef& Cell : Cells)
	{
		for (const EReject Reject : Cell->CandidateRejects)
		{
			Dropped[0] += Reject == EReject::ShallowStep ? 1 : 0;
			Dropped[1] += Reject == EReject::Conditioning ? 1 : 0;
			Dropped[2] += Reject == EReject::WaterBody ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("ShallowSteps: %d sites in %d cells; dropped ShallowStep %d, Conditioning %d, WaterBody %d; candidates by reject: %s"),
		Sites, Cells.Num(), Dropped[0], Dropped[1], Dropped[2], *DescribeRejects(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	TestTrue(TEXT("not vacuous: at least 5 candidates dropped as ShallowStep, Conditioning or WaterBody"), Dropped[0] + Dropped[1] + Dropped[2] >= 5);

	FFailures Failures(*this);
	int32 Probed = 0;
	const int32 ShallowSteps = ProbeShallowSteps(Failures, Context, Cells, TEXT("plane"), Probed);
	AddInfo(FString::Printf(TEXT("ShallowSteps: %d steps of %d probed are under 500 of cover"), ShallowSteps, Probed));
	TestTrue(TEXT("steps under 500 of cover were probed"), ShallowSteps > 0);

	// The relief world's 3 by 3 km: the ground of every step is the relief's top asked directly (not through the rule's
	// shortcut), so a step the shortcut wrongly let pass would fail here
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		const int32 ReliefSites = CountSites(ReliefCells);
		int32 ReliefProbed = 0;
		const int32 ReliefShallow = ProbeShallowSteps(Failures, ReliefContext, ReliefCells, TEXT("relief"), ReliefProbed);
		AddInfo(FString::Printf(TEXT("ShallowSteps relief: %d sites in %d cells; %d steps of %d probed are under 500 of cover; candidates by reject: %s"),
			ReliefSites, ReliefCells.Num(), ReliefShallow, ReliefProbed, *DescribeRejects(ReliefCells)));
		if (ReliefSites < MinSites)
		{
			AddError(FString::Printf(TEXT("vacuous: %d sites in the relief window"), ReliefSites));
		}
		TestTrue(TEXT("relief: steps under 500 of cover were probed"), ReliefShallow > 0);
	}
	TestEqual(TEXT("shallow steps failing a column rule"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRegionsTest,
	"VoxelWorlds.Generation.CaveEntrances.Regions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRegionsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FRoadAndLake Fixture = MakeRoadAndLake(*World.Config);
	const FVoxelCaveEntranceSettings Settings = World.Config->CaveConfiguration->Entrances.Sanitized(World.Config->VoxelSize);
	const float VoxelSize = World.Config->VoxelSize;
	auto ContextFor = [&](const FIntPoint& Cell)
	{
		return GatherFor(*World.Config, Fixture, FVoxelCaveEntrances::GetCellGatherBounds(Settings, VoxelSize, Cell));
	};

	// The window's 400 cells, crossed by the road, with the lake's to the north
	TArray<FIntPoint> Targets;
	for (int32 Y = WindowMin.Y; Y < WindowMin.Y + WindowCells; ++Y)
	{
		for (int32 X = WindowMin.X; X < WindowMin.X + WindowCells; ++X)
		{
			Targets.Add(FIntPoint(X, Y));
		}
	}

	// On workers, all at once
	TArray<FCellRef> Parallel;
	Parallel.SetNum(Targets.Num());
	ParallelFor(Targets.Num(), [&](int32 Index)
	{
		Parallel[Index] = FVoxelCaveEntrances::ComputeCell(ContextFor(Targets[Index]), Targets[Index]);
	}, EParallelForFlags::Unbalanced);

	int32 Sites = 0;
	int32 Compared = 0;
	int32 Differ = 0;
	for (int32 Index = 0; Index < Targets.Num(); ++Index)
	{
		const FIntPoint Cell = Targets[Index];
		const FVoxelCaveEntranceContext Own = ContextFor(Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Alone = FVoxelCaveEntrances::ComputeCell(Own, Cell);
		Sites += Alone->bHasSite ? 1 : 0;

		// After its eight neighbours, each from its own gather
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				if (DX || DY)
				{
					FVoxelCaveEntrances::ComputeCell(ContextFor(Cell + FIntPoint(DX, DY)), Cell + FIntPoint(DX, DY));
				}
			}
		}
		const TSharedRef<const FVoxelCaveEntranceCell> After = FVoxelCaveEntrances::ComputeCell(Own, Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Twice = FVoxelCaveEntrances::ComputeCell(Own, Cell);

		// From a gather twice as wide
		const FBox2D Bounds = FVoxelCaveEntrances::GetCellGatherBounds(Settings, VoxelSize, Cell);
		const FBox2D Wide(Bounds.GetCenter() - Bounds.GetExtent() * 2.0, Bounds.GetCenter() + Bounds.GetExtent() * 2.0);
		const TSharedRef<const FVoxelCaveEntranceCell> Wider = FVoxelCaveEntrances::ComputeCell(GatherFor(*World.Config, Fixture, Wide), Cell);

		const TPair<const TCHAR*, const FVoxelCaveEntranceCell*> Others[] = {
			{ TEXT("after its neighbours"), &After.Get() }, { TEXT("twice"), &Twice.Get() }, { TEXT("from a wider gather"), &Wider.Get() },
			{ TEXT("on a worker"), Parallel[Index].Get() } };
		for (const TPair<const TCHAR*, const FVoxelCaveEntranceCell*>& Other : Others)
		{
			FString Why;
			if (!SameCell(*Alone, *Other.Value, Why))
			{
				AddError(FString::Printf(TEXT("cell (%d, %d) %s differs from the cell alone in %s"), Cell.X, Cell.Y, Other.Key, *Why));
				++Differ;
			}
			++Compared;
		}
	}
	AddInfo(FString::Printf(TEXT("Regions: %d cells, %d with a site, %d comparisons"), Targets.Num(), Sites, Compared));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
	}
	TestEqual(TEXT("comparisons that differ"), Differ, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceSteepestTest,
	"VoxelWorlds.Generation.CaveEntrances.Steepest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceSteepestTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FVoxelCaveEntranceContext Eight = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	Eight.Settings.Candidates = 8;
	FVoxelCaveEntranceContext One = Eight;
	One.Settings.Candidates = 1;

	// Eight candidates, one cell at a time on this thread so that a cell's time can be read (no assertion is made on it)
	TArray<FCellRef> EightCells;
	TArray<double> Times;
	for (int32 Index = 0; Index < WindowCells * WindowCells; ++Index)
	{
		const FIntPoint Cell(WindowMin.X + Index % WindowCells, WindowMin.Y + Index / WindowCells);
		const double Start = FPlatformTime::Seconds();
		EightCells.Add(FVoxelCaveEntrances::ComputeCell(Eight, Cell));
		Times.Add(1000.0 * (FPlatformTime::Seconds() - Start));
	}
	Times.Sort();
	const TArray<FCellRef> OneCells = ComputeWindow(One, WindowMin, WindowCells, WindowCells);

	auto ShareSteep = [](const TArray<FCellRef>& Cells, int32& OutSites)
	{
		int32 Steep = 0;
		OutSites = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (Cell->bHasSite)
			{
				++OutSites;
				Steep += Cell->Site.SlopeDegrees >= 15.0f ? 1 : 0;
			}
		}
		return OutSites > 0 ? static_cast<double>(Steep) / OutSites : 0.0;
	};
	int32 SitesEight = 0;
	int32 SitesOne = 0;
	const double ShareEight = ShareSteep(EightCells, SitesEight);
	const double ShareOne = ShareSteep(OneCells, SitesOne);
	AddInfo(FString::Printf(TEXT("Steepest: 8 candidates %d sites, %.1f %% at 15 degrees or more; 1 candidate %d sites, %.1f %%"),
		SitesEight, 100.0 * ShareEight, SitesOne, 100.0 * ShareOne));
	AddInfo(FString::Printf(TEXT("Steepest: a cell of 8 candidates took %.2f ms at the median, %.2f at the 90th percentile, %.2f at most (this thread, one at a time)"),
		Times[Times.Num() / 2], Times[(Times.Num() * 9) / 10], Times.Last()));
	AddInfo(FString::Printf(TEXT("Steepest: 8 candidates by reject: %s"), *DescribeRejects(EightCells)));
	AddInfo(FString::Printf(TEXT("Steepest: 1 candidate by reject: %s"), *DescribeRejects(OneCells)));
	AddInfo(FString::Printf(TEXT("Steepest: 1 candidate, %s"), *DescribeSites(OneCells)));
	if (SitesEight < MinSites || SitesOne < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d and %d sites in the window"), SitesEight, SitesOne));
		return false;
	}
	TestTrue(TEXT("eight candidates put at least the share of one on ground of 15 degrees or more"), ShareEight >= ShareOne);

	// Every valid candidate steeper than the site (or as steep, with a lower k) was walked and did not reach
	FFailures Failures(*this);
	for (const FCellRef& Cell : EightCells)
	{
		if (!Cell->bHasSite)
		{
			continue;
		}
		const int32 Site = Cell->Site.Candidate;
		for (int32 K = 0; K < Cell->CandidateRejects.Num(); ++K)
		{
			const EReject Reject = Cell->CandidateRejects[K];
			if (K == Site || IsColumnReject(Reject))
			{
				continue;
			}
			const float Slope = Cell->CandidateSlopes[K];
			if (Slope > Cell->Site.SlopeDegrees || (Slope == Cell->Site.SlopeDegrees && K < Site))
			{
				Failures.Expect(IsWalkReject(Reject), FString::Printf(TEXT("cell (%d, %d): candidate %d (%.2f degrees) is steeper than the site (%.2f) and is %s"),
					Cell->Cell.X, Cell->Cell.Y, K, Slope, Cell->Site.SlopeDegrees, RejectName(Reject)));
			}
		}
	}
	TestEqual(TEXT("steeper valid candidates not walked or reached"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceCandidate0Test,
	"VoxelWorlds.Generation.CaveEntrances.Candidate0",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceCandidate0Test::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	Context.Settings.Candidates = 1;
	const double CellSize = Context.Settings.CellSize;
	const int32 Seed = Context.Noise.Seed;

	// Every site of the window stands at its cell's candidate 0, the first candidate's hashed point
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	FFailures Failures(*this);
	for (const FCellRef& Cell : Cells)
	{
		if (!Cell->bHasSite)
		{
			continue;
		}
		const FVector2D Expected = CandidatePoint(Seed, Cell->Cell, 0, CellSize);
		Failures.Expect(Cell->Site.Candidate == 0 && FMath::Abs(Cell->Site.Mouth.X - Expected.X) < 1.0e-6 && FMath::Abs(Cell->Site.Mouth.Y - Expected.Y) < 1.0e-6,
			FString::Printf(TEXT("cell (%d, %d): the mouth (%.3f, %.3f) is not the hashed point (%.3f, %.3f)"), Cell->Cell.X, Cell->Cell.Y,
				Cell->Site.Mouth.X, Cell->Site.Mouth.Y, Expected.X, Expected.Y));
	}

	// The recorded mouths (T5A record, section 4.14; mouths 2 and 7 are one place): each is its cell's first candidate's
	// hashed point, and a site here wherever the rule keeps one there. A mouth that is not a site is named with its
	// reject, and for a shallow step with the step and the column rule, from the test's own walk.
	const FVector2D Recorded[] = { { 5000.0, -66211.0 }, { -79562.0, 124469.0 }, { 39068.0, -66156.0 }, { -85139.0, 11608.0 }, { 153642.0, 5901.0 },
		{ 46071.0, -130142.0 }, { -79562.0, 124469.0 }, { 12131.0, 6531.0 }, { -51552.0, -50771.0 } };
	int32 Kept = 0;
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Recorded); ++Index)
	{
		const FIntPoint Cell = FVoxelCaveEntrances::CellAt(Context.Settings, Recorded[Index].X, Recorded[Index].Y);
		const FVector2D Expected = CandidatePoint(Seed, Cell, 0, CellSize);
		TestTrue(FString::Printf(TEXT("recorded mouth %d (%.0f, %.0f) is its cell's hashed point (%.2f, %.2f)"), Index + 1, Recorded[Index].X, Recorded[Index].Y,
			Expected.X, Expected.Y), FVector2D::Distance(Expected, Recorded[Index]) < 1.0);
		const TSharedRef<const FVoxelCaveEntranceCell> Result = FVoxelCaveEntrances::ComputeCell(Context, Cell);
		if (Result->bHasSite)
		{
			++Kept;
			TestTrue(FString::Printf(TEXT("recorded mouth %d is the site here"), Index + 1), FVector2D::Distance(FVector2D(Result->Site.Mouth), Expected) < 1.0e-6);
			AddInfo(FString::Printf(TEXT("recorded mouth %d: cell (%d, %d), a site here"), Index + 1, Cell.X, Cell.Y));
			continue;
		}
		const EReject Reject = Result->CandidateRejects.Num() ? Result->CandidateRejects[0] : EReject::None;
		FString Detail;
		if (Reject == EReject::ShallowStep)
		{
			const FWalkTrace Trace = TraceWalk(Context, Cell, 0);
			TestEqual(FString::Printf(TEXT("recorded mouth %d: the test's walk ends as the rule's"), Index + 1), RejectName(Trace.Reject), RejectName(Reject));
			Detail = FString::Printf(TEXT(" at step %d (cover %.0f): %s"), Trace.Step, Trace.Cover, *Trace.Why);
		}
		AddInfo(FString::Printf(TEXT("recorded mouth %d: cell (%d, %d), not a site here: %s%s"), Index + 1, Cell.X, Cell.Y, RejectName(Reject), *Detail));
	}
	AddInfo(FString::Printf(TEXT("Candidate0: %d sites in the window; %d of the nine recorded mouths are sites here"), Sites, Kept));
	TestEqual(TEXT("mouths off the hashed point"), Failures.Count, 0);
	return true;
}

namespace VoxelCaveEntranceTestUtil
{
	/**
	 * Every site of a window read again by the floor probe (FVoxelCaveEntrances::ProbeFloor, a voxel of tolerance): no
	 * opening over the drop, no cave floor standing over the tube's by more than the drop and a voxel at a centre arrival.
	 * The probe reads the tube's sides whatever the context's bProbeTubeSides; where the walk probed the centre line alone,
	 * an opening at a side is counted, not asserted.
	 * @param OutThrough Set to the sites that arrived through their floor
	 * @param OutCentre Set to the sites that arrived at their centre
	 * @param OutByHeading Set to the sites by their heading index
	 * @param OutPockets Set to the sites of either kind into a pocket (FVoxelCaveEntrances::IsPocket's Pocket)
	 * @param OutCentrePockets Set to the sites at their centre into a pocket (of OutPockets)
	 * @param OutCapped Set to the sites whose pocket fill held its cap before it could tell (IsPocket's Capped)
	 * @param OutStartNotCave Set to the sites whose arrival's nearest voxel, where IsPocket's fill starts, is not cave air
	 *        (air with the caves over rock without them; IsPocket's NotCaveAir, which the test's own read must match)
	 * @param OutSideViolations Set to the openings over the drop at a side, where the walk probed the centre line alone
	 * @return The deepest drop under an opening, over every site
	 */
	float ProbeFloors(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const TArray<FCellRef>& Cells, const TCHAR* Label, int32& OutThrough,
		int32& OutCentre, TArray<int32>& OutByHeading, int32& OutPockets, int32& OutCentrePockets, int32& OutCapped, int32& OutStartNotCave, int32& OutSideViolations)
	{
		OutSideViolations = 0;
		OutThrough = 0;
		OutCentre = 0;
		OutPockets = 0;
		OutCentrePockets = 0;
		OutCapped = 0;
		OutStartNotCave = 0;
		TArray<EVoxelCaveEntrancePocket> Pockets;
		Pockets.Init(EVoxelCaveEntrancePocket::Open, Cells.Num());
		TArray<bool> StartCave;
		StartCave.Init(true, Cells.Num());
		OutByHeading.Init(0, 8);
		float Deepest = 0.0f;
		TArray<FVoxelCaveEntranceFloorProbe> Probes;
		Probes.SetNum(Cells.Num());
		ParallelFor(Cells.Num(), [&](int32 Index)
		{
			if (Cells[Index]->bHasSite)
			{
				Probes[Index] = FVoxelCaveEntrances::ProbeFloor(Context, Cells[Index]->Site, Context.VoxelSize);
				Pockets[Index] = FVoxelCaveEntrances::IsPocket(Context, Cells[Index]->Site);
				// The fill's start by the fill's own test: air with the caves over rock without them
				const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize,
					VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Cells[Index]->Site.Arrival));
				const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
				StartCave[Index] = !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
					&& FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
			}
		}, EParallelForFlags::Unbalanced);
		for (int32 Index = 0; Index < Cells.Num(); ++Index)
		{
			const FVoxelCaveEntranceCell& Cell = *Cells[Index];
			if (!Cell.bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceFloorProbe& Probe = Probes[Index];
			(Cell.Site.bThroughFloor ? OutThrough : OutCentre) += 1;
			const bool bPocket = Pockets[Index] == EVoxelCaveEntrancePocket::Pocket;
			OutPockets += bPocket ? 1 : 0;
			OutCentrePockets += bPocket && !Cell.Site.bThroughFloor ? 1 : 0;
			OutCapped += Pockets[Index] == EVoxelCaveEntrancePocket::Capped ? 1 : 0;
			Failures.Expect((Pockets[Index] == EVoxelCaveEntrancePocket::NotCaveAir) == !StartCave[Index],
				FString::Printf(TEXT("%s cell (%d, %d): IsPocket answers %s where the test reads the arrival's nearest voxel as %s"), Label, Cell.Cell.X, Cell.Cell.Y,
					LexToString(Pockets[Index]), StartCave[Index] ? TEXT("cave air") : TEXT("not cave air")));
			if (!StartCave[Index])
			{
				++OutStartNotCave;
				Failures.Test.AddInfo(FString::Printf(TEXT("%s cell (%d, %d) heading %d%s: the arrival's nearest voxel is not cave air"), Label, Cell.Cell.X, Cell.Cell.Y,
					Cell.Site.Heading, Cell.Site.bThroughFloor ? TEXT(" through the floor") : TEXT(" at its centre")));
			}
			++OutByHeading[FMath::Clamp(Cell.Site.Heading, 0, 7)];
			Deepest = FMath::Max(Deepest, Probe.DeepestDrop);
			Failures.Expect(Probe.Probes > 0, FString::Printf(TEXT("%s cell (%d, %d): the floor probe looked at no point"), Label, Cell.Cell.X, Cell.Cell.Y));
			for (const FString& Violation : Probe.Violations)
			{
				if (!Context.bProbeTubeSides && (Violation.Contains(TEXT(", left:")) || Violation.Contains(TEXT(", right:"))))
				{
					++OutSideViolations;
					continue;
				}
				Failures.Add(FString::Printf(TEXT("%s cell (%d, %d) heading %d%s: %s"), Label, Cell.Cell.X, Cell.Cell.Y, Cell.Site.Heading,
					Cell.Site.bThroughFloor ? TEXT(" through the floor") : TEXT(""), *Violation));
			}
			Failures.Expect(Probe.ArrivalRise <= Context.Settings.ArrivalDrop + Context.VoxelSize,
				FString::Printf(TEXT("%s cell (%d, %d): the cave's floor stands %.1f over the tube's at the arrival"), Label, Cell.Cell.X, Cell.Cell.Y, Probe.ArrivalRise));
		}
		return Deepest;
	}

	/** The sites' count by heading index, as a line for the log */
	FString DescribeHeadings(const TArray<int32>& ByHeading)
	{
		FString Out;
		for (int32 Index = 0; Index < ByHeading.Num(); ++Index)
		{
			Out += FString::Printf(TEXT("%sh%d=%d"), Index ? TEXT(" ") : TEXT(""), Index, ByHeading[Index]);
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceFloorTest,
	"VoxelWorlds.Generation.CaveEntrances.Floor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceFloorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestEqual(TEXT("the fixture's drop is the default"), Context.Settings.ArrivalDrop, 100.0f);
	TestTrue(TEXT("the context probes the tube's sides by default"), Context.bProbeTubeSides);
	FFailures Failures(*this);

	// The main window: both kinds of arrival, every site's floor within the drop
	const TArray<FCellRef> Cells = MainWindowCells(*this, Context);
	const int32 Sites = CountSites(Cells);
	int32 Through = 0;
	int32 Centre = 0;
	TArray<int32> ByHeading;
	int32 Pockets = 0;
	int32 CentrePockets = 0;
	int32 Capped = 0;
	int32 StartNotCave = 0;
	int32 SideOpenings = 0;
	const float Deepest = ProbeFloors(Failures, Context, Cells, TEXT("window"), Through, Centre, ByHeading, Pockets, CentrePockets, Capped, StartNotCave, SideOpenings);
	AddInfo(FString::Printf(TEXT("[EntranceFloor] window cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f headings %s; candidates by reject: %s"),
		Cells.Num(), Sites, Through, Pockets, Pockets - CentrePockets, CentrePockets, Sites - Pockets - Capped - StartNotCave, Capped, StartNotCave, Centre, Deepest, *DescribeHeadings(ByHeading), *DescribeRejects(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	TestTrue(TEXT("a site arrives through its floor"), Through > 0);
	TestTrue(TEXT("a site arrives at its centre"), Centre > 0);
	for (const FCellRef& Cell : Cells)
	{
		CheckCell(Failures, Context, *Cell, TEXT("window"));
	}

	// The same window with the centre line alone probed by the walk (the floor probe reads the sides whatever the flag)
	{
		FVoxelCaveEntranceContext Sides = Context;
		Sides.bProbeTubeSides = false;
		const TArray<FCellRef> SideCells = ComputeWindow(Sides, WindowMin, WindowCells, WindowCells);
		int32 SideThrough = 0;
		int32 SideCentre = 0;
		TArray<int32> SideByHeading;
		int32 SidePockets = 0;
		int32 SideCentrePockets = 0;
		int32 SideCapped = 0;
		int32 SideStartNotCave = 0;
		const float SideDeepest = ProbeFloors(Failures, Sides, SideCells, TEXT("centre only"), SideThrough, SideCentre, SideByHeading, SidePockets, SideCentrePockets, SideCapped, SideStartNotCave, SideOpenings);
		AddInfo(FString::Printf(TEXT("[EntranceFloor] centre_only cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f side_openings_over_drop=%d headings %s; candidates by reject: %s"),
			SideCells.Num(), CountSites(SideCells), SideThrough, SidePockets, SidePockets - SideCentrePockets, SideCentrePockets,
			CountSites(SideCells) - SidePockets - SideCapped - SideStartNotCave, SideCapped, SideStartNotCave, SideCentre, SideDeepest, SideOpenings, *DescribeHeadings(SideByHeading), *DescribeRejects(SideCells)));
		TestTrue(TEXT("centre only: not vacuous"), CountSites(SideCells) >= MinSites);
		for (const FCellRef& Cell : SideCells)
		{
			CheckCell(Failures, Sides, *Cell, TEXT("centre only"));
		}
	}

	// The relief world's 3 by 3 km
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		int32 ReliefThrough = 0;
		int32 ReliefCentre = 0;
		TArray<int32> ReliefByHeading;
		int32 ReliefPockets = 0;
		int32 ReliefCentrePockets = 0;
		int32 ReliefCapped = 0;
		int32 ReliefStartNotCave = 0;
		const float ReliefDeepest = ProbeFloors(Failures, ReliefContext, ReliefCells, TEXT("relief"), ReliefThrough, ReliefCentre, ReliefByHeading, ReliefPockets, ReliefCentrePockets, ReliefCapped, ReliefStartNotCave, SideOpenings);
		AddInfo(FString::Printf(TEXT("[EntranceFloor] relief cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f headings %s; candidates by reject: %s"),
			ReliefCells.Num(), CountSites(ReliefCells), ReliefThrough, ReliefPockets, ReliefPockets - ReliefCentrePockets, ReliefCentrePockets,
			CountSites(ReliefCells) - ReliefPockets - ReliefCapped - ReliefStartNotCave, ReliefCapped, ReliefStartNotCave, ReliefCentre, ReliefDeepest, *DescribeHeadings(ReliefByHeading), *DescribeRejects(ReliefCells)));
		TestTrue(TEXT("relief: not vacuous"), CountSites(ReliefCells) >= MinSites);
	}
	TestEqual(TEXT("sites whose tube's floor breaks the drop"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceHeadingsTest,
	"VoxelWorlds.Generation.CaveEntrances.Headings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceHeadingsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	const int32 Headings = Context.Settings.Headings;
	TestEqual(TEXT("the fixture walks the default headings"), Headings, FVoxelCaveEntranceSettings().Headings);
	const TArray<FCellRef> Cells = MainWindowCells(*this, Context);
	const int32 Sites = CountSites(Cells);
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}

	// Each cell recomputed from its candidates' walks (WalkCandidate on every heading), on the workers: the site is the
	// deepest arriving heading of the first candidate in the order with any; the candidates before it arrive on none and
	// carry NoFloor where the floor refused a heading, else their first heading's reject
	TArray<TArray<FString>> Lines;
	Lines.SetNum(Cells.Num());
	TArray<int32> Walked;
	Walked.Init(0, Cells.Num());
	// The cells whose site is not their candidate's first arriving heading (the deepest kept, not the first)
	TArray<int32> PastFirst;
	PastFirst.Init(0, Cells.Num());
	ParallelFor(Cells.Num(), [&](int32 Index)
	{
		const FVoxelCaveEntranceCell& Cell = *Cells[Index];
		TArray<FString>& Out = Lines[Index];
		TArray<int32> Order;
		for (int32 K = 0; K < Cell.CandidateRejects.Num(); ++K)
		{
			if (!IsColumnReject(Cell.CandidateRejects[K]))
			{
				Order.Add(K);
			}
		}
		Order.Sort([&Cell](int32 A, int32 B)
		{
			return Cell.CandidateSlopes[A] > Cell.CandidateSlopes[B] || (Cell.CandidateSlopes[A] == Cell.CandidateSlopes[B] && A < B);
		});
		for (const int32 K : Order)
		{
			bool bFloor = false;
			EReject First = EReject::None;
			TArray<FVoxelCaveEntranceSite> Arrivals;
			int32 FirstArriving = -1;
			for (int32 H = 0; H < Headings; ++H)
			{
				FVoxelCaveEntranceSite Site;
				const EReject Reject = FVoxelCaveEntrances::WalkCandidate(Context, Cell.Cell, K, H, Site);
				++Walked[Index];
				if (Reject == EReject::None)
				{
					if (Site.Heading != H)
					{
						Out.Add(FString::Printf(TEXT("candidate %d heading %d: the walk's site carries heading %d"), K, H, Site.Heading));
					}
					FirstArriving = FirstArriving < 0 ? H : FirstArriving;
					Arrivals.Add(Site);
					continue;
				}
				bFloor |= Reject == EReject::NoFloor;
				First = H == 0 ? Reject : First;
			}
			// The arrivals from the deepest down, ties by the lower heading; the first that is not a pocket where the context
			// refuses pockets (D247), else the deepest
			Arrivals.Sort([](const FVoxelCaveEntranceSite& A, const FVoxelCaveEntranceSite& B)
			{
				return A.ArrivalDepth > B.ArrivalDepth || (A.ArrivalDepth == B.ArrivalDepth && A.Heading < B.Heading);
			});
			bool bArrived = false;
			FVoxelCaveEntranceSite Best;
			int32 BestHeading = -1;
			for (const FVoxelCaveEntranceSite& Site : Arrivals)
			{
				if (!Context.bRefusePockets || FVoxelCaveEntrances::IsPocket(Context, Site) != EVoxelCaveEntrancePocket::Pocket)
				{
					Best = Site;
					BestHeading = Site.Heading;
					bArrived = true;
					break;
				}
			}
			const EReject Expected = bArrived ? EReject::None : !Arrivals.IsEmpty() ? EReject::Pocket : (bFloor ? EReject::NoFloor : First);
			if (Cell.CandidateRejects[K] != Expected)
			{
				Out.Add(FString::Printf(TEXT("candidate %d: the cell's reject %s, its headings' %s"), K, RejectName(Cell.CandidateRejects[K]), RejectName(Expected)));
			}
			if (!bArrived)
			{
				continue;
			}
			// The first candidate in the order with an arriving heading: the site, the deepest of its headings
			if (!Cell.bHasSite || Cell.Site.Candidate != K)
			{
				Out.Add(FString::Printf(TEXT("candidate %d arrives on heading %d, steeper than the site (has site %d, candidate %d)"), K, BestHeading, Cell.bHasSite,
					Cell.Site.Candidate));
				break;
			}
			PastFirst[Index] = Cell.Site.Heading != FirstArriving ? 1 : 0;
			FVoxelCaveEntranceCell Recomputed;
			Recomputed.Cell = Cell.Cell;
			Recomputed.bHasSite = true;
			Recomputed.Site = Best;
			Recomputed.CandidateRejects = Cell.CandidateRejects;
			Recomputed.CandidateSlopes = Cell.CandidateSlopes;
			FString Why;
			if (!SameCell(Cell, Recomputed, Why) || Cell.Site.Heading != BestHeading)
			{
				Out.Add(FString::Printf(TEXT("the site (heading %d, depth %.2f) is not the deepest arriving heading %d (depth %.2f): %s"), Cell.Site.Heading,
					Cell.Site.ArrivalDepth, BestHeading, Best.ArrivalDepth, *Why));
			}
			break;
		}
	}, EParallelForFlags::Unbalanced);

	FFailures Failures(*this);
	int32 Walks = 0;
	int32 DeeperThanFirst = 0;
	for (int32 Index = 0; Index < Cells.Num(); ++Index)
	{
		Walks += Walked[Index];
		DeeperThanFirst += PastFirst[Index];
		for (const FString& Line : Lines[Index])
		{
			Failures.Add(FString::Printf(TEXT("cell (%d, %d): %s"), Cells[Index]->Cell.X, Cells[Index]->Cell.Y, *Line));
		}
	}

	// The same window computed again, on this thread and in the reverse order: the same cells
	int32 Differ = 0;
	for (int32 Index = Cells.Num() - 1; Index >= 0; --Index)
	{
		FString Why;
		if (!SameCell(*Cells[Index], *FVoxelCaveEntrances::ComputeCell(Context, Cells[Index]->Cell), Why))
		{
			++Differ;
			Failures.Add(FString::Printf(TEXT("cell (%d, %d) computed again differs in %s"), Cells[Index]->Cell.X, Cells[Index]->Cell.Y, *Why));
		}
	}

	// One heading: every site takes heading 0
	FVoxelCaveEntranceContext One = Context;
	One.Settings.Headings = 1;
	const TArray<FCellRef> OneCells = ComputeWindow(One, WindowMin, WindowCells, WindowCells);
	int32 OneSites = 0;
	for (const FCellRef& Cell : OneCells)
	{
		if (Cell->bHasSite)
		{
			++OneSites;
			Failures.Expect(Cell->Site.Heading == 0, FString::Printf(TEXT("one heading: cell (%d, %d) takes heading %d"), Cell->Cell.X, Cell->Cell.Y, Cell->Site.Heading));
		}
	}
	TArray<int32> ByHeading;
	ByHeading.Init(0, Headings);
	for (const FCellRef& Cell : Cells)
	{
		if (Cell->bHasSite)
		{
			++ByHeading[FMath::Clamp(Cell->Site.Heading, 0, Headings - 1)];
		}
	}
	AddInfo(FString::Printf(TEXT("[EntranceHeadings] cells=%d sites=%d (one heading %d) walks=%d deeper_than_first=%d headings %s; candidates by reject: %s; one heading: %s"), Cells.Num(), Sites,
		OneSites, Walks, DeeperThanFirst, *DescribeHeadings(ByHeading), *DescribeRejects(Cells), *DescribeRejects(OneCells)));
	TestTrue(TEXT("one heading: not vacuous"), OneSites >= MinSites);
	TestTrue(TEXT("a site takes a heading other than the first"), ByHeading[0] < Sites);
	// Keeping the first arriving heading instead of the deepest would pass every check above but this one
	TestTrue(TEXT("a site keeps a deeper heading than its candidate's first arriving one"), DeeperThanFirst > 0);
	TestEqual(TEXT("cells computed again that differ"), Differ, 0);
	TestEqual(TEXT("sites off the deepest heading of the steepest arriving candidate"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceReachesCaveTest,
	"VoxelWorlds.Generation.CaveEntrances.ReachesCave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceReachesCaveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FFailures Failures(*this);
	// One window of a world: every site's arrival is cave air, and its tube joins cave air beyond R + 2V of its axis; a
	// pocket by the chunk fill is counted and logged whichever way it arrived, and no site is a pocket by IsPocket (D247)
	auto RunWindow = [this, &Failures](FStoreWorld& S, const TCHAR* Window, const FIntPoint& Min, int32 NX, int32 NY) -> bool
	{
		if (!S.Store.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: the entrance world makes no store"), Window));
			return false;
		}
		const bool bMainWindow = Min == WindowMin && NX == WindowCells && NY == WindowCells;
		const TArray<FCellRef> Cells = bMainWindow ? MainWindowCells(*this, S.Context) : ComputeWindow(S.Context, Min, NX, NY);
		StoreAll(*S.Store, Cells);
		const FSiteList Sites = FirstSites(Cells, Cells.Num());
		if (Sites.Num() < MinSites)
		{
			AddError(FString::Printf(TEXT("%s: vacuous: %d sites in the window"), Window, Sites.Num()));
			return false;
		}
		const FGrid Grid(S.Config());
		int32 Open = 0;
		int32 StepSolid = 0;
		int32 StepNearestSolid = 0;
		int32 StepFieldSolid = 0;
		int32 StepAsked = 0;
		int32 CaveWithout = 0;
		int32 CaveWithinRadius = 0;
		// The fill of the air the tube joins: its cap, and the sites by how much cave air beyond the tube they join
		constexpr int32 FillCap = 4000;
		int32 JoinedUnder50 = 0;
		int32 JoinedUnder200 = 0;
		int32 JoinedCapped = 0;
		int64 JoinedTotal = 0;
		TArray<FString> SmallJoins;
		// The tunnels through the floor, and the pockets of each kind (no cave air beyond R + 2V of the axis) by the chunk fill
		// below and by FVoxelCaveEntrances::IsPocket
		int32 ThroughFloor = 0;
		int32 PocketsThrough = 0;
		int32 PocketsCentre = 0;
		int32 IsPocketThrough = 0;
		int32 IsPocketCentre = 0;
		int32 IsPocketOpen = 0;
		int32 IsPocketCapped = 0;
		int32 IsPocketNotCave = 0;
		TArray<FString> Pockets;
		constexpr int32 Batch = 24;
		for (int32 First = 0; First < Sites.Num(); First += Batch)
		{
			const int32 Last = FMath::Min(First + Batch, Sites.Num());
			TSet<FIntVector> Set;
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FVoxelCaveEntranceSite& Site = *Sites[Index];
				const FIntVector Nearest = Grid.Nearest(Site.Arrival);
				for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
				{
					Set.Add(Grid.ChunkOfVoxel(Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1)));
				}
				AddCornerChunks(Grid, Site.Arrival, Set);
				AddCornerChunks(Grid, Site.bThroughFloor ? Site.Points.Last() : Site.Points[Site.Points.Num() - 2], Set);
			}
			FChunks With;
			FChunks Without;
			GeneratePairs(S, S.Store, S.Context, Set.Array(), With, Without);
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FVoxelCaveEntranceSite& Site = *Sites[Index];
				const FString Label = FString::Printf(TEXT("%s: site of cell (%d, %d)"), Window, Site.Cell.X, Site.Cell.Y);
				// The arrival's 8 corners with the store: the nearest voxel is one of them (the tube's own air; the fill below is
				// what shows the tube opens into more than itself)
				const FIntVector Base = Grid.Floor(Site.Arrival);
				bool bAirWith = false;
				for (int32 Corner = 0; Corner < 8; ++Corner)
				{
					bAirWith |= !VoxelAt(With, Grid, Base + FIntVector(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1))->IsSolid();
				}
				// Without it, cave air in the arrival's neighbourhood: its nearest voxel and the 26 about it, air carrying the
				// underground flag (open air over a shallow arrival is not a cave)
				const FIntVector Nearest = Grid.Nearest(Site.Arrival);
				bool bAirWithout = false;
				for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
				{
					const FVoxelData* Voxel = VoxelAt(Without, Grid, Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1));
					bAirWithout |= !Voxel->IsSolid() && Voxel->HasUndergroundFlag();
				}
				Open += bAirWith ? 1 : 0;
				CaveWithout += bAirWithout ? 1 : 0;
				switch (FVoxelCaveEntrances::IsPocket(S.Context, Site))
				{
				case EVoxelCaveEntrancePocket::Pocket: (Site.bThroughFloor ? IsPocketThrough : IsPocketCentre) += 1; break;
				case EVoxelCaveEntrancePocket::Capped: ++IsPocketCapped; break;
				case EVoxelCaveEntrancePocket::NotCaveAir: ++IsPocketNotCave; break;
				default: ++IsPocketOpen; break;
				}
				// Through the floor the arrival is the opening's point: rock without the caves and air with them, by the reader
				if (Site.bThroughFloor)
				{
					++ThroughFloor;
					const bool bReaderAir = !FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid();
					const bool bReaderRock = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, nullptr,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid();
					Failures.Expect(bReaderAir && bReaderRock, FString::Printf(TEXT("%s: the opening (%.0f, %.0f, %.0f) is not cave by the reader (air with the caves %d, rock without %d)"),
						*Label, Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z, bReaderAir ? 1 : 0, bReaderRock ? 1 : 0));
				}
				Failures.Expect(bAirWith, FString::Printf(TEXT("%s: the arrival (%.0f, %.0f, %.0f) is closed in its chunk"), *Label, Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z));

				// With it, the air the tube joins: a 6-connected fill over the air of the arrival's chunk and the chunks that touch
				// it, from the air voxel nearest the arrival, through the tube (within R + 2V of the axis) and cave air (the
				// underground flag; open air outside the tube is not passed, so the fill cannot leave by the mouth). The tube opens
				// into a cave when the fill reaches air farther than R + 2V from every segment of the axis.
				if (bAirWith)
				{
					const double Tube = S.R() + 2.0 * S.V();
					const FIntVector ArrivalChunk = Grid.ChunkOfVoxel(Nearest);
					FChunks Extra;
					FChunks Unused;
					auto FillVoxel = [&](const FIntVector& Global) -> const FVoxelData*
					{
						const FIntVector Chunk = Grid.ChunkOfVoxel(Global);
						const FIntVector Off = Chunk - ArrivalChunk;
						if (FMath::Abs(Off.X) > 1 || FMath::Abs(Off.Y) > 1 || FMath::Abs(Off.Z) > 1)
						{
							return nullptr;
						}
						if (const FVoxelData* Voxel = VoxelAt(With, Grid, Global))
						{
							return Voxel;
						}
						if (!Extra.Contains(Chunk))
						{
							GeneratePairs(S, S.Store, S.Context, { Chunk }, Extra, Unused, TFunction<void(FVoxelNoiseGenerationRequest&)>(), false);
						}
						return VoxelAt(Extra, Grid, Global);
					};
					auto FromAxis = [&](const FIntVector& Global)
					{
						const FVector P = Grid.Origin + FVector(Global) * Grid.VoxelSize;
						double Best = TNumericLimits<double>::Max();
						for (int32 Point = 0; Point + 1 < Site.Points.Num(); ++Point)
						{
							Best = FMath::Min(Best, SegmentDistance3D(P, Site.Points[Point], Site.Points[Point + 1]));
						}
						return Best;
					};
					FIntVector Start = Nearest;
					double StartDistance = -1.0;
					for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
					{
						const FIntVector Global = Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1);
						const FVoxelData* Voxel = FillVoxel(Global);
						const double Distance = FVector::Dist(Grid.Origin + FVector(Global) * Grid.VoxelSize, Site.Arrival);
						if (Voxel && !Voxel->IsSolid() && (StartDistance < 0.0 || Distance < StartDistance))
						{
							Start = Global;
							StartDistance = Distance;
						}
					}
					TArray<FIntVector> Queue;
					TSet<FIntVector> Seen;
					Queue.Add(Start);
					Seen.Add(Start);
					int32 Beyond = 0;
					int32 BeyondWall = 0;
					bool bCapped = false;
					static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
					for (int32 Head = 0; Head < Queue.Num(); ++Head)
					{
						if (Queue.Num() >= FillCap)
						{
							bCapped = true;
							break;
						}
						const FIntVector Current = Queue[Head];
						for (const FIntVector& Step : Steps)
						{
							const FIntVector Next = Current + Step;
							if (Seen.Contains(Next))
							{
								continue;
							}
							const FVoxelData* Voxel = FillVoxel(Next);
							if (!Voxel || Voxel->IsSolid())
							{
								continue;
							}
							const double Distance = FromAxis(Next);
							const bool bOutside = Distance > Tube;
							if (bOutside && !Voxel->HasUndergroundFlag())
							{
								continue;
							}
							Seen.Add(Next);
							Queue.Add(Next);
							Beyond += bOutside ? 1 : 0;
							BeyondWall += Distance > S.R() + S.V() && Voxel->HasUndergroundFlag() ? 1 : 0;
						}
					}
					JoinedUnder50 += Beyond < 50 ? 1 : 0;
					JoinedUnder200 += Beyond < 200 ? 1 : 0;
					JoinedCapped += bCapped ? 1 : 0;
					JoinedTotal += Beyond;
					if (Beyond < 50)
					{
						SmallJoins.Add(FString::Printf(TEXT("cell (%d, %d) mouth (%.0f, %.0f, %.0f): %d voxels of cave air beyond the tube (fill %d%s)"),
							Site.Cell.X, Site.Cell.Y, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z, Beyond, Queue.Num(), bCapped ? TEXT(", capped") : TEXT("")));
					}
					if (Beyond == 0)
					{
						// A pocket by the chunk fill, whichever way the tunnel arrived: counted (IsPocket's count is the one failed)
						(Site.bThroughFloor ? PocketsThrough : PocketsCentre) += 1;
						Pockets.Add(FString::Printf(TEXT("cell (%d, %d) mouth (%.0f, %.0f, %.0f) %s heading %d (fill %d voxels, %d of cave air beyond R + V)"),
							Site.Cell.X, Site.Cell.Y, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z, Site.bThroughFloor ? TEXT("through the floor") : TEXT("at its centre"),
							Site.Heading, Queue.Num(), BeyondWall));
					}
				}
				if (!bAirWithout)
				{
					// What the rule saw at the arrival, and how far the nearest air of the chunk without the store lies
					const FVoxelData Point = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes);
					const FVoxelData Rock = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, nullptr,
						S.Context.Water, S.Context.bEnableBiomes);
					FChunks Wide;
					FChunks Unused;
					TSet<FIntVector> WideSet;
					for (int32 Neighbour = 0; Neighbour < 729; ++Neighbour)
					{
						WideSet.Add(Grid.ChunkOfVoxel(Nearest + FIntVector(Neighbour % 9 - 4, (Neighbour / 9) % 9 - 4, Neighbour / 81 - 4)));
					}
					GeneratePairs(S, S.Store, S.Context, WideSet.Array(), Unused, Wide);
					// The arrival on a cave's wall (the rule read air at the point, the grid holds rock about it): the tunnel reaches
					// the cave when the cave's air in the chunk lies within the tube's radius of the arrival
					double Air = -1.0;
					for (int32 Neighbour = 0; Neighbour < 729; ++Neighbour)
					{
						const FIntVector Global = Nearest + FIntVector(Neighbour % 9 - 4, (Neighbour / 9) % 9 - 4, Neighbour / 81 - 4);
						const double Distance = FVector::Dist(Grid.Origin + FVector(Global) * Grid.VoxelSize, Site.Arrival);
						const FVoxelData* Voxel = VoxelAt(Wide, Grid, Global);
						if (!Voxel->IsSolid() && Voxel->HasUndergroundFlag() && (Air < 0.0 || Distance < Air))
						{
							Air = Distance;
						}
					}
					if (Air >= 0.0 && Air <= S.R())
					{
						++CaveWithinRadius;
					}
					else
					{
						Failures.Add(FString::Printf(TEXT("%s: without the store no cave air within the tube's radius of the arrival (the point's density with the caves %d, without %d; the nearest air within 4 voxels %.0f away, -1 none)"),
							*Label, Point.Density, Rock.Density, Air));
					}
					AddInfo(FString::Printf(TEXT("ReachesCave: %s: the arrival on the cave's wall (the point's density with the caves %d, without %d); the cave's nearest air in the chunk %.0f from it, the tube's radius %.0f"),
						*Label, Point.Density, Rock.Density, Air, S.R()));
				}
				// The step before the arrival, where the walk was still in rock (the lifted mouth is no step): through the floor the
				// last step, over the opening, where the walk found rock with the caves (a step in the open is not asked). The rule
				// reads the step's point; the chunk holds the grid about it, and a step within a voxel of the cave's wall can have
				// air at its nearest voxel: the chunk holds rock there when one of its 8 corners is solid. The nearest voxel and the
				// corners' densities interpolated at the step are counted too.
				const bool bStepAsked = Site.bThroughFloor
					? FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Points.Last(), S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid()
					: Site.Points.Num() > 2;
				if (bStepAsked)
				{
					++StepAsked;
					const FVector Step = Site.bThroughFloor ? Site.Points.Last() : Site.Points[Site.Points.Num() - 2];
					const FIntVector StepBase = Grid.Floor(Step);
					const FVector Fraction = (Step - Grid.Origin) / Grid.VoxelSize - FVector(StepBase);
					double Field = 0.0;
					bool bRock = false;
					for (int32 Corner = 0; Corner < 8; ++Corner)
					{
						const FIntVector Offset(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1);
						const FVoxelData& Voxel = *VoxelAt(Without, Grid, StepBase + Offset);
						const double Weight = (Offset.X ? Fraction.X : 1.0 - Fraction.X) * (Offset.Y ? Fraction.Y : 1.0 - Fraction.Y) * (Offset.Z ? Fraction.Z : 1.0 - Fraction.Z);
						Field += Weight * Voxel.Density;
						bRock |= Voxel.IsSolid();
					}
					StepNearestSolid += VoxelAt(Without, Grid, Grid.Nearest(Step))->IsSolid() ? 1 : 0;
					StepFieldSolid += Field >= VOXEL_SURFACE_THRESHOLD ? 1 : 0;
					StepSolid += bRock ? 1 : 0;
					if (!bRock)
					{
						const FVoxelData Point = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Step, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
							S.Context.Water, S.Context.bEnableBiomes);
						Failures.Add(FString::Printf(TEXT("%s: without the store the step before the arrival has no rock on its corners (field %.1f; the point itself %d)"),
							*Label, Field, Point.Density));
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("ReachesCave %s: %d sites; arrival open with the store %d; air in the arrival's neighbourhood without it %d (and %d more within the tube's radius); the step before the arrival without it: rock on its corners %d, its nearest voxel solid %d, its interpolated field solid %d, of %d"),
			Window, Sites.Num(), Open, CaveWithout, CaveWithinRadius, StepSolid, StepNearestSolid, StepFieldSolid, StepAsked));
		AddInfo(FString::Printf(TEXT("ReachesCave %s: cave air the tube joins beyond R + 2V of its axis (a fill capped at %d voxels): under 50 voxels at %d sites, under 200 at %d, the cap reached at %d, of %d; %lld voxels in all"),
			Window, FillCap, JoinedUnder50, JoinedUnder200, JoinedCapped, Sites.Num(), JoinedTotal));
		for (const FString& Small : SmallJoins)
		{
			AddInfo(FString::Printf(TEXT("ReachesCave %s: a small join: %s"), Window, *Small));
		}
		const int32 Centre = Sites.Num() - ThroughFloor;
		const int32 PocketsAll = PocketsThrough + PocketsCentre;
		AddInfo(FString::Printf(TEXT("[EntrancePockets] %s sites=%d centre=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d share=%.1f%% is_pocket_through_floor=%d is_pocket_centre=%d is_pocket_open=%d is_pocket_capped=%d is_pocket_not_cave=%d%s%s"),
			Window, Sites.Num(), Centre, ThroughFloor, PocketsAll, PocketsThrough, PocketsCentre, 100.0 * PocketsAll / Sites.Num(), IsPocketThrough, IsPocketCentre,
			IsPocketOpen, IsPocketCapped, IsPocketNotCave,
			Pockets.IsEmpty() ? TEXT("") : TEXT(": "), *FString::Join(Pockets, TEXT("; "))));
		// The pockets are FVoxelCaveEntrances::IsPocket's (the one definition, G419); the chunk fill's count above is logged beside them
		const int32 IsPocketAll = IsPocketThrough + IsPocketCentre;
		TestEqual(FString::Printf(TEXT("%s: sites of either kind that are pockets by IsPocket (of %d), the rule refusing them"), Window, Sites.Num()), IsPocketAll, 0);
		return true;
	};
	FStoreWorld Main(MakeEntranceWorld());
	const bool bMain = RunWindow(Main, TEXT("window"), WindowMin, WindowCells, WindowCells);
	FStoreWorld Relief(MakeEntranceReliefWorld());
	const bool bRelief = RunWindow(Relief, TEXT("relief"), FIntPoint(-5, -5), 10, 10);
	TestEqual(TEXT("sites whose tunnel does not reach its cave in the chunks"), Failures.Count, 0);
	return bMain && bRelief;
}

namespace VoxelCaveEntrancePocketTestUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** Cave air by the single-voxel reader, as FVoxelCaveEntrances::IsPocket reads it: air with the caves over rock without them */
	bool IsCaveAir(const FVoxelCaveEntranceContext& Context, const FIntVector& Index)
	{
		const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
		const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize, Index);
		return !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
			&& FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
	}

	/**
	 * The test's own fill of a site's cave air with no cap but a safety bound: how many voxels it held, and whether it
	 * reached cave air farther than R + 2V from the axis.
	 */
	int32 FillUncapped(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site, bool& bOutBeyond)
	{
		const double V = Context.VoxelSize;
		const double Tube = 0.5 * Context.Settings.Width + 2.0 * V;
		const FIntVector Start = VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Site.Arrival);
		TArray<FIntVector> Queue = { Start };
		TSet<FIntVector> Seen = { Start };
		bOutBeyond = false;
		static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
		for (int32 Head = 0; Head < Queue.Num() && Queue.Num() < 200000 && !bOutBeyond; ++Head)
		{
			for (const FIntVector& Step : Steps)
			{
				const FIntVector Next = Queue[Head] + Step;
				if (Seen.Contains(Next))
				{
					continue;
				}
				Seen.Add(Next);
				if (!IsCaveAir(Context, Next))
				{
					continue;
				}
				const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Next);
				double Best = TNumericLimits<double>::Max();
				for (int32 Point = 0; Point + 1 < Site.Points.Num(); ++Point)
				{
					Best = FMath::Min(Best, SegmentDistance3D(P, Site.Points[Point], Site.Points[Point + 1]));
				}
				bOutBeyond |= Best > Tube;
				Queue.Add(Next);
			}
		}
		return Queue.Num();
	}

	/**
	 * A raster of lines along X, spaced closer than the tube's reach, filling a cube about a point: as a site's axis, every
	 * voxel of the cube lies within R + 2V of it, so a fill from the point leaves the footprint only past the cube's faces.
	 */
	TArray<FVector> MakeRaster(const FVector& Centre, double Half, double Spacing)
	{
		TArray<FVector> Points;
		const int32 Lines = FMath::CeilToInt32(2.0 * Half / Spacing);
		for (int32 K = 0; K <= Lines; ++K)
		{
			for (int32 J = 0; J <= Lines; ++J)
			{
				const bool bForward = (K * (Lines + 1) + J) % 2 == 0;
				const FVector Row(Centre.X, Centre.Y - Half + J * Spacing, Centre.Z - Half + K * Spacing);
				Points.Add(Row + FVector(bForward ? -Half : Half, 0.0, 0.0));
				Points.Add(Row + FVector(bForward ? Half : -Half, 0.0, 0.0));
			}
		}
		return Points;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntrancePocketStatesTest,
	"VoxelWorlds.Generation.CaveEntrances.PocketStates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntrancePocketStatesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntrancePocketTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	// Without the pocket refusal, so that the window holds pockets to look at (D247)
	FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	Context.bRefusePockets = false;
	const double V = Context.VoxelSize;
	const TArray<FCellRef> Cells = MainWindowCells(*this, Context);
	const FSiteList Sites = FirstSites(Cells, Cells.Num());
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	TArray<EVoxelCaveEntrancePocket> States;
	States.SetNum(Sites.Num());
	ParallelFor(Sites.Num(), [&](int32 Index) { States[Index] = FVoxelCaveEntrances::IsPocket(Context, *Sites[Index]); }, EParallelForFlags::Unbalanced);
	FSiteList Open;
	FSiteList Pockets;
	int32 Counts[4] = {};
	for (int32 Index = 0; Index < Sites.Num(); ++Index)
	{
		++Counts[static_cast<int32>(States[Index])];
		if (States[Index] == EVoxelCaveEntrancePocket::Open)
		{
			Open.Add(Sites[Index]);
		}
		else if (States[Index] == EVoxelCaveEntrancePocket::Pocket)
		{
			Pockets.Add(Sites[Index]);
		}
	}
	AddInfo(FString::Printf(TEXT("[EntrancePocketStates] defaults: sites=%d open=%d pocket=%d capped=%d not_cave=%d cap=%d"), Sites.Num(),
		Counts[0], Counts[1], Counts[2], Counts[3], VoxelCaveEntranceRules::PocketFillCap(Context.Settings.Width, V)));
	if (!TestTrue(TEXT("the window holds open sites"), Open.Num() > 0))
	{
		return false;
	}

	// A wide tube in open cave air: the open sites asked again at a width of 1200 (R + 2V is 10 voxels), where a fixed cap
	// of 400 voxels tripped before the fill could leave the footprint at some of them: none holds the cap now
	{
		FVoxelCaveEntranceContext Wide = Context;
		Wide.Settings.Width = 1200.0f;
		TArray<EVoxelCaveEntrancePocket> WideStates;
		WideStates.SetNum(Open.Num());
		ParallelFor(Open.Num(), [&](int32 Index) { WideStates[Index] = FVoxelCaveEntrances::IsPocket(Wide, *Open[Index]); }, EParallelForFlags::Unbalanced);
		int32 WideCounts[4] = {};
		for (const EVoxelCaveEntrancePocket State : WideStates)
		{
			++WideCounts[static_cast<int32>(State)];
		}
		AddInfo(FString::Printf(TEXT("[EntrancePocketStates] width 1200 on the open sites: sites=%d open=%d pocket=%d capped=%d not_cave=%d cap=%d"), Open.Num(),
			WideCounts[0], WideCounts[1], WideCounts[2], WideCounts[3], VoxelCaveEntranceRules::PocketFillCap(Wide.Settings.Width, V)));
		TestTrue(TEXT("width 1200: most sites open at the default width open at this width too"), WideCounts[0] * 2 > Open.Num());
		TestEqual(TEXT("width 1200: no fill holds its cap before it can tell (a cap of 400 left 52 of these sites capped, read as pockets)"), WideCounts[2], 0);
		TestEqual(TEXT("width 1200: the fill starts in cave air as at the default width"), WideCounts[3], 0);
	}

	// A closed pocket is a pocket: each site read as one, filled again by the test with no cap, reaches no cave air past R + 2V
	TestTrue(TEXT("the window holds a pocket"), Counts[1] > 0);
	for (const FVoxelCaveEntranceSite* Site : Pockets)
	{
		bool bBeyond = false;
		const int32 Filled = FillUncapped(Context, *Site, bBeyond);
		TestFalse(FString::Printf(TEXT("pocket of cell (%d, %d): the test's fill of %d voxels stays within R + 2V"), Site->Cell.X, Site->Cell.Y, Filled), bBeyond);
	}

	// The fill's first voxel not cave air: an open site's arrival raised 50 m over its mouth (air without the caves), and
	// put down its mouth's column on the first voxel the caves leave solid
	{
		FVoxelCaveEntranceSite Sky = *Open[0];
		Sky.Arrival = Sky.Mouth + FVector(0.0, 0.0, 5000.0);
		TestEqual(TEXT("an arrival in the open air over the mouth is not cave air"), FString(LexToString(FVoxelCaveEntrances::IsPocket(Context, Sky))), FString(TEXT("not_cave")));
		FVoxelCaveEntranceSite Rock = *Open[0];
		const FVoxelConditioning* None = nullptr;
		Rock.Arrival = Rock.Mouth;
		for (int32 Down = 0; Down < 100 && !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V,
			VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Rock.Arrival)), V, Context.Noise, None, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid(); ++Down)
		{
			Rock.Arrival.Z -= V;
		}
		TestEqual(TEXT("an arrival in rock is not cave air"), FString(LexToString(FVoxelCaveEntrances::IsPocket(Context, Rock))), FString(TEXT("not_cave")));
	}

	// The cap: an open site's arrival with a raster of lines 300 apart filling a cube of 60 m about it as its axis, so the
	// fill can leave the footprint only 40 voxels away; in a large cave it holds the cap's voxels first. The first of the
	// open sites whose cave holds that many is asked
	{
		int32 Tried = 0;
		int32 CappedAt = -1;
		for (; Tried < FMath::Min(Open.Num(), 12) && CappedAt < 0; ++Tried)
		{
			FVoxelCaveEntranceSite Raster = *Open[Tried];
			const FVector Centre = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Raster.Arrival));
			Raster.Points = MakeRaster(Centre, 3000.0, 300.0);
			const EVoxelCaveEntrancePocket State = FVoxelCaveEntrances::IsPocket(Context, Raster);
			AddInfo(FString::Printf(TEXT("[EntrancePocketStates] raster about the arrival of cell (%d, %d): %s"), Raster.Cell.X, Raster.Cell.Y, LexToString(State)));
			CappedAt = State == EVoxelCaveEntrancePocket::Capped ? Tried : -1;
		}
		TestTrue(TEXT("a fill held inside a raster's footprint in a large cave reports capped"), CappedAt >= 0);
	}
	return true;
}

namespace VoxelCaveEntrancePocketTestUtil
{
	/** The median of a list of values (the upper of the middle two for an even count; 0 for none) */
	double Median(TArray<double> Values)
	{
		if (Values.IsEmpty())
		{
			return 0.0;
		}
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	/** The greatest of a list of values (0 for none) */
	double Greatest(const TArray<double>& Values)
	{
		double Out = 0.0;
		for (const double Value : Values)
		{
			Out = FMath::Max(Out, Value);
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntrancePocketChunksTest,
	"VoxelWorlds.Generation.CaveEntrances.PocketChunks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntrancePocketChunksTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntrancePocketTestUtil;
	// The cost of the reader's fill, over both windows: the voxels each site's fill looked at, the reader calls it made and
	// IsPocket's time a site
	TArray<double> Visited;
	TArray<double> Calls;
	TArray<double> Micros;
	int32 Disagree = 0;
	int32 ReaderDiffers = 0;
	// One window of ReachesCave's fixture: FillPocket over the CPU chunks against IsPocket, site by site
	auto RunWindow = [&](FStoreWorld& S, const TCHAR* Window, const FIntPoint& Min, int32 NX, int32 NY) -> bool
	{
		if (!S.Store.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: the entrance world makes no store"), Window));
			return false;
		}
		// Without the pocket refusal, so that the two definitions are compared on pockets too (D247)
		S.Context.bRefusePockets = false;
		const bool bMainWindow = Min == WindowMin && NX == WindowCells && NY == WindowCells;
		const TArray<FCellRef> Cells = bMainWindow ? MainWindowCells(*this, S.Context) : ComputeWindow(S.Context, Min, NX, NY);
		const FSiteList Sites = FirstSites(Cells, Cells.Num());
		if (Sites.Num() < MinSites)
		{
			AddError(FString::Printf(TEXT("%s: vacuous: %d sites in the window"), Window, Sites.Num()));
			return false;
		}
		const FGrid Grid(S.Config());
		const int32 Cap = VoxelCaveEntranceRules::PocketFillCap(S.Context.Settings.Width, S.V());
		// The chunks with the caves and no store, and without the caves (no store either), made as the fills ask for them
		FChunks CavesOn;
		FChunks CavesOff;
		auto Generate = [&](const TArray<FIntVector>& Coords)
		{
			TArray<FIntVector> Missing;
			for (const FIntVector& Coord : Coords)
			{
				if (!CavesOn.Contains(Coord))
				{
					Missing.Add(Coord);
				}
			}
			const int32 Count = Missing.Num();
			TArray<TArray<FVoxelData>> Results;
			Results.SetNum(2 * Count);
			ParallelFor(2 * Count, [&](int32 Index)
			{
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Missing[Index % Count]);
				Request.CaveEntrances = nullptr;
				Request.bEnableCaves = Index < Count;
				S.Generator.GenerateChunkCPU(Request, Results[Index]);
			}, EParallelForFlags::Unbalanced);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				CavesOn.Add(Missing[Index], MoveTemp(Results[Index]));
				CavesOff.Add(Missing[Index], MoveTemp(Results[Count + Index]));
			}
		};
		auto ChunkCaveAir = [&](const FIntVector& Global)
		{
			const FIntVector Chunk = Grid.ChunkOfVoxel(Global);
			if (!CavesOn.Contains(Chunk))
			{
				Generate({ Chunk });
			}
			return !VoxelAt(CavesOn, Grid, Global)->IsSolid() && VoxelAt(CavesOff, Grid, Global)->IsSolid();
		};
		int32 ReaderPockets = 0;
		int32 ChunkPockets = 0;
		TArray<FString> Lines;
		constexpr int32 Batch = 24;
		constexpr int32 Reach = 10;
		for (int32 First = 0; First < Sites.Num(); First += Batch)
		{
			// The chunks within a few voxels of each arrival, made together; a fill that goes farther makes its own
			const int32 Last = FMath::Min(First + Batch, Sites.Num());
			TSet<FIntVector> Set;
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FIntVector Nearest = Grid.Nearest(Sites[Index]->Arrival);
				const FIntVector Low = Grid.ChunkOfVoxel(Nearest - FIntVector(Reach));
				const FIntVector High = Grid.ChunkOfVoxel(Nearest + FIntVector(Reach));
				for (int32 Z = Low.Z; Z <= High.Z; ++Z)
				{
					for (int32 Y = Low.Y; Y <= High.Y; ++Y)
					{
						for (int32 X = Low.X; X <= High.X; ++X)
						{
							Set.Add(FIntVector(X, Y, Z));
						}
					}
				}
			}
			Generate(Set.Array());
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FVoxelCaveEntranceSite& Site = *Sites[Index];
				const double Start = FPlatformTime::Seconds();
				const EVoxelCaveEntrancePocket Reader = FVoxelCaveEntrances::IsPocket(S.Context, Site);
				Micros.Add(1.0e6 * (FPlatformTime::Seconds() - Start));
				// The reader's fill again, counting its reader calls (the second generation only where the first reads air)
				int32 ReaderCalls = 0;
				int32 ReaderVisited = 0;
				const FVoxelConditioning* Conditioning = S.Context.Conditioning.IsEmpty() ? nullptr : &S.Context.Conditioning;
				const EVoxelCaveEntrancePocket Again = FVoxelCaveEntrances::FillPocket(S.Context, Site, [&](const FIntVector& Voxel)
				{
					const FVector P = VoxelCaveEntranceLattice::PositionOf(S.Context.GridOrigin, S.V(), Voxel);
					++ReaderCalls;
					if (FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, P, S.V(), S.Context.Noise, Conditioning, S.Context.Caves, S.Context.Water, S.Context.bEnableBiomes).IsSolid())
					{
						return false;
					}
					++ReaderCalls;
					return FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, P, S.V(), S.Context.Noise, Conditioning, nullptr, S.Context.Water, S.Context.bEnableBiomes).IsSolid();
				}, Cap, ReaderVisited);
				Visited.Add(ReaderVisited);
				Calls.Add(ReaderCalls);
				ReaderDiffers += Again != Reader ? 1 : 0;
				int32 ChunkVisited = 0;
				const EVoxelCaveEntrancePocket Chunk = FVoxelCaveEntrances::FillPocket(S.Context, Site, ChunkCaveAir, Cap, ChunkVisited);
				ReaderPockets += Reader == EVoxelCaveEntrancePocket::Pocket ? 1 : 0;
				ChunkPockets += Chunk == EVoxelCaveEntrancePocket::Pocket ? 1 : 0;
				if (Chunk != Reader)
				{
					++Disagree;
					Lines.Add(FString::Printf(TEXT("cell (%d, %d) %s arrival (%.0f, %.0f, %.0f): reader %s (%d voxels), chunks %s (%d voxels)"),
						Site.Cell.X, Site.Cell.Y, Site.bThroughFloor ? TEXT("through the floor") : TEXT("at its centre"), Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z,
						LexToString(Reader), ReaderVisited, LexToString(Chunk), ChunkVisited));
				}
			}
		}
		AddInfo(FString::Printf(TEXT("[EntrancePocketDefs] %s sites=%d reader=%d chunks=%d disagree=%d%s%s"), Window, Sites.Num(), ReaderPockets, ChunkPockets, Lines.Num(),
			Lines.IsEmpty() ? TEXT("") : TEXT(": "), *FString::Join(Lines, TEXT("; "))));
		return true;
	};
	FStoreWorld Main(MakeEntranceWorld());
	const bool bMain = RunWindow(Main, TEXT("window"), WindowMin, WindowCells, WindowCells);
	FStoreWorld Relief(MakeEntranceReliefWorld());
	const bool bRelief = RunWindow(Relief, TEXT("relief"), FIntPoint(-5, -5), 10, 10);
	AddInfo(FString::Printf(TEXT("[EntrancePocketCost] sites=%d cap=%d visited_median=%.0f visited_max=%.0f reader_calls_median=%.0f reader_calls_max=%.0f is_pocket_us_median=%.1f is_pocket_us_max=%.1f"),
		Visited.Num(), VoxelCaveEntranceRules::PocketFillCap(Main.Context.Settings.Width, Main.V()), Median(Visited), Greatest(Visited), Median(Calls), Greatest(Calls),
		Median(Micros), Greatest(Micros)));
	TestEqual(TEXT("sites where FillPocket over the reader answers otherwise than IsPocket"), ReaderDiffers, 0);
	TestEqual(TEXT("sites where the chunk fill and IsPocket disagree"), Disagree, 0);
	return bMain && bRelief;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntrancePocketCeilingTest,
	"VoxelWorlds.Generation.CaveEntrances.PocketCeiling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntrancePocketCeilingTest::RunTest(const FString& Parameters)
{
	// The formula as it stood before the ceiling: the cells within n steps of the fill's first, n = ceil(sqrt(1.5) T / V) + 1
	const auto Formula = [](double Width, double VoxelSize) -> int64
	{
		const double Tube = 0.5 * Width + 2.0 * VoxelSize;
		const int64 N = FMath::CeilToInt64(FMath::Sqrt(1.5) * Tube / VoxelSize) + 1;
		return (2 * N + 1) * (2 * N * N + 2 * N + 3) / 3;
	};
	TestEqual(TEXT("the cap at the default width on a 75 uu voxel"), VoxelCaveEntranceRules::PocketFillCap(350.0, 75.0), 575);
	for (const double Width : { 100.0, 350.0, 800.0, 1200.0, 1600.0 })
	{
		TestEqual(FString::Printf(TEXT("the cap at a width of %.0f on a 75 uu voxel is the formula's"), Width),
			static_cast<int64>(VoxelCaveEntranceRules::PocketFillCap(Width, 75.0)), Formula(Width, 75.0));
	}
	const int32 At1600 = VoxelCaveEntranceRules::PocketFillCap(1600.0, 75.0);
	AddInfo(FString::Printf(TEXT("[EntrancePocketCeiling] cap at 1600 on 75 uu=%d (formula %lld) ceiling=%d; at 1600 on 10 uu=%d (formula %lld)"), At1600, Formula(1600.0, 75.0),
		VoxelCaveEntranceRules::PocketFillCeiling, VoxelCaveEntranceRules::PocketFillCap(1600.0, 10.0), Formula(1600.0, 10.0)));
	TestTrue(TEXT("the cap at a width of 1600 on a 75 uu voxel is under the ceiling"), At1600 < VoxelCaveEntranceRules::PocketFillCeiling);
	TestEqual(TEXT("the cap at a width of 1600 on a 10 uu voxel is the ceiling"), VoxelCaveEntranceRules::PocketFillCap(1600.0, 10.0), VoxelCaveEntranceRules::PocketFillCeiling);

	// A fill in cave air everywhere, from an arrival at the end of a straight axis: it holds the ceiling's voxels before it
	// can leave R + 2V (820 uu, 82 voxels) of the axis
	FVoxelCaveEntranceContext Context;
	Context.VoxelSize = 10.0f;
	Context.Settings.Width = 1600.0f;
	Context.GridOrigin = FVector::ZeroVector;
	FVoxelCaveEntranceSite Site;
	Site.Points = { FVector(0.0, 0.0, 0.0), FVector(10000.0, 0.0, 0.0) };
	Site.Arrival = FVector(10000.0, 0.0, 0.0);
	int32 Visited = 0;
	const EVoxelCaveEntrancePocket State = FVoxelCaveEntrances::FillPocket(Context, Site, [](const FIntVector&) { return true; },
		VoxelCaveEntranceRules::PocketFillCap(Context.Settings.Width, Context.VoxelSize), Visited);
	TestEqual(TEXT("an all cave-air fill at a width of 1600 on a 10 uu voxel answers capped"), FString(LexToString(State)), FString(TEXT("capped")));
	TestEqual(TEXT("the capped fill looked at the ceiling's voxels"), Visited, VoxelCaveEntranceRules::PocketFillCeiling);

	// The other answers of the fill over a functor: rock at the start, and a single cave-air voxel
	int32 RockVisited = -1;
	TestEqual(TEXT("a fill whose first voxel is not cave air"), FString(LexToString(FVoxelCaveEntrances::FillPocket(Context, Site, [](const FIntVector&) { return false; }, 100, RockVisited))),
		FString(TEXT("not_cave")));
	TestEqual(TEXT("a fill that does not start looked at its first voxel"), RockVisited, 1);
	int32 OneVisited = 0;
	const FIntVector First = VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Site.Arrival);
	TestEqual(TEXT("a single voxel of cave air is a pocket"), FString(LexToString(FVoxelCaveEntrances::FillPocket(Context, Site,
		[First](const FIntVector& Voxel) { return Voxel == First; }, 100, OneVisited))), FString(TEXT("pocket")));
	TestEqual(TEXT("the single voxel's fill looked at it and its 6 neighbours"), OneVisited, 7);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceKeptRankTest,
	"VoxelWorlds.Generation.CaveEntrances.KeptRank",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceKeptRankTest::RunTest(const FString& Parameters)
{
	using EReject = EVoxelCaveEntranceReject;
	// A cell from its candidates' rejects and slopes, the site on one of them (INDEX_NONE: no site)
	const auto MakeCell = [](const TArray<EReject>& Rejects, const TArray<float>& Slopes, int32 SiteCandidate)
	{
		FVoxelCaveEntranceCell Cell;
		Cell.CandidateRejects = Rejects;
		Cell.CandidateSlopes = Slopes;
		Cell.bHasSite = SiteCandidate != INDEX_NONE;
		if (Cell.bHasSite)
		{
			Cell.Site.Candidate = SiteCandidate;
			Cell.Site.SlopeDegrees = Slopes[SiteCandidate];
		}
		return Cell;
	};
	float Steepest = -2.0f;

	// The site on the steepest valid candidate: a steeper candidate refused by the slope's range is not valid
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Slope, EReject::None, EReject::None, EReject::UnderWater }, { 60.0f, 30.0f, 20.0f, 0.0f }, 1);
		TestEqual(TEXT("a site on the steepest valid candidate ranks 0"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), 0);
		TestEqual(TEXT("the steepest valid slope is the site's"), Steepest, 30.0f);
	}
	// The site on the third valid candidate, steepest first
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Slope, EReject::TooLong, EReject::NoFloor, EReject::None, EReject::None },
			{ 70.0f, 35.0f, 40.0f, 25.0f, 10.0f }, 3);
		TestEqual(TEXT("a site on the third valid candidate ranks 2"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), 2);
		TestEqual(TEXT("the steepest valid slope is the first walked"), Steepest, 40.0f);
	}
	// The steeper candidates all refused as Surfaced: a walked candidate is valid, as the survey counts it
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Surfaced, EReject::UnderWater, EReject::Surfaced, EReject::Slope, EReject::None },
			{ 45.0f, 0.0f, 38.0f, 80.0f, 12.0f }, 4);
		TestEqual(TEXT("a site under two surfaced candidates ranks 2 (valid candidates only)"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), 2);
		TestEqual(TEXT("the steepest valid slope is the surfaced one's"), Steepest, 45.0f);
	}
	// A tie on the slope: the lower k is walked first
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Floor, EReject::ShallowStep, EReject::None }, { 20.0f, 10.0f, 20.0f }, 2);
		TestEqual(TEXT("a site tied with a lower k ranks after it"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), 1);
		TestEqual(TEXT("the steepest valid slope on a tie"), Steepest, 20.0f);
	}
	// A steeper candidate refused as a pocket: it was walked and arrived, so it is valid
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Pocket, EReject::None }, { 50.0f, 25.0f }, 1);
		TestEqual(TEXT("a site under a candidate refused as a pocket ranks 1"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), 1);
		TestEqual(TEXT("the steepest valid slope is the pocket's"), Steepest, 50.0f);
	}
	// No site
	{
		const FVoxelCaveEntranceCell Cell = MakeCell({ EReject::Surfaced, EReject::TooLong }, { 30.0f, 20.0f }, INDEX_NONE);
		TestEqual(TEXT("a cell with no site has no rank"), FVoxelCaveEntrances::GetKeptRank(Cell, Steepest), static_cast<int32>(INDEX_NONE));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntrancePocketsRefusedTest,
	"VoxelWorlds.Generation.CaveEntrances.Pockets.Refused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntrancePocketsRefusedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FFailures Failures(*this);
	// One window with the pocket refusal and without it: no site is a pocket with it; a site that was a pocket without it
	// moved or went (where it went, a candidate carries Pocket); every other site stayed where it was
	auto RunWindow = [this, &Failures](const FVoxelCaveEntranceContext& On, const TCHAR* Window, const TArray<FCellRef>& OnCells, const TArray<FCellRef>& OffCells)
	{
		FVoxelCaveEntranceContext Off = On;
		Off.bRefusePockets = false;
		if (OnCells.Num() != OffCells.Num() || CountSites(OffCells) < MinSites)
		{
			AddError(FString::Printf(TEXT("%s: vacuous: %d and %d cells, %d sites without the refusal"), Window, OnCells.Num(), OffCells.Num(), CountSites(OffCells)));
			return;
		}
		TArray<EVoxelCaveEntrancePocket> OnStates;
		TArray<EVoxelCaveEntrancePocket> OffStates;
		OnStates.Init(EVoxelCaveEntrancePocket::Open, OnCells.Num());
		OffStates.Init(EVoxelCaveEntrancePocket::Open, OnCells.Num());
		ParallelFor(OnCells.Num(), [&](int32 Index)
		{
			if (OnCells[Index]->bHasSite)
			{
				OnStates[Index] = FVoxelCaveEntrances::IsPocket(On, OnCells[Index]->Site);
			}
			if (OffCells[Index]->bHasSite)
			{
				OffStates[Index] = FVoxelCaveEntrances::IsPocket(Off, OffCells[Index]->Site);
			}
		}, EParallelForFlags::Unbalanced);
		int32 OnPockets = 0, OffPockets = 0, Lost = 0, MovedHeading = 0, MovedCandidate = 0, Kept = 0, PocketRejects = 0;
		for (int32 Index = 0; Index < OnCells.Num(); ++Index)
		{
			const FVoxelCaveEntranceCell& A = *OnCells[Index];
			const FVoxelCaveEntranceCell& B = *OffCells[Index];
			const FString Label = FString::Printf(TEXT("%s cell (%d, %d)"), Window, A.Cell.X, A.Cell.Y);
			PocketRejects += A.CandidateRejects.FilterByPredicate([](EReject Reject) { return Reject == EReject::Pocket; }).Num();
			Failures.Expect(!B.CandidateRejects.Contains(EReject::Pocket), FString::Printf(TEXT("%s: a candidate carries Pocket without the refusal"), *Label));
			if (A.bHasSite && OnStates[Index] == EVoxelCaveEntrancePocket::Pocket)
			{
				++OnPockets;
				Failures.Add(FString::Printf(TEXT("%s: the site (candidate %d heading %d) is a pocket with the refusal"), *Label, A.Site.Candidate, A.Site.Heading));
			}
			if (!B.bHasSite)
			{
				Failures.Expect(!A.bHasSite, FString::Printf(TEXT("%s: a site with the refusal and none without it"), *Label));
				continue;
			}
			const bool bSame = A.bHasSite && A.Site.Candidate == B.Site.Candidate && A.Site.Mouth == B.Site.Mouth && A.Site.Heading == B.Site.Heading
				&& A.Site.Arrival == B.Site.Arrival;
			if (OffStates[Index] != EVoxelCaveEntrancePocket::Pocket)
			{
				++Kept;
				Failures.Expect(bSame, FString::Printf(TEXT("%s: the site (candidate %d heading %d) was no pocket without the refusal and moved with it (has site %d, candidate %d heading %d)"),
					*Label, B.Site.Candidate, B.Site.Heading, A.bHasSite, A.Site.Candidate, A.Site.Heading));
				continue;
			}
			++OffPockets;
			if (bSame)
			{
				Failures.Add(FString::Printf(TEXT("%s: the pocket site (candidate %d heading %d) stayed with the refusal"), *Label, B.Site.Candidate, B.Site.Heading));
			}
			else if (!A.bHasSite)
			{
				++Lost;
				Failures.Expect(A.CandidateRejects.Contains(EReject::Pocket), FString::Printf(TEXT("%s: the pocket site went and no candidate carries Pocket"), *Label));
			}
			else if (A.Site.Candidate == B.Site.Candidate)
			{
				++MovedHeading;
			}
			else
			{
				++MovedCandidate;
				Failures.Expect(A.CandidateRejects.IsValidIndex(B.Site.Candidate) && A.CandidateRejects[B.Site.Candidate] == EReject::Pocket,
					FString::Printf(TEXT("%s: the site moved from candidate %d to %d and the first does not carry Pocket"), *Label, B.Site.Candidate, A.Site.Candidate));
			}
		}
		AddInfo(FString::Printf(TEXT("[EntrancePocketRefusal] %s cells=%d sites_off=%d sites_on=%d pockets_off=%d pockets_on=%d kept=%d lost=%d moved_heading=%d moved_candidate=%d pocket_rejects=%d"),
			Window, OnCells.Num(), CountSites(OffCells), CountSites(OnCells), OffPockets, OnPockets, Kept, Lost, MovedHeading, MovedCandidate, PocketRejects));
		TestEqual(FString::Printf(TEXT("%s: sites that are pockets with the refusal"), Window), OnPockets, 0);
	};

	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestTrue(TEXT("the context refuses pockets by default"), Context.bRefusePockets);
	FVoxelCaveEntranceContext Off = Context;
	Off.bRefusePockets = false;
	const TArray<FCellRef> OnCells = MainWindowCells(*this, Context);
	const TArray<FCellRef> OffCells = MainWindowCells(*this, Off);
	RunWindow(Context, TEXT("window"), OnCells, OffCells);
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		FVoxelCaveEntranceContext ReliefOn = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		FVoxelCaveEntranceContext ReliefOff = ReliefOn;
		ReliefOff.bRefusePockets = false;
		RunWindow(ReliefOn, TEXT("relief"), ComputeWindow(ReliefOn, FIntPoint(-5, -5), 10, 10), ComputeWindow(ReliefOff, FIntPoint(-5, -5), 10, 10));
	}

	// The refusal depends on the cell's own inputs: ten cells (those whose site was a pocket without it first) computed
	// twice, and again after their eight neighbours, give the cell of the window
	TArray<int32> Chosen;
	for (int32 Index = 0; Index < OffCells.Num() && Chosen.Num() < 10; ++Index)
	{
		if (OffCells[Index]->bHasSite && FVoxelCaveEntrances::IsPocket(Off, OffCells[Index]->Site) == EVoxelCaveEntrancePocket::Pocket)
		{
			Chosen.Add(Index);
		}
	}
	for (int32 Index = 0; Index < OnCells.Num() && Chosen.Num() < 10; Index += 37)
	{
		Chosen.AddUnique(Index);
	}
	int32 Differ = 0;
	for (const int32 Index : Chosen)
	{
		const FIntPoint Cell = OnCells[Index]->Cell;
		const TSharedRef<const FVoxelCaveEntranceCell> First = FVoxelCaveEntrances::ComputeCell(Context, Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Second = FVoxelCaveEntrances::ComputeCell(Context, Cell);
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				if (DX || DY)
				{
					FVoxelCaveEntrances::ComputeCell(Context, Cell + FIntPoint(DX, DY));
				}
			}
		}
		const TSharedRef<const FVoxelCaveEntranceCell> After = FVoxelCaveEntrances::ComputeCell(Context, Cell);
		const TPair<const TCHAR*, const FVoxelCaveEntranceCell*> Others[] = { { TEXT("first"), &First.Get() }, { TEXT("twice"), &Second.Get() },
			{ TEXT("after its neighbours"), &After.Get() } };
		for (const TPair<const TCHAR*, const FVoxelCaveEntranceCell*>& Other : Others)
		{
			FString Why;
			if (!SameCell(*OnCells[Index], *Other.Value, Why))
			{
				++Differ;
				Failures.Add(FString::Printf(TEXT("cell (%d, %d) computed %s differs from the window's in %s"), Cell.X, Cell.Y, Other.Key, *Why));
			}
		}
	}
	TestEqual(TEXT("the cells computed again"), Chosen.Num(), 10);
	TestEqual(TEXT("cells computed again that differ"), Differ, 0);
	TestEqual(TEXT("sites against the pocket refusal"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceBlockSitesTest,
	"VoxelWorlds.Generation.CaveEntrances.BlockSites",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceBlockSitesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld Smooth = MakeEntranceWorld();
	FHeldWorld Block = MakeEntranceWorld();
	Block.Config->MeshingMode = EMeshingMode::Cubic;
	TestTrue(TEXT("the fixture is a smooth world"), Smooth.Config->MeshingMode != EMeshingMode::Cubic);
	TestTrue(TEXT("a block world makes a store"), FVoxelCaveEntrances::Create(*Block.Config).IsValid());

	const FVoxelCaveEntranceContext SmoothContext = MakeEntranceContext(*Smooth.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Smooth.Config));
	const FVoxelCaveEntranceContext BlockContext = MakeEntranceContext(*Block.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Block.Config));
	const FMainWindow& Main = MainWindow();
	if (!TestEqual(TEXT("the cached window has this world's settings"), Main.Describe, SmoothContext.Settings.Describe())
		|| !TestEqual(TEXT("... and its seed"), Main.Seed, SmoothContext.Noise.Seed))
	{
		return false;
	}
	const TArray<FCellRef> BlockCells = ComputeWindow(BlockContext, WindowMin, WindowCells, WindowCells);
	if (!TestEqual(TEXT("both windows hold the same number of cells"), BlockCells.Num(), Main.Cells.Num()))
	{
		return false;
	}

	int32 Both = 0, SmoothOnly = 0, BlockOnly = 0, Differ = 0;
	for (int32 Index = 0; Index < BlockCells.Num(); ++Index)
	{
		const FVoxelCaveEntranceCell& S = *Main.Cells[Index];
		const FVoxelCaveEntranceCell& B = *BlockCells[Index];
		if (S.bHasSite && B.bHasSite)
		{
			++Both;
			const FVoxelCaveEntranceSite& X = S.Site;
			const FVoxelCaveEntranceSite& Y = B.Site;
			const bool bSame = X.Candidate == Y.Candidate && X.Mouth == Y.Mouth && X.Heading == Y.Heading && X.HeadingDegrees == Y.HeadingDegrees
				&& X.Length == Y.Length && X.Points == Y.Points && X.Arrival == Y.Arrival && X.bThroughFloor == Y.bThroughFloor;
			if (!bSame && ++Differ <= 10)
			{
				AddError(FString::Printf(TEXT("cell (%d, %d): the sites differ, mouth %s (smooth) and %s (blocks)"), S.Cell.X, S.Cell.Y,
					*X.Mouth.ToString(), *Y.Mouth.ToString()));
			}
		}
		else if (S.bHasSite || B.bHasSite)
		{
			S.bHasSite ? ++SmoothOnly : ++BlockOnly;
			AddInfo(FString::Printf(TEXT("BlockSites: cell (%d, %d) has a site on the %s world alone; smooth rejects: %s; block rejects: %s"),
				S.Cell.X, S.Cell.Y, S.bHasSite ? TEXT("smooth") : TEXT("block"), *DescribeRejects({ Main.Cells[Index] }),
				*DescribeRejects({ BlockCells[Index] })));
		}
	}
	AddInfo(FString::Printf(TEXT("BlockSites: %d cells; a site on both %d, on the smooth world alone %d, on the block world alone %d; %d sites differ"),
		BlockCells.Num(), Both, SmoothOnly, BlockOnly, Differ));
	TestTrue(TEXT("not vacuous: sites on both worlds"), Both >= MinSites);
	TestEqual(TEXT("cells whose sites differ"), Differ, 0);
	TestTrue(TEXT("cells with a site on one world alone are at most 1 % of the window's"), (SmoothOnly + BlockOnly) * 100 <= BlockCells.Num());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
