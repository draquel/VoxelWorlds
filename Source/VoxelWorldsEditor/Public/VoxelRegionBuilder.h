// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ChunkRenderData.h"
#include "VoxelScatterTypes.h"

class UVoxelMaterialAtlas;
class UVoxelWorldConfiguration;

/** What FVoxelRegionBuilder builds: a rectangle of chunk columns of a world, all the layers its ground crosses. */
struct FVoxelRegionRequest
{
	/** The world: an infinite plane or an island, Dual Contouring, no caves, hydrology or 3D relief */
	const UVoxelWorldConfiguration* Configuration = nullptr;

	/** The world's atlas, whose slope rock the plants' placement reads; null: the voxels' own materials */
	const UVoxelMaterialAtlas* Atlas = nullptr;

	/** Chunk columns (X, Y), the maximum exclusive */
	FIntRect Columns;

	/** Place the scatter configuration's plants */
	bool bPlants = true;

	/** Leave out the plant types whose own cull distance is shorter than this, in uu */
	float MinPlantCullDistance = 0.0f;
};

/** A built block of chunks. */
struct FVoxelRegion
{
	/** World position of the region's minimum corner in X and Y, at the bottom of chunk layer 0 */
	FVector Origin = FVector::ZeroVector;

	/** Each chunk's own mesh, positions local to the chunk's corner; an empty mesh where no surface crosses it */
	TMap<FIntVector, FChunkMeshData> Chunks;

	/** The seams each chunk owns (its +X, +Y and +Z sides), as one mesh, positions local to the owner's corner */
	TMap<FIntVector, FChunkMeshData> Seams;

	/** Each chunk's plants, at world positions */
	TMap<FIntVector, TArray<FScatterSpawnPoint>> Plants;

	/** The lowest and the highest vertex, world Z */
	FFloatInterval Ground = FFloatInterval(0.0f, 0.0f);

	/** The chunk column at Origin (its Z is 0) */
	FIntVector FirstColumn = FIntVector::ZeroValue;

	/** The size of a chunk, in uu */
	float ChunkWorldSize = 0.0f;

	/** @return Every chunk and seam as one mesh, positions relative to Origin */
	VOXELWORLDSEDITOR_API FChunkMeshData Merge() const;
};

/**
 * Builds a block of chunks outside the streaming, with the streaming's own CPU generator, Dual Contouring mesher, seam
 * meshes and scatter placement, at LOD 0. What it builds equals what the chunk manager and the scatter manager draw
 * there with no edits and no POI (VoxelWorlds.Editor.Region.MatchesStreamed). For editor tools and the chunk showcase.
 */
struct FVoxelRegionBuilder
{
	/**
	 * Build a region. Blocks the calling thread, the game thread; the chunks run on the workers.
	 *
	 * The layers come from IVoxelWorldMode::GetSurfaceRange, which samples a column five times: ground that leaves them
	 * is an error, never a hole. The seams on the region's +X and +Y sides are built too, from the chunks beyond, so two
	 * regions side by side meet.
	 *
	 * @param Request What to build
	 * @param Out Receives the region; empty on failure
	 * @param OutError Receives why it failed: the setting that is not supported, or the chunk
	 * @return Whether the region was built
	 */
	static VOXELWORLDSEDITOR_API bool Build(const FVoxelRegionRequest& Request, FVoxelRegion& Out, FString& OutError);
};
