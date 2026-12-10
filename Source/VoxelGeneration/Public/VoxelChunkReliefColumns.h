// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

struct FVoxelNoiseGenerationRequest;
struct FVoxelChunkLineSegments;
struct FVoxelChunkValleyColumns;

/**
 * A chunk's keep weights for the 3D relief (the terrain variety plan), one per XY column of a heightmap chunk (X + Y *
 * ChunkSize): 0 where the relief is suppressed, 1 where nothing stands. What stands on the height takes the relief's
 * amplitude to 0 there: a conditioning zone (a POI's pad), a conditioning line (a road), a valley's floor, a lake or a
 * river reach and the margin around it. Built once a chunk on the CPU from the chunk forms of each (the request's zones,
 * the chunk's line segments and valley columns, the request's water bodies), at the positions FVoxelColumnHeights gives
 * its columns (X x VoxelSize, Y x VoxelSize from the chunk's origin); FVoxelRelief3D::KeepAt gives the same weight at a
 * point from the point forms.
 */
struct VOXELGENERATION_API FVoxelChunkReliefColumns
{
	/** Empty when the relief is off or every column of the chunk is 1 (the generators then read 1). */
	TArray<float> Keep;

	/**
	 * From the request's zones, line segments, valley segments and water bodies, on the request's columns (as
	 * FVoxelChunkWaterColumns builds its rows). Builds the chunk's line segments and valley columns itself.
	 * @param Request The chunk's generation request
	 * @param Out Reset and filled
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkReliefColumns& Out);

	/**
	 * Build, from the chunk's line segments and valley columns already built from the same request (FVoxelColumnHeights
	 * builds them for the height).
	 * @param Request The chunk's generation request
	 * @param LineSegments The chunk's line segments (FVoxelChunkLineSegments::Build; empty with no line)
	 * @param ValleyColumns The chunk's valley columns (FVoxelChunkValleySegments::EvaluateColumns; empty with no valley)
	 * @param Out Reset and filled
	 */
	static void Build(const FVoxelNoiseGenerationRequest& Request, const FVoxelChunkLineSegments& LineSegments,
		const FVoxelChunkValleyColumns& ValleyColumns, FVoxelChunkReliefColumns& Out);

	/**
	 * @param Column The column's index, X + Y x ChunkSize
	 * @return The column's keep weight; 1 for an empty table
	 */
	float Get(int32 Column) const { return Keep.Num() > 0 ? Keep[Column] : 1.0f; }
};
