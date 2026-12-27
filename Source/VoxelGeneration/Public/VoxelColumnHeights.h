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
 * with the same operands, as the voxel loop ran them, so the voxels are unchanged.
 */
struct VOXELGENERATION_API FVoxelColumnHeights
{
	/** The chunk's size in voxels along an axis; the arrays hold ChunkSize x ChunkSize columns */
	int32 ChunkSize = 0;
	/** The generated height: the natural height, the island's falloff, the valleys, the lines, the zones. */
	TArray<float> Heights;
	/** The continentalness the height sampled (the biome blend reuses it). */
	TArray<float> Continentalness;
	/** The erosion the height sampled (FInfinitePlaneWorldMode::SampleErosion; 0 with the field off). */
	TArray<float> Erosion;
	/**
	 * The steep-face density's divisor a column (FVoxelTerrainShape::SlopeDivisor of its four neighbours' heights, the
	 * margin's at the chunk's border): the generator divides the column's signed distances by it. Empty unless
	 * Request.bSlopeCorrectedDensity.
	 */
	TArray<float> SlopeDivisors;
	/** A column's height gradient, ((X+ - X-) / (2 * VoxelSize), (Y+ - Y-) / (2 * VoxelSize)), unclamped; empty unless Request.Relief3D.bEnabled. */
	TArray<FVector2f> HeightGradients;
	/**
	 * Relief.Amplitude * RegionMask * SlopeWeight(|HeightGradient|) * SeaKeep * Keep, a column, Keep the chunk's keep
	 * weight there (FVoxelChunkReliefColumns: its zones, lines, valleys and water bodies); empty unless Request.Relief3D.bEnabled.
	 */
	TArray<float> ReliefAmplitudes;
	/**
	 * The depth, uu, a column a ravine cuts adds to the depth its material's layer is chosen by (D240;
	 * VoxelValleyCarve::RavineMaterialShift, from the column's height after the zones): 0 off a ravine and on its floor.
	 * Empty when no ravine piece reaches the chunk's columns.
	 */
	TArray<float> RavineMaterialShift;

	/** The sides of MarginHeights, in its order */
	enum class EMargin : int32
	{
		XMinus = 0,
		XPlus = 1,
		YMinus = 2,
		YPlus = 3,
	};

	/**
	 * The heights of the columns one voxel outside the chunk, which its border columns' divisors and height gradients read;
	 * empty unless Request.bSlopeCorrectedDensity or Request.Relief3D.bEnabled. ChunkSize a side, the sides in EMargin's
	 * order: X = -1 and X = ChunkSize (each at Y 0 to ChunkSize - 1), then Y = -1 and Y = ChunkSize (each at X 0 to
	 * ChunkSize - 1); MarginIndex. Each is the height the neighbouring chunk's Build stores for that column, bit for bit
	 * where no line or valley reaches it (theirs are evaluated in each chunk's own frame).
	 */
	TArray<float> MarginHeights;
	/** The lines' columns: the loop reads their Surfaces (the band, the caves' minimum depth). */
	FVoxelChunkLineColumns LineColumns;

	/**
	 * @param Side The side of the chunk
	 * @param Along The column's index along the side: its Y on an X side, its X on a Y side
	 * @return The column's index in MarginHeights
	 */
	int32 MarginIndex(EMargin Side, int32 Along) const { return static_cast<int32>(Side) * ChunkSize + Along; }

	/**
	 * Works out a chunk's columns: per column the 2D terrain noise, the continentalness' and the erosion's modulation, the island's edge
	 * falloff, the valleys, the conditioning lines and the zones, as the heightmap generator applies them.
	 * @param Request The chunk's generation request (its chunk, voxel size, noise, valleys and conditioning)
	 * @param WorldMode The heightmap world mode generation made for the request (InfinitePlane or IslandBowl); its
	 *        terrain parameters, and the island's, are read
	 * @param BiomeSnapshot The continentalness snapshot of the request's biomes (FVoxelBiomeSnapshot::FromConfig)
	 * @param Out The columns; on a planet world mode, logged as an error and left empty. With the request's
	 *        bSlopeCorrectedDensity also the margin's heights and each column's slope divisor; with its relief the
	 *        margin's heights and each column's gradient and amplitude
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, const IVoxelWorldMode& WorldMode,
		const FVoxelBiomeSnapshot& BiomeSnapshot, FVoxelColumnHeights& Out);
};
