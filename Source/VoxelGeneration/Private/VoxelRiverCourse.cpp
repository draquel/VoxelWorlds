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
	 */
	static void ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
		double BankMargin, const TConstArrayView<EZone>* Zones, const TFunctionRef<bool(const FVector& Place)>* OnRavine,
		TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
		TArray<double>& OutBankGround)
	{
		const bool bZoned = Zones && OnRavine;
		const int32 Num = Points.Num();
		const bool bPlanet = Ups.Num() >= Num && Num > 0;
		OutBankGround.Reset(Num);
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32(BankWidth / FMath::Max(VoxelSize, 1.0)));
		for (int32 Index = 0; Index < Num; ++Index)
		{
			const EZone Zone = bZoned && Zones->IsValidIndex(Index) ? (*Zones)[Index] : EZone::Open;
			const FVector Up = bPlanet ? Ups[Index] : FVector::UpVector;
			const auto OwnGround = [&]() { return Ground(bPlanet ? Points[Index].GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, Up) : Points[Index]); };
			if (Zone == EZone::Wall)
			{
				// On a wall no bank is read: across a line that does not run straight down the wall one bank is the wall further down.
				OutBankGround.Add(OwnGround());
				continue;
			}
			// The way across the river here, along the surface.
			FVector AlongLine = Points[FMath::Min(Index + 1, Num - 1)] - Points[FMath::Max(Index - 1, 0)];
			AlongLine -= Up * FVector::DotProduct(AlongLine, Up);
			const FVector Across = FVector::CrossProduct(Up, AlongLine.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::ForwardVector));
			const double Floor = Floors.IsValidIndex(Index) ? Floors[Index] : 0.0;
			double Lowest = TNumericLimits<double>::Max();
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const double Distance = Floor + BankWidth * Step / Steps;
				for (const double Side : { -1.0, 1.0 })
				{
					FVector Place = Points[Index] + Across * (Side * Distance);
					if (bPlanet)
					{
						Place = Place.GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, Up);
					}
					if (bZoned && Zone == EZone::Open && (*OnRavine)(Place))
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
	VoxelRiverCoursePrivate::ReadBanks(Points, Ups, Floors, BankWidth, VoxelSize, BankMargin, nullptr, nullptr, Ground, BodyLevel, OutBankGround);
}

void FVoxelRiverCourse::ReadBanks(TConstArrayView<FVector> Points, TConstArrayView<FVector> Ups, TConstArrayView<double> Floors, double BankWidth, double VoxelSize,
	double BankMargin, TConstArrayView<FVoxelConditioningLineShape::ERiverProfileZone> Zones, TFunctionRef<bool(const FVector& Place)> OnRavine,
	TFunctionRef<double(const FVector& Place)> Ground, TFunctionRef<double(const FVector& Place, double GroundHeight)> BodyLevel,
	TArray<double>& OutBankGround)
{
	VoxelRiverCoursePrivate::ReadBanks(Points, Ups, Floors, BankWidth, VoxelSize, BankMargin, &Zones, &OnRavine, Ground, BodyLevel, OutBankGround);
}
