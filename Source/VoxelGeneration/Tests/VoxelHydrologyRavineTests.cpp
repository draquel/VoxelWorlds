// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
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
//   45 degrees with it. Where a stretch is made, no vertex turns more than the bend bound (the junction with the line
//   before it too, on the descent's own heading, whose wall part then runs on that heading), consecutive vertices lie
//   at most one and a half spacings apart, the zones run Wall then Floor, every vertex more than 2500 uu of arc past
//   the entry lies on the centre line, and the last vertex is the line's last; no vertex is off the ravine, and the
//   heights stand at the floor's on the floor and between the floor's and the rim's on the wall, never rising. The
//   mouth, and the entry against the line on its own heading, are refused (the turn is made on the floor only), with
//   nothing out. The same bounds hold on a curved line (a circular arc of radius 3000) for a side entry from the
//   outside of the curve and from the inside. A heading exactly against the line, and no spacing or no turn allowed,
//   are refused with nothing out. A reach that begins on the ravine is the line itself, every vertex on the floor.
//
// On made hills with the valley network carved and ravines at set B's values (density 0.5), over a 12 by 12 km window:
// - Generation.Hydrology.Ravines.Descent: every descent that comes onto a ravine follows its line: the ravine records
//   are as long as the cells, no ravine is followed twice, the arcs never fall within a run, a run ends at the cell
//   holding the ravine's last vertex (unless the descent ended in it, in the sea, a valley river or too long, or that cell
//   starts a run on another ravine), and every
//   cell of a run lies within a cell's diagonal of the ravine's line.
// - Generation.Hydrology.Ravines.Reaches: for three seeds, no system with a reach on a ravine is refused; past the
//   first 2500 uu of each stretch on a ravine (short of its end) a reach's vertices lie on the centre line; no reach's
//   surface stands over the ground outside other water; no reach ends on land; no cut is deeper than the cap.
// - Generation.Hydrology.Ravines.Regions: the window as one region, as four quarters and traced in reverse order gives
//   the same systems, reaches and lakes.
// - Generation.Hydrology.Ravines.Off: with ravines off no descent carries a ravine record and the systems are those of
//   a second network built the same way, with no ravine run; with ravines on, a block world's descents carry none.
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
			int32 WallAfterFloor = 0, NumWall = 0, NumOpen = 0, FloorOff = 0, WallOff = 0, Rises = 0;
			for (int32 Index = 0; Index < Zones.Num(); ++Index)
			{
				NumWall += Zones[Index] == EZone::Wall ? 1 : 0;
				NumOpen += Zones[Index] == EZone::Open ? 1 : 0;
				WallAfterFloor += Index > 0 && Zones[Index] == EZone::Wall && Zones[Index - 1] == EZone::Floor ? 1 : 0;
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
			Test.TestEqual(*FString::Printf(TEXT("%s: no vertex of the stretch is off the ravine"), *Name), NumOpen, 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: the zones run Wall then Floor, no Wall after a Floor"), *Name), WallAfterFloor, 0);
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

	/** The made hills of the valley tests: ground falling 1 % toward the sea on both sides of X = 0 */
	double Hills(double X, double Y)
	{
		return 6000.0 - 0.01 * FMath::Abs(X) + 3000.0 * FMath::Sin(X / 80000.0) * FMath::Cos(Y / 65000.0) + 1500.0 * FMath::Sin((X - Y) / 31000.0);
	}

	/** The window the tests walk: 12 by 12 km about the origin */
	constexpr double WindowHalf = 600000.0;
	FBox2D Window() { return FBox2D(FVector2D(-WindowHalf), FVector2D(WindowHalf)); }

	/** How far into a stretch on a ravine its reach may lie off the centre line (the wall, the lead, the arc, the ease) */
	constexpr double StretchLength = 2500.0;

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
	int32 WithRun = 0, RefusedWithRun = 0, InAir = 0, OnLand = 0, OnLandOff = 0, TooDeep = 0, OffLine = 0, Checked = 0;
	int32 TotalRuns = 0, TotalUnlined = 0, Retried = 0, SkippedUnlined = 0;
	double WorstTurnShare = 0.0, DeepestCut = 0.0, WorstOff = 0.0, FarthestInto = 0.0;
	FString FirstFault;
	const auto Fault = [&FirstFault](const FString& Text) { if (FirstFault.IsEmpty()) { FirstFault = Text; } };
	for (const int32 Seed : { 1, 2, 3 })
	{
		const FWorld World = MakeRavineWorld(Seed);
		const double Voxel = World.Ground.VoxelSize;
		const double Spacing = 2.0 * Voxel;
		const double BankWidth = World.Settings.BankWidthVoxels * Voxel;
		const double MaxCut = World.Settings.MaxCutVoxels * Voxel;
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
		int32 SeedRuns = 0, SeedUnlined = 0, SeedWithRun = 0, SeedRetried = 0, SeedRefused = 0, TracesWithRavine = 0;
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
				AddError(FString::Printf(TEXT("seed %d: the system of mouth (%d, %d) with %d run(s) on a ravine (%d unlined) is refused: %s"), Seed, System->Mouth.X, System->Mouth.Y,
					System->NumRavineRuns, System->NumRavineRunsUnlined, *System->Refused));
			}
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			if (System->bValleyRiver)
			{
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
			}
			// The seeds the system's descents followed: a stretch on one of them is a lined run when the system has no unlined one
			TSet<FIntPoint> Followed;
			for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>>& Entry : Cache.Traces)
			{
				if (Entry.Value->bKept && Entry.Value->Mouth == System->Mouth)
				{
					Followed.Append(Entry.Value->Ravines);
				}
			}
			// Their centre lines: where two followed ravines overlap (one running into another) the read answers the lower,
			// so a vertex is on the centre line when it lies on any followed one's
			TArray<TArray<FVector>> FollowedLines;
			for (const FIntPoint& FollowedSeed : Followed)
			{
				// The ravine's own pieces, where FindRavineAt measures (a line sampled from them cuts their joints by a few uu)
				const TSharedRef<const FVoxelRavineTile> Tile = World.Valleys->GetRavineTile(World.Valleys->TileOf(FollowedSeed));
				if (const FVoxelRavine* Ravine = Tile->Ravines.FindByPredicate([&FollowedSeed](const FVoxelRavine& R) { return R.Seed == FollowedSeed; }))
				{
					TArray<FVector> Line;
					for (int32 Piece = 0; Piece < Ravine->NumSegments; ++Piece)
					{
						const FVoxelValleySegment& Segment = Tile->Segments[Ravine->FirstSegment + Piece];
						Line.Add(FVector(Segment.A.X, Segment.A.Y, 0.0));
						Line.Add(FVector(Segment.B.X, Segment.B.Y, 0.0));
					}
					FollowedLines.Add(MoveTemp(Line));
				}
			}
			const bool bCheckLine = bOnRavine && System->NumRavineRunsUnlined == 0;
			SkippedUnlined += bOnRavine && !bCheckLine ? 1 : 0;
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

				if (!bOnRavine)
				{
					continue;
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

				// Past the first 2500 uu of a stretch on a followed ravine, short of its end, the vertex is on the centre line
				if (!bCheckLine)
				{
					continue;
				}
				double Along = 0.0, StretchStart = 0.0;
				FIntPoint On(MAX_int32);
				for (int32 K = 0; K < Vertices.Num(); ++K)
				{
					Along += K > 0 ? FVector2D::Distance(FVector2D(Vertices[K].Position), FVector2D(Vertices[K - 1].Position)) : 0.0;
					FVoxelRavineAt At;
					if (!World.Valleys->FindRavineAt(Vertices[K].Position, At) || !Followed.Contains(At.Seed) || At.Arc >= At.Length - 1.0)
					{
						On = FIntPoint(MAX_int32, MAX_int32);
						continue;
					}
					if (At.Seed != On)
					{
						On = At.Seed;
						StretchStart = Along;
					}
					if (Along - StretchStart > StretchLength)
					{
						for (const TArray<FVector>& Line : FollowedLines)
						{
							At.Offset = FMath::Min(At.Offset, DistanceToLine(Line, Vertices[K].Position));
						}
						++Checked;
						WorstOff = FMath::Max(WorstOff, At.Offset);
						if (At.Offset > 1.0)
						{
							++OffLine;
							FarthestInto = FMath::Max(FarthestInto, Along - StretchStart);
							Fault(FString::Printf(TEXT("seed %d: the reach from cell (%d, %d) lies %.1f uu off the centre line of (%d, %d) at (%.0f, %.0f), %.0f uu into the stretch"), Seed,
								Reach.StartCell.X, Reach.StartCell.Y, At.Offset, At.Seed.X, At.Seed.Y, Vertices[K].Position.X, Vertices[K].Position.Y, Along - StretchStart));
						}
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("seed %d: %d springs, %d descents with a ravine, %d systems kept (%d refused), %d with a ravine run (%d refused): %d runs, %d unlined; %d made again for the bend bound"),
			Seed, Region.NumSprings, TracesWithRavine, Region.Systems.Num(), Region.Refused.Num(), SeedWithRun, SeedRefused, SeedRuns, SeedUnlined, SeedRetried));
		WithRun += SeedWithRun;
		TotalRuns += SeedRuns;
		TotalUnlined += SeedUnlined;
		Retried += SeedRetried;
	}
	AddInfo(FString::Printf(TEXT("over three seeds: %d systems with a ravine run, %d runs, %d unlined, %d made again; worst kept turn %.2f of its bound; deepest cut %.0f uu; %d vertices checked on the line (%d systems with an unlined run skipped), the farthest %.3f uu off"),
		WithRun, TotalRuns, TotalUnlined, Retried, WorstTurnShare, DeepestCut, Checked, SkippedUnlined, WorstOff));
	AddInfo(FString::Printf(TEXT("vertices off the centre line past a stretch's first %.0f uu: %d, the farthest %.0f uu into its stretch; reaches that end on land: %d in systems on a ravine, %d in systems off them"),
		StretchLength, OffLine, FarthestInto, OnLand, OnLandOff));
	if (!FirstFault.IsEmpty())
	{
		AddInfo(FirstFault);
	}
	TestTrue(TEXT("10 systems with a ravine run or more over the three seeds (else the test is vacuous)"), WithRun >= 10);
	TestEqual(TEXT("no system with a ravine run is refused"), RefusedWithRun, 0);
	TestEqual(TEXT("past a stretch's first 2500 uu a reach on a ravine lies on its centre line"), OffLine, 0);
	TestEqual(TEXT("no surface stands over the ground outside other water"), InAir, 0);
	TestEqual(TEXT("no reach of a system on a ravine ends on land"), OnLand, 0);
	TestEqual(TEXT("no cut is deeper than the cap"), TooDeep, 0);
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
	int32 WithRun = 0;
	for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : WholeSystems)
	{
		WithRun += Entry.Value->NumRavineRuns > 0 ? 1 : 0;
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

	AddInfo(FString::Printf(TEXT("the whole window: %d systems (%d with a ravine run), %d lakes; the quarters %d systems, %d lakes"), WholeSystems.Num(), WithRun, WholeLakes.Num(),
		QuarterSystems.Num(), QuarterLakes.Num()));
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
	int32 WithRun = 0;
	for (const TPair<FIntVector, TSharedRef<const FVoxelHydrologySystem>>& Entry : SystemsOf(A))
	{
		WithRun += (Entry.Value->NumRavineRuns > 0 || Entry.Value->NumRavineRunsUnlined > 0) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("ravines off: %d systems, %d refused, %d lakes"), A.Systems.Num(), A.Refused.Num(), A.Lakes.Num()));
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
	TestEqual(TEXT("a block world's descents carry no ravine record"), BlocksWith, 0);
	return true;
}


#endif // WITH_DEV_AUTOMATION_TESTS
