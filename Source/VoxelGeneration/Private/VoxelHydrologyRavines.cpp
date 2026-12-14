// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelHydrologyRavines.h"
#include "VoxelValleyNetwork.h"
#include "Algo/BinarySearch.h"

namespace VoxelHydrologyRavinesPrivate
{
	using FShape = FVoxelConditioningLineShape;
	using EZone = FShape::ERiverProfileZone;

	/** A ravine's centre line measured in X and Y: its vertices flat, each one's arc along the line and its height. */
	struct FFlatLine
	{
		TArray<FVector2D> Points;
		TArray<double> Arcs;
		TArray<double> Heights;
		double Length = 0.0;

		explicit FFlatLine(TConstArrayView<FVector> Line)
		{
			Points.Reserve(Line.Num());
			Arcs.Reserve(Line.Num());
			Heights.Reserve(Line.Num());
			for (const FVector& Point : Line)
			{
				const FVector2D Flat(Point.X, Point.Y);
				Length += Points.Num() > 0 ? FVector2D::Distance(Points.Last(), Flat) : 0.0;
				Points.Add(Flat);
				Arcs.Add(Length);
				Heights.Add(Point.Z);
			}
		}

		/** The segment an arc lies on: the first vertex at or before it, clamped to the line's segments */
		int32 SegmentAt(double Arc) const
		{
			const int32 Upper = Algo::UpperBound(Arcs, Arc);
			return FMath::Clamp(Upper - 1, 0, Points.Num() - 2);
		}

		/** The share of the way along a segment an arc lies */
		double ShareOn(int32 Segment, double Arc) const
		{
			const double SegmentLength = Arcs[Segment + 1] - Arcs[Segment];
			return SegmentLength > UE_DOUBLE_SMALL_NUMBER ? FMath::Clamp((Arc - Arcs[Segment]) / SegmentLength, 0.0, 1.0) : 0.0;
		}

		/** The place at an arc (clamped to the line) */
		FVector2D At(double Arc) const
		{
			const int32 Segment = SegmentAt(Arc);
			return FMath::Lerp(Points[Segment], Points[Segment + 1], ShareOn(Segment, Arc));
		}

		/** The floor's height at an arc */
		double HeightAt(double Arc) const
		{
			const int32 Segment = SegmentAt(Arc);
			return FMath::Lerp(Heights[Segment], Heights[Segment + 1], ShareOn(Segment, Arc));
		}

		/** The line's direction at an arc (its segment's) */
		FVector2D TangentAt(double Arc) const
		{
			const int32 Segment = SegmentAt(Arc);
			return (Points[Segment + 1] - Points[Segment]).GetSafeNormal();
		}

		/** The nearest place on the line to a point: its arc and the point's distance from it */
		void Project(const FVector2D& Point, double& OutArc, double& OutDistance) const
		{
			double Best = TNumericLimits<double>::Max();
			OutArc = 0.0;
			for (int32 Segment = 0; Segment + 1 < Points.Num(); ++Segment)
			{
				const FVector2D Way = Points[Segment + 1] - Points[Segment];
				const double LengthSquared = Way.SizeSquared();
				const double Share = LengthSquared > UE_DOUBLE_SMALL_NUMBER ? FMath::Clamp(FVector2D::DotProduct(Point - Points[Segment], Way) / LengthSquared, 0.0, 1.0) : 0.0;
				const double DistanceSquared = FVector2D::DistSquared(Point, Points[Segment] + Way * Share);
				if (DistanceSquared < Best)
				{
					Best = DistanceSquared;
					OutArc = Arcs[Segment] + Share * FMath::Sqrt(LengthSquared);
				}
			}
			OutDistance = FMath::Sqrt(Best);
		}

		/** A point's distance from the line */
		double DistanceTo(const FVector2D& Point) const
		{
			double Arc = 0.0, Distance = 0.0;
			Project(Point, Arc, Distance);
			return Distance;
		}
	};

	/**
	 * The circular arc from a heading onto another, from a start: sampled a quarter spacing apart, the start left out.
	 * Nothing when the two headings agree.
	 * @return False when the headings are so nearly opposite that no side to turn to can be chosen (nothing added)
	 */
	bool AddArc(const FVector2D& Start, const FVector2D& In, const FVector2D& Onto, double Radius, double Spacing, TArray<FVector2D>& Out)
	{
		constexpr double Least = 1.0e-3;
		const double Cos = FMath::Clamp(FVector2D::DotProduct(In, Onto), -1.0, 1.0);
		const double Turn = FMath::Acos(Cos);
		if (Turn > UE_DOUBLE_PI - Least)
		{
			return false;
		}
		const FVector2D Side = (Onto - In * Cos).GetSafeNormal();
		if (Turn < Least || Side.IsNearlyZero())
		{
			return true;
		}
		const int32 Steps = FMath::Max(4, FMath::CeilToInt32(Turn * Radius / (0.25 * Spacing)));
		for (int32 Step = 1; Step <= Steps; ++Step)
		{
			const double Theta = Turn * Step / Steps;
			Out.Add(Start + Radius * (FMath::Sin(Theta) * In + (1.0 - FMath::Cos(Theta)) * Side));
		}
		return true;
	}
}

namespace VoxelHydrologyRavinesPrivate
{
	/**
	 * A line that joins a reach on a ravine's floor from over its wall: straight on a heading from the last place off the
	 * ravine, down the wall and on over the floor to where it first comes within a distance of the joined water: the
	 * centre line (to its nearest approach on the floor when it never does), or, given, the joined reach's own line; or,
	 * aimed, straight to the joined line's first vertex, the join itself, where a chain that joins off a ravine ends. A
	 * vertex a spacing apart (the first place left out). No vertex turns: the water it brings meets the joined reach's,
	 * whatever their headings.
	 * @param From Where the line starts (the last place off the ravine)
	 * @param In The unit heading (unused when aimed)
	 * @param Centre The ravine's centre line, which sets each vertex's zone: Open beyond the outer half width, Wall between
	 *        it and the floor's half width, Floor within
	 * @param Joined The joined reach's line from its first vertex, or empty for the centre line
	 * @param Floor The floor's half width
	 * @param Within How near the joined water the line ends (the joined reach's half width)
	 * @param Spacing The vertex spacing
	 * @param bAim Whether to go straight to the joined line's first vertex
	 * @param OutPoints Receives the vertices after From
	 * @param OutZones Receives each vertex's zone
	 * @return False when the heading never comes within the distance of the joined reach's line, or, on the centre line,
	 *         never reaches the floor within four outer half widths past the line's distance
	 */
	static bool MakeJoinDescent(const FVector2D& From, FVector2D In, const FFlatLine& Centre, const FFlatLine& Joined, double Floor, double Outer, double Within,
		double Spacing, bool bAim, TArray<FVector>& OutPoints, TArray<EZone>& OutZones)
	{
		OutPoints.Reset();
		OutZones.Reset();
		const bool bOnJoined = Joined.Points.Num() >= 2;
		if (Centre.Points.Num() < 2 || Spacing <= UE_DOUBLE_SMALL_NUMBER || (bAim && !bOnJoined))
		{
			return false;
		}
		double EndT = -1.0;
		if (bAim)
		{
			EndT = FVector2D::Distance(From, Joined.Points[0]);
			In = (Joined.Points[0] - From).GetSafeNormal();
		}
		else if (!In.IsNearlyZero())
		{
			const FFlatLine& Target = bOnJoined ? Joined : Centre;
			constexpr double March = 10.0;
			const double Farthest = Target.DistanceTo(From) + 4.0 * Outer;
			double NearestT = 0.0, Nearest = TNumericLimits<double>::Max();
			for (double T = March; T <= Farthest; T += March)
			{
				const double Distance = Target.DistanceTo(From + In * T);
				if (Distance <= Within)
				{
					EndT = T;
					break;
				}
				if (Distance < Nearest)
				{
					Nearest = Distance;
					NearestT = T;
				}
			}
			if (EndT < 0.0 && !bOnJoined && Nearest <= Floor)
			{
				EndT = NearestT;
			}
		}
		if (EndT <= 0.0 || In.IsNearlyZero())
		{
			return false;
		}
		const TArray<FVector> Flat = { FVector(From, 0.0), FVector(From + In * EndT, 0.0) };
		TArray<FVector> Sampled;
		FShape::ResampleEvenly(Flat, Spacing, Sampled);
		for (int32 Index = 1; Index < Sampled.Num(); ++Index)
		{
			OutPoints.Add(Sampled[Index]);
			const double Distance = Centre.DistanceTo(FVector2D(Sampled[Index]));
			OutZones.Add(Distance > Outer ? EZone::Open : (Distance > Floor ? EZone::Wall : EZone::Floor));
		}
		return OutPoints.Num() > 0;
	}
}

double VoxelHydrologyRavines::GetStretchRadius(double Spacing, double MaxTurn)
{
	return FVoxelConditioningLineShape::GetCornerRadius(Spacing, MaxTurn) / 0.95;
}

double VoxelHydrologyRavines::GetEaseLength(double Offset, double Spacing, double MaxTurn)
{
	return FMath::Max(2.0 * Spacing, FMath::Sqrt(6.0 * Offset * Spacing / (0.45 * FMath::Max(MaxTurn, UE_DOUBLE_SMALL_NUMBER))));
}

bool VoxelHydrologyRavines::MakeStretch(TConstArrayView<FVector> Before, TConstArrayView<FVector> Line, float FloorHalfWidth, float OuterHalfWidth,
	double Spacing, double MaxTurn, bool bOwnHeading, TArray<FVector>& OutPoints, TArray<FVoxelConditioningLineShape::ERiverProfileZone>& OutZones,
	double VoxelSize, int32* OutArcFrom, int32* OutLineFrom)
{
	using namespace VoxelHydrologyRavinesPrivate;
	OutPoints.Reset();
	OutZones.Reset();
	const auto SetParts = [OutArcFrom, OutLineFrom](int32 ArcFrom, int32 LineFrom)
	{
		if (OutArcFrom) { *OutArcFrom = ArcFrom; }
		if (OutLineFrom) { *OutLineFrom = LineFrom; }
	};
	SetParts(INDEX_NONE, INDEX_NONE);
	if (Line.Num() < 2 || Spacing <= UE_DOUBLE_SMALL_NUMBER || MaxTurn <= UE_DOUBLE_SMALL_NUMBER)
	{
		// No spacing or no turn allowed: no arc can be laid (its radius would have no bound).
		return false;
	}
	if (Before.Num() < 2)
	{
		// A reach that begins on the ravine: the centre line itself, on the floor.
		OutPoints = TArray<FVector>(Line);
		OutZones.Init(EZone::Floor, Line.Num());
		SetParts(0, 0);
		return true;
	}
	const FFlatLine Centre(Line);
	const double Floor = FloorHalfWidth;
	const double Outer = FMath::Max<double>(OuterHalfWidth, Floor);
	const FVector2D From(Before.Last().X, Before.Last().Y);
	double EntryArc = 0.0, EntryDistance = 0.0;
	Centre.Project(From, EntryArc, EntryDistance);

	// The heading in: square to the centre line (toward its nearest place), or the descent's own last heading.
	FVector2D In;
	if (bOwnHeading)
	{
		In = (From - FVector2D(Before[Before.Num() - 2].X, Before[Before.Num() - 2].Y)).GetSafeNormal();
	}
	else
	{
		In = EntryDistance > 1.0 ? (Centre.At(EntryArc) - From).GetSafeNormal() : Centre.TangentAt(EntryArc);
	}
	if (In.IsNearlyZero())
	{
		return false;
	}

	// Straight down the wall on that heading: where it crosses the rim and where it reaches the wall's foot (to within a
	// hundredth of a uu), marched no farther than the entry's distance and four outer half widths; nothing when the last
	// vertex off the ravine already lies on its floor.
	TArray<FVector2D> Path;
	Path.Add(From);
	FVector2D Foot = From;
	const bool bWall = EntryDistance > Floor;
	if (bWall)
	{
		const auto FirstWithin = [&](double Within, double& OutT) -> bool
		{
			constexpr double March = 10.0;
			const double Farthest = EntryDistance + 4.0 * Outer;
			for (double T = 0.0; T <= Farthest; T += March)
			{
				if (Centre.DistanceTo(From + In * T) <= Within)
				{
					double Low = FMath::Max(T - March, 0.0), High = T;
					for (int32 Halving = 0; Halving < 20 && T > 0.0; ++Halving)
					{
						const double Mid = 0.5 * (Low + High);
						(Centre.DistanceTo(From + In * Mid) <= Within ? High : Low) = Mid;
					}
					OutT = High;
					return true;
				}
			}
			return false;
		};
		double RimT = 0.0, FootT = 0.0;
		if (!FirstWithin(Floor, FootT))
		{
			return false; // the heading does not reach the floor within the march's cap
		}
		if (FirstWithin(Outer, RimT) && RimT > 1.0)
		{
			Path.Add(From + In * RimT);
		}
		Foot = From + In * FootT;
		Path.Add(Foot);
	}

	// A straight lead over the floor from the wall's foot (two spacings, less where the floor is too narrow for it, so the
	// first vertex that turns has the floor on both sides), then a circular arc onto the centre line's direction where
	// the arc ends. The arc stays on the floor and ends a quarter spacing inside its edge.
	// Its radius is the bend bound's or more. A floor that falls moves the bed's target across a bend's bisector by up
	// to 2 x grade x tan(turn / 2) x the reach's height reach (FVoxelConditioningLine's bend bound, with the peak of
	// distance x weight at most that reach), so on a steep floor an arc at the bound's radius breaks a tenth of a voxel:
	// the arc takes the smallest radius of StretchRadiusLadder that holds it at the floor's steepest grade over the
	// stretch's span, the largest of the ladder when none does, and a smaller one where the floor is too narrow for it
	// or too little line is left for the ease. A level floor keeps the bound's radius.
	const double BoundRadius = GetStretchRadius(Spacing, MaxTurn);
	double FirstScale = 1.0;
	if (VoxelSize > 0.0 && Centre.Heights.Num() == Centre.Points.Num())
	{
		const double Span = UE_DOUBLE_PI * BoundRadius * StretchRadiusLadder[0] + GetEaseLength(Floor, Spacing, MaxTurn) + Spacing;
		double Grade = 0.0;
		for (int32 Index = 1; Index < Centre.Points.Num(); ++Index)
		{
			const double Length = Centre.Arcs[Index] - Centre.Arcs[Index - 1];
			if (Centre.Arcs[Index] >= EntryArc && Centre.Arcs[Index - 1] <= EntryArc + Span && Length > UE_DOUBLE_SMALL_NUMBER)
			{
				Grade = FMath::Max(Grade, FMath::Abs(Centre.Heights[Index] - Centre.Heights[Index - 1]) / Length);
			}
		}
		// The height reach the bound was made for (GetMaxTurnForReach: tan(bound / 2) = spacing / (2 x reach)), and the
		// turn a vertex may make at this grade; an arc of radius R sampled a spacing apart turns by 2 asin(spacing / 2R)
		const double Reach = Spacing / (2.0 * FMath::Tan(0.5 * MaxTurn));
		if (Grade > UE_DOUBLE_SMALL_NUMBER)
		{
			const double HalfTan = 0.1 * VoxelSize / (2.0 * Grade * Reach);
			const double Allowed = 2.0 * FMath::Atan(HalfTan);
			const double Needed = Spacing / (2.0 * FMath::Sin(0.5 * FMath::Max(Allowed, UE_DOUBLE_SMALL_NUMBER)));
			FirstScale = StretchRadiusLadder[0];
			for (const double Scale : StretchRadiusLadder)
			{
				FirstScale = BoundRadius * Scale >= Needed ? Scale : FirstScale;
			}
		}
	}
	const double Inside = 0.25 * Spacing;
	TArray<FVector2D> Turn;
	FVector2D TurnEnd = Foot;
	FVector2D ArcStart = Foot;
	FVector2D Onto = Centre.TangentAt(EntryArc);
	bool bFits = false;
	double EaseFrom = 0.0, Offset = 0.0, EaseLength = 0.0;
	int32 Join = Centre.Points.Num();
	for (const double Scale : StretchRadiusLadder)
	{
		if (Scale > FirstScale)
		{
			continue;
		}
		const double Radius = BoundRadius * Scale;
		bFits = false;
		Onto = Centre.TangentAt(EntryArc);
		// A radius wider than the bound's keeps a lead of a spacing at least: with less its arc starts within a spacing of
		// the wall's foot, the vertex where the turn begins lies on the wall, and there the bed's target falls at the wall's
		// grade, so any turn steps it past the bend bound. The next smaller radius is taken instead; the bound's own radius
		// may still shorten the lead to nothing (D238).
		const double LeastLead = bWall && Scale > StretchRadiusLadder[UE_ARRAY_COUNT(StretchRadiusLadder) - 1] ? Spacing : 0.0;
		for (double Lead = bWall ? 2.0 * Spacing : 0.0; Lead >= LeastLead - UE_DOUBLE_KINDA_SMALL_NUMBER && !bFits; Lead -= 0.25 * Spacing)
		{
			const FVector2D LeadEnd = Foot + In * FMath::Max(Lead, 0.0);
			for (int32 Pass = 0; Pass < 3; ++Pass)
			{
				// The direction to turn onto is the line's where the arc ends: found again from the arc's end, twice.
				Turn.Reset();
				if (Lead > 1.0)
				{
					Turn.Add(LeadEnd);
				}
				if (!AddArc(LeadEnd, In, Onto, Radius, Spacing, Turn))
				{
					return false; // the heading runs exactly against the line: no side to turn to
				}
				TurnEnd = Turn.Num() > 0 ? Turn.Last() : LeadEnd;
				double EndArc = 0.0, EndDistance = 0.0;
				Centre.Project(TurnEnd, EndArc, EndDistance);
				Onto = Centre.TangentAt(EndArc);
			}
			bFits = true;
			for (const FVector2D& Point : Turn)
			{
				bFits &= Centre.DistanceTo(Point) <= Floor;
			}
			bFits &= Centre.DistanceTo(TurnEnd) <= Floor - Inside;
			ArcStart = LeadEnd;
		}
		if (!bFits)
		{
			continue; // the floor is too narrow for the arc at this heading and radius
		}

		// The ease: the offset the arc ends at taken onto the centre line along a smoothstep, long enough that its bend
		// at either end stays within under half the bound, ending on one of Line's vertices.
		Centre.Project(TurnEnd, EaseFrom, Offset);
		EaseLength = GetEaseLength(Offset, Spacing, MaxTurn);
		Join = Algo::LowerBound(Centre.Arcs, EaseFrom + EaseLength);
		if (Join < Centre.Points.Num())
		{
			break;
		}
		bFits = false; // too little line left for the turn and the ease at this radius
	}
	if (!bFits)
	{
		return false; // the floor is too narrow for the arc at this heading, or too little line is left
	}
	Path.Append(Turn);

	// The ease: the ray on from the arc's end and the centre line blended, so the ease leaves on the arc's heading and
	// arrives on the line's.
	const double EaseTo = Centre.Arcs[Join];
	const int32 EaseSteps = FMath::Max(2, FMath::CeilToInt32((EaseTo - EaseFrom) / (0.25 * Spacing)));
	for (int32 Step = 1; Step < EaseSteps; ++Step)
	{
		const double Arc = FMath::Lerp(EaseFrom, EaseTo, static_cast<double>(Step) / EaseSteps);
		const double Share = (Arc - EaseFrom) / (EaseTo - EaseFrom);
		const double Weight = Share * Share * (3.0 - 2.0 * Share);
		Path.Add(FMath::Lerp(TurnEnd + Onto * (Arc - EaseFrom), Centre.At(Arc), Weight));
	}
	Path.Add(Centre.Points[Join]);

	// The stretch sampled a spacing apart (Before's last left out), then the line's own vertices from the join on.
	TArray<FVector> Flat;
	for (const FVector2D& Point : Path)
	{
		if (Flat.Num() == 0 || FVector2D::Distance(FVector2D(Flat.Last()), Point) > UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			Flat.Add(FVector(Point, 0.0));
		}
	}
	TArray<FVector> Sampled;
	FShape::ResampleEvenly(Flat, Spacing, Sampled);
	// Where the arc starts along the stretch, for the first vertex on it (the samples lie evenly along the stretch)
	double ToArc = 0.0;
	for (int32 Index = 1; Index < Flat.Num() && FVector2D::Distance(FVector2D(Flat[Index - 1]), ArcStart) > UE_DOUBLE_KINDA_SMALL_NUMBER; ++Index)
	{
		ToArc += FVector2D::Distance(FVector2D(Flat[Index - 1]), FVector2D(Flat[Index]));
	}
	const double Length = FShape::GetLength(Flat);
	const int32 Steps = FMath::Max(Sampled.Num() - 1, 1);
	const int32 ArcSample = Length > UE_DOUBLE_SMALL_NUMBER ? FMath::CeilToInt32(ToArc / (Length / Steps) - 1.0e-6) : 0;
	const double RimZ = Before.Last().Z;
	for (int32 Index = 1; Index + 1 < Sampled.Num(); ++Index)
	{
		// The floor's height on the floor; down the wall, from the rim's height to the floor's; beyond the rim (the approach
		// from a last place off the ravine farther out than the rim) open ground, at the rim's height.
		const FVector2D Point(Sampled[Index]);
		double Arc = 0.0, Distance = 0.0;
		Centre.Project(Point, Arc, Distance);
		const double FloorZ = Centre.HeightAt(Arc);
		const double Up = Outer > Floor ? FMath::Clamp((Distance - Floor) / (Outer - Floor), 0.0, 1.0) : 0.0;
		OutPoints.Add(FVector(Point, FMath::Lerp(FloorZ, RimZ, Up)));
		OutZones.Add(Distance > Outer ? EZone::Open : (Distance > Floor ? EZone::Wall : EZone::Floor));
	}
	const int32 LineFrom = OutPoints.Num();
	for (int32 Index = Join; Index < Line.Num(); ++Index)
	{
		OutPoints.Add(Line[Index]);
		OutZones.Add(EZone::Floor);
	}
	SetParts(FMath::Clamp(ArcSample - 1, 0, LineFrom), LineFrom);
	return true;
}

bool VoxelHydrologyRavines::MakeRavineCells(const FVoxelValleyNetwork& Network, const FIntPoint& Seed, double CellSize,
	TFunctionRef<FIntPoint(const FVector& Place)> CellAt, FRavineCells& Out)
{
	Out = FRavineCells();
	Out.Seed = Seed;
	TArray<FVector> Points;
	TArray<double> Arcs;
	if (CellSize <= 0.0 || !Network.GetRavineLine(Seed, 0.0, 0.25 * CellSize, Points, &Arcs) || Points.Num() == 0 || Arcs.Num() != Points.Num())
	{
		return false;
	}
	double Along = 0.0;
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		if (Index > 0)
		{
			Along += FVector2D::Distance(FVector2D(Points[Index - 1]), FVector2D(Points[Index]));
		}
		const FIntPoint Cell = CellAt(FVector(Points[Index].X, Points[Index].Y, 0.0));
		if (Out.Cells.Num() > 0 && Out.Cells.Last() == Cell)
		{
			continue;
		}
		// A line that wanders back into a cell it left: the loop is cut there, the way on from the cell is the line's on
		// from its last visit (the length along the line still counts the loop).
		const int32 Seen = Out.Cells.Find(Cell);
		if (Seen != INDEX_NONE)
		{
			Out.Cells.SetNum(Seen + 1);
			Out.Arcs.SetNum(Seen + 1);
			Out.Along.SetNum(Seen + 1);
			Out.Places.SetNum(Seen + 1);
			continue;
		}
		Out.Cells.Add(Cell);
		Out.Arcs.Add(Arcs[Index]);
		Out.Along.Add(Along);
		Out.Places.Add(FVector(Points[Index].X, Points[Index].Y, 0.0));
	}
	return Out.Cells.Num() > 0;
}

int32 VoxelHydrologyRavines::FindRavineEntry(const FRavineCells& Cells, const FIntPoint& Cell, double Arc)
{
	if (Cells.Cells.Num() == 0)
	{
		return INDEX_NONE;
	}
	const int32 Own = Cells.Cells.Find(Cell);
	if (Own != INDEX_NONE)
	{
		return Own;
	}
	for (int32 Index = 0; Index < Cells.Arcs.Num(); ++Index)
	{
		if (Cells.Arcs[Index] >= Arc)
		{
			return Index;
		}
	}
	return Cells.Cells.Num() - 1;
}

namespace VoxelHydrologyRavines
{
	/**
	 * MakeChainLine's line with some runs laid as their rounded cells whatever their stretch (bFallback must be set for any).
	 * @param Unlined The runs, by their first cell's index in Cells, laid as rounded cells
	 * @param OutLeavingRun Receives the run (its first cell's index) whose last direction the first piece that could not be
	 *                      rounded held at its start, or INDEX_NONE when no piece failed or the first that did held none; a
	 *                      failure rolled back with a run's stretch counts for none
	 * The other parameters are MakeChainLine's.
	 */
	static void LayChainLine(const FVoxelValleyNetwork& Network, TConstArrayView<FChainCell> Cells, double Spacing, double MaxTurn, double VoxelSize,
		double ExitLead, bool bOwnHeading, bool bFallback, double JoinWithin, TConstArrayView<FVector> JoinLine, TFunctionRef<FIntPoint(const FVector& Place)> CellAt,
		TFunctionRef<bool(TConstArrayView<FVector> Raw, const FVector2D& StartHeading, TArray<FVector>& OutRounded)> Round, const TSet<int32>& Unlined,
		int32& OutLeavingRun, FChainLine& Out);
}

void VoxelHydrologyRavines::LayChainLine(const FVoxelValleyNetwork& Network, TConstArrayView<FChainCell> Cells, double Spacing, double MaxTurn, double VoxelSize,
	double ExitLead, bool bOwnHeading, bool bFallback, double JoinWithin, TConstArrayView<FVector> JoinLine, TFunctionRef<FIntPoint(const FVector& Place)> CellAt,
	TFunctionRef<bool(TConstArrayView<FVector> Raw, const FVector2D& StartHeading, TArray<FVector>& OutRounded)> Round, const TSet<int32>& Unlined,
	int32& OutLeavingRun, FChainLine& Out)
{
	using namespace VoxelHydrologyRavinesPrivate;
	Out = FChainLine();
	OutLeavingRun = INDEX_NONE;
	const int32 Num = Cells.Num();
	const auto Flat = [](const FVector& Point) { return FVector(Point.X, Point.Y, 0.0); };
	const auto ZoneAt = [&Network](const FVector& Point)
	{
		FVoxelRavineAt At;
		if (!Network.FindRavineAt(Point, At))
		{
			return EZone::Open;
		}
		return At.Place == EVoxelRavinePlace::Floor ? EZone::Floor : EZone::Wall;
	};
	// The place of a cell: off a ravine its own; on one the place of its arc on the line (the line from that arc starts there)
	const auto PlaceOn = [&Network, &Flat](const FChainCell& Cell)
	{
		if (!Cell.bOnRavine)
		{
			return Cell.Place;
		}
		TArray<FVector> From;
		return Network.GetRavineLine(Cell.Seed, Cell.Arc, TNumericLimits<float>::Max(), From) && From.Num() > 0 ? Flat(From[0]) : Cell.Place;
	};
	const auto WidthsOf = [&Network](const FIntPoint& Seed, float& OutFloor, float& OutOuter)
	{
		const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(Network.TileOf(Seed));
		const FVoxelRavine* Found = Tile->Ravines.FindByPredicate([&Seed](const FVoxelRavine& Ravine) { return Ravine.Seed == Seed; });
		if (!Found)
		{
			return false;
		}
		OutFloor = Found->FloorHalfWidth;
		OutOuter = Found->OuterHalfWidth;
		return true;
	};

	// The line made so far, where each vertex came from (false: rounded places, true: a stretch onto a ravine), and the
	// first piece of places that could not be rounded within the bound
	TArray<bool> FromStretch;
	// Each vertex's run (an index of Out.Runs) when a run's stretch laid it, else INDEX_NONE
	TArray<int32> RunOfPoint;
	// Each vertex's part of its run's stretch: down the wall or the lead, on the arc or the ease, or on the centre line
	enum class EPart : uint8 { Entry, Arc, Line };
	TArray<EPart> PartOfPoint;
	int32 StretchArcFrom = INDEX_NONE, StretchLineFrom = INDEX_NONE;
	FString RoundFault;
	// The run (its first cell's index) whose last direction the places being rounded hold at their start
	int32 HoldRun = INDEX_NONE;
	const auto Append = [&](TConstArrayView<FVector> Points, TConstArrayView<EZone> Zones, bool bStretch)
	{
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FVector Place = Flat(Points[Index]);
			if (Out.Points.Num() > 0 && FVector2D::Distance(FVector2D(Out.Points.Last()), FVector2D(Place)) < 1.0e-3)
			{
				continue;
			}
			Out.Points.Add(Place);
			Out.Zones.Add(Zones.IsValidIndex(Index) ? Zones[Index] : ZoneAt(Place));
			FromStretch.Add(bStretch);
			RunOfPoint.Add(bStretch ? Out.Runs.Num() - 1 : INDEX_NONE);
			PartOfPoint.Add(!bStretch || StretchArcFrom < 0 || StretchLineFrom < 0 || Index < StretchArcFrom ? EPart::Entry : Index < StretchLineFrom ? EPart::Arc : EPart::Line);
		}
	};
	const auto RoundPiece = [&](TConstArrayView<FVector> Piece, const FVector2D& StartHeading, TArray<FVector>& OutRounded)
	{
		if (Piece.Num() < 2)
		{
			OutRounded = TArray<FVector>(Piece);
		}
		else if (!Round(Piece, StartHeading, OutRounded))
		{
			Out.bWithinBound = false;
			if (RoundFault.IsEmpty())
			{
				OutLeavingRun = StartHeading.IsNearlyZero() ? INDEX_NONE : HoldRun;
				RoundFault = FString::Printf(TEXT("its %d places off a ravine's line from (%.0f, %.0f) to (%.0f, %.0f) cannot be rounded within the bend bound"),
					Piece.Num(), Piece[0].X, Piece[0].Y, Piece.Last().X, Piece.Last().Y);
			}
		}
	};

	// The places not yet laid, rounded as one piece when a run or the chain's end comes. The first RawFixed of them are
	// never left out as an approach: the chain's first place, or a run's end and the lead on from it. Leaving a run, the
	// places within the lead of its end are left out, so the turn from the run's direction is the rounding's, past the lead.
	TArray<FVector> Raw;
	int32 RawFixed = 0;
	bool bLeaving = false;
	FVector2D LeaveFrom = FVector2D::ZeroVector;
	double LeaveLength = 0.0;
	// Leaving a run: the run's last direction, which the rounded places after it hold at their start, so the turn off the
	// run is the rounding's, past the run's end, and none is made at it
	bool bHoldHeading = false;
	FVector2D HoldHeading = FVector2D::ZeroVector;
	const auto Flush = [&]()
	{
		TArray<FVector> Rounded;
		RoundPiece(Raw, bHoldHeading ? HoldHeading : FVector2D::ZeroVector, Rounded);
		bHoldHeading = false;
		Append(Rounded, TConstArrayView<EZone>(), false);
		Raw.Reset();
		RawFixed = 0;
		bLeaving = false;
	};

	for (int32 Index = 0; Index < Num;)
	{
		const FChainCell& First = Cells[Index];
		int32 Last = Index;
		if (First.bOnRavine)
		{
			while (Last + 1 < Num && Cells[Last + 1].bOnRavine && Cells[Last + 1].Seed == First.Seed && Cells[Last + 1].Arc > Cells[Last].Arc)
			{
				++Last;
			}
		}
		// The chain's last cell alone on a ravine where it joins another chain: come down the wall onto the line from there
		const bool bJoinOn = Last == Index && First.bOnRavine && Index > 0 && Index + 1 == Num && JoinWithin > 0.0;
		float FloorHalf = 0.0f, OuterHalf = 0.0f;
		if ((Last == Index && !bJoinOn) || !WidthsOf(First.Seed, FloorHalf, OuterHalf))
		{
			// A place off a ravine, or alone on one's line
			const FVector Place = PlaceOn(First);
			if (!(bLeaving && Index + 1 < Num && FVector2D::Distance(FVector2D(Place), LeaveFrom) < LeaveLength))
			{
				Raw.Add(Place);
				bLeaving = false;
			}
			RawFixed = Index == 0 ? 1 : RawFixed;
			++Index;
			continue;
		}

		// A run: the ravine's line from the place of its first cell's arc to its last's, or on to the ravine's end when the
		// chain goes on past the run and that end lies in its last cell.
		++Out.NumRuns;
		const bool bGoesOn = Last + 1 < Num;
		const auto LineFrom = [&](double StartArc, TArray<FVector>& OutLine)
		{
			OutLine.Reset();
			TArray<FVector> Full;
			TArray<double> Arcs;
			Network.GetRavineLine(First.Seed, StartArc, Spacing, Full, &Arcs);
			if (bGoesOn && Full.Num() > 0 && CellAt(Flat(Full.Last())) == Cells[Last].Cell)
			{
				OutLine = MoveTemp(Full);
			}
			else
			{
				const FVector EndPlace = PlaceOn(Cells[Last]);
				for (int32 Vertex = 0; Vertex < Full.Num() && Arcs[Vertex] < Cells[Last].Arc; ++Vertex)
				{
					OutLine.Add(Full[Vertex]);
				}
				OutLine.Add(FVector(EndPlace.X, EndPlace.Y, OutLine.Num() > 0 ? OutLine.Last().Z : 0.0));
			}
			// No last segment much shorter than a spacing (the end lies anywhere past the last vertex)
			if (OutLine.Num() >= 3 && FVector2D::Distance(FVector2D(OutLine[OutLine.Num() - 2]), FVector2D(OutLine.Last())) < 0.5 * Spacing)
			{
				OutLine.RemoveAt(OutLine.Num() - 2);
			}
		};
		TArray<FVector> Line;
		LineFrom(First.Arc, Line);
		TArray<FVector> Whole;
		Network.GetRavineLine(First.Seed, 0.0, Spacing, Whole);
		const FFlatLine Centre(Whole);

		const int32 SavedPoints = Out.Points.Num();
		const TArray<FVector> SavedRaw = Raw;
		const int32 SavedFixed = RawFixed;
		const bool bSavedBound = Out.bWithinBound;
		const FString SavedRoundFault = RoundFault;
		const int32 SavedLeavingRun = OutLeavingRun;
		const bool bSavedLeaving = bLeaving;
		const bool bSavedHoldHeading = bHoldHeading;
		TArray<FVector> Stretch;
		TArray<EZone> StretchZones;
		bool bLined = false;
		// A join's descent has no arc and lies on no centre line: its vertices all count as the entry
		StretchArcFrom = StretchLineFrom = TNumericLimits<int32>::Max();
		if (Unlined.Contains(Index))
		{
			// Laid as its rounded cells (below)
		}
		else if (Out.Points.Num() == 0 && Raw.Num() == 0)
		{
			// The chain starts on the run: its line is the ravine's.
			bLined = MakeStretch(TConstArrayView<FVector>(), Line, FloorHalf, OuterHalf, Spacing, MaxTurn, bOwnHeading, Stretch, StretchZones, VoxelSize, &StretchArcFrom, &StretchLineFrom);
		}
		else
		{
			// The approach's places within the rim are left out: the stretch goes down the wall itself.
			while (Raw.Num() > RawFixed)
			{
				FVoxelRavineAt At;
				if (!Network.FindRavineAt(Raw.Last(), At) || At.Seed != First.Seed)
				{
					break;
				}
				Raw.Pop();
			}
			// Straight on from another ravine's run (a lower ravine across its line, with no open ground between): onto
			// this one on that run's own heading, never square from its floor
			const bool bFromRun = FromStretch.Num() > 0 && FromStretch.Last() && Raw.Num() <= RawFixed;
			bool bHeading = bOwnHeading || bFromRun;
			const FVector2D Off = Raw.Num() > 0 ? FVector2D(Raw.Last()) : FVector2D::ZeroVector;
			double OffArc = 0.0, OffDistance = 0.0;
			if (Raw.Num() > 0 && Centre.Points.Num() >= 2)
			{
				Centre.Project(Off, OffArc, OffDistance);
			}
			if (!bHeading && Raw.Num() > 0 && OffDistance > OuterHalf + 1.0)
			{
				// Square to the line: the rim's place on the square heading, and the heading on past it into the ravine,
				// enter the rounding; the rounded line is cut where it crosses the rim. The turn square is the rounding's,
				// made on open ground, and the stretch goes on on the rounded line's own heading from the rim (D238).
				const FVector2D Near = Centre.At(OffArc);
				const FVector2D Into = (Near - Off).GetSafeNormal();
				TArray<FVector> Piece = Raw;
				const FVector2D Rim = Near - Into * OuterHalf;
				Piece.Add(FVector(Rim, 0.0));
				const int32 Tail = FMath::Clamp(FMath::CeilToInt32((2.0 * Spacing + 6.0 * ExitLead) / FMath::Max(Spacing, 1.0)), 2, 400);
				for (int32 Step = 1; Step <= Tail; ++Step)
				{
					Piece.Add(FVector(Rim + Into * (Step * Spacing), 0.0));
				}
				TArray<FVector> Rounded;
				RoundPiece(Piece, bHoldHeading ? HoldHeading : FVector2D::ZeroVector, Rounded);
				bHoldHeading = false;
				int32 Cut = 0;
				while (Cut < Rounded.Num() && Centre.DistanceTo(FVector2D(Rounded[Cut])) > OuterHalf)
				{
					++Cut;
				}
				TArray<FVector> Kept(Rounded.GetData(), FMath::Max(Cut, 1));
				if (Cut > 0 && Cut < Rounded.Num())
				{
					// Where the rounded line crosses the rim, to within a hundredth of a uu
					FVector2D Low(Rounded[Cut - 1]), High(Rounded[Cut]);
					for (int32 Halving = 0; Halving < 30; ++Halving)
					{
						const FVector2D Mid = 0.5 * (Low + High);
						(Centre.DistanceTo(Mid) > OuterHalf ? Low : High) = Mid;
					}
					if (FVector2D::Distance(Low, FVector2D(Kept.Last())) > 1.0)
					{
						Kept.Add(FVector(Low, 0.0));
					}
				}
				Append(Kept, TConstArrayView<EZone>(), false);
				Raw.Reset();
				RawFixed = 0;
				bLeaving = false;
				bHeading = true;
			}
			else
			{
				Flush();
			}
			TArray<FVector> Before;
			if (Out.Points.Num() >= 2)
			{
				Before = TArray<FVector>(Out.Points);
			}
			else if (Out.Points.Num() == 1 && Centre.Points.Num() >= 2)
			{
				// One place before the ravine: a heading into it square to the line (along the line where it lies on it)
				double Arc = 0.0, Distance = 0.0;
				const FVector2D From(Out.Points[0]);
				Centre.Project(From, Arc, Distance);
				const FVector2D In = Distance > 1.0 ? (Centre.At(Arc) - From).GetSafeNormal() : Centre.TangentAt(Arc);
				Before = { FVector(From - In * Spacing, 0.0), Out.Points[0] };
			}
			const FFlatLine Joined(JoinLine);
			const FVector2D From = Before.Num() > 0 ? FVector2D(Before.Last()) : FVector2D::ZeroVector;
			if (bJoinOn && Before.Num() >= 2)
			{
				// Joining a reach on the floor: straight down the wall on the heading (square to the line, or the
				// approach's own), ending in the joined reach's water
				double FromArc = 0.0, FromDistance = 0.0;
				Centre.Project(From, FromArc, FromDistance);
				const FVector2D In = bHeading ? (From - FVector2D(Before[Before.Num() - 2])).GetSafeNormal()
					: (FromDistance > 1.0 ? (Centre.At(FromArc) - From).GetSafeNormal() : Centre.TangentAt(FromArc));
				bLined = MakeJoinDescent(From, In, Centre, Joined, FloorHalf, OuterHalf, JoinWithin, Spacing, false, Stretch, StretchZones);
			}
			if (!bLined && (!bJoinOn || Joined.Points.Num() >= 2))
			{
				// A run onto the line, or a join whose heading meets no water of the reach it joins, laid as a run ending at
				// its last cell (a join's own cell, where the joined reach's line starts). The line from where the approach
				// comes square to it, when that lies before the run's first cell's arc (the cell's first vertex lies up to a
				// cell's diagonal down the line from where the descent came over the rim)
				if (Before.Num() > 0 && Centre.Points.Num() >= 2)
				{
					double BeforeArc = 0.0, BeforeDistance = 0.0;
					Centre.Project(FVector2D(Before.Last()), BeforeArc, BeforeDistance);
					if (BeforeArc < First.Arc - 1.0)
					{
						LineFrom(BeforeArc, Line);
					}
				}
				if (bJoinOn)
				{
					// A join: onto the line to the join and on along the joined reach's line, cut where it first lies on that
					// line, past the ease, in the joined reach's water
					// The joined reach's line is flat (a chain's places carry no height): it takes the ravine's last floor
					// height, so the floor's grade, which sets the arc's radius, is read over the ravine's own vertices
					const double LastFloor = Line.Num() > 0 ? Line.Last().Z : 0.0;
					for (int32 Vertex = 1; Vertex < JoinLine.Num(); ++Vertex)
					{
						Line.Add(FVector(JoinLine[Vertex].X, JoinLine[Vertex].Y, LastFloor));
					}
					bLined = MakeStretch(Before, Line, FloorHalf, OuterHalf, Spacing, MaxTurn, bHeading, Stretch, StretchZones, VoxelSize, &StretchArcFrom, &StretchLineFrom);
					int32 OnJoined = 0;
					while (bLined && OnJoined < Stretch.Num() && Joined.DistanceTo(FVector2D(Stretch[OnJoined])) > 1.0)
					{
						++OnJoined;
					}
					bLined = bLined && OnJoined < Stretch.Num();
					if (bLined)
					{
						Stretch.SetNum(OnJoined + 1);
						StretchZones.SetNum(OnJoined + 1);
					}
				}
				else
				{
					bLined = MakeStretch(Before, Line, FloorHalf, OuterHalf, Spacing, MaxTurn, bHeading, Stretch, StretchZones, VoxelSize, &StretchArcFrom, &StretchLineFrom);
				}
			}
			if (!bLined && bJoinOn && Before.Num() >= 2 && Joined.Points.Num() >= 2)
			{
				// Else straight from the rim to the join, where that turns off the line's last heading within the bound's
				// margin (else the run is laid another way: the chord would make the turn at its start, unrounded)
				const FVector2D LastHeading = (From - FVector2D(Before[Before.Num() - 2])).GetSafeNormal();
				const FVector2D Chord = (Joined.Points[0] - From).GetSafeNormal();
				const double ChordTurn = FMath::Acos(FMath::Clamp(FVector2D::DotProduct(LastHeading, Chord), -1.0, 1.0));
				if (!LastHeading.IsNearlyZero() && !Chord.IsNearlyZero() && ChordTurn <= FShape::BoundMargin * MaxTurn)
				{
					bLined = MakeJoinDescent(From, FVector2D::ZeroVector, Centre, Joined, FloorHalf, OuterHalf, JoinWithin, Spacing, true, Stretch, StretchZones);
				}
			}
		}

		if (!bLined)
		{
			if (!bFallback)
			{
				Out.Fault = FString::Printf(TEXT("cannot come onto the ravine seeded at (%d, %d) at cell (%d, %d) within the bend bound"),
					First.Seed.X, First.Seed.Y, First.Cell.X, First.Cell.Y);
				return;
			}
			// The last attempt: the run laid as the rounded places of its cells on the line.
			Out.Points.SetNum(SavedPoints);
			Out.Zones.SetNum(SavedPoints);
			FromStretch.SetNum(SavedPoints);
			RunOfPoint.SetNum(SavedPoints);
			PartOfPoint.SetNum(SavedPoints);
			Raw = SavedRaw;
			RawFixed = SavedFixed;
			Out.bWithinBound = bSavedBound;
			RoundFault = SavedRoundFault;
			OutLeavingRun = SavedLeavingRun;
			bLeaving = bSavedLeaving;
			bHoldHeading = bSavedHoldHeading;
			++Out.NumUnlined;
			Out.Runs.Add({ First.Seed, false, bJoinOn });
			for (int32 Cell = Index; Cell <= Last; ++Cell)
			{
				Raw.Add(PlaceOn(Cells[Cell]));
			}
			bLeaving = false;
			RawFixed = Index == 0 ? FMath::Max(RawFixed, 1) : RawFixed;
			Index = Last + 1;
			continue;
		}
		Out.Runs.Add({ First.Seed, true, bJoinOn });
		Append(Stretch, StretchZones, true);
		if (bGoesOn && Out.Points.Num() >= 2)
		{
			// Leaving the run on its last direction (over a spacing at least), for a lead of two corner widths at most and
			// half the way to the chain's end: the rounding turns from there, on open ground.
			const FVector2D End(Out.Points.Last());
			int32 Back = Out.Points.Num() - 2;
			while (Back > 0 && FVector2D::Distance(FVector2D(Out.Points[Back]), End) < Spacing)
			{
				--Back;
			}
			const FVector2D Direction = (End - FVector2D(Out.Points[Back])).GetSafeNormal();
			const double Lead = FMath::Min(2.0 * ExitLead, 0.5 * FVector2D::Distance(End, FVector2D(PlaceOn(Cells[Num - 1]))));
			Raw.Add(Out.Points.Last());
			bHoldHeading = !Direction.IsNearlyZero();
			HoldHeading = Direction;
			HoldRun = Index;
			if (Lead > 1.0 && !Direction.IsNearlyZero())
			{
				Raw.Add(FVector(End + Direction * Lead, 0.0));
				bLeaving = true;
				LeaveFrom = End;
				LeaveLength = Lead;
			}
			RawFixed = Raw.Num();
		}
		Index = Last + 1;
	}
	Flush();

	// No segment much shorter than a spacing (where two pieces meet): a vertex so near the one before is left out (the
	// one before it, at the line's end)
	{
		TArray<FVector> Points;
		TArray<EZone> Zones;
		TArray<bool> Sources;
		TArray<int32> RunSources;
		TArray<EPart> PartSources;
		for (int32 Index = 0; Index < Out.Points.Num(); ++Index)
		{
			const bool bLastVertex = Index + 1 == Out.Points.Num();
			if (Points.Num() > 0 && FVector2D::Distance(FVector2D(Points.Last()), FVector2D(Out.Points[Index])) < 0.5 * Spacing)
			{
				if (!bLastVertex)
				{
					continue;
				}
				if (Points.Num() >= 2)
				{
					Points.Pop();
					Zones.Pop();
					Sources.Pop();
					RunSources.Pop();
					PartSources.Pop();
				}
			}
			Points.Add(Out.Points[Index]);
			Zones.Add(Out.Zones[Index]);
			Sources.Add(FromStretch[Index]);
			RunSources.Add(RunOfPoint[Index]);
			PartSources.Add(PartOfPoint[Index]);
		}
		Out.Points = MoveTemp(Points);
		Out.Zones = MoveTemp(Zones);
		FromStretch = MoveTemp(Sources);
		RunOfPoint = MoveTemp(RunSources);
		PartOfPoint = MoveTemp(PartSources);
	}
	// Each lined run's vertices: the first and the last its stretch laid, the first on its arc or its ease and the first
	// on the centre line
	for (int32 Index = 0; Index < RunOfPoint.Num(); ++Index)
	{
		if (Out.Runs.IsValidIndex(RunOfPoint[Index]))
		{
			FChainLine::FRun& Run = Out.Runs[RunOfPoint[Index]];
			Run.FirstVertex = Run.FirstVertex == INDEX_NONE ? Index : Run.FirstVertex;
			Run.LastVertex = Index;
			if (PartOfPoint[Index] == EPart::Arc && Run.ArcVertex == INDEX_NONE)
			{
				Run.ArcVertex = Index;
			}
			if (PartOfPoint[Index] == EPart::Line && Run.LineVertex == INDEX_NONE)
			{
				Run.LineVertex = Index;
				Run.ArcVertex = Run.ArcVertex == INDEX_NONE ? Index : Run.ArcVertex;
			}
		}
	}

	// The bend bound at every vertex, the junctions with the ravines' lines included
	int32 Worst = INDEX_NONE;
	double WorstTurn = 0.0;
	for (int32 Index = 1; Index + 1 < Out.Points.Num(); ++Index)
	{
		const double Turn = FShape::GetTurnAt(Out.Points, Index);
		if (Turn > WorstTurn)
		{
			WorstTurn = Turn;
			Worst = Index;
		}
	}
	if (Worst != INDEX_NONE && WorstTurn > FShape::BoundMargin * MaxTurn)
	{
		Out.bWithinBound = false;
		const TCHAR* Where = FromStretch[Worst - 1] == FromStretch[Worst + 1] ? (FromStretch[Worst] ? TEXT("on a ravine") : TEXT("off the ravines"))
			: (FromStretch[Worst + 1] ? TEXT("where it comes onto a ravine") : TEXT("where it leaves a ravine"));
		Out.Fault = FString::Printf(TEXT("turns %.1f degrees at (%.0f, %.0f) %s, over the bend bound's %.1f"), FMath::RadiansToDegrees(WorstTurn),
			Out.Points[Worst].X, Out.Points[Worst].Y, Where, FMath::RadiansToDegrees(FShape::BoundMargin * MaxTurn));
	}
	if (!RoundFault.IsEmpty())
	{
		Out.Fault = RoundFault;
	}
	else
	{
		// Only the failure the line keeps names a leaving run: one rolled back with a run's stretch names none
		OutLeavingRun = INDEX_NONE;
	}
}

void VoxelHydrologyRavines::MakeChainLine(const FVoxelValleyNetwork& Network, TConstArrayView<FChainCell> Cells, double Spacing, double MaxTurn, double VoxelSize,
	double ExitLead, bool bOwnHeading, bool bFallback, double JoinWithin, TConstArrayView<FVector> JoinLine, TFunctionRef<FIntPoint(const FVector& Place)> CellAt,
	TFunctionRef<bool(TConstArrayView<FVector> Raw, const FVector2D& StartHeading, TArray<FVector>& OutRounded)> Round, FChainLine& Out)
{
	// On the attempt that may fall back, a run after which the places cannot be rounded holding its last direction is laid
	// as its rounded cells, as a run whose stretch is refused, and the line is laid again; each run once at most (D238).
	TSet<int32> Unlined;
	for (;;)
	{
		int32 LeavingRun = INDEX_NONE;
		LayChainLine(Network, Cells, Spacing, MaxTurn, VoxelSize, ExitLead, bOwnHeading, bFallback, JoinWithin, JoinLine, CellAt, Round, Unlined, LeavingRun, Out);
		if (!bFallback || LeavingRun == INDEX_NONE || Unlined.Contains(LeavingRun))
		{
			return;
		}
		Unlined.Add(LeavingRun);
	}
}
