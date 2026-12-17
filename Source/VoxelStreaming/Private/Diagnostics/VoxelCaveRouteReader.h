// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The open rule voxel.World.Caves.Route searches with (VoxelCaveRouteConsole.cpp), in a header of its own so the
// streaming tests can ask it cell by cell (VoxelWorlds.Streaming.CaveRoute.OpenRule).

#include "CoreMinimal.h"
#include "IVoxelWorldMode.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"

namespace VoxelCaveRouteConsole
{
	/** A column of the lattice: its generated ground and whether water stands over it */
	struct FColumn
	{
		/** World Z of the generated ground: the relief's top on a column with relief, else the generated height */
		double Ground = 0.0;
		/** A water body's surface stands over the ground */
		bool bWet = false;
	};

	/**
	 * The world's open rule over the route's lattice, with every piece the single-voxel reader takes gathered once for
	 * the search's box: a cell is open when the reader's voxel at its centre is not solid, the centre lies more than one
	 * voxel under its column's generated ground, at or above the world's floor (a world with an underground depth), and,
	 * dry, its column has no water over the ground. Cells are lattice indices from the world's origin, Grid apart; each
	 * cell's answer and each column are cached.
	 */
	struct FReader
	{
		const IVoxelWorldMode& WorldMode;
		FVoxelNoiseParams Noise;
		float VoxelSize = 100.0f;
		bool bEnableBiomes = false;
		const UVoxelCaveConfiguration* Caves = nullptr;
		TSharedPtr<const FVoxelCaveEntrances> Entrances;
		FVoxelConditioning Conditioning;
		FVoxelWaterLevels Water;
		FVector Origin = FVector::ZeroVector;
		double Grid = 75.0;
		double FloorZ = -TNumericLimits<double>::Max();
		bool bDry = true;
		TMap<FIntPoint, FColumn> Columns;
		TMap<FIntVector, bool> Open;

		explicit FReader(const IVoxelWorldMode& InWorldMode) : WorldMode(InWorldMode) {}

		/** @return The world position of a cell's centre */
		FVector PositionOf(const FIntVector& Cell) const
		{
			return Origin + FVector(Cell) * Grid;
		}

		/** @return The cell whose centre is nearest a world position */
		FIntVector CellOf(const FVector& Position) const
		{
			const FVector G = (Position - Origin) / Grid;
			return FIntVector(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
		}

		/** @return The gathered conditioning, or null when there is none */
		const FVoxelConditioning* ConditioningOrNull() const
		{
			return Conditioning.IsEmpty() ? nullptr : &Conditioning;
		}

		/** @return The column a cell stands in, computed once */
		const FColumn& ColumnOf(const FIntVector& Cell)
		{
			const FIntPoint Key(Cell.X, Cell.Y);
			if (const FColumn* Known = Columns.Find(Key))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			FColumn Column;
			float Height = 0.0f;
			const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(WorldMode, At.X, At.Y, VoxelSize, Noise, ConditioningOrNull(), Water, &Height);
			Column.Ground = Amplitude > 0.0f
				? FVoxelSurfaceQuery::GetReliefTop(WorldMode, At.X, At.Y, VoxelSize, Noise, ConditioningOrNull(), Water, Origin.Z).Z
				: Height;
			FVoxelWaterSample Sample;
			Column.bWet = Water.Sample(FVector(At.X, At.Y, Column.Ground), Sample) && Sample.bWater && Sample.SurfaceLevel > Column.Ground;
			return Columns.Add(Key, Column);
		}

		/** @return A cell's depth under its column's generated ground, m */
		double DepthOf(const FIntVector& Cell)
		{
			return (ColumnOf(Cell).Ground - PositionOf(Cell).Z) / 100.0;
		}

		/** @return Whether a cell is open by the rule, computed once */
		bool IsOpen(const FIntVector& Cell)
		{
			if (const bool* Known = Open.Find(Cell))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			const FColumn& Column = ColumnOf(Cell);
			bool bOpen = At.Z < Column.Ground - VoxelSize && At.Z >= FloorZ && !(bDry && Column.bWet);
			if (bOpen)
			{
				bOpen = !FVoxelSurfaceQuery::GenerateVoxelAt(WorldMode, At, VoxelSize, Noise, ConditioningOrNull(), Caves, Water, bEnableBiomes, -1,
					nullptr, 0.0f, Entrances.Get()).IsSolid();
			}
			Open.Add(Cell, bOpen);
			return bOpen;
		}
	};
}
