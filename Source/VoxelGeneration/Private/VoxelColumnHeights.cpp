// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelColumnHeights.h"
#include "VoxelGeneration.h"
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelChunkReliefColumns.h"
#include "VoxelTerrainShape.h"
#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"

namespace VoxelColumnHeightsPrivate
{
	/**
	 * The height of one column, every step but the valleys and the lines, in one place for the chunk's columns and the
	 * margin's: the 2D terrain noise, the continentalness' modulation, the height from the noise, the island's edge
	 * falloff, then the caller's valleys and lines (the chunk's columns read their per-column tables, the margin the
	 * segment lists' point forms), then the zones. A step added to a column's height goes here, so the margin's heights
	 * stay the neighbouring chunks' own.
	 */
	struct FColumnPipeline
	{
		const FVoxelNoiseGenerationRequest& Request;
		const FWorldModeTerrainParams& TerrainParams;
		const FIslandBowlParams* IslandParams;
		const FVoxelBiomeSnapshot& BiomeSnapshot;
		bool bZones;

		/**
		 * @param WorldPos The column's world position (its Z is not read)
		 * @param OutContinentalness The continentalness the height sampled
		 * @param OutErosion The erosion the height sampled
		 * @param ValleysAndLines float(float Height): the valleys and the lines applied to the height after the island's falloff
		 * @return The column's generated height
		 */
		template <typename FuncType>
		FORCEINLINE float Height(const FVector& WorldPos, float& OutContinentalness, float& OutErosion, FuncType&& ValleysAndLines) const
		{
			// The column's natural height, shared with the analytic surface query (the modes' own height) so spawn,
			// nav and POI placement match this generated surface. The sampled continentalness and erosion are kept for
			// the biome blend; the island's edge falloff composes on the height (FIslandBowlWorldMode::ComposeTerrainHeight),
			// as its analytic height does.
			const FVoxelTerrainColumnSample Column = FInfinitePlaneWorldMode::SampleTerrainColumn(
				WorldPos.X, WorldPos.Y, TerrainParams, Request.NoiseParams, &BiomeSnapshot);
			const float Continentalness = Column.Continentalness;
			float TerrainHeight = Column.Height;
			if (IslandParams)
			{
				TerrainHeight = FIslandBowlWorldMode::ComposeTerrainHeight(
					WorldPos.X, WorldPos.Y, TerrainHeight, *IslandParams);
			}

			// The valleys, then the conditioning lines' blends (level along lines)
			TerrainHeight = ValleysAndLines(TerrainHeight);

			// Then the zones (flatten under POIs / claims)
			if (bZones)
			{
				TerrainHeight = Request.Conditioning.ApplyZonesToHeight(WorldPos.X, WorldPos.Y, TerrainHeight);
			}
			OutContinentalness = Continentalness;
			OutErosion = Column.Erosion;
			return TerrainHeight;
		}
	};
}

void FVoxelColumnHeights::Build(const FVoxelNoiseGenerationRequest& Request, const IVoxelWorldMode& WorldMode,
	const FVoxelBiomeSnapshot& BiomeSnapshot, FVoxelColumnHeights& Out)
{
	const int32 ChunkSize = Request.ChunkSize;
	Out.ChunkSize = ChunkSize;
	Out.Heights.Reset();
	Out.Continentalness.Reset();
	Out.Erosion.Reset();
	// Filled at the end with the steep-face density's flag (the gradients and amplitudes with the relief); empty without,
	// and on every early return.
	Out.SlopeDivisors.Reset();
	Out.HeightGradients.Reset();
	Out.ReliefAmplitudes.Reset();
	Out.RavineMaterialShift.Reset();
	Out.MarginHeights.Reset();
	Out.LineColumns = FVoxelChunkLineColumns();

	const EWorldMode ModeType = WorldMode.GetWorldModeType();
	if (ModeType != EWorldMode::InfinitePlane && ModeType != EWorldMode::IslandBowl)
	{
		UE_LOG(LogVoxelGeneration, Error, TEXT("FVoxelColumnHeights::Build: world mode %d is not a heightmap world; no columns built"),
			static_cast<int32>(ModeType));
		return;
	}

	// The plane's and the island's heights differ only in the island's edge falloff, composed on the base height.
	const FWorldModeTerrainParams& TerrainParams = ModeType == EWorldMode::IslandBowl
		? static_cast<const FIslandBowlWorldMode&>(WorldMode).GetTerrainParams()
		: static_cast<const FInfinitePlaneWorldMode&>(WorldMode).GetTerrainParams();
	const FIslandBowlParams* IslandParams = ModeType == EWorldMode::IslandBowl
		? &static_cast<const FIslandBowlWorldMode&>(WorldMode).GetIslandParams()
		: nullptr;

	// Always at the base VoxelSize: the LOD stride is applied during meshing, not generation.
	const float VoxelSize = Request.VoxelSize;
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();

	// The lines: the chunk's segment list (the floats the GPU uploads), evaluated once per column: each column's blends of
	// the height and the surface the lines leave there (the band, the caves' minimum depth). A chunk no line reaches pays
	// the count test. The list is kept for the margin columns (below), which take its point form.
	FVoxelChunkLineSegments LineSegments;
	if (Request.Conditioning.Lines.Num() > 0)
	{
		FVoxelChunkLineSegments::Build(Request, LineSegments);
		LineSegments.EvaluateColumns(ChunkSize, VoxelSize, Out.LineColumns);
	}
	const bool bLines = !Out.LineColumns.IsEmpty();
	// The valleys (the valleys plan, section 6.2): each column's (weight, floor) entries, applied to the column's natural
	// height after the island's falloff and before the lines, as the shader does (Valleys.ush). The list is kept for the
	// margin columns too.
	FVoxelChunkValleySegments ValleySegments;
	FVoxelChunkValleyColumns ValleyColumns;
	if (Request.Valleys.IsValid())
	{
		FVoxelChunkValleySegments::Build(Request, ValleySegments);
		ValleySegments.EvaluateColumns(ChunkSize, VoxelSize, ValleyColumns);
	}
	const bool bValleys = !ValleyColumns.IsEmpty();
	// A ravine's wall reads the depth under the ground it was cut from (D240): with a ravine entry in any column, each
	// column keeps the valleys' height, the ravines' cut and the deepest piece's weight, and its shift is worked out from
	// its height after the zones. A chunk no ravine piece reaches keeps no shift.
	const bool bRavines = bValleys && ValleyColumns.RavineFirst.Num() > 0;
	const VoxelColumnHeightsPrivate::FColumnPipeline Pipeline{ Request, TerrainParams, IslandParams, BiomeSnapshot,
		Request.Conditioning.Zones.Num() > 0 };

	const int32 NumColumns = ChunkSize * ChunkSize;
	Out.Heights.SetNumUninitialized(NumColumns);
	Out.Continentalness.SetNumUninitialized(NumColumns);
	Out.Erosion.SetNumUninitialized(NumColumns);
	if (bRavines)
	{
		Out.RavineMaterialShift.SetNumUninitialized(NumColumns);
	}

	for (int32 Y = 0; Y < ChunkSize; ++Y)
	{
		for (int32 X = 0; X < ChunkSize; ++X)
		{
			// The column's world position, as the voxel loop forms a voxel's (its X and Y do not depend on Z)
			const FVector WorldPos = ChunkWorldPos + FVector(
				X * VoxelSize,
				Y * VoxelSize,
				0.0f
			);
			const int32 Column = X + Y * ChunkSize;
			float Continentalness = 0.0f;
			float Erosion = 0.0f;
			float Carved = 0.0f, RavineCut = 0.0f, RavineWeight = 0.0f;
			// The valleys' and the lines' per-column tables
			Out.Heights[Column] = Pipeline.Height(WorldPos, Continentalness, Erosion, [&](float TerrainHeight)
			{
				if (bRavines)
				{
					TerrainHeight = ValleyColumns.ApplyKeepingRavine(Column, TerrainHeight, Carved, RavineCut, RavineWeight);
				}
				else if (bValleys)
				{
					TerrainHeight = ValleyColumns.Apply(Column, TerrainHeight);
				}
				if (bLines)
				{
					TerrainHeight = Out.LineColumns.Apply(Column, TerrainHeight);
				}
				return TerrainHeight;
			});
			Out.Continentalness[Column] = Continentalness;
			Out.Erosion[Column] = Erosion;
			if (bRavines)
			{
				// After the lines and the zones: the part of the cut still open at the column's final height
				Out.RavineMaterialShift[Column] = VoxelValleyCarve::RavineMaterialShift(RavineWeight, RavineCut, Carved, Out.Heights[Column]);
			}
		}
	}

	// The margin columns are read by the steep-face density's divisors and by the relief's height gradient: a block world has
	// the relief without the density (D435)
	if (!Request.bSlopeCorrectedDensity && !Request.Relief3D.bEnabled)
	{
		return;
	}

	// The steep-face density: each column's slope divisor from its four neighbours' heights, and the relief's gradient from
	// the same. A chunk's border columns read the columns one voxel outside it (the margin), worked out by the same
	// pipeline, with the valleys' and the lines' point forms at the column's offset from this chunk's origin (their lists
	// were gathered one voxel wider with the flag or the relief).
	const float ChunkWorldSize = ChunkSize * VoxelSize;
	auto MarginHeight = [&](const FIntVector& NeighbourOffset, int32 NeighbourX, int32 NeighbourY, int32 X, int32 Y) -> float
	{
		// The column's world position as the neighbouring chunk forms it, its origin (GetChunkWorldPosition's expression)
		// plus its own column times the voxel size, so the noise and the zones read the same doubles as the neighbour's
		// Build: from this chunk's origin, -1 x VoxelSize and (ChunkSize - 1) x VoxelSize from the neighbour's can round
		// apart in float at a voxel size whose multiples are not floats.
		const FVector NeighbourOrigin = Request.WorldOrigin + FVector(Request.ChunkCoord + NeighbourOffset) * ChunkWorldSize;
		const FVector WorldPos = NeighbourOrigin + FVector(
			NeighbourX * VoxelSize,
			NeighbourY * VoxelSize,
			0.0f
		);
		// The segment lists are in this chunk's frame: the column's offset from its origin, as EvaluateColumns forms it.
		const FVector3f Point(static_cast<float>(X) * VoxelSize, static_cast<float>(Y) * VoxelSize, 0.0f);
		float Continentalness = 0.0f;
		float Erosion = 0.0f;
		return Pipeline.Height(WorldPos, Continentalness, Erosion, [&](float TerrainHeight)
		{
			if (!ValleySegments.IsEmpty())
			{
				TerrainHeight = ValleySegments.Apply(Point, TerrainHeight);
			}
			if (LineSegments.Num() > 0 && LineSegments.MayReach(Point))
			{
				TerrainHeight = LineSegments.Apply(Point, TerrainHeight);
			}
			return TerrainHeight;
		});
	};

	Out.MarginHeights.SetNumUninitialized(4 * ChunkSize);
	for (int32 I = 0; I < ChunkSize; ++I)
	{
		Out.MarginHeights[Out.MarginIndex(EMargin::XMinus, I)] = MarginHeight(FIntVector(-1, 0, 0), ChunkSize - 1, I, -1, I);
		Out.MarginHeights[Out.MarginIndex(EMargin::XPlus, I)] = MarginHeight(FIntVector(1, 0, 0), 0, I, ChunkSize, I);
		Out.MarginHeights[Out.MarginIndex(EMargin::YMinus, I)] = MarginHeight(FIntVector(0, -1, 0), I, ChunkSize - 1, I, -1);
		Out.MarginHeights[Out.MarginIndex(EMargin::YPlus, I)] = MarginHeight(FIntVector(0, 1, 0), I, 0, I, ChunkSize);
	}

	// The divisors are the steep-face density's alone: without the flag they stay empty and the voxel loop takes the
	// vertical distance
	const bool bSlopeDivisors = Request.bSlopeCorrectedDensity;
	if (bSlopeDivisors)
	{
		Out.SlopeDivisors.SetNumUninitialized(NumColumns);
	}
	const bool bRelief = Request.Relief3D.bEnabled;
	// What stands on the height keeps the relief off it: each column's keep weight, from the line segments and the valley
	// columns built above for the height
	FVoxelChunkReliefColumns ReliefKeep;
	if (bRelief)
	{
		Out.HeightGradients.SetNumUninitialized(NumColumns);
		Out.ReliefAmplitudes.SetNumUninitialized(NumColumns);
		FVoxelChunkReliefColumns::Build(Request, LineSegments, ValleyColumns, ReliefKeep);
	}
	for (int32 Y = 0; Y < ChunkSize; ++Y)
	{
		for (int32 X = 0; X < ChunkSize; ++X)
		{
			const int32 Column = X + Y * ChunkSize;
			const float HeightXMinus = X > 0 ? Out.Heights[Column - 1] : Out.MarginHeights[Out.MarginIndex(EMargin::XMinus, Y)];
			const float HeightXPlus = X < ChunkSize - 1 ? Out.Heights[Column + 1] : Out.MarginHeights[Out.MarginIndex(EMargin::XPlus, Y)];
			const float HeightYMinus = Y > 0 ? Out.Heights[Column - ChunkSize] : Out.MarginHeights[Out.MarginIndex(EMargin::YMinus, X)];
			const float HeightYPlus = Y < ChunkSize - 1 ? Out.Heights[Column + ChunkSize] : Out.MarginHeights[Out.MarginIndex(EMargin::YPlus, X)];
			if (bSlopeDivisors)
			{
				Out.SlopeDivisors[Column] = FVoxelTerrainShape::SlopeDivisor(HeightXMinus, HeightXPlus, HeightYMinus, HeightYPlus, VoxelSize);
			}
			if (bRelief)
			{
				// The unclamped central difference; the amplitude is the setting's, weighted by the region, the slope, the sea
				// and what stands on the height.
				const FVector2f Gradient((HeightXPlus - HeightXMinus) / (2.0f * VoxelSize), (HeightYPlus - HeightYMinus) / (2.0f * VoxelSize));
				Out.HeightGradients[Column] = Gradient;
				const FVector3f Offset(static_cast<float>(X) * VoxelSize, static_cast<float>(Y) * VoxelSize, 0.0f);
				Out.ReliefAmplitudes[Column] = Request.Relief3D.Amplitude
					* FVoxelRelief3D::RegionMask(Request.Relief3D, ChunkWorldPos, Offset)
					* FVoxelRelief3D::SlopeWeight(Request.Relief3D, Gradient.Size())
					* FVoxelRelief3D::SeaKeep(Request.Relief3D, Out.Heights[Column], Request.bEnableWaterLevel, Request.WaterLevel)
					* ReliefKeep.Get(Column);
			}
		}
	}
}
