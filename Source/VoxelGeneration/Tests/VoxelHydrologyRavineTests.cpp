// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelConditioningLineShape.h"
#include "VoxelHydrologyRavines.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Hydrology at a ravine (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5.1; D238).
//
// - Generation.Hydrology.Ravines.Stretch: VoxelHydrologyRavines::MakeStretch on a synthetic ravine (a centre line along
//   +X, 6000 uu long, a vertex every 150 uu, its floor 450 uu to each side, its rim 950). Five entries, each square to
//   the centre line and on the descent's own heading: from the side at arc 2000, at the head, from the side at arc
//   5700 (the mouth: 300 uu of line left), and onto the rim at arc 2000 on a heading 45 degrees against the line and
//   45 degrees with it. Where a stretch is made, no vertex turns more than the bend bound (the junction with the line
//   before it too, on the descent's own heading, whose wall part then runs on that heading), consecutive vertices lie
//   at most one and a half spacings apart, the zones run Wall then Floor, every vertex more than 2500 uu of arc past
//   the entry lies on the centre line, and the last vertex is the line's last. The mouth, and the entry against the
//   line on its own heading, are refused (the turn is made on the floor only), with nothing out. A reach that begins
//   on the ravine is the line itself, every vertex on the floor.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyRavineTest
{
	using FShape = FVoxelConditioningLineShape;
	using EZone = FShape::ERiverProfileZone;
	constexpr double Spacing = 150.0;
	constexpr double LineLength = 6000.0;
	constexpr double FloorZ = -1500.0;
	constexpr float FloorHalfWidth = 450.0f;
	constexpr float OuterHalfWidth = 950.0f;

	FVector Flat(const FVector& Point) { return FVector(Point.X, Point.Y, 0.0); }

	/** One entry onto the synthetic ravine. */
	struct FEntry
	{
		const TCHAR* Name;
		TArray<FVector> Before;
		double EntryArc;
		/** Whether the stretch is made square to the line, and on the descent's own heading */
		bool bSquare;
		bool bOwn;
	};

	/** A Before of six vertices a spacing apart, ending at Last, arriving on Heading. */
	TArray<FVector> Arriving(const FVector& Last, const FVector& Heading)
	{
		TArray<FVector> Points;
		for (int32 Back = 5; Back >= 0; --Back)
		{
			Points.Add(Last - Heading.GetSafeNormal() * (Back * Spacing));
		}
		return Points;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavinesStretchTest,
	"VoxelWorlds.Generation.Hydrology.Ravines.Stretch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyRavinesStretchTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineTest;

	TArray<FVector> Line;
	for (int32 Index = 0; Index * Spacing <= LineLength + 1.0; ++Index)
	{
		Line.Add(FVector(Index * Spacing, 0.0, FloorZ));
	}
	const double MaxTurn = FShape::GetMaxTurnForReach(Spacing, 550.0);
	AddInfo(FString::Printf(TEXT("Stretch: the bend bound for (150, 550) is %.2f degrees"), FMath::RadiansToDegrees(MaxTurn)));

	// The rim is crossed 100 uu after each side entry's last vertex off the ravine.
	const FVector Against = FVector(-1.0, -1.0, 0.0).GetSafeNormal();
	const FVector With = FVector(1.0, -1.0, 0.0).GetSafeNormal();
	TArray<FEntry> Entries;
	Entries.Add({ TEXT("Side"), Arriving(FVector(2000.0, OuterHalfWidth + 100.0, 0.0), FVector(0.0, -1.0, 0.0)), 2000.0, true, true });
	Entries.Add({ TEXT("Head"), Arriving(FVector(-Spacing, 0.0, FloorZ + 100.0), FVector(1.0, 0.0, 0.0)), 0.0, true, true });
	// The mouth is refused on both headings (the same here): the arc alone runs about 615 uu along the line, 300 are left.
	Entries.Add({ TEXT("Mouth"), Arriving(FVector(5700.0, OuterHalfWidth + 100.0, 0.0), FVector(0.0, -1.0, 0.0)), 5700.0, false, false });
	// Against the line on its own heading the turn is 135 degrees: it needs 1.707 R across the line, 947 uu at the
	// bound's radius (555), on a floor 900 wide; square to the line it turns 90 degrees and fits.
	Entries.Add({ TEXT("Against"), Arriving(FVector(2000.0, OuterHalfWidth, 0.0) - Against * 100.0, Against), 2000.0, true, false });
	Entries.Add({ TEXT("With"), Arriving(FVector(2000.0, OuterHalfWidth, 0.0) - With * 100.0, With), 2000.0, true, true });

	for (const FEntry& Entry : Entries)
	{
		for (const bool bOwnHeading : { false, true })
		{
			const FString Name = FString::Printf(TEXT("%s, %s"), Entry.Name, bOwnHeading ? TEXT("own heading") : TEXT("square"));
			TArray<FVector> Points;
			TArray<EZone> Zones;
			const bool bMade = VoxelHydrologyRavines::MakeStretch(Entry.Before, Line, FloorHalfWidth, OuterHalfWidth, Spacing, MaxTurn, bOwnHeading, Points, Zones);
			const bool bExpected = bOwnHeading ? Entry.bOwn : Entry.bSquare;
			TestEqual(*FString::Printf(TEXT("%s: %s"), *Name, bExpected ? TEXT("the stretch is made") : TEXT("the stretch is refused")), bMade, bExpected);
			if (!bMade)
			{
				AddInfo(FString::Printf(TEXT("%s: refused"), *Name));
				TestTrue(*FString::Printf(TEXT("%s: refused, nothing out"), *Name), Points.Num() == 0 && Zones.Num() == 0);
				continue;
			}
			if (!TestTrue(*FString::Printf(TEXT("%s: a zone per vertex, two vertices at least"), *Name), Points.Num() >= 2 && Zones.Num() == Points.Num()))
			{
				continue;
			}

			// The turns, flat: over the stretch's own vertices, from the first (whose way in is from Before's last), and at
			// Before's last only on the descent's own heading (square, the junction is the caller's bend fault).
			TArray<FVector> Whole;
			for (const FVector& Point : Entry.Before)
			{
				Whole.Add(Flat(Point));
			}
			for (const FVector& Point : Points)
			{
				Whole.Add(Flat(Point));
			}
			double Worst = 0.0;
			int32 WorstAt = -1;
			for (int32 Index = Entry.Before.Num() - (bOwnHeading ? 1 : 0); Index + 1 < Whole.Num(); ++Index)
			{
				const double Turn = FShape::GetTurnAt(Whole, Index);
				if (Turn > Worst)
				{
					Worst = Turn;
					WorstAt = Index - Entry.Before.Num();
				}
			}
			const double Junction = FShape::GetTurnAt(Whole, Entry.Before.Num() - 1);
			double Farthest = 0.0;
			for (int32 Index = Entry.Before.Num() - 1; Index + 1 < Whole.Num(); ++Index)
			{
				Farthest = FMath::Max(Farthest, FVector::Dist(Whole[Index], Whole[Index + 1]));
			}
			int32 WallAfterFloor = 0, NumWall = 0, FloorOff = 0;
			for (int32 Index = 0; Index < Zones.Num(); ++Index)
			{
				NumWall += Zones[Index] == EZone::Wall ? 1 : 0;
				WallAfterFloor += Index > 0 && Zones[Index] == EZone::Wall && Zones[Index - 1] == EZone::Floor ? 1 : 0;
				FloorOff += Zones[Index] == EZone::Floor && !FMath::IsNearlyEqual(Points[Index].Z, FloorZ, 1.0) ? 1 : 0;
			}
			int32 Settled = 0, Unsettled = 0;
			double Reached = LineLength;
			for (const FVector& Point : Points)
			{
				const bool bOn = Point.X >= -1.0 && Point.X <= LineLength + 1.0 && FMath::Abs(Point.Y) <= 1.0;
				if (FMath::Clamp(Point.X, 0.0, LineLength) > Entry.EntryArc + 2500.0)
				{
					(bOn ? Settled : Unsettled) += 1;
				}
			}
			// The arc past the entry from which every vertex lies on the centre line.
			for (int32 Index = Points.Num() - 1; Index >= 0 && FMath::Abs(Points[Index].Y) <= 1.0 && Points[Index].X >= -1.0; --Index)
			{
				Reached = Points[Index].X;
			}
			AddInfo(FString::Printf(TEXT("%s: made, %d vertices (%d on the wall), worst turn %.2f deg (vertex %d) against %.2f, the junction %.2f deg, the line reached %.0f uu of arc past the entry, farthest step %.1f"),
				*Name, Points.Num(), NumWall, FMath::RadiansToDegrees(Worst), WorstAt, FMath::RadiansToDegrees(MaxTurn), FMath::RadiansToDegrees(Junction), Reached - Entry.EntryArc, Farthest));
			TestTrue(*FString::Printf(TEXT("%s: no vertex turns more than the bend bound"), *Name), Worst <= MaxTurn);
			TestTrue(*FString::Printf(TEXT("%s: consecutive vertices at most one and a half spacings apart"), *Name), Farthest <= 1.5 * Spacing);
			TestEqual(*FString::Printf(TEXT("%s: the zones run Wall then Floor, no Wall after a Floor"), *Name), WallAfterFloor, 0);
			TestEqual(*FString::Printf(TEXT("%s: a vertex on the floor stands at the floor's height"), *Name), FloorOff, 0);
			TestEqual(*FString::Printf(TEXT("%s: every vertex more than 2500 uu of arc past the entry lies on the centre line"), *Name), Unsettled, 0);
			if (Entry.EntryArc + 2500.0 < LineLength)
			{
				TestTrue(*FString::Printf(TEXT("%s: ... of which there are some (non-vacuous)"), *Name), Settled > 0);
			}
			TestTrue(*FString::Printf(TEXT("%s: the last vertex is the line's last"), *Name), Points.Last().Equals(Line.Last(), 1.0e-6));
			if (Entry.Before[0].Y > OuterHalfWidth)
			{
				TestTrue(*FString::Printf(TEXT("%s: an entry from the side comes down a wall (non-vacuous)"), *Name), NumWall > 0);
			}
			if (bOwnHeading)
			{
				// On the descent's own heading the stretch goes on from Before's last segment: no turn at the junction, and
				// the wall part on that segment's line.
				TestTrue(*FString::Printf(TEXT("%s: the junction with Before's last segment turns within the bend bound"), *Name), Junction <= MaxTurn);
				const FVector LastFrom = Flat(Entry.Before[Entry.Before.Num() - 2]);
				const FVector LastTo = Flat(Entry.Before.Last());
				int32 OffHeading = 0;
				for (int32 Index = 0; Index < Points.Num(); ++Index)
				{
					OffHeading += Zones[Index] == EZone::Wall && FMath::PointDistToLine(Flat(Points[Index]), LastTo - LastFrom, LastTo) > 1.0 ? 1 : 0;
				}
				TestEqual(*FString::Printf(TEXT("%s: the wall vertices lie on Before's last heading"), *Name), OffHeading, 0);
			}
		}
	}

	// A reach that begins on the ravine (a spring that lies on one): the line itself, every vertex on the floor.
	for (const int32 NumBefore : { 0, 1 })
	{
		TArray<FVector> Before;
		if (NumBefore > 0)
		{
			Before.Add(Line[0]);
		}
		TArray<FVector> Points;
		TArray<EZone> Zones;
		const bool bMade = VoxelHydrologyRavines::MakeStretch(Before, Line, FloorHalfWidth, OuterHalfWidth, Spacing, MaxTurn, false, Points, Zones);
		TestTrue(*FString::Printf(TEXT("On the ravine (%d vertices before): made"), NumBefore), bMade);
		TestTrue(*FString::Printf(TEXT("On the ravine (%d vertices before): the line itself"), NumBefore), Points == Line);
		TestTrue(*FString::Printf(TEXT("On the ravine (%d vertices before): every vertex on the floor"), NumBefore),
			Zones.Num() == Line.Num() && !Zones.Contains(EZone::Wall) && !Zones.Contains(EZone::Open));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
