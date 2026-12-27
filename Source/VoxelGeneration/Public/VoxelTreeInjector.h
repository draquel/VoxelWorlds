// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelCaveEntrances.h"
#include "VoxelData.h"
#include "VoxelTreeTypes.h"

struct FVoxelNoiseParams;
class IVoxelWorldMode;
class UVoxelBiomeConfiguration;

/**
 * One voxel tree as the injector places it (world modes review WM-C8, KC9): recomputed from the same seeded positions the
 * stamp uses, so gameplay can find and fell the tree whose voxels a chunk holds.
 */
struct FVoxelTreeInstance
{
	/** Global voxel coordinate of the trunk's lowest block (the ground's top voxel, which the trunk replaces). */
	FIntVector BaseVoxel = FIntVector::ZeroValue;

	/** Index into the templates the trees were placed with. */
	int32 TemplateIndex = INDEX_NONE;

	/** The tree's own seed (height and canopy variation). */
	uint32 Seed = 0;

	bool IsValid() const { return TemplateIndex != INDEX_NONE; }
};

/** One voxel a tree's stamp writes (FVoxelTreeInjector::CollectTreeVoxels). */
struct FVoxelTreeVoxel
{
	/** Global voxel coordinate (above WorldOrigin, in voxels). */
	FIntVector GlobalVoxel = FIntVector::ZeroValue;

	/** The material the stamp writes there (the template's trunk or leaf material). */
	uint8 MaterialID = 0;

	/** A trunk block (written over anything) rather than a leaf (written only over air or other trees' blocks). */
	bool bTrunk = false;
};

/**
 * Where no voxel tree is planted at the cave entrances of a block world (D435): the capsules scatter clears about the
 * mouths, gathered from the world's store (FVoxelCaveEntrances::GatherClearSegments).
 */
struct FVoxelTreeClearings
{
	/** The mouths' clear segments */
	TArray<FVoxelCaveEntranceClearSegment> Segments;

	/** How far from a segment no tree is planted, in world units: the entrance settings' ClearRadius (their feather is scatter's alone) */
	float Radius = 0.0f;

	/** @return Whether nothing is cleared */
	bool IsEmpty() const { return Segments.Num() == 0 || !(Radius > 0.0f); }

	/**
	 * @param X World X
	 * @param Y World Y
	 * @return Whether the position lies within the radius of a segment, the radius included
	 */
	bool IsClearedAt(double X, double Y) const
	{
		if (IsEmpty())
		{
			return false;
		}
		const double RadiusSquared = FMath::Square(static_cast<double>(Radius));
		return Segments.ContainsByPredicate([X, Y, RadiusSquared](const FVoxelCaveEntranceClearSegment& Segment)
		{
			return Segment.DistSquaredTo(FVector2D(X, Y)) <= RadiusSquared;
		});
	}
};

/**
 * Stamps voxel tree blocks into chunk VoxelData during generation.
 *
 * Deterministic: same seed + templates = same trees every time.
 * Cross-chunk safe: trees near chunk borders are computed by checking
 * neighboring chunk tree positions and only writing voxels within bounds.
 *
 * Thread Safety: All methods are stateless and thread-safe.
 *
 * @see FVoxelTreeTemplate
 */
class VOXELGENERATION_API FVoxelTreeInjector
{
public:
	/**
	 * Inject all trees that affect a given chunk.
	 *
	 * Computes tree positions for this chunk AND neighboring chunks (within tree extent range),
	 * then stamps tree blocks only within this chunk's voxel bounds.
	 * Tree positions are filtered by per-template placement rules (material, biome, slope, elevation).
	 * A tree whose base lies in this chunk is left out where the chunk has ground over the base; on a world with the 3D
	 * relief ComputeTreePositionsForChunk alone decides, so every chunk a tree reaches writes it or none does.
	 *
	 * @param ChunkCoord This chunk's coordinate
	 * @param ChunkSize Voxels per chunk edge
	 * @param VoxelSize World units per voxel
	 * @param WorldOrigin World origin offset
	 * @param WorldSeed World generation seed
	 * @param Templates Available tree templates
	 * @param NoiseParams Noise parameters for height sampling
	 * @param WorldMode World mode interface for height queries
	 * @param TreeDensity Trees per chunk (fractional = probability)
	 * @param BiomeConfig Biome configuration for material/biome queries (can be nullptr to skip biome filtering)
	 * @param bEnableWaterLevel Whether water level is active
	 * @param WaterLevel Water level height (trees below this are skipped)
	 * @param InOutVoxelData Voxel data to modify (must be ChunkSize^3 elements)
	 * @param Conditioning The conditioning over the chunk and the source chunks around it (GetSourceChunkRadius of them
	 *        each way), or null: its lines and its zones (ComputeTreePositionsForChunk)
	 * @param WaterOver The water levels gathered over the same chunks where a lake or a river reach lies there, or null:
	 *        each tree is then tested against the level over its own column. On a world with the 3D relief always given, the
	 *        sea alone included (ComputeTreePositionsForChunk)
	 * @param Clearings The cave entrances' clearings gathered over the same chunks, or null (ComputeTreePositionsForChunk)
	 */
	static void InjectTrees(
		const FIntVector& ChunkCoord,
		int32 ChunkSize, float VoxelSize,
		const FVector& WorldOrigin, int32 WorldSeed,
		const TArray<FVoxelTreeTemplate>& Templates,
		const FVoxelNoiseParams& NoiseParams,
		const IVoxelWorldMode& WorldMode,
		float TreeDensity,
		const UVoxelBiomeConfiguration* BiomeConfig,
		bool bEnableWaterLevel, float WaterLevel,
		TArray<FVoxelData>& InOutVoxelData,
		const struct FVoxelConditioning* Conditioning = nullptr,
		const class FVoxelWaterLevels* WaterOver = nullptr,
		const FVoxelTreeClearings* Clearings = nullptr);

	/**
	 * How many chunks each way in X and Y a chunk's trees may be planted in: a tree in a neighbouring chunk reaches into
	 * this one by its canopy. InjectTrees and FindTreesWithTrunkAt compute the source chunks' trees this far out, so the
	 * conditioning they are given covers the chunk grown by as many chunks.
	 * @param Templates The world's tree templates
	 * @param ChunkSize Voxels per chunk edge
	 * @return The radius in chunks, at least 1
	 */
	static int32 GetSourceChunkRadius(const TArray<FVoxelTreeTemplate>& Templates, int32 ChunkSize);

	/**
	 * Compute deterministic tree positions for a specific source chunk.
	 * Positions are filtered by per-template placement rules.
	 *
	 * A tree roots at the generated height (the natural height with the conditioning; its slope is the height's). On a world
	 * whose mode has the 3D relief (IVoxelWorldMode::GetRelief3D, D435) it roots at the made top of its column
	 * (FVoxelSurfaceQuery::GetReliefBlockTop): its water, elevation, material and biome are read at that top and its slope is
	 * the top's normal's. There the position is also skipped where the top is one block with air under it. Both come from
	 * the generator's inputs alone (caves are not read), so every caller refuses the same trees.
	 *
	 * @param SourceChunkCoord The chunk to compute tree positions for
	 * @param ChunkSize Voxels per chunk edge
	 * @param VoxelSize World units per voxel
	 * @param WorldOrigin World origin offset
	 * @param WorldSeed World generation seed
	 * @param NoiseParams Noise parameters for height sampling
	 * @param WorldMode World mode interface for height queries
	 * @param TreeDensity Trees per chunk
	 * @param Templates Available templates (for random selection)
	 * @param BiomeConfig Biome configuration for material/biome queries (can be nullptr)
	 * @param bEnableWaterLevel Whether water level filtering is active
	 * @param WaterLevel Water level height
	 * @param OutGlobalVoxelPositions Global voxel coordinates of tree base positions
	 * @param OutTemplateIDs Template ID for each tree
	 * @param OutSeeds Per-tree random seed
	 * @param Conditioning The conditioning over the source chunk, or null. No tree is planted inside a line's clear width
	 *        (the terrain lines plan's L3), and a tree stands on the ground generation makes at its column: the natural
	 *        height with the lines' blend and then the zones' (FVoxelConditioning::ApplyToHeight; G206), so a tree beside
	 *        a road stands on the ground the road leaves and a tree on a POI's pad on the pad. Its height rule, its water
	 *        check and its surface material are judged at that height. With no conditioning (null, or a set with no line
	 *        and no zone) the trees are the natural ground's. Every caller passes the same conditioning for a place (a
	 *        complete gather), so the trees are the same ones
	 * @param WaterOver The water levels gathered over the source chunk (a complete gather), or null. With a lake or a
	 *        river reach in them a tree is tested against the level over its own column in place of bEnableWaterLevel
	 *        and WaterLevel (the hydrology plan's section 5.4): no tree stands in a pond, and one beside it does. Null,
	 *        or the sea alone: the scalar. With the 3D relief the columns' amplitudes read them too, so they are given
	 *        with the sea alone as well and hold every body within the relief's water margin of the source chunk
	 *        (FVoxelRelief3D::GrowWaterGatherBox); null there means the sea at WaterLevel, or none, and no body
	 * @param Clearings The clearings of the cave entrances about the source chunk (complete, so every caller refuses the
	 *        same trees), or null. A position inside one is skipped after its draws, so the other trees are the ones planted
	 *        without it
	 */
	static void ComputeTreePositionsForChunk(
		const FIntVector& SourceChunkCoord,
		int32 ChunkSize, float VoxelSize,
		const FVector& WorldOrigin, int32 WorldSeed,
		const FVoxelNoiseParams& NoiseParams,
		const IVoxelWorldMode& WorldMode,
		float TreeDensity,
		const TArray<FVoxelTreeTemplate>& Templates,
		const UVoxelBiomeConfiguration* BiomeConfig,
		bool bEnableWaterLevel, float WaterLevel,
		TArray<FIntVector>& OutGlobalVoxelPositions,
		TArray<int32>& OutTemplateIDs,
		TArray<uint32>& OutSeeds,
		const struct FVoxelConditioning* Conditioning = nullptr,
		const class FVoxelWaterLevels* WaterOver = nullptr,
		const FVoxelTreeClearings* Clearings = nullptr);

	/**
	 * How many tree positions a source chunk draws before any rule refuses one: ComputeTreePositionsForChunk returns at
	 * most as many.
	 *
	 * @param SourceChunkCoord The chunk (its Z is not read)
	 * @param WorldSeed World generation seed
	 * @param TreeDensity Trees per chunk
	 * @return The number of positions drawn
	 */
	static int32 CountDrawnPositions(const FIntVector& SourceChunkCoord, int32 WorldSeed, float TreeDensity);

	/**
	 * Every voxel one tree's stamp writes, in the order the stamp writes them (canopy, then trunk), the trunk's base block
	 * included. The same shape enumeration as InjectTrees, so the result equals what the stamp wrote wherever nothing
	 * stamped later (a neighbouring tree, or terrain under a leaf) overrode it.
	 *
	 * @param BaseGlobalVoxel The tree's base (FVoxelTreeInstance::BaseVoxel)
	 * @param Template The tree's template
	 * @param TreeSeed The tree's seed
	 * @param OutVoxels Receives the voxels (appended)
	 */
	static void CollectTreeVoxels(const FIntVector& BaseGlobalVoxel, const FVoxelTreeTemplate& Template, uint32 TreeSeed,
		TArray<FVoxelTreeVoxel>& OutVoxels);

	/**
	 * The trees whose trunk passes through a voxel (world modes review WM-C8): recomputed from the seeded positions of the
	 * chunks around it, as InjectTrees places them. A tree the stamp skipped (its base under an overhang; never on a world
	 * with the 3D relief) is still listed; callers check the voxels are there. Arguments as InjectTrees.
	 *
	 * @param GlobalVoxel The voxel (global voxel coordinate)
	 * @param OutTrees Receives the trees (appended); usually one, two only where trunks touch
	 * @param Conditioning The conditioning over the voxel's chunk and the source chunks around it, as InjectTrees takes it
	 * @param WaterOver The water levels over the same chunks, as InjectTrees takes them
	 * @param Clearings The cave entrances' clearings over the same chunks, as InjectTrees takes them
	 */
	static void FindTreesWithTrunkAt(
		const FIntVector& GlobalVoxel,
		int32 ChunkSize, float VoxelSize,
		const FVector& WorldOrigin, int32 WorldSeed,
		const TArray<FVoxelTreeTemplate>& Templates,
		const FVoxelNoiseParams& NoiseParams,
		const IVoxelWorldMode& WorldMode,
		float TreeDensity,
		const UVoxelBiomeConfiguration* BiomeConfig,
		bool bEnableWaterLevel, float WaterLevel,
		TArray<FVoxelTreeInstance>& OutTrees,
		const struct FVoxelConditioning* Conditioning = nullptr,
		const class FVoxelWaterLevels* WaterOver = nullptr,
		const FVoxelTreeClearings* Clearings = nullptr);

private:
	/**
	 * Visit every voxel a tree's stamp writes, canopy first then trunk (the trunk punches through the canopy): the shape
	 * StampTree writes and CollectTreeVoxels lists.
	 */
	static void ForEachTreeVoxel(const FIntVector& BaseGlobalVoxel, const FVoxelTreeTemplate& Template, uint32 TreeSeed,
		TFunctionRef<void(int32 GX, int32 GY, int32 GZ, uint8 MaterialID, bool bTrunk)> Visit);

	/**
	 * Stamp a single tree, writing only voxels that fall within the target chunk bounds.
	 */
	static void StampTree(
		const FIntVector& BaseGlobalVoxel,
		const FVoxelTreeTemplate& Template,
		uint32 TreeSeed,
		const FIntVector& ChunkCoord,
		int32 ChunkSize,
		TArray<FVoxelData>& InOutVoxelData);

	/** The number of trees a chunk draws from its seed, which it advances where the density has a fraction */
	static int32 DrawTreeCount(uint32& InOutSeed, float TreeDensity);

	/** Compute a deterministic seed for a chunk's trees */
	static uint32 ComputeTreeChunkSeed(const FIntVector& ChunkCoord, int32 WorldSeed);

	/** LCG random in [0,1) */
	static float RandomFromSeed(uint32& Seed);

	/** LCG random integer in [Min, Max] */
	static int32 RandomIntFromSeed(uint32& Seed, int32 Min, int32 Max);

	// Surface slope and biome/material queries are provided by the shared
	// FVoxelSurfaceQuery utility (VoxelGeneration/Public/VoxelSurfaceQuery.h),
	// reused by both this injector and the VoxelPCG surface sampler.
};
