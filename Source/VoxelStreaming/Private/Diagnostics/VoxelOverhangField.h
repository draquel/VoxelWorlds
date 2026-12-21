// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The terrain's field the cliff and overhang survey's walks read (voxel.World.Relief.Overhangs, VoxelOverhangConsole.cpp),
// in a header of its own so voxel.World.Caves.RouteCheck (VoxelCaveRouteCheckConsole.cpp) reads a walk file's world as
// the survey did.

#include "CoreMinimal.h"
#include "IVoxelWorldMode.h"
#include "VoxelData.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "Containers/Map.h"

#if !UE_BUILD_SHIPPING

namespace VoxelOverhangConsole
{
	/**
	 * The terrain's field over one walk's lattice: a cell is open where its centre lies over its column's relief top (air
	 * by the top's definition), else where FVoxelSurfaceQuery::GenerateVoxelAt with no caves and no cave entrances is not
	 * solid. The water is read apart (IsWet): the walk takes a wet cell as neither open nor a floor nor a roof
	 * (FVoxelOverhangSurvey::FindWalkUnder with IsWet). Cells are offsets of Grid from Origin, the start cell's centre. Single-threaded.
	 */
	struct FField
	{
		const IVoxelWorldMode& Mode;
		const UVoxelWorldConfiguration& Config;
		const FVoxelNoiseParams& Noise;
		const FVoxelConditioning* Conditioning = nullptr;
		const FVoxelWaterLevels& Water;
		FVector Origin = FVector::ZeroVector;
		double Grid = 25.0;
		TMap<FIntPoint, float> Tops;

		FField(const IVoxelWorldMode& InMode, const UVoxelWorldConfiguration& InConfig, const FVoxelNoiseParams& InNoise,
			const FVoxelConditioning* InConditioning, const FVoxelWaterLevels& InWater)
			: Mode(InMode), Config(InConfig), Noise(InNoise), Conditioning(InConditioning), Water(InWater) {}

		/** @return A cell's centre, world position */
		FVector PositionOf(const FIntVector& Cell) const
		{
			return Origin + FVector(Cell) * Grid;
		}

		/**
		 * @param X World X
		 * @param Y World Y
		 * @return The relief's top of the column at (X, Y), world Z, as the survey reads a lattice column's top
		 */
		float TopAt(double X, double Y) const
		{
			return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Config.VoxelSize, Noise, Conditioning, Water, Config.WorldOrigin.Z).Z;
		}

		/** @return The relief's top of a cell's column, world Z, computed once */
		float TopOf(const FIntVector& Cell)
		{
			const FIntPoint Key(Cell.X, Cell.Y);
			if (const float* Known = Tops.Find(Key))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			return Tops.Add(Key, TopAt(At.X, At.Y));
		}

		/** @return Whether a cell's centre lies under a water surface */
		bool IsWet(const FIntVector& Cell) const
		{
			FVoxelWaterSample Sample;
			const FVector At = PositionOf(Cell);
			return Water.Sample(At, Sample) && Sample.bWater && Sample.SurfaceLevel > At.Z;
		}

		/** @return Whether a cell is open by the rock's field, the water not read (the walk's search caches the answers) */
		bool IsOpen(const FIntVector& Cell)
		{
			const FVector At = PositionOf(Cell);
			if (At.Z > TopOf(Cell))
			{
				return true;
			}
			return !FVoxelSurfaceQuery::GenerateVoxelAt(Mode, At, Config.VoxelSize, Noise, Conditioning, nullptr, Water, Config.bEnableBiomes, -1,
				nullptr, 0.0f, nullptr).IsSolid();
		}
	};
}

#endif // !UE_BUILD_SHIPPING
