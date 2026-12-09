// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelChunkLineSegments.h"

struct FVoxelNoiseGenerationRequest;
struct FVoxelBiomeSnapshot;
class IVoxelWorldMode;

/**
 * A chunk's columns on a heightmap world, worked out once before the voxel loop: index X + Y * ChunkSize.
 *
 * The heightmap generator (FVoxelCPUNoiseGenerator::GenerateChunkHeightmap) reads each column's height here instead of
 * evaluating it at every voxel: the height depends on (X, Y) alone. Build runs the same operations, in the same order
 * with the same operands, as the voxel loop ran them, so the voxels are unchanged (the terrain variety plan, task 3).
 */
struct VOXELGENERATION_API FVoxelColumnHeights
{
	/** The chunk's size in voxels along an axis; the arrays hold ChunkSize x ChunkSize columns */
	int32 ChunkSize = 0;
	/** The generated height: the natural height, the island's falloff, the valleys, the lines, the zones. */
	TArray<float> Heights;
	/** The continentalness the height sampled (the biome blend reuses it). */
	TArray<float> Continentalness;
	/** sqrt(1 + min(slope^2, 64)) a column; empty unless Request.bSlopeCorrectedDensity (Task 5). */
	TArray<float> SlopeDivisors;
	/** The lines' columns: the loop reads their Surfaces (the band, the caves' minimum depth). */
	FVoxelChunkLineColumns LineColumns;

	/**
	 * Works out a chunk's columns: per column the 2D terrain noise, the continentalness' modulation, the island's edge
	 * falloff, the valleys, the conditioning lines and the zones, as the heightmap generator applies them.
	 * @param Request The chunk's generation request (its chunk, voxel size, noise, valleys and conditioning)
	 * @param WorldMode The heightmap world mode generation made for the request (InfinitePlane or IslandBowl); its
	 *        terrain parameters, and the island's, are read
	 * @param BiomeSnapshot The continentalness snapshot of the request's biomes (FVoxelBiomeSnapshot::FromConfig)
	 * @param Out The columns; on a planet world mode, logged as an error and left empty
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, const IVoxelWorldMode& WorldMode,
		const FVoxelBiomeSnapshot& BiomeSnapshot, FVoxelColumnHeights& Out);
};
