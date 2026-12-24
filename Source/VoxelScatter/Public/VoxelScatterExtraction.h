// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelData.h"
#include "VoxelCoreTypes.h"
#include "VoxelWaterLevels.h"
#include "VoxelEditTypes.h"

class IVoxelWorldMode;
class UVoxelCaveConfiguration;
class FVoxelMaterialTable;
class FVoxelCaveEntrances;
struct FVoxelCaveEntranceSite;
struct FVoxelConditioning;

/**
 * How far scatter's clear area at a cave entrance runs along the tunnel's heading from the mouth, in world units: the
 * capsule of FScatterEntranceClearSegment reaches this far past the mouth, the entrance settings' ClearRadius about it
 * (D249). Read by FScatterExtractionContext::GatherEntranceMouths.
 */
inline constexpr float ScatterEntranceClearLength = 800.0f;

/**
 * Scatter's clear area at one cave entrance, in XY: a capsule, the points within the entrance settings' ClearRadius of
 * the segment from A to B (D249, G428). A is the mouth; B is A plus ScatterEntranceClearLength along the XY of the tube's
 * first step (the site's Points[1] - Points[0]), so the area covers the opening on the tunnel's side. A site with one
 * point, or whose first step is vertical, has B = A: the capsule is then the disc about the mouth.
 */
struct FScatterEntranceClearSegment
{
	/** The mouth's XY */
	FVector2D A = FVector2D::ZeroVector;
	/** The segment's far end: A, or A plus ScatterEntranceClearLength along the tube's first step in XY */
	FVector2D B = FVector2D::ZeroVector;

	/**
	 * The segment of a stored site.
	 * @param Site A cave entrance site (its Mouth and Points)
	 * @return A at the mouth's XY, B as the type's comment says
	 */
	static FScatterEntranceClearSegment FromSite(const FVoxelCaveEntranceSite& Site);

	/**
	 * The squared XY distance from a point to the segment (to A when B = A).
	 * @param Point A position in XY, world units
	 * @return The squared distance, in uu^2
	 */
	double DistSquaredTo(const FVector2D& Point) const
	{
		const FVector2D AB = B - A;
		const double LengthSquared = AB.SizeSquared();
		const double T = LengthSquared > 0.0 ? FMath::Clamp(FVector2D::DotProduct(Point - A, AB) / LengthSquared, 0.0, 1.0) : 0.0;
		return FVector2D::DistSquared(Point, A + AB * T);
	}

	/** Whether both ends are equal, exactly */
	bool operator==(const FScatterEntranceClearSegment& Other) const
	{
		return A == Other.A && B == Other.B;
	}
};

/**
 * Global signals used to classify extracted surface points as underground / underwater — the things a
 * single chunk's voxel data cannot know on its own. A surface point can be covered by terrain that lives
 * in a NEIGHBORING chunk (a cave floor, or ground under an overhang, whose roof is in the chunk above),
 * or it can be submerged; per-chunk data can't see either. These provide the cross-chunk answers: the
 * analytic terrain-height query (solid terrain above the point → underground) and the world water level.
 */
struct FScatterExtractionContext
{
	/**
	 * World mode for the analytic terrain-height query. Null = coverage check skipped. Non-owning: a caller that runs
	 * the extraction synchronously keeps the mode alive; a context handed to a worker also sets WorldModeOwner.
	 */
	const IVoxelWorldMode* WorldMode = nullptr;
	/**
	 * Keeps WorldMode alive while a worker holds this context: the scatter manager's contexts share the chunk manager's
	 * mode, so an extraction still running after the chunk manager's Shutdown reset its pointer (a PIE stop) reads a live
	 * mode (G104). Null for a synchronous caller that owns the mode itself.
	 */
	TSharedPtr<const IVoxelWorldMode> WorldModeOwner;

	/**
	 * The world's material table (its atlas's): on the smooth terrain a surface point where the shader draws a material's
	 * slope rock counts as that material (FVoxelMaterialTable::GetDrawnMaterial), so a definition limited to grass does not
	 * grow on the rock (G106). Null: the voxels' materials.
	 */
	TSharedPtr<const FVoxelMaterialTable> Materials;
	/** Noise params for IVoxelWorldMode::GetTerrainHeightAt. */
	FVoxelNoiseParams NoiseParams;
	/**
	 * The world's water levels (generation's): a point under the water's surface over it that is not underground is
	 * underwater. The sea's plane in heightmap modes, its sphere on a planet (spherical SP-E1). No water: no
	 * underwater class from it.
	 */
	FVoxelWaterLevels Water;
	/**
	 * The terrain conditioning over the chunk (POI pads and their falloff rings), so the analytic surface the
	 * extractors compare with is the generated ground, not the natural one. Heightmap worlds: the buried-chunk test
	 * compares the chunk's top with the natural height plus this conditioning (FVoxelConditioning::ApplyToHeight;
	 * world modes review G23). Planets (spherical SP-B10): the voxels past a chunk's +X, +Y and +Z faces
	 * (GetVoxelOutsideChunk) are generated on the flattened ground (ApplyToAltitude). Each kind of zone applies only
	 * in its own kind of world. A conditioning line's clear width (FVoxelConditioning::IsClearedAt, IsClearedOnSphere)
	 * keeps the chunk's surface points on the ground out of it (UVoxelScatterManager::ExtractChunkSurfacePoints), so
	 * nothing is placed there.
	 * Null or empty: the world mode's natural surface.
	 */
	TSharedPtr<const FVoxelConditioning> Conditioning;

	/**
	 * The world's cave configuration when its caves are on, so the voxels a chunk's extraction reads past its own data are
	 * carved as generation carves them (GetVoxelOutsideChunk: on a heightmap the voxel over the chunk's top layer, world
	 * modes review G26 / G28; on a planet the voxels past its +X, +Y and +Z faces, G72). Null: no caves (the terrain's
	 * voxel alone). Non-owning: the world configuration's asset.
	 */
	const UVoxelCaveConfiguration* CaveConfiguration = nullptr;

	/**
	 * The world's store of cave entrance cells when a stored tunnel comes within reach of the voxels the extraction reads
	 * past the chunk (the chunk's columns grown by two voxels, at any height), so those voxels carry the tunnel's carve as
	 * the chunk does (GetVoxelOutsideChunk). Null: no tunnel there, or a world without entrances (the voxel is then what it
	 * was, and no voxel pays for the store's lookups).
	 */
	TSharedPtr<const FVoxelCaveEntrances> CaveEntrances;

	/**
	 * The stored cave entrance sites' clear areas whose capsule (EntranceClearRadius about the segment from the mouth along
	 * the tunnel's heading, FScatterEntranceClearSegment; D249) meets the chunk's columns, whether or not a tunnel's rows
	 * reach the chunk (GatherEntranceMouths). A surface point on the ground inside a capsule is dropped
	 * (UVoxelScatterManager::ExtractChunkSurfacePoints), so nothing is placed there; one in the feather's band past it
	 * (EntranceClearFeather) is thinned. Empty: no clear area (a world without entrances, a radius of 0, or no capsule or
	 * band near the chunk).
	 */
	TArray<FScatterEntranceClearSegment> EntranceClearSegments;

	/** The capsules' radius about each of EntranceClearSegments, in world units (the entrance settings' ClearRadius); 0 with none */
	float EntranceClearRadius = 0.0f;

	/**
	 * The width of the band past EntranceClearRadius in which a surface point on the ground keeps a share of its spawn
	 * weight, the smoothstep of (d - EntranceClearRadius) / EntranceClearFeather at a distance d from the nearest of
	 * EntranceClearSegments (the entrance settings' ClearFeather; G417). 0: the hard edge, and no weight is touched; 0 with
	 * no segment
	 */
	float EntranceClearFeather = 0.0f;

	/** Whether the world's biomes are on (bEnableBiomes): which biome generation gives a planet voxel, for the cave
	 *  configuration's biome overrides (GetVoxelOutsideChunk). */
	bool bEnableBiomes = false;

	/**
	 * For audits and tests (G72): when set, the voxels outside the chunk come from here (the neighbours' own voxels,
	 * LocalCoord in this chunk's frame as GetVoxelOutsideChunk takes it) instead of being made; returning false falls back
	 * to GetVoxelOutsideChunk. Unset in the streaming.
	 */
	TFunction<bool(const FIntVector& LocalCoord, FVoxelData& OutVoxel)> OutsideVoxelSource;

	/**
	 * The edits in the voxels just outside the chunk that its extraction reads (code review CR2, SCAT-16: one overlay for
	 * both modes), keyed by the voxel's coordinate in this chunk's frame: on a heightmap world the chunk above's bottom
	 * layer, the voxels over this chunk's top layer (local (X, Y, ChunkSize); world modes review G26); on a planet the
	 * layers of the seven neighbours past its +X, +Y and +Z faces that touch it (each component in [-1, ChunkSize], one of
	 * them ChunkSize; G29, G31). GetVoxelOutsideChunk applies these to the voxel the generator made there. Null: no edits
	 * there.
	 */
	TSharedPtr<const TMap<FIntVector, FVoxelEdit>> OutsideEdits;

	/**
	 * Heightmap worlds: the generated terrain height at a world X,Y, the world mode's natural height with
	 * Conditioning layered on as the generator does. Requires a heightmap WorldMode.
	 * @param WorldX World X
	 * @param WorldY World Y
	 * @return The generated surface's world Z
	 */
	float GetGeneratedTerrainHeight(double WorldX, double WorldY) const;

	/**
	 * How far under the generated height the 3D relief can put the ground at a column (the terrain variety plan):
	 * FVoxelRelief3D::AmplitudeBoundAt * (1 + |Bias|), with Conditioning and Water's bodies. The reach over the height is
	 * this over the relief's AboveHeightPull. Nothing is sampled on a world with no relief (or no WorldMode).
	 * @param X World X of the column
	 * @param Y World Y of the column
	 * @return The reach, in uu; 0 on a world with none
	 */
	float GetReliefReachBelow(double X, double Y) const;

	/**
	 * A voxel just outside the chunk that its extraction reads, which the chunk's own data cannot show, as generation
	 * makes it (FVoxelSurfaceQuery::GenerateVoxelAt: the signed distance to the generated surface, the cave carve where it
	 * is solid under the ground, CaveConfiguration, then the cave entrances' tubes, CaveEntrances), with the neighbour's
	 * edit there applied (OutsideEdits). On a heightmap
	 * world the voxel over a column's top layer (the chunk above's bottom voxel; world modes review G26, G28), on a planet
	 * a voxel past the chunk's +X, +Y or +Z face (G29, G72). Only Density and MaterialID are meaningful. The one
	 * outside-voxel source (code review CR2, SCAT-16).
	 * @param LocalCoord The voxel's coordinate in this chunk's frame (ChunkSize on at least one axis)
	 * @param WorldPos The voxel's sample position (the chunk's origin + LocalCoord * VoxelSize, as generation samples it)
	 * @param VoxelSize Voxel edge in world units
	 * @param BiomeHint The biome generation gives the voxel when the caller knows it (a heightmap column's, which the
	 *        chunk's own voxels carry), else -1 (a planet derives it when a cave override needs it)
	 * @param GeneratedHeight Heightmap worlds: the generated height the caller sampled for the column
	 *        (GetGeneratedTerrainHeight), so the voxel is judged against the height the scan judges the column by
	 * @return The voxel as generated, with any edit applied
	 */
	FVoxelData GetVoxelOutsideChunk(const FIntVector& LocalCoord, const FVector& WorldPos, float VoxelSize, int32 BiomeHint = -1,
		const float* GeneratedHeight = nullptr) const;

	/**
	 * Sets EntranceClearSegments, EntranceClearRadius and EntranceClearFeather for a chunk: the stored sites whose clear
	 * segment (FScatterEntranceClearSegment::FromSite) comes within the store's ClearRadius plus ClearFeather of the
	 * chunk's columns in XY; the cells read are those within that reach plus ScatterEntranceClearLength of the columns
	 * (G417). Clears all three when there is no store, the radius is 0 or no segment is that near. Only the stored cells are
	 * read (a cell not computed yet has no site here).
	 * Game thread or any thread: the store is thread-safe.
	 * @param Store The world's store of cave entrance cells, or null for a world without entrances
	 * @param ChunkBox The chunk's box in world units (its Z is not read)
	 * @return True when at least one site's capsule meets the chunk
	 */
	bool GatherEntranceMouths(const FVoxelCaveEntrances* Store, const FBox& ChunkBox);
};
