// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelConditioningLine.h"
#include "VoxelConditioningLineShape.h"
#include "VoxelHydrologyRavines.h"
#include "VoxelHydrology.h"
#include "VoxelRiverCourse.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWaterLevels.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Hydrology at a ravine (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5.1; D238).
//
// - Generation.Hydrology.Ravines.Stretch: VoxelHydrologyRavines::MakeStretch on a synthetic ravine (a centre line along
//   +X, 6000 uu long, a vertex every 150 uu, its floor 450 uu to each side, its rim 950). Five entries, each square to
//   the centre line and on the descent's own heading: from the side at arc 2000, at the head, from the side at arc
//   5700 (the mouth: 300 uu of line left), and onto the rim at arc 2000 on a heading 45 degrees against the line and
//   45 degrees with it, and from the side at arc 2000 from a last vertex 600 uu beyond the rim. Where a stretch is
//   made, no vertex turns more than the bend bound (the junction with the line before it too, on the descent's own
//   heading, whose wall part then runs on that heading), consecutive vertices lie at most one and a half spacings apart,
//   each vertex's zone is its distance's (Open beyond the rim, Wall between the rim and the floor's edge, Floor within)
//   and the zones run Open, Wall, Floor in that order (Open only where the last vertex lies more than a spacing beyond
//   the rim, where there is some), every vertex more than 2500 uu of arc past the entry lies on the centre line, and
//   the last vertex is the line's last; the heights stand at the floor's on the floor and between the floor's and the
//   rim's on the wall, never rising. The
//   mouth, and the entry against the line on its own heading, are refused (the turn is made on the floor only), with
//   nothing out. The same bounds hold on a curved line (a circular arc of radius 3000) for a side entry from the
//   outside of the curve and from the inside. A heading exactly against the line, and no spacing or no turn allowed,
//   are refused with nothing out. A reach that begins on the ravine is the line itself, every vertex on the floor. On a
//   floor too steep and too narrow for the ladder's widest arc with a lead (a line falling 0.15, its floor 437 uu to each
//   side, its rim 937), a square entry with the world's voxel size: no vertex on the wall turns, and the stretch laid as
//   a lower-only bed on its own heights holds the bend bound (FVoxelConditioningLine::GetWarnings).
//
// On made hills with the valley network carved and ravines at set B's values (density 0.5), over a 12 by 12 km window:
// - Generation.Hydrology.Ravines.Descent: every descent that comes onto a ravine follows its line: the ravine records
//   are as long as the cells, no ravine is followed twice, the arcs never fall within a run, a run ends at the cell
//   holding the ravine's last vertex (unless the descent ended in it, in the sea, a valley river or too long, or that cell
//   starts a run on another ravine), and every
//   cell of a run lies within a cell's diagonal of the ravine's line.
// - Generation.Hydrology.Ravines.Reaches: leaving a run (MakeChainLine): a chain of a ravine's last six cells and one
//   cell off it past the ravine's end, 40 to 75 degrees off the line's last heading; where the attempt that may not fall
//   back cannot round the places after the run holding its heading, the attempt that may lays the run as its rounded
//   cells, within the bound at every vertex and ending on the last place (10 such chains or more, else vacuous); a cell
//   straight on is laid the same by both attempts. A chain of two runs whose second's stretch is refused is laid the
//   same whether the approach to that run, rolled back with it, could be rounded or not (the first run stays lined;
//   1 such chain or more, else vacuous). For three seeds, the systems with a ravine run refused are at most the
//   ceiling (G388), each printed with its cause. Per lined run of a kept reach (runs laid as rounded cells and joins
//   counted and exempt): the vertices its stretch lays on the centre line by construction (past the entry's ease, before
//   the exit's lead) lie within 1 uu of the line, and a run longer than its entry and exit bounds has some; the entry
//   (from the run's first vertex to that range) is no longer than a bound computed from the stretch's construction, its
//   way down the wall stays within the rim from its first vertex inside it (the vertices before are the approach over
//   open ground) and its arc and ease on the floor; the exit, from the range's last vertex to where the reach leaves the
//   rim (or reaches the next run, or ends), is no longer than its lead and the rounding's spread. No reach's surface
//   stands over the ground outside other water; no reach of a system on a ravine ends on land; no cut is deeper than
//   the cap. The cells with two ways on are printed, with each system's first, and not asserted (Regions asserts one
//   answer for one place). The steep mark (FVoxelWaterReach::IsSteepMarked, D238's fallback): a reach with a vertex of
//   a run's stretch on a ravine's wall (more than 2 uu past its floor's half width, more than 2 uu within its outer half
//   width) has it; a reach no vertex of which lies near a ravine's wall (FindRavineAt) and a valley river's reach do
//   not (10 reaches or more of each of the first two kinds, else the check is vacuous). The footprint's edges on a wall
//   (G390), by the chain's own zones (FVoxelHydrologyReach::Zones) on every reach of a system on a ravine made with a
//   mended tier of bank rules (FVoxelHydrologyReach::BankRules not Version2): both footprint edges inside the window
//   stand no more than 10 uu over the ground and any other water there (FVoxelHydrology::EdgeOverGround, the survey's
//   construction) at a Wall vertex, and at a rim vertex (an Open vertex next to a Wall one) of the full Mended tier; no
//   more than 112.5 uu at the midpoint of a segment whose ends are Wall or Floor (a voxel and a half: a chord between
//   two wall vertices cuts a curved face, and the survey does not sample it); no more than 187.5 uu at the midpoint of
//   the lip at the rim (a segment with an Open end) of the full Mended tier; 10 fully mended reaches with a Wall or rim
//   vertex or more, else vacuous. The known residue, the vertices on a wall by place (FindRavineAt) their chain does not
//   call Wall, stays under its ceilings (count and worst excess). G390's tiers: the reaches and the systems made with the
//   walls-only banks and with version 2's stay under their ceilings (the measured counts), and every system refused
//   with a ravine run is one version 2 refused (the seven WasRefusedByVersion2 names): no system version 2 kept is lost.
// - Generation.Hydrology.Ravines.Regions: the window as one region, as four quarters and traced in reverse order gives
//   the same systems, reaches and lakes.
// - Generation.Hydrology.Ravines.Off: with ravines off no descent carries a ravine record and the systems are those of
//   a second network built the same way, with no ravine run; with ravines on, a block world's descents carry none,
//   while the same world's smooth descents do (else that check is vacuous).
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
		/** Whether the entry comes from the side, down a wall */
		bool bSide;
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

	/** A point's nearest place on a polyline, flat: its arc along the line and its distance from it */
	void ProjectOn(TConstArrayView<FVector> Line, const FVector& Point, double& OutArc, double& OutDistance)
	{
		double Best = TNumericLimits<double>::Max(), Along = 0.0;
		OutArc = 0.0;
		for (int32 Index = 0; Index + 1 < Line.Num(); ++Index)
		{
			const FVector From = Flat(Line[Index]);
			const FVector Way = Flat(Line[Index + 1]) - From;
			const double Share = FMath::Clamp(FVector::DotProduct(Flat(Point) - From, Way) / FMath::Max(Way.SizeSquared(), UE_DOUBLE_SMALL_NUMBER), 0.0, 1.0);
			const double Distance = FVector::Dist(Flat(Point), From + Way * Share);
			if (Distance < Best)
			{
				Best = Distance;
				OutArc = Along + Share * Way.Size();
			}
			Along += Way.Size();
		}
		OutDistance = Best;
	}

	/** Make an entry's stretch square to the line and on its own heading, and check it against every bound. */
	void CheckEntry(FAutomationTestBase& Test, const TCHAR* LineName, TConstArrayView<FVector> Line, const FEntry& Entry, double MaxTurn)
	{
		const double Length = FShape::GetLength(Line);
		const double RimZ = Entry.Before.Last().Z;
		for (const bool bOwnHeading : { false, true })
		{
			const FString Name = FString::Printf(TEXT("%s %s, %s"), LineName, Entry.Name, bOwnHeading ? TEXT("own heading") : TEXT("square"));
			TArray<FVector> Points;
			TArray<EZone> Zones;
			const bool bMade = VoxelHydrologyRavines::MakeStretch(Entry.Before, Line, FloorHalfWidth, OuterHalfWidth, Spacing, MaxTurn, bOwnHeading, Points, Zones);
			const bool bExpected = bOwnHeading ? Entry.bOwn : Entry.bSquare;
			Test.TestEqual(*FString::Printf(TEXT("%s: %s"), *Name, bExpected ? TEXT("the stretch is made") : TEXT("the stretch is refused")), bMade, bExpected);
			if (!bMade)
			{
				Test.AddInfo(FString::Printf(TEXT("%s: refused"), *Name));
				Test.TestTrue(*FString::Printf(TEXT("%s: refused, nothing out"), *Name), Points.Num() == 0 && Zones.Num() == 0);
				continue;
			}
			if (!Test.TestTrue(*FString::Printf(TEXT("%s: a zone per vertex, two vertices at least"), *Name), Points.Num() >= 2 && Zones.Num() == Points.Num()))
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

			// The zones, and the heights: on the floor the floor's, on the wall between the floor's and the rim's, never rising.
			int32 WallAfterFloor = 0, OpenAfter = 0, NumWall = 0, NumOpen = 0, ZoneOff = 0, FloorOff = 0, WallOff = 0, Rises = 0;
			for (int32 Index = 0; Index < Zones.Num(); ++Index)
			{
				NumWall += Zones[Index] == EZone::Wall ? 1 : 0;
				NumOpen += Zones[Index] == EZone::Open ? 1 : 0;
				WallAfterFloor += Index > 0 && Zones[Index] == EZone::Wall && Zones[Index - 1] == EZone::Floor ? 1 : 0;
				OpenAfter += Index > 0 && Zones[Index] == EZone::Open && Zones[Index - 1] != EZone::Open ? 1 : 0;
				// The zone by the vertex's distance from the centre line (a hundredth of a uu either way at an edge)
				double Arc = 0.0, Distance = 0.0;
				ProjectOn(Line, Points[Index], Arc, Distance);
				const bool bOpen = Distance > OuterHalfWidth + 0.01, bWall = Distance > FloorHalfWidth + 0.01 && Distance <= OuterHalfWidth - 0.01;
				const bool bFloor = Distance <= FloorHalfWidth - 0.01;
				ZoneOff += (bOpen && Zones[Index] != EZone::Open) || (bWall && Zones[Index] != EZone::Wall) || (bFloor && Zones[Index] != EZone::Floor) ? 1 : 0;
				FloorOff += Zones[Index] == EZone::Floor && !FMath::IsNearlyEqual(Points[Index].Z, FloorZ, 1.0) ? 1 : 0;
				WallOff += Zones[Index] == EZone::Wall && (Points[Index].Z < FloorZ - 1.0e-6 || Points[Index].Z > RimZ + 1.0e-6) ? 1 : 0;
				Rises += Index > 0 && Points[Index].Z > Points[Index - 1].Z + 1.0e-6 ? 1 : 0;
			}

			// Past the entry: every vertex more than 2500 uu of arc past it lies on the line; and the arc from which all do.
			int32 Settled = 0, Unsettled = 0;
			double Reached = Length;
			bool bStillOn = true;
			for (int32 Index = Points.Num() - 1; Index >= 0; --Index)
			{
				double Arc = 0.0, Distance = 0.0;
				ProjectOn(Line, Points[Index], Arc, Distance);
				const bool bOn = Distance <= 1.0;
				if (Arc > Entry.EntryArc + 2500.0)
				{
					(bOn ? Settled : Unsettled) += 1;
				}
				bStillOn &= bOn;
				Reached = bStillOn ? Arc : Reached;
			}
			Test.AddInfo(FString::Printf(TEXT("%s: made, %d vertices (%d on the wall), worst turn %.2f deg (vertex %d) against %.2f, the junction %.2f deg, the line reached %.0f uu of arc past the entry, farthest step %.1f"),
				*Name, Points.Num(), NumWall, FMath::RadiansToDegrees(Worst), WorstAt, FMath::RadiansToDegrees(MaxTurn), FMath::RadiansToDegrees(Junction), Reached - Entry.EntryArc, Farthest));
			Test.TestTrue(*FString::Printf(TEXT("%s: no vertex turns more than the bend bound"), *Name), Worst <= MaxTurn);
			Test.TestTrue(*FString::Printf(TEXT("%s: consecutive vertices at most one and a half spacings apart"), *Name), Farthest <= 1.5 * Spacing);
			Test.TestEqual(*FString::Printf(TEXT("%s: each vertex's zone is its distance's (Open beyond the rim, Wall to the floor's edge, Floor within)"), *Name), ZoneOff, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: the zones run Open, Wall, Floor: no Wall after a Floor"), *Name), WallAfterFloor, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: ... and no Open after another zone"), *Name), OpenAfter, 0);
			double LastArc = 0.0, LastDistance = 0.0;
			ProjectOn(Line, Entry.Before.Last(), LastArc, LastDistance);
			if (LastDistance > OuterHalfWidth + Spacing)
			{
				Test.TestTrue(*FString::Printf(TEXT("%s: a last vertex more than a spacing beyond the rim gives Open vertices (non-vacuous)"), *Name), NumOpen > 0);
			}
			Test.TestEqual(*FString::Printf(TEXT("%s: a vertex on the floor stands at the floor's height"), *Name), FloorOff, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: a vertex on the wall stands between the floor's height and the rim's"), *Name), WallOff, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: the heights never rise along the stretch"), *Name), Rises, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: every vertex more than 2500 uu of arc past the entry lies on the centre line"), *Name), Unsettled, 0);
			if (Entry.EntryArc + 2500.0 < Length)
			{
				Test.TestTrue(*FString::Printf(TEXT("%s: ... of which there are some (non-vacuous)"), *Name), Settled > 0);
			}
			Test.TestTrue(*FString::Printf(TEXT("%s: the last vertex is the line's last"), *Name), Points.Last().Equals(Line.Last(), 1.0e-6));
			if (Entry.bSide)
			{
				Test.TestTrue(*FString::Printf(TEXT("%s: an entry from the side comes down a wall (non-vacuous)"), *Name), NumWall > 0);
			}
			if (bOwnHeading)
			{
				// On the descent's own heading the stretch goes on from Before's last segment: no turn at the junction, and
				// the wall part on that segment's line.
				Test.TestTrue(*FString::Printf(TEXT("%s: the junction with Before's last segment turns within the bend bound"), *Name), Junction <= MaxTurn);
				const FVector LastFrom = Flat(Entry.Before[Entry.Before.Num() - 2]);
				const FVector LastTo = Flat(Entry.Before.Last());
				int32 OffHeading = 0;
				for (int32 Index = 0; Index < Points.Num(); ++Index)
				{
					OffHeading += Zones[Index] == EZone::Wall && FMath::PointDistToLine(Flat(Points[Index]), LastTo - LastFrom, LastTo) > 1.0 ? 1 : 0;
				}
				Test.TestEqual(*FString::Printf(TEXT("%s: the wall vertices lie on Before's last heading"), *Name), OffHeading, 0);
			}
		}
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
	Entries.Add({ TEXT("Side"), Arriving(FVector(2000.0, OuterHalfWidth + 100.0, 0.0), FVector(0.0, -1.0, 0.0)), 2000.0, true, true, true });
	Entries.Add({ TEXT("Head"), Arriving(FVector(-Spacing, 0.0, FloorZ + 100.0), FVector(1.0, 0.0, 0.0)), 0.0, true, true, false });
	// The mouth is refused on both headings (the same here): the arc alone runs about 615 uu along the line, 300 are left.
	Entries.Add({ TEXT("Mouth"), Arriving(FVector(5700.0, OuterHalfWidth + 100.0, 0.0), FVector(0.0, -1.0, 0.0)), 5700.0, false, false, true });
	// Against the line on its own heading the turn is 135 degrees: it needs 1.707 R across the line, 947 uu at the
	// bound's radius (555), on a floor 900 wide; square to the line it turns 90 degrees and fits.
	Entries.Add({ TEXT("Against"), Arriving(FVector(2000.0, OuterHalfWidth, 0.0) - Against * 100.0, Against), 2000.0, true, false, true });
	Entries.Add({ TEXT("With"), Arriving(FVector(2000.0, OuterHalfWidth, 0.0) - With * 100.0, With), 2000.0, true, true, true });
	// From the side, the last vertex off the ravine 600 uu beyond the rim: the approach over open ground is zoned Open
	Entries.Add({ TEXT("Far side"), Arriving(FVector(2000.0, OuterHalfWidth + 600.0, 0.0), FVector(0.0, -1.0, 0.0)), 2000.0, true, true, true });

	for (const FEntry& Entry : Entries)
	{
		CheckEntry(*this, TEXT("Straight"), Line, Entry, MaxTurn);
	}

	// A curved line: a circular arc of radius 3000 uu turning left (toward +Y), a vertex every 150 uu along it, 6000 uu
	// long; a side entry at arc 2000 from the outside of the curve and from the inside, square to the line.
	{
		constexpr double Bend = 3000.0;
		TArray<FVector> Curved;
		for (int32 Index = 0; Index * Spacing <= LineLength + 1.0; ++Index)
		{
			const double Angle = Index * Spacing / Bend;
			Curved.Add(FVector(Bend * FMath::Sin(Angle), Bend - Bend * FMath::Cos(Angle), FloorZ));
		}
		const double Angle = 2000.0 / Bend;
		const FVector At(Bend * FMath::Sin(Angle), Bend - Bend * FMath::Cos(Angle), 0.0);
		const FVector TowardCentre = (FVector(0.0, Bend, 0.0) - At).GetSafeNormal();
		const FVector Outside = At - TowardCentre * (OuterHalfWidth + 100.0);
		const FVector Inside = At + TowardCentre * (OuterHalfWidth + 100.0);
		CheckEntry(*this, TEXT("Curved"), Curved, { TEXT("Outside"), Arriving(Outside, TowardCentre), 2000.0, true, true, true }, MaxTurn);
		CheckEntry(*this, TEXT("Curved"), Curved, { TEXT("Inside"), Arriving(Inside, -TowardCentre), 2000.0, true, true, true }, MaxTurn);
	}

	// A heading exactly against the line from a Before already on its floor: no side to turn to, refused.
	{
		const TArray<FVector> Reversed = { FVector(2150.0, 0.0, FloorZ), FVector(2000.0, 0.0, FloorZ) };
		TArray<FVector> Points;
		TArray<EZone> Zones;
		const bool bMade = VoxelHydrologyRavines::MakeStretch(Reversed, Line, FloorHalfWidth, OuterHalfWidth, Spacing, MaxTurn, true, Points, Zones);
		TestTrue(TEXT("Reversed, own heading: refused, nothing out"), !bMade && Points.Num() == 0 && Zones.Num() == 0);
	}

	// No spacing or no turn allowed: refused, nothing out.
	{
		const TArray<FVector> Before = Arriving(FVector(2000.0, OuterHalfWidth + 100.0, 0.0), FVector(0.0, -1.0, 0.0));
		TArray<FVector> Points;
		TArray<EZone> Zones;
		const bool bNoTurn = VoxelHydrologyRavines::MakeStretch(Before, Line, FloorHalfWidth, OuterHalfWidth, Spacing, 0.0, false, Points, Zones);
		TestTrue(TEXT("No turn allowed: refused, nothing out"), !bNoTurn && Points.Num() == 0 && Zones.Num() == 0);
		const bool bNoSpacing = VoxelHydrologyRavines::MakeStretch(Before, Line, FloorHalfWidth, OuterHalfWidth, 0.0, MaxTurn, false, Points, Zones);
		TestTrue(TEXT("No spacing: refused, nothing out"), !bNoSpacing && Points.Num() == 0 && Zones.Num() == 0);
	}

	// A floor too steep and too narrow for the widest arc with its lead (a brook of VoxelDemo's settings on a ravine of
	// set B): a straight line falling 0.15 uu a uu, its floor 437 uu to each side and its rim 937, entered square from the
	// side at arc 2000 with the rim 1400 uu over the floor, for a reach of half width 112.5 and banks 225 at a voxel of 75
	// (the hydrology's defaults). The floor's grade asks for the ladder's widest arc, which fits on this floor only with no
	// lead. Laid as the hydrology lays a bed (a lower-only line, the stretch's own heights as its targets), the stretch
	// holds the bend bound: no vertex on the wall turns, where the target falls at the wall's grade.
	{
		constexpr double Voxel = 75.0;
		constexpr double Grade = 0.15;
		constexpr double RimOver = 1400.0;
		constexpr double EntryArc = 2000.0;
		constexpr float SteepFloor = 437.0f;
		constexpr float SteepOuter = 937.0f;
		const double HalfWidth = 1.5 * Voxel;
		const double Bank = 3.0 * Voxel;
		const double SteepTurn = FShape::GetMaxTurnForReach(Spacing, HalfWidth + Bank);
		TArray<FVector> Steep;
		for (int32 Index = 0; Index * Spacing <= LineLength + 1.0; ++Index)
		{
			Steep.Add(FVector(Index * Spacing, 0.0, FloorZ - Grade * Index * Spacing));
		}
		const TArray<FVector> Before = Arriving(FVector(EntryArc, SteepOuter + 100.0, FloorZ - Grade * EntryArc + RimOver), FVector(0.0, -1.0, 0.0));
		for (const bool bOwnHeading : { false, true })
		{
			const TCHAR* Name = bOwnHeading ? TEXT("Steep narrow floor, own heading") : TEXT("Steep narrow floor, square");
			TArray<FVector> Points;
			TArray<EZone> Zones;
			const bool bMade = VoxelHydrologyRavines::MakeStretch(Before, Steep, SteepFloor, SteepOuter, Spacing, SteepTurn, bOwnHeading, Points, Zones, Voxel);
			if (!TestTrue(*FString::Printf(TEXT("%s: the stretch is made"), Name), bMade && Points.Num() >= 2 && Zones.Num() == Points.Num()))
			{
				continue;
			}
			TArray<FVector> Whole;
			FVoxelConditioningLineParams Bed;
			Bed.FalloffWidth = static_cast<float>(Bank);
			Bed.Strength = 1.0f;
			Bed.Blend = EVoxelConditioningLineBlend::LowerOnly;
			for (const TConstArrayView<FVector> Part : { TConstArrayView<FVector>(Before), TConstArrayView<FVector>(Points) })
			{
				for (const FVector& Point : Part)
				{
					Whole.Add(Flat(Point));
					Bed.Vertices.Add(FVoxelConditioningLineVertex(Flat(Point), static_cast<float>(Point.Z), static_cast<float>(HalfWidth)));
				}
			}
			int32 WallTurns = 0;
			double WorstWallTurn = 0.0;
			for (int32 Index = 0; Index < Points.Num() && Before.Num() + Index + 1 < Whole.Num(); ++Index)
			{
				const double Turn = FShape::GetTurnAt(Whole, Before.Num() + Index);
				if (Zones[Index] == EZone::Wall && Turn > FMath::DegreesToRadians(0.01))
				{
					++WallTurns;
					WorstWallTurn = FMath::Max(WorstWallTurn, Turn);
				}
			}
			FVoxelConditioningLineLimits Limits;
			Limits.VoxelSize = static_cast<float>(Voxel);
			const TArray<FString> Warnings = FVoxelConditioningLine::Make(Bed)->GetWarnings(Limits);
			FString Bound;
			for (const FString& Warning : Warnings)
			{
				Bound = Warning.Contains(TEXT("break the bend bound")) ? Warning : Bound;
			}
			AddInfo(FString::Printf(TEXT("%s: %d vertices, %d wall vertices turn (the most %.2f deg); the bed's warnings: %s"), Name, Points.Num(), WallTurns,
				FMath::RadiansToDegrees(WorstWallTurn), Warnings.Num() > 0 ? *FString::Join(Warnings, TEXT("; ")) : TEXT("none")));
			TestEqual(*FString::Printf(TEXT("%s: no vertex on the wall turns"), Name), WallTurns, 0);
			TestTrue(*FString::Printf(TEXT("%s: the bed laid on the stretch holds the bend bound (%s)"), Name, *Bound), Bound.IsEmpty());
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

namespace VoxelHydrologyRavineWorldTest
{
	using FShape = FVoxelConditioningLineShape;
	using EZone = FShape::ERiverProfileZone;
	using ERules = FVoxelRiverCourse::ERavineBankRules;

	/** The made hills of the valley tests: ground falling 1 % toward the sea on both sides of X = 0 */
	double Hills(double X, double Y)
	{
		return 6000.0 - 0.01 * FMath::Abs(X) + 3000.0 * FMath::Sin(X / 80000.0) * FMath::Cos(Y / 65000.0) + 1500.0 * FMath::Sin((X - Y) / 31000.0);
	}

	/** The window the tests walk: 12 by 12 km about the origin */
	constexpr double WindowHalf = 600000.0;
	FBox2D Window() { return FBox2D(FVector2D(-WindowHalf), FVector2D(WindowHalf)); }

	/**
	 * The most systems with a ravine run the fixture refuses (G388): the residual of a stress world far denser in hanging
	 * and overlapping ravines than a world made for them, each refusal printed with its cause
	 */
	constexpr int32 RefusalCeiling = 7;

	/**
	 * The footprint's edges on a wall (G390): over the ground at a Wall or rim vertex (10 uu, the survey's threshold), at
	 * the midpoint of a Wall or Floor segment (a voxel and a half: a chord between two wall vertices cuts a curved face),
	 * and at the midpoint of the lip at the rim (two and a half voxels: the chord from the open ground over the edge)
	 */
	constexpr double EdgeVertexBound = 10.0;
	constexpr double EdgeMidBound = 112.5;
	constexpr double EdgeLipBound = 187.5;

	/**
	 * G390's known residue, at the counts measured when it was made: the vertices on a ravine's wall by place
	 * (FindRavineAt) that their chain's zones do not call Wall (the wall's foot), 20 on reaches of a mended tier, and the
	 * worst edge over the ground there, 1342.5 uu
	 */
	constexpr int32 EdgeResidueCeiling = 20;
	constexpr double EdgeResidueWorstCeiling = 1350.0;

	/**
	 * G390's tiers over the three seeds, at the counts measured when they were made: kept reaches made with the
	 * walls-only banks and with version 2's (a chain's own fall-back or a whole system's): 33 and 7; kept systems made
	 * whole from the walls-only banks and from version 2's: 8 and 0
	 */
	constexpr int32 WallsOnlyReachCeiling = 33;
	constexpr int32 Version2ReachCeiling = 7;
	constexpr int32 WallsOnlySystemCeiling = 8;
	constexpr int32 Version2SystemCeiling = 0;

	/** One class of the edges' checked points (G390): how many were read, how many over their bound, the worst excess */
	struct FEdgeClass
	{
		int32 Points = 0;
		int32 Over = 0;
		double Worst = 0.0;
	};

	/**
	 * Whether the ravine network's version 2 refused a system with a ravine run of the fixture (G390): the seven of the
	 * test's run at version 2 (code before G390), by seed and mouth
	 * @param Seed The fixture's seed
	 * @param Mouth The system's mouth
	 * @return Whether version 2 refused it
	 */
	bool WasRefusedByVersion2(int32 Seed, const FIntPoint& Mouth)
	{
		static const int32 Refused[][3] = { { 1, 676, -520 }, { 2, 412, -142 }, { 2, 477, 879 }, { 3, -566, 506 }, { 3, 105, -793 }, { 3, 474, -408 }, { 3, 77, 466 } };
		for (const int32 (&Each)[3] : Refused)
		{
			if (Each[0] == Seed && Each[1] == Mouth.X && Each[2] == Mouth.Y)
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * FVoxelHydrology::BuildSystem's construction, for the bounds on a run's entry and exit: its widest corner (in cells)
	 * sets the lead out of a run and the first spread of the rounding after it, which spreads wider by 1.5 a try, 5 tries
	 */
	constexpr double WidestCornerCells = 4.0;
	constexpr double RoundingGrowth = 1.5;
	constexpr int32 RoundingTries = 5;

	/** A ravine's own pieces (where FindRavineAt measures) and its widths */
	struct FRavinePieces
	{
		TArray<FVector> Line;
		double Floor = 0.0;
		double Outer = 0.0;
	};

	/** @return The pieces of the ravine with a seed, or false when no kept ravine has it */
	bool GetRavinePieces(const FVoxelValleyNetwork& Valleys, const FIntPoint& Seed, FRavinePieces& Out)
	{
		const TSharedRef<const FVoxelRavineTile> Tile = Valleys.GetRavineTile(Valleys.TileOf(Seed));
		const FVoxelRavine* Ravine = Tile->Ravines.FindByPredicate([&Seed](const FVoxelRavine& R) { return R.Seed == Seed; });
		if (!Ravine)
		{
			return false;
		}
		Out.Line.Reset();
		for (int32 Piece = 0; Piece < Ravine->NumSegments; ++Piece)
		{
			const FVoxelValleySegment& Segment = Tile->Segments[Ravine->FirstSegment + Piece];
			Out.Line.Add(FVector(Segment.A.X, Segment.A.Y, 0.0));
			Out.Line.Add(FVector(Segment.B.X, Segment.B.Y, 0.0));
		}
		Out.Floor = Ravine->FloorHalfWidth;
		Out.Outer = FMath::Max(Ravine->OuterHalfWidth, Ravine->FloorHalfWidth);
		return true;
	}

	/** A refusal's cause, from its text */
	const TCHAR* GetRefusalCause(const FString& Text)
	{
		if (Text.Contains(TEXT("target steps")))
		{
			return TEXT("the bed steps across a bend's bisector");
		}
		if (Text.Contains(TEXT("under the ground")))
		{
			return TEXT("the cut's cap");
		}
		if (Text.Contains(TEXT("cannot be rounded")))
		{
			return TEXT("places between runs that cannot be rounded");
		}
		if (Text.Contains(TEXT("comes onto a ravine")))
		{
			return TEXT("a turn coming onto a ravine");
		}
		if (Text.Contains(TEXT("leaves a ravine")))
		{
			return TEXT("a turn leaving a ravine");
		}
		if (Text.Contains(TEXT("bends more sharply")))
		{
			return TEXT("a chain off the ravines that cannot be rounded");
		}
		return TEXT("another");
	}

	/** A hydrology world on the hills with the valley network carved (ravines on or off) */
	struct FWorld
	{
		TSharedPtr<FVoxelValleyNetwork> Valleys;
		FVoxelHydrologyGround Ground;
		/** The hydrology settings, sanitised */
		FVoxelHydrologySettings Settings;
	};

	/** The default valley settings with ravines at set B's values and density 0.5 (VoxelRavineTests.cpp's MakeRavineSettings(8, 0.5f)) */
	FVoxelValleySettings MakeValleySettings(bool bRavines)
	{
		FVoxelValleySettings Settings;
		Settings.TileCells = 8;
		Settings.bEnableRavines = bRavines;
		Settings.RavineDensity = 0.5f;
		Settings.RavineDepthMin = 2000.0f;
		Settings.RavineDepthMax = 4000.0f;
		Settings.RavineFloorHalfWidthMin = 400.0f;
		Settings.RavineFloorHalfWidthMax = 800.0f;
		Settings.RavineWallWidth = 500.0f;
		Settings.RavineMaxLinks = 4;
		Settings.RavineRunMin = 0.5f;
		Settings.RavineRunMax = 1.5f;
		Settings.RavineMinCut = 300.0f;
		return Settings;
	}

	/** @return The lattice squares whose springs lie in the window */
	TArray<FIntPoint> GetWindowSprings(const FWorld& World)
	{
		FVoxelHydrologyHeights Heights(World.Ground, World.Settings);
		const double Square = World.Settings.SpringSpacingCells * Heights.GetCellSize();
		const int32 Low = FMath::FloorToInt32(-WindowHalf / Square);
		const int32 High = FMath::FloorToInt32(WindowHalf / Square);
		TArray<FIntPoint> Out;
		for (int32 Y = Low; Y <= High; ++Y)
		{
			for (int32 X = Low; X <= High; ++X)
			{
				FIntPoint Cell;
				if (FVoxelHydrology::GetSpring(World.Settings, Heights, FIntPoint(X, Y), Cell) && Window().IsInside(FVector2D(Heights.PlaceOf(Cell))))
				{
					Out.Add(FIntPoint(X, Y));
				}
			}
		}
		return Out;
	}

	/**
	 * The fixture: the hills with a sea at 0, a valley network with ravines (or not) from a seed, the ground the hydrology
	 * reads the hills with the valleys and the ravines carved, hydrology at its defaults with the springs' spacing lowered
	 * until the window holds 150 springs or more.
	 */
	FWorld MakeRavineWorld(int32 Seed, bool bRavines = true)
	{
		FWorld World;
		FVoxelValleyGround ValleyGround;
		ValleyGround.Height = &Hills;
		ValleyGround.bSea = true;
		ValleyGround.SeaLevel = 0.0;
		ValleyGround.Seed = Seed;
		World.Valleys = MakeShared<FVoxelValleyNetwork>(MakeValleySettings(bRavines), ValleyGround);
		const TSharedPtr<FVoxelValleyNetwork> Valleys = World.Valleys;
		World.Ground.Height = [Valleys](double X, double Y) { return Valleys->ApplyToHeight(X, Y, Hills(X, Y)); };
		World.Ground.bSea = true;
		World.Ground.SeaLevel = 0.0;
		World.Ground.VoxelSize = 75.0;
		World.Ground.ChunkWorldSize = 2400.0;
		World.Ground.Seed = Seed;
		World.Ground.Valleys = World.Valleys;
		FVoxelHydrologySettings Base;
		for (;;)
		{
			World.Settings = FVoxelHydrology::Sanitize(Base, World.Ground);
			if (Base.SpringSpacingCells <= 8 || GetWindowSprings(World).Num() >= 150)
			{
				break;
			}
			Base.SpringSpacingCells -= 8;
		}
		return World;
	}

	/** What the generator keeps, on one thread */
	struct FCache : IVoxelHydrologyCache
	{
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>> Traces;
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologyLake>> Lakes;
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologySystem>> Systems;
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologySystem>> ValleyRivers;
		virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) override { const auto* F = Traces.Find(Square); return F ? F->ToSharedPtr() : nullptr; }
		virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& T) override { return Traces.FindOrAdd(T->Square, T); }
		virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) override { const auto* F = Lakes.Find(Pit); return F ? F->ToSharedPtr() : nullptr; }
		virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& L) override { return Lakes.FindOrAdd(L->Pit, L); }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) override { const auto* F = Systems.Find(Mouth); return F ? F->ToSharedPtr() : nullptr; }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& S) override { return Systems.FindOrAdd(S->Mouth, S); }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindValleyRiver(const FIntPoint& Link) override { const auto* F = ValleyRivers.Find(Link); return F ? F->ToSharedPtr() : nullptr; }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreValleyRiver(const TSharedRef<const FVoxelHydrologySystem>& R) override { return ValleyRivers.FindOrAdd(R->Mouth, R); }
	};

	/** @return A point's distance from a polyline, flat */
	double DistanceToLine(TConstArrayView<FVector> Line, const FVector& Point)
	{
		const FVector2D At(Point.X, Point.Y);
		double Best = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index + 1 < Line.Num(); ++Index)
		{
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(At, FVector2D(Line[Index]), FVector2D(Line[Index + 1]));
			Best = FMath::Min(Best, FVector2D::Distance(At, Closest));
		}
		return Line.Num() == 1 ? FVector2D::Distance(At, FVector2D(Line[0])) : Best;
	}

	/** Two reaches the same: id, every vertex of the water and of the bed */
	bool SameReach(const FVoxelHydrologyReach& A, const FVoxelHydrologyReach& B)
	{
		if (A.Body.Id != B.Body.Id || A.Body.Reach.IsValid() != B.Body.Reach.IsValid() || A.Bed.IsValid() != B.Bed.IsValid())
		{
			return false;
		}
		if (A.Body.Reach.IsValid())
		{
			const TArray<FVoxelWaterReachVertex>& VA = A.Body.Reach->GetVertices();
			const TArray<FVoxelWaterReachVertex>& VB = B.Body.Reach->GetVertices();
			if (VA.Num() != VB.Num())
			{
				return false;
			}
			for (int32 K = 0; K < VA.Num(); ++K)
			{
				if (VA[K].Position != VB[K].Position || VA[K].SurfaceLevel != VB[K].SurfaceLevel || VA[K].BedLevel != VB[K].BedLevel || VA[K].HalfWidth != VB[K].HalfWidth)
				{
					return false;
				}
			}
		}
		return A.BedParams.Vertices.Num() == B.BedParams.Vertices.Num() && A.BedParams.Id == B.BedParams.Id;
	}

	/** Two systems the same: mouth, refusal, counters, every reach */
	bool SameSystem(const FVoxelHydrologySystem& A, const FVoxelHydrologySystem& B)
	{
		bool bSame = A.Mouth == B.Mouth && A.bValleyRiver == B.bValleyRiver && A.Refused == B.Refused && A.NumRavineRuns == B.NumRavineRuns
			&& A.NumRavineRunsUnlined == B.NumRavineRunsUnlined && A.Reaches.Num() == B.Reaches.Num();
		for (int32 K = 0; bSame && K < A.Reaches.Num(); ++K)
		{
			bSame = SameReach(A.Reaches[K], B.Reaches[K]);
		}
		return bSame;
	}

	/** A region's systems and refusals by kind and mouth */
	TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>> SystemsOf(const FVoxelHydrologyRegion& Region)
	{
		TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>> Out;
		for (const TArray<TSharedRef<const FVoxelHydrologySystem>>* List : { &Region.Systems, &Region.Refused })
		{
			for (const TSharedRef<const FVoxelHydrologySystem>& System : *List)
			{
				Out.Add(FIntVector(System->Mouth.X, System->Mouth.Y, System->bValleyRiver ? 1 : 0), System);
			}
		}
		return Out;
	}

	/** Compares a region's systems and lakes with another's: returns the number of differences and notes the first */
	int32 CompareRegions(const TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& A, const TMap<uint32, TSharedRef<const FVoxelHydrologyLake>>& LakesA,
		const TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& B, const TMap<uint32, TSharedRef<const FVoxelHydrologyLake>>& LakesB, FString& OutFirst)
	{
		int32 Differ = 0;
		const auto Note = [&OutFirst](const FString& Text) { if (OutFirst.IsEmpty()) { OutFirst = Text; } };
		for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : A)
		{
			const TSharedRef<const FVoxelHydrologySystem>* Other = B.Find(Entry.Key);
			if (!Other || !SameSystem(*Entry.Value, **Other))
			{
				++Differ;
				Note(FString::Printf(TEXT("the system of mouth (%d, %d)%s %s"), Entry.Key.X, Entry.Key.Y, Entry.Key.Z ? TEXT(" (a valley river)") : TEXT(""),
					Other ? TEXT("differs") : TEXT("is missing")));
			}
		}
		Differ += FMath::Max(0, B.Num() - A.Num());
		for (const TPair<uint32, TSharedRef<const FVoxelHydrologyLake>>& Entry : LakesA)
		{
			const TSharedRef<const FVoxelHydrologyLake>* Other = LakesB.Find(Entry.Key);
			const FString Difference = Other ? FVoxelHydrology::FindLakeDifference(*Entry.Value, **Other) : FString(TEXT("missing"));
			if (!Difference.IsEmpty())
			{
				++Differ;
				Note(FString::Printf(TEXT("the lake %u: %s"), Entry.Key, *Difference));
			}
		}
		Differ += FMath::Max(0, LakesB.Num() - LakesA.Num());
		return Differ;
	}

	TMap<uint32, TSharedRef<const FVoxelHydrologyLake>> LakesOf(const FVoxelHydrologyRegion& Region)
	{
		TMap<uint32, TSharedRef<const FVoxelHydrologyLake>> Out;
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			Out.Add(Lake->Body.Id, Lake);
		}
		return Out;
	}

	/** A run of a trace: consecutive cells on one ravine */
	struct FRun
	{
		int32 First = 0;
		int32 Last = 0;
		int32 Ravine = INDEX_NONE;
	};

	TArray<FRun> RunsOf(const FVoxelHydrologyTrace& Trace)
	{
		TArray<FRun> Runs;
		for (int32 Index = 0; Index < Trace.RavineOf.Num(); ++Index)
		{
			const int32 Ravine = Trace.RavineOf[Index];
			if (Ravine == INDEX_NONE)
			{
				continue;
			}
			if (Runs.Num() > 0 && Runs.Last().Ravine == Ravine && Runs.Last().Last == Index - 1)
			{
				Runs.Last().Last = Index;
			}
			else
			{
				Runs.Add({ Index, Index, Ravine });
			}
		}
		return Runs;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavineDescentTest,
	"VoxelWorlds.Generation.Hydrology.Ravines.Descent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyRavineDescentTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineWorldTest;
	const FWorld World = MakeRavineWorld(1);
	FVoxelHydrologyHeights Heights(World.Ground, World.Settings);
	const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
	const double CellSize = Heights.GetCellSize();
	const TArray<FIntPoint> Springs = GetWindowSprings(World);
	FCache Cache;

	// Every ravine whose pieces reach the window, with its line, for the cells that lie under two
	TMap<FIntPoint, TArray<FVector>> Lines;
	TMap<FIntPoint, double> Outer;
	{
		const double Reach = (World.Valleys->GetRavineReachCells() + 1) * World.Valleys->GetLattice().GetCellSize();
		const FIntPoint Low = World.Valleys->TileOf(World.Valleys->CellOf(FVector2D(-WindowHalf - Reach)));
		const FIntPoint High = World.Valleys->TileOf(World.Valleys->CellOf(FVector2D(WindowHalf + Reach)));
		for (int32 TY = Low.Y; TY <= High.Y; ++TY)
		{
			for (int32 TX = Low.X; TX <= High.X; ++TX)
			{
				for (const FVoxelRavine& Ravine : World.Valleys->GetRavineTile(FIntPoint(TX, TY))->Ravines)
				{
					TArray<FVector> Line;
					if (World.Valleys->GetRavineLine(Ravine.Seed, 0.0, 0.25 * CellSize, Line))
					{
						Lines.Add(Ravine.Seed, MoveTemp(Line));
						Outer.Add(Ravine.Seed, Ravine.OuterHalfWidth);
					}
				}
			}
		}
	}

	int32 NumTraces = 0, WithRavine = 0, NumRuns = 0, RunCells = 0, EndedInRun = 0, BadLength = 0, Twice = 0, Falls = 0, Short = 0, Far = 0;
	double Farthest = 0.0;
	TSet<FIntPoint> UnderTwo;
	int32 AlreadyFollowed = 0, OntoLower = 0, StayedOnLine = 0;
	FString FirstFault;
	const auto Fault = [&FirstFault](const FString& Text) { if (FirstFault.IsEmpty()) { FirstFault = Text; } };
	for (const FIntPoint& Square : Springs)
	{
		const TSharedRef<const FVoxelHydrologyTrace> Trace = FVoxelHydrology::TraceSpring(World.Settings, Heights, Square, &Cache);
		++NumTraces;
		if (Trace->RavineOf.Num() == 0 && Trace->Ravines.Num() == 0)
		{
			continue;
		}
		++WithRavine;
		if (Trace->RavineOf.Num() != Trace->Cells.Num() || Trace->RavineArc.Num() != Trace->Cells.Num())
		{
			++BadLength;
			Fault(FString::Printf(TEXT("square (%d, %d): %d cells, %d ravine records, %d arcs"), Square.X, Square.Y, Trace->Cells.Num(), Trace->RavineOf.Num(), Trace->RavineArc.Num()));
			continue;
		}
		TSet<FIntPoint> Seeds;
		for (const FIntPoint& Seed : Trace->Ravines)
		{
			bool bAlready = false;
			Seeds.Add(Seed, &bAlready);
			Twice += bAlready ? 1 : 0;
		}
		TSet<int32> RunRavines;
		const TArray<FRun> Runs = RunsOf(*Trace);
		for (const FRun& Run : Runs)
		{
			++NumRuns;
			RunCells += Run.Last - Run.First + 1;
			bool bAlready = false;
			RunRavines.Add(Run.Ravine, &bAlready);
			if (bAlready)
			{
				++Twice;
				Fault(FString::Printf(TEXT("square (%d, %d): ravine %d followed in two runs"), Square.X, Square.Y, Run.Ravine));
			}
			const FIntPoint Seed = Trace->Ravines.IsValidIndex(Run.Ravine) ? Trace->Ravines[Run.Ravine] : FIntPoint(MAX_int32, MAX_int32);
			for (int32 Index = Run.First + 1; Index <= Run.Last; ++Index)
			{
				if (Trace->RavineArc[Index] < Trace->RavineArc[Index - 1])
				{
					++Falls;
					Fault(FString::Printf(TEXT("square (%d, %d): the arc falls from %.1f to %.1f at cell %d"), Square.X, Square.Y, Trace->RavineArc[Index - 1], Trace->RavineArc[Index], Index));
				}
			}
			TArray<FVector> Line;
			World.Valleys->GetRavineLine(Seed, 0.0, 0.25 * CellSize, Line);
			if (Line.Num() == 0)
			{
				++Short;
				Fault(FString::Printf(TEXT("square (%d, %d): no line for seed (%d, %d)"), Square.X, Square.Y, Seed.X, Seed.Y));
				continue;
			}
			const bool bEnded = Run.Last == Trace->Cells.Num() - 1 && (Trace->End == EVoxelHydrologyEnd::Sea || Trace->End == EVoxelHydrologyEnd::ValleyRiver
				|| Trace->End == EVoxelHydrologyEnd::TooLong);
			EndedInRun += bEnded ? 1 : 0;
			// The ravine's last cell may start a run on another ravine that the descent comes onto there; or the descent came
			// onto a lower ravine across the line at the next cell (on its line, or on its wall a cell before its line)
			const bool bHandedOn = Trace->Cells.IsValidIndex(Run.Last + 1) && Trace->Cells[Run.Last + 1] == Grid.CellAt(Line.Last())
				&& Trace->RavineOf[Run.Last + 1] != INDEX_NONE && Trace->RavineOf[Run.Last + 1] != Run.Ravine;
			const auto StartsOther = [&](int32 Index) { return Trace->RavineOf.IsValidIndex(Index) && Trace->RavineOf[Index] != INDEX_NONE && Trace->RavineOf[Index] != Run.Ravine; };
			const bool bCameOnto = StartsOther(Run.Last + 1)
				|| (Trace->RavineOf.IsValidIndex(Run.Last + 1) && Trace->RavineOf[Run.Last + 1] == INDEX_NONE && StartsOther(Run.Last + 2));
			OntoLower += bCameOnto && !bHandedOn ? 1 : 0;
			// The cells of the run where the read at the cell's place on the line answers a ravine the descent followed
			// before: it stays on the line (the overlap rule)
			{
				VoxelHydrologyRavines::FRavineCells RunLine;
				if (VoxelHydrologyRavines::MakeRavineCells(*World.Valleys, Seed, CellSize, [&Grid](const FVector& Place) { return Grid.CellAt(Place); }, RunLine))
				{
					for (int32 Index = Run.First + 1; Index <= Run.Last; ++Index)
					{
						const int32 K = RunLine.Cells.Find(Trace->Cells[Index]);
						FVoxelRavineAt Read;
						if (K != INDEX_NONE && World.Valleys->FindRavineAt(RunLine.Places[K], Read) && Read.Seed != Seed)
						{
							const int32 Before = Trace->Ravines.Find(Read.Seed);
							StayedOnLine += Before != INDEX_NONE && Before < Run.Ravine ? 1 : 0;
						}
					}
				}
			}
			if (!bEnded && !bHandedOn && !bCameOnto && Trace->Cells[Run.Last] != Grid.CellAt(Line.Last()))
			{
				++Short;
				Fault(FString::Printf(TEXT("square (%d, %d): the run on (%d, %d) ends at cell (%d, %d) (%d of %d), not at its last vertex's (%d, %d) (the descent ends %d; the next cell's lake %d)"),
					Square.X, Square.Y, Seed.X, Seed.Y, Trace->Cells[Run.Last].X, Trace->Cells[Run.Last].Y, Run.Last, Trace->Cells.Num(), Grid.CellAt(Line.Last()).X, Grid.CellAt(Line.Last()).Y,
					static_cast<int32>(Trace->End), Trace->LakeOf.IsValidIndex(Run.Last + 1) ? Trace->LakeOf[Run.Last + 1] : -2));
			}
			for (int32 Index = Run.First; Index <= Run.Last; ++Index)
			{
				const double Distance = DistanceToLine(Line, Heights.PlaceOf(Trace->Cells[Index]));
				Farthest = FMath::Max(Farthest, Distance);
				if (Distance > UE_DOUBLE_SQRT_2 * CellSize)
				{
					++Far;
					Fault(FString::Printf(TEXT("square (%d, %d): cell (%d, %d) of the run on (%d, %d) lies %.0f uu from its line"), Square.X, Square.Y,
						Trace->Cells[Index].X, Trace->Cells[Index].Y, Seed.X, Seed.Y, Distance));
				}
			}
		}

		// The cells under two ravines, and those where the ravine the read answers was followed before (the rule's "not a new ravine")
		for (int32 Index = 0; Index < Trace->Cells.Num(); ++Index)
		{
			const FVector Place = Heights.PlaceOf(Trace->Cells[Index]);
			int32 Under = 0;
			for (const TPair<FIntPoint, TArray<FVector>>& Entry : Lines)
			{
				Under += DistanceToLine(Entry.Value, Place) < Outer[Entry.Key] ? 1 : 0;
			}
			if (Under >= 2)
			{
				UnderTwo.Add(Trace->Cells[Index]);
			}
			FVoxelRavineAt At;
			if (Trace->RavineOf[Index] == INDEX_NONE && World.Valleys->FindRavineAt(Place, At))
			{
				const int32 Followed = Trace->Ravines.Find(At.Seed);
				AlreadyFollowed += (Followed != INDEX_NONE && Runs.ContainsByPredicate([&](const FRun& Run) { return Run.Ravine == Followed && Run.Last < Index; })) ? 1 : 0;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d springs (a spring every %d cells), %d descents with a ravine, %d runs of %d cells (%d ended in the run); the farthest run cell %.0f uu from its line (a diagonal is %.0f)"),
		NumTraces, World.Settings.SpringSpacingCells, WithRavine, NumRuns, RunCells, EndedInRun, Farthest, UE_DOUBLE_SQRT_2 * CellSize));
	AddInfo(FString::Printf(TEXT("%d cells of descents under two ravines; %d cells on a ravine the descent had followed before"), UnderTwo.Num(), AlreadyFollowed));
	AddInfo(FString::Printf(TEXT("the overlap rule: %d runs ended where the descent came onto a lower ravine across the line; %d run cells where the read on the line answers a ravine followed before (the descent stays on the line)"),
		OntoLower, StayedOnLine));
	if (!FirstFault.IsEmpty())
	{
		AddInfo(FirstFault);
	}
	TestTrue(TEXT("10 descents with a ravine or more (else the test is vacuous)"), WithRavine >= 10);
	TestEqual(TEXT("the ravine records are as long as the cells"), BadLength, 0);
	TestEqual(TEXT("no ravine is followed twice in a descent"), Twice, 0);
	TestEqual(TEXT("within a run the arcs never fall"), Falls, 0);
	TestEqual(TEXT("a run ends at its ravine's last vertex's cell, where the descent ends, or where it came onto another ravine at the next cell"), Short, 0);
	TestEqual(TEXT("every cell of a run lies within a cell's diagonal of its ravine's line"), Far, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavineReachesTest,
	"VoxelWorlds.Generation.Hydrology.Ravines.Reaches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyRavineReachesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineWorldTest;
	int32 WithRun = 0, RefusedWithRun = 0, InAir = 0, OnLand = 0, OnLandOff = 0, TooDeep = 0, Conflicts = 0;
	int32 TotalRuns = 0, TotalUnlined = 0, Retried = 0;
	double WorstTurnShare = 0.0, DeepestCut = 0.0;
	// The centre line per lined run: the runs checked, those exempt, those with a range on the line, the vertices of the
	// range off it, the runs with no range though long enough for one, the entry's vertices past the rim and its arc's
	// and ease's past the floor, the entries and exits past their bounds, the greatest seen
	int32 RunsChecked = 0, ExemptUnlined = 0, ExemptJoins = 0, RangesChecked = 0, OffRange = 0, EmptyRanges = 0, OffRim = 0, OffFloor = 0;
	int32 LongEntries = 0, LongExits = 0, Approach = 0;
	double WorstOnRange = 0.0, WorstEntryOut = -TNumericLimits<double>::Max(), LongestEntry = 0.0, LongestExit = 0.0, EntryBoundSeen = 0.0, ExitBoundSeen = 0.0;
	// The steep mark: reaches with a run's vertex on a wall, marked and not; reaches near no wall, marked and not; the
	// reaches between (printed, not asserted); valley rivers' reaches marked
	int32 WallMarked = 0, WallUnmarked = 0, OffMarked = 0, OffUnmarked = 0, BetweenMarked = 0, BetweenUnmarked = 0, ValleyMarked = 0;
	TMap<FString, int32> RefusalsByCause;
	// The footprint's edges on a wall (G390), on reaches made with a mended tier, by the chain's zones: the fully mended
	// reaches with a Wall or rim vertex; each class of points (Wall vertices, rim vertices, the midpoints of Wall or Floor
	// segments, the lips' midpoints, those under WallsOnly, the residue's vertices on a wall by place only)
	int32 EdgeReaches = 0, EdgeNotes = 0, EdgeResidueVertices = 0;
	FEdgeClass EdgeWall, EdgeRim, EdgeMidRavine, EdgeMidLip, EdgeMidLipWallsOnly, EdgeResidue;
	FString FirstEdge, ResidueWorstNote;
	// G390's tiers on systems with a ravine run: kept reaches on a ravine by the tier they were made with, kept systems by
	// the tier they were made from whole; refused systems with a ravine run version 2 did not refuse
	int32 TierReaches[3] = { 0, 0, 0 }, TierSystems[3] = { 0, 0, 0 }, NewlyRefused = 0;
	FString FirstFault;
	const auto Fault = [&FirstFault](const FString& Text) { if (FirstFault.IsEmpty()) { FirstFault = Text; } };

	// Leaving a run where the places after it cannot be rounded holding its last direction (MakeChainLine, D238): a chain
	// of a ravine's last six cells and one cell off it, 600 to 900 uu past the ravine's end at 40 to 75 degrees off the
	// line's last heading, to either side. The rounding is the hydrology's in kind: a piece held to a heading is only
	// sampled evenly (the turn from the heading counted), a free piece has its corners spread (RoundCorners). Where the
	// attempt that may not fall back cannot round the places after the run, the attempt that may lays the run as its
	// rounded cells; where those come within the bound (many, not all: rounded cells may break it too), the line holds the
	// bound's margin at every vertex and ends on the last cell's place. A cell straight on from the ravine's end is rounded
	// holding the heading, and there both attempts lay the same line.
	{
		const FWorld World = MakeRavineWorld(1);
		FVoxelHydrologyHeights Heights(World.Ground, World.Settings);
		const FVoxelHydrologyGrid& Grid = Heights.GetGrid();
		const double CellSize = Heights.GetCellSize();
		const double Voxel = World.Ground.VoxelSize;
		const double Spacing = 2.0 * Voxel;
		const double MaxTurn = FShape::GetMaxTurnForReach(Spacing, World.Settings.HalfWidthVoxels * Voxel + World.Settings.BankWidthVoxels * Voxel);
		const double Bound = FShape::BoundMargin * MaxTurn;
		const double ExitLead = WidestCornerCells * CellSize;
		const auto CellAt = [&Grid](const FVector& Place) { return Grid.CellAt(Place); };
		const auto Round = [&](TConstArrayView<FVector> Raw, const FVector2D& Heading, TArray<FVector>& Out)
		{
			if (Heading.IsNearlyZero())
			{
				return FShape::RoundCorners(Raw, Spacing, MaxTurn, CellSize, Out, RoundingTries).bWithinBound;
			}
			FShape::ResampleEvenly(Raw, Spacing, Out);
			const double Start = Out.Num() >= 2 ? FMath::Acos(FMath::Clamp(FVector2D::DotProduct((FVector2D(Out[1]) - FVector2D(Out[0])).GetSafeNormal(), Heading.GetSafeNormal()), -1.0, 1.0)) : 0.0;
			return Out.Num() >= 2 && FMath::Max(FShape::GetWorstTurn(Out), Start) <= Bound;
		};
		const auto Lay = [&](TConstArrayView<VoxelHydrologyRavines::FChainCell> Chain, bool bFallback, VoxelHydrologyRavines::FChainLine& Out)
		{
			VoxelHydrologyRavines::MakeChainLine(*World.Valleys, Chain, Spacing, MaxTurn, Voxel, ExitLead, true, bFallback, 0.0, TConstArrayView<FVector>(), CellAt, Round, Out);
		};
		const auto SameLine = [](const VoxelHydrologyRavines::FChainLine& A, const VoxelHydrologyRavines::FChainLine& B)
		{
			return A.Points == B.Points && A.Zones == B.Zones && A.NumRuns == B.NumRuns && A.NumUnlined == B.NumUnlined && A.Fault == B.Fault && A.bWithinBound == B.bWithinBound;
		};
		int32 Cases = 0, Kept = 0, OffBound = 0, OffEnd = 0, Lined = 0, Straight = 0, StraightDiffer = 0;
		FString FirstLeft;
		const double Reach = (World.Valleys->GetRavineReachCells() + 1) * World.Valleys->GetLattice().GetCellSize();
		const FIntPoint Low = World.Valleys->TileOf(World.Valleys->CellOf(FVector2D(-WindowHalf - Reach)));
		const FIntPoint High = World.Valleys->TileOf(World.Valleys->CellOf(FVector2D(WindowHalf + Reach)));
		for (int32 TY = Low.Y; TY <= High.Y; ++TY)
		{
			for (int32 TX = Low.X; TX <= High.X; ++TX)
			{
				for (const FVoxelRavine& Ravine : World.Valleys->GetRavineTile(FIntPoint(TX, TY))->Ravines)
				{
					VoxelHydrologyRavines::FRavineCells RavineCells;
					TArray<FVector> Line;
					if (!VoxelHydrologyRavines::MakeRavineCells(*World.Valleys, Ravine.Seed, CellSize, CellAt, RavineCells) || RavineCells.Cells.Num() < 8
						|| !World.Valleys->GetRavineLine(Ravine.Seed, 0.0, Spacing, Line) || Line.Num() < 3)
					{
						continue;
					}
					TArray<VoxelHydrologyRavines::FChainCell> Chain;
					for (int32 Index = RavineCells.Cells.Num() - 6; Index < RavineCells.Cells.Num(); ++Index)
					{
						VoxelHydrologyRavines::FChainCell& Cell = Chain.AddDefaulted_GetRef();
						Cell.Cell = RavineCells.Cells[Index];
						Cell.Place = Grid.PointOf(Heights.PlaceOf(Cell.Cell));
						Cell.bOnRavine = true;
						Cell.Seed = Ravine.Seed;
						Cell.Arc = RavineCells.Arcs[Index];
					}
					const FVector2D End(Line.Last());
					const FVector2D Heading = (End - FVector2D(Line[Line.Num() - 3])).GetSafeNormal();
					const auto WithTail = [&](const FVector2D& Towards)
					{
						TArray<VoxelHydrologyRavines::FChainCell> Out = Chain;
						VoxelHydrologyRavines::FChainCell& Tail = Out.AddDefaulted_GetRef();
						Tail.Cell = Grid.CellAt(FVector(Towards, 0.0));
						Tail.Place = Grid.PointOf(Heights.PlaceOf(Tail.Cell));
						return Out;
					};
					// Straight on: rounded holding the heading, the same line on both attempts
					{
						const TArray<VoxelHydrologyRavines::FChainCell> Ahead = WithTail(End + Heading * 1500.0);
						if (Ahead.Last().Cell != Chain.Last().Cell)
						{
							VoxelHydrologyRavines::FChainLine May, MayNot;
							Lay(Ahead, true, May);
							Lay(Ahead, false, MayNot);
							if (MayNot.Fault.IsEmpty() && MayNot.NumUnlined == 0)
							{
								++Straight;
								StraightDiffer += SameLine(May, MayNot) ? 0 : 1;
							}
						}
					}
					for (const double Side : { -1.0, 1.0 })
					{
						for (const double Degrees : { 40.0, 55.0, 75.0 })
						{
							for (const double Distance : { 600.0, 900.0 })
							{
								const FVector2D Off = Heading.GetRotated(Side * Degrees);
								const TArray<VoxelHydrologyRavines::FChainCell> Turned = WithTail(End + Off * Distance);
								if (Turned.Last().Cell == Chain.Last().Cell || RavineCells.Cells.Contains(Turned.Last().Cell))
								{
									continue;
								}
								VoxelHydrologyRavines::FChainLine MayNot;
								Lay(Turned, false, MayNot);
								if (!MayNot.Fault.Contains(TEXT("cannot be rounded")))
								{
									continue;
								}
								++Cases;
								VoxelHydrologyRavines::FChainLine May;
								Lay(Turned, true, May);
								const bool bKept = May.Fault.IsEmpty() && May.bWithinBound && May.Points.Num() >= 2;
								Kept += bKept ? 1 : 0;
								OffBound += bKept && FShape::GetWorstTurn(May.Points) > Bound + 1.0e-6 ? 1 : 0;
								OffEnd += bKept && FVector2D::Distance(FVector2D(May.Points.Last()), FVector2D(Turned.Last().Place)) > 1.0e-3 ? 1 : 0;
								Lined += May.NumUnlined != 1 || May.Runs.Num() != 1 || May.Runs[0].bLined ? 1 : 0;
								if (!bKept && FirstLeft.IsEmpty())
								{
									FirstLeft = FString::Printf(TEXT("leaving the ravine seeded at (%d, %d) %.0f degrees to the %s, %.0f uu on, the run as its rounded cells: %s"), Ravine.Seed.X, Ravine.Seed.Y, Degrees,
										Side < 0.0 ? TEXT("right") : TEXT("left"), Distance, *May.Fault);
								}
							}
						}
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("leaving a run: %d chains whose places after the run cannot be rounded holding its heading, %d with the run not laid as its rounded cells; %d of them laid within the bound (%d past the bound, %d not ending on the last place); %d chains straight on, %d laid differently by the two attempts"),
			Cases, Lined, Kept, OffBound, OffEnd, Straight, StraightDiffer));
		if (!FirstLeft.IsEmpty())
		{
			AddInfo(FirstLeft);
		}
		TestTrue(TEXT("leaving a run: 10 chains or more whose places after it cannot be rounded holding its heading (else the check is vacuous)"), Cases >= 10);
		TestEqual(TEXT("leaving a run: the attempt that may fall back lays the run of each such chain as its rounded cells"), Lined, 0);
		TestTrue(TEXT("leaving a run: 10 such chains or more then laid within the bound (else the check is vacuous)"), Kept >= 10);
		TestEqual(TEXT("leaving a run: ... each within the bound's margin at every vertex"), OffBound, 0);
		TestEqual(TEXT("leaving a run: ... each ending on the last cell's place"), OffEnd, 0);
		TestTrue(TEXT("leaving a run: 10 chains or more straight on from a ravine's end (else the check is vacuous)"), Straight >= 10);
		TestEqual(TEXT("leaving a run: a chain straight on is laid the same by both attempts"), StraightDiffer, 0);

		// A failure rolled back leaves nothing: a chain of two runs, a ravine's last six cells (run A, lined) and one cell
		// on another ravine's line nearly straight ahead (run B, a join whose descent finds no water: its stretch is
		// refused and laid as its rounded cell). A rounding that refuses the approach to B (the places after A, held to A's
		// heading), a piece then rolled back with B's stretch, must give the line the rounding that takes it gives: A
		// lined, B alone laid as its rounded cell, no fault. The leaving run named by the rolled-back failure is not kept.
		int32 RollbackCases = 0, RollbackDiffer = 0;
		FString FirstRollback;
		TArray<FIntPoint> All;
		for (int32 TY = Low.Y; TY <= High.Y; ++TY)
		{
			for (int32 TX = Low.X; TX <= High.X; ++TX)
			{
				for (const FVoxelRavine& Ravine : World.Valleys->GetRavineTile(FIntPoint(TX, TY))->Ravines)
				{
					All.Add(Ravine.Seed);
				}
			}
		}
		for (const FIntPoint& Seed : All)
		{
			VoxelHydrologyRavines::FRavineCells RavineCells;
			TArray<FVector> Line;
			if (!VoxelHydrologyRavines::MakeRavineCells(*World.Valleys, Seed, CellSize, CellAt, RavineCells) || RavineCells.Cells.Num() < 8
				|| !World.Valleys->GetRavineLine(Seed, 0.0, Spacing, Line) || Line.Num() < 3)
			{
				continue;
			}
			TArray<VoxelHydrologyRavines::FChainCell> Chain;
			for (int32 Index = RavineCells.Cells.Num() - 6; Index < RavineCells.Cells.Num(); ++Index)
			{
				VoxelHydrologyRavines::FChainCell& Cell = Chain.AddDefaulted_GetRef();
				Cell.Cell = RavineCells.Cells[Index];
				Cell.Place = Grid.PointOf(Heights.PlaceOf(Cell.Cell));
				Cell.bOnRavine = true;
				Cell.Seed = Seed;
				Cell.Arc = RavineCells.Arcs[Index];
			}
			const FVector2D End(Line.Last());
			const FVector2D Heading = (End - FVector2D(Line[Line.Num() - 3])).GetSafeNormal();
			// The nearest place on another ravine's line 1500 to 8000 uu on, within 12 degrees of the heading
			FIntPoint Other = FIntPoint::ZeroValue;
			bool bOther = false;
			double OtherArc = 0.0, OtherDistance = TNumericLimits<double>::Max();
			FVector2D OtherPlace = FVector2D::ZeroVector;
			for (const FIntPoint& Candidate : All)
			{
				TArray<FVector> CandidateLine;
				TArray<double> Arcs;
				if (Candidate == Seed || !World.Valleys->GetRavineLine(Candidate, 0.0, Spacing, CandidateLine, &Arcs))
				{
					continue;
				}
				for (int32 Vertex = 0; Vertex < CandidateLine.Num(); ++Vertex)
				{
					const FVector2D To = FVector2D(CandidateLine[Vertex]) - End;
					const double Distance = To.Size();
					if (Distance >= 1500.0 && Distance <= 8000.0 && Distance < OtherDistance
						&& FVector2D::DotProduct(To / Distance, Heading) >= FMath::Cos(FMath::DegreesToRadians(12.0)))
					{
						Other = Candidate;
						bOther = true;
						OtherArc = Arcs[Vertex];
						OtherDistance = Distance;
						OtherPlace = FVector2D(CandidateLine[Vertex]);
					}
				}
			}
			if (!bOther)
			{
				continue;
			}
			VoxelHydrologyRavines::FChainCell& Join = Chain.AddDefaulted_GetRef();
			Join.Cell = Grid.CellAt(FVector(OtherPlace, 0.0));
			Join.Place = FVector(OtherPlace, 0.0);
			Join.bOnRavine = true;
			Join.Seed = Other;
			Join.Arc = OtherArc;
			if (RavineCells.Cells.Contains(Join.Cell))
			{
				continue;
			}
			// Refuses only a held piece that does not end on B's place: the approach to B, rolled back with B's stretch
			const auto RefuseApproach = [&](TConstArrayView<FVector> Raw, const FVector2D& Heading2, TArray<FVector>& Out)
			{
				const bool bResult = Round(Raw, Heading2, Out);
				return bResult && (Heading2.IsNearlyZero() || FVector2D::Distance(FVector2D(Raw.Last()), OtherPlace) < 1.0);
			};
			const auto LayJoin = [&](bool bFallback, bool bRefuse, VoxelHydrologyRavines::FChainLine& Out)
			{
				if (bRefuse)
				{
					VoxelHydrologyRavines::MakeChainLine(*World.Valleys, Chain, Spacing, MaxTurn, Voxel, ExitLead, true, bFallback, 1.0e-3, TConstArrayView<FVector>(), CellAt, RefuseApproach, Out);
				}
				else
				{
					VoxelHydrologyRavines::MakeChainLine(*World.Valleys, Chain, Spacing, MaxTurn, Voxel, ExitLead, true, bFallback, 1.0e-3, TConstArrayView<FVector>(), CellAt, Round, Out);
				}
			};
			VoxelHydrologyRavines::FChainLine MayNot, Taken, Refused;
			LayJoin(false, false, MayNot);
			LayJoin(true, false, Taken);
			if (!MayNot.Fault.StartsWith(TEXT("cannot come onto")) || !Taken.Fault.IsEmpty() || Taken.Runs.Num() != 2 || !Taken.Runs[0].bLined || Taken.Runs[1].bLined)
			{
				continue;
			}
			++RollbackCases;
			LayJoin(true, true, Refused);
			if (!SameLine(Taken, Refused) || Refused.Runs.Num() != 2 || !Refused.Runs[0].bLined)
			{
				++RollbackDiffer;
				if (FirstRollback.IsEmpty())
				{
					FirstRollback = FString::Printf(TEXT("from the ravine seeded at (%d, %d) onto the one at (%d, %d): %d runs, %d unlined, the first %s; fault '%s'"), Seed.X, Seed.Y,
						Other.X, Other.Y, Refused.Runs.Num(), Refused.NumUnlined, Refused.Runs.Num() > 0 && Refused.Runs[0].bLined ? TEXT("lined") : TEXT("unlined"), *Refused.Fault);
				}
			}
		}
		AddInfo(FString::Printf(TEXT("a failure rolled back: %d chains of two runs, the second's stretch refused; %d laid otherwise when the approach to it cannot be rounded"), RollbackCases, RollbackDiffer));
		if (!FirstRollback.IsEmpty())
		{
			AddInfo(FirstRollback);
		}
		TestTrue(TEXT("a failure rolled back: 1 chain or more of two runs whose second's stretch is refused (else the check is vacuous)"), RollbackCases >= 1);
		TestEqual(TEXT("a failure rolled back: such a chain is laid the same whether the approach rolled back with the run could be rounded or not"), RollbackDiffer, 0);
	}

	for (const int32 Seed : { 1, 2, 3 })
	{
		const FWorld World = MakeRavineWorld(Seed);
		const double Voxel = World.Ground.VoxelSize;
		const double Spacing = 2.0 * Voxel;
		const double BankWidth = World.Settings.BankWidthVoxels * Voxel;
		const double MaxCut = World.Settings.MaxCutVoxels * Voxel;
		const double CellSize = FVoxelHydrologyHeights(World.Ground, World.Settings).GetCellSize();
		FCache Cache;
		FVoxelHydrologyRegion Region;
		FVoxelHydrology::BuildRegion(World.Settings, World.Ground, Window(), &Cache, Region);

		TArray<FVoxelWaterBody> Bodies;
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			Bodies.Add(Lake->Body);
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				Bodies.Add(Reach.Body);
			}
		}
		int32 SeedRuns = 0, SeedUnlined = 0, SeedWithRun = 0, SeedRetried = 0, SeedRefused = 0, TracesWithRavine = 0, SeedConflicts = 0;
		for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>>& Entry : Cache.Traces)
		{
			TracesWithRavine += Entry.Value->RavineOf.Num() > 0 ? 1 : 0;
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Refused)
		{
			if (!System->bValleyRiver && System->NumRavineRuns > 0)
			{
				++RefusedWithRun;
				++SeedRefused;
				++SeedWithRun;
				++RefusalsByCause.FindOrAdd(GetRefusalCause(System->Refused));
				if (!WasRefusedByVersion2(Seed, System->Mouth))
				{
					++NewlyRefused;
					Fault(FString::Printf(TEXT("seed %d: the system of mouth (%d, %d) is refused, which version 2 kept (G390)"), Seed, System->Mouth.X, System->Mouth.Y));
				}
				AddInfo(FString::Printf(TEXT("seed %d: the system of mouth (%d, %d) with %d run(s) on a ravine (%d unlined) is refused: %s"), Seed, System->Mouth.X, System->Mouth.Y,
					System->NumRavineRuns, System->NumRavineRunsUnlined, *System->Refused));
			}
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			Conflicts += System->NumConflicts;
			SeedConflicts += System->NumConflicts;
			if (!System->ConflictNote.IsEmpty())
			{
				AddInfo(FString::Printf(TEXT("seed %d: %s"), Seed, *System->ConflictNote));
			}
			if (System->bValleyRiver)
			{
				for (const FVoxelHydrologyReach& Reach : System->Reaches)
				{
					ValleyMarked += Reach.Body.Reach->IsSteepMarked() ? 1 : 0;
				}
				continue;
			}
			DeepestCut = FMath::Max(DeepestCut, System->DeepestCut);
			if (System->DeepestCut > MaxCut)
			{
				++TooDeep;
			}
			const bool bOnRavine = System->NumRavineRuns > 0;
			if (bOnRavine)
			{
				++SeedWithRun;
				SeedRuns += System->NumRavineRuns;
				SeedUnlined += System->NumRavineRunsUnlined;
				SeedRetried += System->NumAttempts > 1 ? 1 : 0;
				++TierSystems[static_cast<int32>(System->BankRules)];
				for (const FVoxelHydrologyReach& Reach : System->Reaches)
				{
					TierReaches[static_cast<int32>(Reach.BankRules)] += Reach.Zones.Num() > 0 ? 1 : 0;
				}
			}
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				const TArray<FVoxelWaterReachVertex>& Vertices = Reach.Body.Reach->GetVertices();
				TArray<FVoxelWaterBody> Others = Bodies.FilterByPredicate([&Reach](const FVoxelWaterBody& Body) { return Body.Id != Reach.Body.Id; });
				const FVoxelWaterLevels Water = FVoxelWaterLevels::Make(World.Ground.GetSea(), World.Ground.GetFrame(), FVoxelWaterLevels::WholeWorld(), MoveTemp(Others));

				// The surface stands at or under the ground wherever no other water covers the place
				for (const FVoxelWaterReachVertex& Vertex : Vertices)
				{
					const double GroundThere = World.Ground.HeightAt(Vertex.Position);
					if (FMath::IsNaN(FVoxelRiverCourse::GetBodyLevelAt(Water, Vertex.Position, GroundThere)) && Vertex.SurfaceLevel > GroundThere + 1.0e-3)
					{
						++InAir;
						Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) stands %.1f uu over the ground at (%.0f, %.0f)%s"), Seed, Reach.StartCell.X, Reach.StartCell.Y,
							Vertex.SurfaceLevel - GroundThere, Vertex.Position.X, Vertex.Position.Y, bOnRavine ? TEXT(" (a system on a ravine)") : TEXT("")));
					}
				}

				// It ends in water: the sea, a lake, another reach. The survey's rule (voxel.Water.Hydrology.Survey): the last
				// vertex of every reach, a join's too, lies in another body, unless it lies outside the window, where the body
				// it ends in may lie too.
				{
					const FVoxelWaterReachVertex& Last = Vertices.Last();
					if (Window().IsInside(FVector2D(Last.Position)) && FMath::IsNaN(FVoxelRiverCourse::GetBodyLevelAt(Water, Last.Position, World.Ground.HeightAt(Last.Position))))
					{
						// A system off the ravines that ends on land is the generator's as it was before them: counted apart
						++(bOnRavine ? OnLand : OnLandOff);
						Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) ends on land at (%.0f, %.0f)"), Seed, Reach.StartCell.X, Reach.StartCell.Y, Last.Position.X, Last.Position.Y));
					}
				}

				// The steep mark against the reach's own vertices. A run's stretch zones its vertices by their distance from its
				// ravine's line (Stretch), so a vertex of a run's range clearly on the wall (more than 2 uu past the floor, 2 uu
				// within the rim) makes a wall reach; a reach no vertex of which lies near a ravine's wall (FindRavineAt: none,
				// or more than 2 uu within a floor) has no wall vertex. A reach between the two is counted, not asserted.
				{
					bool bOnWall = false;
					for (const FVoxelHydrologyRavineRun& Run : Reach.RavineRuns)
					{
						FRavinePieces Pieces;
						if (Run.FirstVertex == INDEX_NONE || !GetRavinePieces(*World.Valleys, Run.Seed, Pieces))
						{
							continue;
						}
						for (int32 K = Run.FirstVertex; K <= FMath::Min(Run.LastVertex, Vertices.Num() - 1); ++K)
						{
							const double Off = DistanceToLine(Pieces.Line, Vertices[K].Position);
							bOnWall |= Off > Pieces.Floor + 2.0 && Off < Pieces.Outer - 2.0;
						}
					}
					bool bNearWall = false;
					for (const FVoxelWaterReachVertex& Vertex : Vertices)
					{
						FVoxelRavineAt At;
						bNearWall |= World.Valleys->FindRavineAt(Vertex.Position, At) && At.Offset > At.FloorHalfWidth - 2.0;
					}
					const bool bMarked = Reach.Body.Reach->IsSteepMarked();
					if (bOnWall)
					{
						++(bMarked ? WallMarked : WallUnmarked);
						if (!bMarked)
						{
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) has a vertex of a run on a ravine's wall and no steep mark"), Seed, Reach.StartCell.X, Reach.StartCell.Y));
						}
					}
					else if (!bNearWall)
					{
						++(bMarked ? OffMarked : OffUnmarked);
						if (bMarked)
						{
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) lies near no ravine's wall and has the steep mark"), Seed, Reach.StartCell.X, Reach.StartCell.Y));
						}
					}
					else
					{
						++(bMarked ? BetweenMarked : BetweenUnmarked);
					}
				}

				if (!bOnRavine)
				{
					continue;
				}

				// The footprint's edges on a wall (G390), on a reach made with a mended tier of rules: the survey's construction
				// (voxel.Water.Hydrology.Survey's edge points), by the chain's own zones (FVoxelHydrologyReach::Zones, what the
				// banks were read by). The water is level across the footprint; where the ground at an edge lies under it and
				// no other water stands there, the sheet stands proud. Asserted: a Wall vertex (either mended tier), a rim
				// vertex (an Open vertex next to a Wall one, the full Mended tier), the midpoint of a segment whose ends are
				// Wall or Floor (either mended tier), and the midpoint of a segment with one Open end and the other Wall or
				// Floor, the lip at the rim (the full Mended tier; counted, not asserted, under WallsOnly). Counted with a
				// ceiling: vertices on a wall by place (FindRavineAt) that the chain's zones do not call Wall, the known residue.
				if (Reach.Zones.Num() > 0 && Reach.BankRules != ERules::Version2)
				{
					const bool bFullMended = Reach.BankRules == ERules::Mended;
					const int32 First = Reach.Profile.First;
					const auto ChainZone = [&](int32 K) { return Reach.Zones.IsValidIndex(First + K) ? Reach.Zones[First + K] : EZone::Open; };
					const auto ZoneLetter = [](EZone Zone) { return Zone == EZone::Wall ? TEXT('W') : Zone == EZone::Floor ? TEXT('F') : TEXT('O'); };
					TArray<TCHAR> PlaceZone;
					PlaceZone.Init(TEXT('O'), Vertices.Num());
					for (int32 K = 0; K < Vertices.Num(); ++K)
					{
						FVoxelRavineAt At;
						if (World.Valleys->FindRavineAt(Vertices[K].Position, At))
						{
							PlaceZone[K] = At.Place == EVoxelRavinePlace::Wall ? TEXT('W') : TEXT('F');
						}
					}
					const auto IsRim = [&](int32 K)
					{
						return ChainZone(K) == EZone::Open && ((K > 0 && ChainZone(K - 1) == EZone::Wall) || (K + 1 < Vertices.Num() && ChainZone(K + 1) == EZone::Wall));
					};
					// The worst excess of both edges of a vertex or a midpoint inside the window, or a negative number where none is
					const auto ReadEdges = [&](const FVector& Position, const FVector& Along, double Surface, double HalfWidth, int32& OutPoints, double& OutEdgeGround, FVector& OutPlace, double& OutSide)
					{
						double Worst = -TNumericLimits<double>::Max();
						const FVector Right = FVector::CrossProduct(FVector::UpVector, FVector(Along.X, Along.Y, 0.0)).GetSafeNormal();
						if (Right.IsNearlyZero())
						{
							return Worst;
						}
						for (const double Side : { 1.0, -1.0 })
						{
							const FVector Place = Position + Right * (Side * HalfWidth);
							if (!Window().IsInside(FVector2D(Place)))
							{
								continue;
							}
							const double EdgeGround = World.Ground.HeightAt(Place);
							const double Other = FVoxelRiverCourse::GetBodyLevelAt(Water, Place, EdgeGround);
							const double Excess = FVoxelHydrology::EdgeOverGround(Surface, EdgeGround, FMath::IsNaN(Other) ? -1.0e30 : Other);
							++OutPoints;
							if (Excess > Worst)
							{
								Worst = Excess;
								OutEdgeGround = EdgeGround;
								OutPlace = Place;
								OutSide = Side;
							}
						}
						return Worst;
					};
					// One class of checked points: its points, those over the bound, the worst
					const auto Check = [&](FEdgeClass& Class, double Bound, const TCHAR* What, int32 K, const FVector& Position, const FVector& Along, double Surface, double HalfWidth)
					{
						double EdgeGround = 0.0, Side = 0.0;
						FVector Place = FVector::ZeroVector;
						const double Excess = ReadEdges(Position, Along, Surface, HalfWidth, Class.Points, EdgeGround, Place, Side);
						if (Excess == -TNumericLimits<double>::Max())
						{
							return;
						}
						if (&Class == &EdgeResidue && Excess > Class.Worst)
						{
							// The residue's worst, where it is: the vertices about it by the chain's zones and by place
							FString Around;
							for (int32 J = FMath::Max(K - 2, 0); J <= FMath::Min(K + 2, Vertices.Num() - 1); ++J)
							{
								Around += FString::Printf(TEXT(" %d:%c%c/%.0f/%.0f"), J, ZoneLetter(ChainZone(J)), PlaceZone[J], Vertices[J].HalfWidth, Vertices[J].SurfaceLevel);
							}
							ResidueWorstNote = FString::Printf(TEXT("seed %d: the residue's worst: the reach from cell (%d, %d) (%s) stands %.1f uu over the ground at its %s edge at vertex %d (%.0f, %.0f): surface %.1f, ground %.1f; about it (vertex:chain zone, zone by place/half width/surface)%s"),
								Seed, Reach.StartCell.X, Reach.StartCell.Y, bFullMended ? TEXT("mended") : TEXT("walls only"), Excess, Side > 0.0 ? TEXT("right") : TEXT("left"), K, Place.X, Place.Y, Surface, EdgeGround, *Around);
						}
						Class.Worst = FMath::Max(Class.Worst, Excess);
						if (Excess <= Bound)
						{
							return;
						}
						++Class.Over;
						// The first ten points over their bounds, with the zones (the chain's, then by place), the half widths and
						// the surfaces of the vertices about each
						if (++EdgeNotes > 10)
						{
							return;
						}
						FString Around;
						for (int32 J = FMath::Max(K - 2, 0); J <= FMath::Min(K + 3, Vertices.Num() - 1); ++J)
						{
							Around += FString::Printf(TEXT(" %d:%c%c/%.0f/%.0f"), J, ZoneLetter(ChainZone(J)), PlaceZone[J], Vertices[J].HalfWidth, Vertices[J].SurfaceLevel);
						}
						FirstEdge += FString::Printf(TEXT("%sseed %d: %s: the reach from cell (%d, %d) (%s) stands %.1f uu over the ground at its %s edge at %d (%.0f, %.0f): surface %.1f, ground %.1f; about it (vertex:chain zone, zone by place/half width/surface)%s"),
							FirstEdge.IsEmpty() ? TEXT("") : TEXT("\n"), Seed, What, Reach.StartCell.X, Reach.StartCell.Y, bFullMended ? TEXT("mended") : TEXT("walls only"), Excess,
							Side > 0.0 ? TEXT("right") : TEXT("left"), K, Place.X, Place.Y, Surface, EdgeGround, *Around);
					};
					bool bAny = false;
					for (int32 K = 0; K < Vertices.Num(); ++K)
					{
						const FVoxelWaterReachVertex& Vertex = Vertices[K];
						const FVector Along = Vertices[FMath::Min(K + 1, Vertices.Num() - 1)].Position - Vertices[FMath::Max(K - 1, 0)].Position;
						if (ChainZone(K) == EZone::Wall)
						{
							bAny = true;
							Check(EdgeWall, EdgeVertexBound, TEXT("a Wall vertex"), K, Vertex.Position, Along, Vertex.SurfaceLevel, Vertex.HalfWidth);
						}
						else if (bFullMended && IsRim(K))
						{
							bAny = true;
							Check(EdgeRim, EdgeVertexBound, TEXT("a rim vertex"), K, Vertex.Position, Along, Vertex.SurfaceLevel, Vertex.HalfWidth);
						}
						else if (PlaceZone[K] == TEXT('W'))
						{
							++EdgeResidueVertices;
							Check(EdgeResidue, TNumericLimits<double>::Max(), TEXT("a vertex on a wall by place"), K, Vertex.Position, Along, Vertex.SurfaceLevel, Vertex.HalfWidth);
						}
					}
					for (int32 K = 0; K + 1 < Vertices.Num(); ++K)
					{
						const EZone ZoneA = ChainZone(K), ZoneB = ChainZone(K + 1);
						const bool bARavine = ZoneA != EZone::Open, bBRavine = ZoneB != EZone::Open;
						if (!bARavine && !bBRavine)
						{
							continue;
						}
						const FVoxelWaterReachVertex& A = Vertices[K];
						const FVoxelWaterReachVertex& B = Vertices[K + 1];
						const FVector Mid = 0.5 * (A.Position + B.Position);
						const double Surface = 0.5 * (A.SurfaceLevel + B.SurfaceLevel), HalfWidth = 0.5 * (A.HalfWidth + B.HalfWidth);
						if (bARavine && bBRavine)
						{
							Check(EdgeMidRavine, EdgeMidBound, TEXT("the midpoint of a Wall or Floor segment after vertex"), K, Mid, B.Position - A.Position, Surface, HalfWidth);
						}
						else if (bFullMended)
						{
							Check(EdgeMidLip, EdgeLipBound, TEXT("the midpoint of the lip after vertex"), K, Mid, B.Position - A.Position, Surface, HalfWidth);
						}
						else
						{
							Check(EdgeMidLipWallsOnly, TNumericLimits<double>::Max(), TEXT("the midpoint of the lip (walls only) after vertex"), K, Mid, B.Position - A.Position, Surface, HalfWidth);
						}
					}
					EdgeReaches += bAny && bFullMended ? 1 : 0;
				}

				// The worst turn against the bound of a reach this wide
				const double HalfWidth = Voxel * FMath::Min(static_cast<double>(World.Settings.MaxHalfWidthVoxels),
					World.Settings.HalfWidthVoxels * (1.0 + World.Settings.HalfWidthGrowth * FMath::Log2(static_cast<double>(FMath::Max(Reach.Flow, 1)))));
				const double MaxTurn = FShape::GetMaxTurnForReach(Spacing, HalfWidth + BankWidth);
				TArray<FVector> Flat;
				for (const FVoxelWaterReachVertex& Vertex : Vertices)
				{
					Flat.Add(FVector(Vertex.Position.X, Vertex.Position.Y, 0.0));
				}
				WorstTurnShare = FMath::Max(WorstTurnShare, FShape::GetWorstTurn(Flat) / MaxTurn);

				// The centre line per lined run (FVoxelHydrologyRavineRun): the vertices the stretch lays on the line by
				// construction (from LineVertex, past the entry's ease, to LastVertex, before the exit's lead) lie within 1 uu
				// of its ravine's line, and the range is not empty for a run longer than its entry and exit bounds together.
				// The entry (the run's first vertex to the range's first) and the exit (the range's last to where the reach
				// leaves the rim, reaches the next run or ends) are no longer than the stretch's construction makes them; the
				// entry lies within the ravine's rim and its arc and ease on the floor. An arc that crosses the centre line
				// before its ease brings it back is the construction's. Runs laid as rounded cells and joins are counted and
				// exempt.
				TArray<double> Along;
				Along.Reserve(Vertices.Num());
				for (int32 K = 0; K < Vertices.Num(); ++K)
				{
					Along.Add(K > 0 ? Along.Last() + FVector2D::Distance(FVector2D(Vertices[K].Position), FVector2D(Vertices[K - 1].Position)) : 0.0);
				}
				// The arc at its largest radius (half a turn at most)
				const double ArcRadius = VoxelHydrologyRavines::GetStretchRadius(Spacing, MaxTurn) * VoxelHydrologyRavines::StretchRadiusLadder[0];
				// The exit's length within the rim, from the range's last vertex to the first vertex beyond the rim (or the next
				// run's first, or the reach's end), against the lead out of the run (two corner widths at the widest corners),
				// the rounding of its held heading, which spreads the corner at the lead's end by two windows of the last try's
				// distance, and a spacing
				const double ExitBound = 2.0 * WidestCornerCells * CellSize + 2.0 * WidestCornerCells * CellSize * FMath::Pow(RoundingGrowth, RoundingTries - 1) + Spacing;
				for (int32 RunIndex = 0; RunIndex < Reach.RavineRuns.Num(); ++RunIndex)
				{
					const FVoxelHydrologyRavineRun& Run = Reach.RavineRuns[RunIndex];
					if (!Run.bLined || Run.bJoin)
					{
						++(Run.bLined ? ExemptJoins : ExemptUnlined);
						continue;
					}
					++RunsChecked;
					FRavinePieces Pieces;
					const int32 First = Run.FirstVertex;
					const int32 Last = FMath::Min(Run.LastVertex, Vertices.Num() - 1);
					if (!GetRavinePieces(*World.Valleys, Run.Seed, Pieces) || First == INDEX_NONE || First > Last)
					{
						++EmptyRanges;
						Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) has a lined run on (%d, %d) with no vertex of its own"), Seed, Reach.StartCell.X, Reach.StartCell.Y, Run.Seed.X, Run.Seed.Y));
						continue;
					}
					const auto Off = [&](int32 K) { return DistanceToLine(Pieces.Line, Vertices[K].Position); };
					// The entry: from the stretch's first vertex down the wall (the march's cap: its distance from the line and
					// four outer half widths), the lead, the arc, the ease and its offset, a spacing for the line's vertex it
					// ends on and a spacing for the resampling
					const double EntryBound = Off(First) + 4.0 * Pieces.Outer + 2.0 * Spacing + UE_DOUBLE_PI * ArcRadius
						+ VoxelHydrologyRavines::GetEaseLength(Pieces.Floor, Spacing, MaxTurn) + Pieces.Floor + 2.0 * Spacing;
					EntryBoundSeen = FMath::Max(EntryBoundSeen, EntryBound);
					ExitBoundSeen = FMath::Max(ExitBoundSeen, ExitBound);
					const bool bHasRange = Run.LineVertex != INDEX_NONE && Run.LineVertex <= Last;
					if (!bHasRange)
					{
						if (Along[Last] - Along[First] > EntryBound + ExitBound)
						{
							++EmptyRanges;
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) has a lined run on (%d, %d) of %.0f uu with no vertex on its line by construction"), Seed,
								Reach.StartCell.X, Reach.StartCell.Y, Run.Seed.X, Run.Seed.Y, Along[Last] - Along[First]));
						}
						continue;
					}
					++RangesChecked;
					const int32 LineFirst = Run.LineVertex;
					for (int32 K = LineFirst; K <= Last; ++K)
					{
						const double Distance = Off(K);
						WorstOnRange = FMath::Max(WorstOnRange, Distance);
						if (Distance > 1.0)
						{
							++OffRange;
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) lies %.1f uu off the line of (%d, %d) at (%.0f, %.0f), on its range on the line"), Seed,
								Reach.StartCell.X, Reach.StartCell.Y, Distance, Run.Seed.X, Run.Seed.Y, Vertices[K].Position.X, Vertices[K].Position.Y));
						}
					}
					// The entry within the rim, its arc and its ease on the floor. The stretch starts from the last vertex off the
					// ravine, which may lie farther off than the rim (a heading of its own, a march over open ground): its
					// vertices before the first within the rim are that approach, counted apart; from that one on, none leaves
					const int32 ArcFirst = Run.ArcVertex != INDEX_NONE ? FMath::Min(Run.ArcVertex, LineFirst) : LineFirst;
					int32 InRim = First;
					while (InRim < ArcFirst && Off(InRim) > Pieces.Outer + 1.0)
					{
						++InRim;
						++Approach;
					}
					for (int32 K = InRim; K < LineFirst; ++K)
					{
						const double Distance = Off(K);
						const double Within = K >= ArcFirst ? Pieces.Floor : Pieces.Outer;
						WorstEntryOut = FMath::Max(WorstEntryOut, Distance - Within);
						if (Distance > Within + 1.0)
						{
							++(K >= ArcFirst ? OffFloor : OffRim);
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) lies %.1f uu off the line of (%d, %d) at (%.0f, %.0f) on its %s, past the %s's %.0f"), Seed,
								Reach.StartCell.X, Reach.StartCell.Y, Distance, Run.Seed.X, Run.Seed.Y, Vertices[K].Position.X, Vertices[K].Position.Y,
								K >= ArcFirst ? TEXT("arc or ease") : TEXT("way down the wall"), K >= ArcFirst ? TEXT("floor") : TEXT("rim"), Within));
						}
					}
					// Where the exit ends: off the rim, at the next run's first vertex, or at the reach's end
					int32 NextFirst = Vertices.Num() - 1;
					for (int32 After = RunIndex + 1; After < Reach.RavineRuns.Num(); ++After)
					{
						if (Reach.RavineRuns[After].FirstVertex != INDEX_NONE)
						{
							NextFirst = FMath::Min(NextFirst, Reach.RavineRuns[After].FirstVertex);
							break;
						}
					}
					int32 ExitEnd = FMath::Max(NextFirst, Last);
					for (int32 K = Last + 1; K < ExitEnd; ++K)
					{
						if (Off(K) > Pieces.Outer + 1.0)
						{
							ExitEnd = K;
							break;
						}
					}
					const double Entry = Along[LineFirst] - Along[First];
					const double Exit = Along[ExitEnd] - Along[Last];
					LongestEntry = FMath::Max(LongestEntry, Entry);
					LongestExit = FMath::Max(LongestExit, Exit);
					if (Entry > EntryBound)
					{
						++LongEntries;
						Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) comes onto the line of (%d, %d) %.0f uu into its stretch, over the bound's %.0f"), Seed,
							Reach.StartCell.X, Reach.StartCell.Y, Run.Seed.X, Run.Seed.Y, Entry, EntryBound));
					}
					if (Exit > ExitBound)
					{
						++LongExits;
						Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) leaves the line of (%d, %d) over %.0f uu, over the bound's %.0f"), Seed,
							Reach.StartCell.X, Reach.StartCell.Y, Run.Seed.X, Run.Seed.Y, Exit, ExitBound));
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("seed %d: %d springs, %d descents with a ravine, %d systems kept (%d refused), %d with a ravine run (%d refused): %d runs, %d unlined; %d made again for the bend bound; %d cells with two ways on"),
			Seed, Region.NumSprings, TracesWithRavine, Region.Systems.Num(), Region.Refused.Num(), SeedWithRun, SeedRefused, SeedRuns, SeedUnlined, SeedRetried, SeedConflicts));
		WithRun += SeedWithRun;
		TotalRuns += SeedRuns;
		TotalUnlined += SeedUnlined;
		Retried += SeedRetried;
	}
	AddInfo(FString::Printf(TEXT("over three seeds: %d systems with a ravine run, %d runs, %d unlined, %d made again; worst kept turn %.2f of its bound; deepest cut %.0f uu"),
		WithRun, TotalRuns, TotalUnlined, Retried, WorstTurnShare, DeepestCut));
	AddInfo(FString::Printf(TEXT("refused systems with a ravine run: %d (the ceiling %d, G388)"), RefusedWithRun, RefusalCeiling));
	for (const TPair<FString, int32>& Cause : RefusalsByCause)
	{
		AddInfo(FString::Printf(TEXT("  %d: %s"), Cause.Value, *Cause.Key));
	}
	AddInfo(FString::Printf(TEXT("the centre line: %d lined runs checked (%d unlined and %d joins exempt), %d with a range on the line; %d vertices of the ranges off the line (the farthest %.2f uu), %d runs without a range though long enough; entries: %d vertices of an approach over open ground before the rim, %d past the rim after it, %d of an arc or an ease past the floor (the farthest past its bound %.1f uu); the longest entry %.0f uu (bound up to %.0f), the longest exit %.0f uu (bound %.0f), %d and %d past their bounds"),
		RunsChecked, ExemptUnlined, ExemptJoins, RangesChecked, OffRange, WorstOnRange, EmptyRanges, Approach, OffRim, OffFloor, WorstEntryOut, LongestEntry, EntryBoundSeen, LongestExit, ExitBoundSeen, LongEntries, LongExits));
	AddInfo(FString::Printf(TEXT("reaches that end on land: %d in systems on a ravine, %d in systems off them"), OnLand, OnLandOff));
	AddInfo(FString::Printf(TEXT("cells with two ways on: %d in all (the region keeps a count per system, not which descents met there)"), Conflicts));
	AddInfo(FString::Printf(TEXT("the steep mark: %d reaches with a run's vertex on a wall marked, %d not; %d near no wall marked, %d not; between: %d marked, %d not; %d valley rivers' reaches marked"),
		WallMarked, WallUnmarked, OffMarked, OffUnmarked, BetweenMarked, BetweenUnmarked, ValleyMarked));
	const auto ClassText = [](const FEdgeClass& Class, double Bound) { return FString::Printf(TEXT("%d points, %d over %.1f uu (the worst %.1f)"), Class.Points, Class.Over, Bound, Class.Worst); };
	AddInfo(FString::Printf(TEXT("the footprint's edges on a wall (G390), by the chains' zones: %d fully mended reaches with a Wall or rim vertex; Wall vertices %s; rim vertices %s; Wall or Floor midpoints %s; the lips' midpoints %s; under walls only, the lips' midpoints (not asserted) %d points, the worst %.1f; the residue: %d vertices on a wall by place the chain does not call Wall, %d points, the worst %.1f (ceilings %d and %.1f)"),
		EdgeReaches, *ClassText(EdgeWall, EdgeVertexBound), *ClassText(EdgeRim, EdgeVertexBound), *ClassText(EdgeMidRavine, EdgeMidBound), *ClassText(EdgeMidLip, EdgeLipBound),
		EdgeMidLipWallsOnly.Points, EdgeMidLipWallsOnly.Worst, EdgeResidueVertices, EdgeResidue.Points, EdgeResidue.Worst, EdgeResidueCeiling, EdgeResidueWorstCeiling));
	if (!FirstEdge.IsEmpty())
	{
		AddInfo(FirstEdge);
	}
	if (!ResidueWorstNote.IsEmpty())
	{
		AddInfo(ResidueWorstNote);
	}
	AddInfo(FString::Printf(TEXT("G390's tiers: kept reaches on a ravine %d mended, %d walls only (the ceiling %d), %d version 2's (the ceiling %d); kept systems made whole from %d mended, %d walls only (the ceiling %d), %d version 2's (the ceiling %d); %d refused systems version 2 kept"),
		TierReaches[0], TierReaches[1], WallsOnlyReachCeiling, TierReaches[2], Version2ReachCeiling, TierSystems[0], TierSystems[1], WallsOnlySystemCeiling, TierSystems[2], Version2SystemCeiling, NewlyRefused));
	if (!FirstFault.IsEmpty())
	{
		AddInfo(FirstFault);
	}
	TestTrue(TEXT("10 fully mended reaches or more with a Wall or rim vertex (else the edges' check is vacuous)"), EdgeReaches >= 10);
	// The rim rule's only streamed coverage is in the two classes below: a floor on their points, so an over count of 0
	// cannot pass with nothing checked (1,655 and 1,658 points when the floors were set)
	TestTrue(TEXT("10 rim vertices or more checked (else the rim's check is vacuous)"), EdgeRim.Points >= 10);
	TestTrue(TEXT("10 midpoints of the lip at the rim or more checked (else the lip's check is vacuous)"), EdgeMidLip.Points >= 10);
	TestEqual(TEXT("no footprint edge at a Wall vertex of a mended tier stands more than 10 uu over the ground and other water there (G390)"), EdgeWall.Over, 0);
	TestEqual(TEXT("no footprint edge at a rim vertex of the mended tier stands more than 10 uu over the ground and other water there (G390)"), EdgeRim.Over, 0);
	TestEqual(TEXT("no footprint edge at the midpoint of a Wall or Floor segment stands more than 112.5 uu over the ground and other water there (G390)"), EdgeMidRavine.Over, 0);
	TestEqual(TEXT("no footprint edge at the midpoint of the lip at the rim stands more than 187.5 uu over the ground and other water there (G390)"), EdgeMidLip.Over, 0);
	TestTrue(*FString::Printf(TEXT("at most %d vertices on a wall by place that their chain does not call Wall (G390's residue)"), EdgeResidueCeiling), EdgeResidueVertices <= EdgeResidueCeiling);
	TestTrue(*FString::Printf(TEXT("the residue's worst edge stands at most %.1f uu over the ground (G390)"), EdgeResidueWorstCeiling), EdgeResidue.Worst <= EdgeResidueWorstCeiling);
	TestTrue(*FString::Printf(TEXT("at most %d kept reaches made with the walls-only banks (G390's tiers)"), WallsOnlyReachCeiling), TierReaches[1] <= WallsOnlyReachCeiling);
	TestTrue(*FString::Printf(TEXT("at most %d kept reaches made with version 2's banks (G390's tiers)"), Version2ReachCeiling), TierReaches[2] <= Version2ReachCeiling);
	TestTrue(*FString::Printf(TEXT("at most %d kept systems made whole from the walls-only banks (G390's tiers)"), WallsOnlySystemCeiling), TierSystems[1] <= WallsOnlySystemCeiling);
	TestTrue(*FString::Printf(TEXT("at most %d kept systems made whole from version 2's banks (G390's tiers)"), Version2SystemCeiling), TierSystems[2] <= Version2SystemCeiling);
	TestEqual(TEXT("every system refused with a ravine run is one version 2 refused: none version 2 kept is lost (G390)"), NewlyRefused, 0);
	TestTrue(TEXT("10 systems with a ravine run or more over the three seeds (else the test is vacuous)"), WithRun >= 10);
	TestTrue(TEXT("10 lined runs or more checked on the centre line (else the test is vacuous)"), RunsChecked >= 10);
	TestTrue(TEXT("10 ranges on the line or more checked (else the test is vacuous)"), RangesChecked >= 10);
	TestTrue(*FString::Printf(TEXT("at most %d systems with a ravine run are refused (G388: the stress fixture's residual)"), RefusalCeiling), RefusedWithRun <= RefusalCeiling);
	TestEqual(TEXT("every vertex of a lined run's range on the line lies within 1 uu of its ravine's line"), OffRange, 0);
	TestEqual(TEXT("a lined run longer than its entry and exit bounds has a range on the line"), EmptyRanges, 0);
	TestEqual(TEXT("an entry's way down the wall, from its first vertex within the rim, stays within it"), OffRim, 0);
	TestEqual(TEXT("an entry's arc and ease lie on the ravine's floor"), OffFloor, 0);
	TestEqual(TEXT("a lined run comes onto the line within the stretch's construction"), LongEntries, 0);
	TestEqual(TEXT("a lined run leaves the line within its lead and ease"), LongExits, 0);
	TestEqual(TEXT("no surface stands over the ground outside other water"), InAir, 0);
	TestEqual(TEXT("no reach of a system on a ravine ends on land"), OnLand, 0);
	TestEqual(TEXT("no cut is deeper than the cap"), TooDeep, 0);
	TestTrue(TEXT("10 reaches or more with a run's vertex on a wall, and 10 or more near no wall (else the steep mark's check is vacuous)"),
		WallMarked + WallUnmarked >= 10 && OffMarked + OffUnmarked >= 10);
	TestEqual(TEXT("a reach with a run's vertex on a ravine's wall has the steep mark"), WallUnmarked, 0);
	TestEqual(TEXT("a reach near no ravine's wall has no steep mark"), OffMarked, 0);
	TestEqual(TEXT("a valley river's reach has no steep mark"), ValleyMarked, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavineRegionsTest,
	"VoxelWorlds.Generation.Hydrology.Ravines.Regions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyRavineRegionsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineWorldTest;
	const FWorld World = MakeRavineWorld(1);
	FVoxelHydrologyRegion Whole;
	FVoxelHydrology::BuildRegion(World.Settings, World.Ground, Window(), nullptr, Whole);
	const TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>> WholeSystems = SystemsOf(Whole);
	const TMap<uint32, TSharedRef<const FVoxelHydrologyLake>> WholeLakes = LakesOf(Whole);
	int32 WithRun = 0, Conflicts = 0;
	for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : WholeSystems)
	{
		WithRun += Entry.Value->NumRavineRuns > 0 ? 1 : 0;
		Conflicts += Entry.Value->NumConflicts;
	}

	// Four quarters: every system and lake of the whole is in one of them, the same, and none more
	TMap<FIntVector, TSharedRef<const FVoxelHydrologySystem>> QuarterSystems;
	TMap<uint32, TSharedRef<const FVoxelHydrologyLake>> QuarterLakes;
	int32 QuartersDiffer = 0;
	FString FirstFault;
	for (int32 QY = 0; QY < 2; ++QY)
	{
		for (int32 QX = 0; QX < 2; ++QX)
		{
			const FVector2D Min(-WindowHalf + QX * WindowHalf, -WindowHalf + QY * WindowHalf);
			FVoxelHydrologyRegion Quarter;
			FVoxelHydrology::BuildRegion(World.Settings, World.Ground, FBox2D(Min, Min + FVector2D(WindowHalf)), nullptr, Quarter);
			for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : SystemsOf(Quarter))
			{
				const TSharedRef<const FVoxelHydrologySystem>* Seen = QuarterSystems.Find(Entry.Key);
				if (Seen && !SameSystem(**Seen, *Entry.Value))
				{
					++QuartersDiffer;
					FirstFault = FirstFault.IsEmpty() ? FString::Printf(TEXT("two quarters disagree on the system of mouth (%d, %d)"), Entry.Key.X, Entry.Key.Y) : FirstFault;
				}
				QuarterSystems.Add(Entry.Key, Entry.Value);
			}
			for (const TPair<uint32, TSharedRef<const FVoxelHydrologyLake>>& Entry : LakesOf(Quarter))
			{
				QuarterLakes.Add(Entry.Key, Entry.Value);
			}
		}
	}
	const int32 Differ = QuartersDiffer + CompareRegions(WholeSystems, WholeLakes, QuarterSystems, QuarterLakes, FirstFault);

	// Traced in reverse order into a cache, then built from it
	FCache Cache;
	{
		FVoxelHydrologyHeights Heights(World.Ground, World.Settings);
		TArray<FIntPoint> Squares;
		FVoxelHydrology::GetSquaresFor(World.Settings, World.Ground, FVoxelConditioningRegion::OfBox(Window()), Squares);
		for (int32 Index = Squares.Num() - 1; Index >= 0; --Index)
		{
			Cache.StoreTrace(FVoxelHydrology::TraceSpring(World.Settings, Heights, Squares[Index], &Cache));
		}
	}
	FVoxelHydrologyRegion Reversed;
	FVoxelHydrology::BuildRegion(World.Settings, World.Ground, Window(), &Cache, Reversed);
	FString ReverseFault;
	const int32 ReverseDiffer = CompareRegions(WholeSystems, WholeLakes, SystemsOf(Reversed), LakesOf(Reversed), ReverseFault);

	AddInfo(FString::Printf(TEXT("the whole window: %d systems (%d with a ravine run), %d lakes, %d cells with two ways on; the quarters %d systems, %d lakes"), WholeSystems.Num(), WithRun,
		WholeLakes.Num(), Conflicts, QuarterSystems.Num(), QuarterLakes.Num()));
	if (!FirstFault.IsEmpty())
	{
		AddInfo(FirstFault);
	}
	if (!ReverseFault.IsEmpty())
	{
		AddInfo(TEXT("reversed: ") + ReverseFault);
	}
	TestTrue(TEXT("systems with a ravine run in the window"), WithRun > 0);
	TestEqual(TEXT("the four quarters give the whole's systems, reaches and lakes"), Differ, 0);
	TestEqual(TEXT("traced in reverse order, the same systems, reaches and lakes"), ReverseDiffer, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyRavineOffTest,
	"VoxelWorlds.Generation.Hydrology.Ravines.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyRavineOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyRavineWorldTest;

	// Ravines off: no descent carries a ravine record, and the systems are those of a second network built the same way
	const FWorld Off = MakeRavineWorld(1, false);
	const FWorld Again = MakeRavineWorld(1, false);
	TestFalse(TEXT("ravines off: the network has none"), Off.Valleys->HasRavines());
	{
		FVoxelHydrologyHeights Heights(Off.Ground, Off.Settings);
		int32 WithRecord = 0, NumTraces = 0;
		for (const FIntPoint& Square : GetWindowSprings(Off))
		{
			const TSharedRef<const FVoxelHydrologyTrace> Trace = FVoxelHydrology::TraceSpring(Off.Settings, Heights, Square, nullptr);
			++NumTraces;
			WithRecord += (Trace->RavineOf.Num() > 0 || Trace->RavineArc.Num() > 0 || Trace->Ravines.Num() > 0) ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("ravines off: %d descents"), NumTraces));
		TestEqual(TEXT("ravines off: no descent carries a ravine record"), WithRecord, 0);
	}
	FVoxelHydrologyRegion A, B;
	FVoxelHydrology::BuildRegion(Off.Settings, Off.Ground, Window(), nullptr, A);
	FVoxelHydrology::BuildRegion(Again.Settings, Again.Ground, Window(), nullptr, B);
	FString FirstFault;
	const int32 Differ = CompareRegions(SystemsOf(A), LakesOf(A), SystemsOf(B), LakesOf(B), FirstFault);
	int32 WithRun = 0, Conflicts = 0;
	for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : SystemsOf(A))
	{
		WithRun += (Entry.Value->NumRavineRuns > 0 || Entry.Value->NumRavineRunsUnlined > 0) ? 1 : 0;
		Conflicts += Entry.Value->NumConflicts;
	}
	AddInfo(FString::Printf(TEXT("ravines off: %d systems, %d refused, %d lakes, %d cells with two ways on"), A.Systems.Num(), A.Refused.Num(), A.Lakes.Num(), Conflicts));
	if (!FirstFault.IsEmpty())
	{
		AddInfo(FirstFault);
	}
	TestTrue(TEXT("ravines off: systems in the window"), A.Systems.Num() > 0);
	TestEqual(TEXT("ravines off: the same systems, reaches and lakes from a second network"), Differ, 0);
	TestEqual(TEXT("ravines off: no system has a ravine run"), WithRun, 0);

	// Ravines on, a block world: no descent carries a ravine record (the smooth world's do)
	FWorld Blocks = MakeRavineWorld(1);
	int32 SmoothWith = 0, BlocksWith = 0;
	{
		FVoxelHydrologyHeights Heights(Blocks.Ground, Blocks.Settings);
		for (const FIntPoint& Square : GetWindowSprings(Blocks))
		{
			SmoothWith += FVoxelHydrology::TraceSpring(Blocks.Settings, Heights, Square, nullptr)->RavineOf.Num() > 0 ? 1 : 0;
		}
	}
	Blocks.Ground.bBlocks = true;
	{
		FVoxelHydrologyHeights Heights(Blocks.Ground, Blocks.Settings);
		for (const FIntPoint& Square : GetWindowSprings(Blocks))
		{
			const TSharedRef<const FVoxelHydrologyTrace> Trace = FVoxelHydrology::TraceSpring(Blocks.Settings, Heights, Square, nullptr);
			BlocksWith += (Trace->RavineOf.Num() > 0 || Trace->Ravines.Num() > 0) ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("ravines on: %d descents with a ravine on the smooth world, %d on the block world"), SmoothWith, BlocksWith));
	TestTrue(TEXT("the smooth world's descents carry ravine records (else the block world's check is vacuous)"), SmoothWith > 0);
	TestEqual(TEXT("a block world's descents carry no ravine record"), BlocksWith, 0);
	return true;
}


#endif // WITH_DEV_AUTOMATION_TESTS
