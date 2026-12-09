// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelColumnHeights.h"
#include "VoxelGeneration.h"
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelChunkValleySegments.h"
#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"

void FVoxelColumnHeights::Build(const FVoxelNoiseGenerationRequest& Request, const IVoxelWorldMode& WorldMode,
	const FVoxelBiomeSnapshot& BiomeSnapshot, FVoxelColumnHeights& Out)
{
	const int32 ChunkSize = Request.ChunkSize;
	Out.ChunkSize = ChunkSize;
	Out.Heights.Reset();
	Out.Continentalness.Reset();
	// Filled by the steep-face density (the terrain variety plan, task 5); empty until then whatever the request's flag.
	Out.SlopeDivisors.Reset();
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
	// the count test.
	if (Request.Conditioning.Lines.Num() > 0)
	{
		FVoxelChunkLineSegments LineSegments;
		FVoxelChunkLineSegments::Build(Request, LineSegments);
		LineSegments.EvaluateColumns(ChunkSize, VoxelSize, Out.LineColumns);
	}
	const bool bLines = !Out.LineColumns.IsEmpty();
	// The valleys (the valleys plan, section 6.2): each column's (weight, floor) entries, applied to the column's natural
	// height after the island's falloff and before the lines, as the shader does (Valleys.ush)
	FVoxelChunkValleyColumns ValleyColumns;
	if (Request.Valleys.IsValid())
	{
		FVoxelChunkValleySegments ValleySegments;
		FVoxelChunkValleySegments::Build(Request, ValleySegments);
		ValleySegments.EvaluateColumns(ChunkSize, VoxelSize, ValleyColumns);
	}
	const bool bValleys = !ValleyColumns.IsEmpty();
	const bool bZones = Request.Conditioning.Zones.Num() > 0;

	const int32 NumColumns = ChunkSize * ChunkSize;
	Out.Heights.SetNumUninitialized(NumColumns);
	Out.Continentalness.SetNumUninitialized(NumColumns);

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

			// Sample 2D noise at X,Y (Z=0 for heightmap)
			const float NoiseValue = FInfinitePlaneWorldMode::SampleTerrainNoise2D(
				WorldPos.X, WorldPos.Y, Request.NoiseParams);

			// Continentalness height modulation, shared with the analytic surface query (the modes' own height) so spawn,
			// nav and POI placement match this generated surface. The sampled continentalness is kept for the biome blend.
			float Continentalness = 0.0f;
			const FWorldModeTerrainParams EffectiveParams =
				FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams(
					WorldPos.X, WorldPos.Y, TerrainParams,
					Request.NoiseParams, &BiomeSnapshot, Continentalness);

			// The terrain height from the noise (with the modulated params); the island's edge falloff composes on it
			// (FIslandBowlWorldMode::ComposeTerrainHeight), as its analytic height does.
			float TerrainHeight = FInfinitePlaneWorldMode::NoiseToTerrainHeight(
				NoiseValue, EffectiveParams);
			if (IslandParams)
			{
				TerrainHeight = FIslandBowlWorldMode::ComposeTerrainHeight(
					WorldPos.X, WorldPos.Y, TerrainHeight, *IslandParams);
			}
			if (bValleys)
			{
				TerrainHeight = ValleyColumns.Apply(X + Y * ChunkSize, TerrainHeight);
			}

			// Phase 6c: blend the natural height toward the chunk's terrain conditioning (level along lines, flatten under
			// POIs / claims): the lines' blends at this column, then the zones.
			if (bLines)
			{
				TerrainHeight = Out.LineColumns.Apply(X + Y * ChunkSize, TerrainHeight);
			}
			if (bZones)
			{
				TerrainHeight = Request.Conditioning.ApplyZonesToHeight(WorldPos.X, WorldPos.Y, TerrainHeight);
			}

			Out.Heights[X + Y * ChunkSize] = TerrainHeight;
			Out.Continentalness[X + Y * ChunkSize] = Continentalness;
		}
	}
}
