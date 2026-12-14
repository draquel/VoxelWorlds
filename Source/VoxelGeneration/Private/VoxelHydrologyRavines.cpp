// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelHydrologyRavines.h"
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

bool VoxelHydrologyRavines::MakeStretch(TConstArrayView<FVector> Before, TConstArrayView<FVector> Line, float FloorHalfWidth, float OuterHalfWidth,
	double Spacing, double MaxTurn, bool bOwnHeading, TArray<FVector>& OutPoints, TArray<FVoxelConditioningLineShape::ERiverProfileZone>& OutZones)
{
	using namespace VoxelHydrologyRavinesPrivate;
	OutPoints.Reset();
	OutZones.Reset();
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
	// first vertex that turns has the floor on both sides), then a circular arc of the bend bound's radius onto the
	// centre line's direction where the arc ends. The arc stays on the floor and ends a quarter spacing inside its edge.
	const double Radius = FShape::GetCornerRadius(Spacing, MaxTurn);
	const double Inside = 0.25 * Spacing;
	TArray<FVector2D> Turn;
	FVector2D TurnEnd = Foot;
	FVector2D Onto = Centre.TangentAt(EntryArc);
	bool bFits = false;
	for (double Lead = bWall ? 2.0 * Spacing : 0.0; Lead >= -UE_DOUBLE_KINDA_SMALL_NUMBER && !bFits; Lead -= 0.25 * Spacing)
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
	}
	if (!bFits)
	{
		return false; // the floor is too narrow for the arc at this heading
	}
	Path.Append(Turn);

	// The ease: the offset the arc ends at taken onto the centre line along a smoothstep, long enough that its bend at
	// either end stays within under half the bound, ending on one of Line's vertices. The ray on from the arc's end and
	// the centre line are blended, so the ease leaves on the arc's heading and arrives on the line's.
	double EaseFrom = 0.0, Offset = 0.0;
	Centre.Project(TurnEnd, EaseFrom, Offset);
	const double EaseLength = FMath::Max(2.0 * Spacing, FMath::Sqrt(6.0 * Offset * Spacing / (0.45 * FMath::Max(MaxTurn, UE_DOUBLE_SMALL_NUMBER))));
	const int32 Join = Algo::LowerBound(Centre.Arcs, EaseFrom + EaseLength);
	if (Join >= Centre.Points.Num())
	{
		return false; // too little line left for the turn and the ease
	}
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
	const double RimZ = Before.Last().Z;
	for (int32 Index = 1; Index + 1 < Sampled.Num(); ++Index)
	{
		// The floor's height on the floor; down the wall, from the rim's height to the floor's.
		const FVector2D Point(Sampled[Index]);
		double Arc = 0.0, Distance = 0.0;
		Centre.Project(Point, Arc, Distance);
		const double FloorZ = Centre.HeightAt(Arc);
		const double Up = Outer > Floor ? FMath::Clamp((Distance - Floor) / (Outer - Floor), 0.0, 1.0) : 0.0;
		OutPoints.Add(FVector(Point, FMath::Lerp(FloorZ, RimZ, Up)));
		OutZones.Add(Distance > Floor ? EZone::Wall : EZone::Floor);
	}
	for (int32 Index = Join; Index < Line.Num(); ++Index)
	{
		OutPoints.Add(Line[Index]);
		OutZones.Add(EZone::Floor);
	}
	return true;
}
