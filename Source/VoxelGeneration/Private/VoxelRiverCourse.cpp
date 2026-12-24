// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelRiverCourse.h"
#include <limits>

double FVoxelRiverCourse::GetBodyLevelAt(const FVoxelWaterLevels& Water, const FVector& Place, double GroundHeight)
{
	const FVoxelWaterFrame& Frame = Water.GetFrame();
	const double LevelBase = Frame.bRadial ? Frame.DatumRadius : 0.0;
	double Best = std::numeric_limits<double>::quiet_NaN();
	const auto Take = [&Best](double Level) { Best = FMath::IsNaN(Best) ? Level : FMath::Max(Best, Level); };
	if (Water.GetSea().bEnabled)
	{
		const FVector GroundPoint = Frame.bRadial ? Frame.Center + Place * (Frame.DatumRadius + GroundHeight) : FVector(Place.X, Place.Y, GroundHeight);
		const double Depth = Water.GetSea().GetDepth(GroundPoint);
		if (Depth > 0.0)
		{
			Take(GroundHeight + Depth);
		}
	}
	for (const FVoxelWaterBody& Body : Water.GetBodies())
	{
		if (Body.Kind == EVoxelWaterBodyKind::Lake && Body.Lake.IsValid())
		{
			if ((Frame.bRadial ? Body.Lake->CoversDirection(Place) : Body.Lake->Covers(Place.X, Place.Y)) && GroundHeight + LevelBase < Body.Level)
			{
				Take(Body.Level - LevelBase);
			}
		}
		else if (Body.Kind == EVoxelWaterBodyKind::Reach && Body.Reach.IsValid())
		{
			FVoxelWaterReachSample Sample;
			if (Frame.bRadial ? Body.Reach->SampleOnSphere(Place, Frame.DatumRadius, Sample) : Body.Reach->SampleAt(Place.X, Place.Y, Sample))
			{
				Take(Sample.SurfaceLevel - LevelBase);
			}
		}
	}
	return Best;
}

namespace VoxelRiverCoursePrivate
{
	using EZone = FVoxelConditioningLineShape::ERiverProfileZone;

	/**
	 * The bank read of both ReadBanks overloads. Unzoned (no zones, no ravine test) it performs the first overload's
	 * operations in their order: every vertex read on both sides, no sample left out.
	 * @param Zones Each vertex's zone, or null for the unzoned read
	 * @param OnRavine Whether a place lies on a ravine, or null for the unzoned read (given with Zones)
	 * @param Rules Which rules a zoned read takes at a wall and at the rim (unread unzoned)
	 */
	static void ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
		double BankMargin, const TConstArrayView<EZone>* Zones, const TFunctionRef<bool(const FVector& Place)>* OnRavine, FVoxelRiverCourse::ERavineBankRules Rules,
		TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
		TArray<double>& OutBankGround)
	{
		const bool bZoned = Zones && OnRavine;
		const bool bMended = Rules != FVoxelRiverCourse::ERavineBankRules::Version2;
		const bool bMendedRim = Rules == FVoxelRiverCourse::ERavineBankRules::Mended;
		const int32 Num = Points.Num();
		const bool bPlanet = Ups.Num() >= Num && Num > 0;
		OutBankGround.Reset(Num);
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32(BankWidth / FMath::Max(VoxelSize, 1.0)));
		const auto ZoneOf = [&](int32 Index) { return bZoned && Zones->IsValidIndex(Index) ? (*Zones)[Index] : EZone::Open; };
		for (int32 Index = 0; Index < Num; ++Index)
		{
			const EZone Zone = ZoneOf(Index);
			const FVector Up = bPlanet ? Ups[Index] : FVector::UpVector;
			const auto OwnGround = [&]() { return Ground(bPlanet ? Points[Index].GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, Up) : Points[Index]); };
			if (Zone == EZone::Wall && !bMended)
			{
				// Version 2: on a wall no bank is read, the vertex's own ground is its bank.
				OutBankGround.Add(OwnGround());
				continue;
			}
			// Mended, on a wall: the banks are the ground across the core, where the water lies there. A line that does
			// not run on the wall's fall line crosses the face, so one side is the wall further down, and the surface is
			// held under that lower side's ground rather than standing proud of the rock at the water's edge (G390).
			const bool bWallCore = Zone == EZone::Wall;
			// Mended, the rim: the Open vertex directly next to a Wall vertex reads the samples on the ravine, as the
			// vertex where the line goes over the edge (G390). Every other Open vertex leaves them out (D238), and under
			// WallsOnly the rim's too.
			const bool bRim = bMendedRim && Zone == EZone::Open && (ZoneOf(Index - 1) == EZone::Wall || ZoneOf(Index + 1) == EZone::Wall);
			// The way across the river here, along the surface.
			FVector AlongLine = Points[FMath::Min(Index + 1, Num - 1)] - Points[FMath::Max(Index - 1, 0)];
			AlongLine -= Up * FVector::DotProduct(AlongLine, Up);
			const FVector Across = FVector::CrossProduct(Up, AlongLine.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::ForwardVector));
			const double Floor = Floors.IsValidIndex(Index) ? Floors[Index] : 0.0;
			const int32 CoreSteps = FMath::Max(1, FMath::CeilToInt32(Floor / FMath::Max(VoxelSize, 1.0)));
			const int32 NumSteps = bWallCore ? CoreSteps : Steps;
			double Lowest = TNumericLimits<double>::Max();
			for (int32 Step = 0; Step <= NumSteps; ++Step)
			{
				const double Distance = bWallCore ? Floor * Step / CoreSteps : Floor + BankWidth * Step / Steps;
				for (const double Side : { -1.0, 1.0 })
				{
					FVector Place = Points[Index] + Across * (Side * Distance);
					if (bPlanet)
					{
						Place = Place.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, Up);
					}
					if (bZoned && Zone == EZone::Open && !bRim && (*OnRavine)(Place))
					{
						// Off a ravine the ground inside one (its wall, its floor) is not this reach's bank.
						continue;
					}
					double Bank = Ground(Place);
					const double Level = BodyLevel(Place, Bank);
					if (!FMath::IsNaN(Level))
					{
						Bank = FMath::Max(Bank, Level + BankMargin);
					}
					Lowest = FMath::Min(Lowest, Bank);
				}
			}
			// Zoned, every sample on a ravine: the vertex's own ground is its bank.
			OutBankGround.Add(!bZoned || Lowest < TNumericLimits<double>::Max() ? Lowest : OwnGround());
		}
	}
}

void FVoxelRiverCourse::ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
	double BankMargin, TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
	TArray<double>& OutBankGround)
{
	VoxelRiverCoursePrivate::ReadBanks(Points, Ups, Floors, BankWidth, VoxelSize, BankMargin, nullptr, nullptr, FVoxelRiverCourse::ERavineBankRules::Mended, Ground, BodyLevel, OutBankGround);
}

void FVoxelRiverCourse::ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
	double BankMargin, TConstArrayView<FVoxelConditioningLineShape::ERiverProfileZone> Zones, TFunctionRef<bool(const FVector& Place)> OnRavine,
	ERavineBankRules Rules, TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
	TArray<double>& OutBankGround)
{
	VoxelRiverCoursePrivate::ReadBanks(Points, Ups, Floors, BankWidth, VoxelSize, BankMargin, &Zones, &OnRavine, Rules, Ground, BodyLevel, OutBankGround);
}
