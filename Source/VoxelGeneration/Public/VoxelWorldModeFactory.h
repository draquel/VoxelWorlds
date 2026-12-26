// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IVoxelWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "SphericalPlanetWorldMode.h"

class UVoxelWorldConfiguration;
struct FVoxelNoiseGenerationRequest;

/**
 * The one place world-mode parameters are built from a world configuration (world modes review WM-A1, KI3/KI4;
 * spherical requirement SP-A6).
 *
 * Generation (CPU and GPU, through the request), the LOD strategy's island and shell culls, the chunk manager's
 * analytic world mode, the map and the editor field viewer all take their params from here, so they cannot drift
 * apart again. Before this, island params were copied field by field in six places and the island centre meant two
 * things: generation read IslandCenterX/Y as an absolute position, the LOD cull as an offset from WorldOrigin.
 *
 * Positions in the built params are absolute world space: the island centre is WorldOrigin + IslandCenterX/Y (the
 * config's documented meaning), the planet centre is WorldOrigin.
 *
 * Thread safety: the functions read the configuration, so call them on the game thread (or wherever the config is
 * not being edited). The world modes they return are immutable afterwards and safe to share with worker threads.
 */
struct VOXELGENERATION_API FVoxelWorldModeFactory
{
	/**
	 * Version of the generation code, recorded in every world save's fingerprint (WM-A4). Bump it when the same
	 * configuration starts generating different terrain (noise, height composition, island falloff, caves, ...): saves
	 * made before the bump are then refused, instead of loading their edits and records onto terrain that moved.
	 * 1: the first recorded version (WM-A1 moved islands whose WorldOrigin is not zero onto WorldOrigin + offset).
	 * 2: G18, the GPU heightmap caves apply the cave configuration's biome overrides and underwater minimum depth as the
	 *    CPU does (GPU InfinitePlane and IslandBowl worlds stop carving caves under the sea and in biomes scaled to 0).
	 * 3: world modes review MP4 (WM-MP6, WM-MP7, decision D39): heightmap worlds sample the planet's noise
	 *    (FVoxelNoise: a hashed lattice with no 256-unit period, split-origin sampling, the continuous Simplex
	 *    kernel) in every field, and their ores take the planet's streak map and Rarity hash; every heightmap world's
	 *    terrain changes once. A planet's terrain does not change, but this version is in every fingerprint, so planet
	 *    saves from before are refused too.
	 */
	static constexpr int32 GenerationVersion = 3;

	/**
	 * Version of the planet's generation, in a planet's fingerprint shape ("PlanetGeneration=N") so a change to planet
	 * terrain refuses planet saves only; GenerationVersion would refuse every save. 2: spherical Phase 1 (noise by 3D
	 * direction on the datum sphere, continentalness on the radial height, materials by altitude; SP-B1, SP-B2, SP-B5).
	 * 3: spherical Phase 4 (decision D13): the ore Rarity test hashes the planet-relative position (SP-H3), and the
	 * planet's map tiles, explored tiles, map overlays and surface NPC ids key on the surface coordinate.
	 * 4: spherical Phase 5 (decision D16): planet generation applies conditioning zones (POI pads, SP-B10), and POIs,
	 * their claims, campsites and dungeons are placed on planets (dungeon records keyed by cube-sphere cell).
	 * 5: spherical Phase 6 (decisions D21, D22): the planet noise (FVoxelNoise: a hashed lattice with no period,
	 * split-origin sampling) for every planet field, caves and ores relative to the planet centre, and the SDF in double.
	 * 6: G43 (decision D27): the planet Simplex noise's corner kernel is continuous at the simplex boundaries, so every
	 * planet field (terrain, continentalness, climate, caves, ores) moves slightly and the steps along the cube sphere's
	 * face edges are gone.
	 * Fingerprints from before have no entry and are refused.
	 */
	static constexpr int32 PlanetGenerationVersion = 6;

	/**
	 * Version of the ridged sum's gradients, in the fingerprint shape of a world that reaches the ridged form
	 * ("RidgedNoise=N", ReachesRidgedNoise). 2: the ridged sum of a heightmap world reads the turned gradient table
	 * (FVoxelNoise::HeightmapGradients; D235, G378), so its crests no longer run in straight lines; the first form, on the
	 * classic table, was never in a fingerprint. Fingerprints of such a world from before have no term and are refused;
	 * every other world has no term and keeps its fingerprint.
	 */
	static constexpr int32 RidgedNoiseVersion = 2;

	/**
	 * Whether a world's terrain reaches the ridged sum on the turned gradient table: not a planet (a planet keeps the
	 * classic table), the noise type Simplex (only Simplex reads a table), and the noise ridged or the biome
	 * configuration's erosion field blending toward the ridged form somewhere (UVoxelBiomeConfiguration::
	 * ErosionReachesRidgedForm; the configuration read as the TerrainRegions term reads it, whatever bEnableBiomes).
	 *
	 * @param Config World configuration
	 * @return True when the fingerprint carries the RidgedNoise term
	 */
	static bool ReachesRidgedNoise(const UVoxelWorldConfiguration& Config);

	/**
	 * Terrain params for the heightmap modes (InfinitePlane, IslandBowl).
	 *
	 * @param Config World configuration
	 * @return SeaLevel, HeightScale and BaseHeight from the config
	 */
	static FWorldModeTerrainParams MakeTerrainParams(const UVoxelWorldConfiguration& Config);

	/**
	 * Terrain params for a spherical planet: radial, so SeaLevel is 0 and the height scale is PlanetHeightScale.
	 *
	 * @param Config World configuration
	 * @return The planet's terrain params
	 */
	static FWorldModeTerrainParams MakePlanetTerrainParams(const UVoxelWorldConfiguration& Config);

	/**
	 * Island params, with the centre resolved to WorldOrigin + IslandCenterX/Y.
	 *
	 * @param Config World configuration (read whatever its WorldMode)
	 * @return The island's shape, extent, falloff, absolute centre and edge height
	 */
	static FIslandBowlParams MakeIslandParams(const UVoxelWorldConfiguration& Config);

	/**
	 * Spherical planet params; the planet is centred on WorldOrigin.
	 *
	 * @param Config World configuration (read whatever its WorldMode)
	 * @return The planet's radius, shell and centre
	 */
	static FSphericalPlanetParams MakePlanetParams(const UVoxelWorldConfiguration& Config);

	/**
	 * The analytic world mode for a configuration, with its biome context set (continentalness), so its height
	 * queries match generation. Each caller gets its own instance: a caller whose background tasks may outlive the
	 * chunk manager (map tiles, POI placement) must not borrow the manager's.
	 *
	 * @param Config World configuration
	 * @return A new world mode of the config's WorldMode (InfinitePlane for an unknown mode)
	 */
	static TSharedRef<IVoxelWorldMode> Create(const UVoxelWorldConfiguration& Config);

	/**
	 * How far under the lowest ground a world goes (D228), in uu: the configuration's UndergroundDepth, clamped to
	 * 0 .. 1000 m (not finite: 0), on a plane or an island, smooth or block; 0 on a planet, which ignores it. Create hands
	 * it to the world mode (SetUndergroundDepth).
	 *
	 * @param Config World configuration
	 * @return The depth in uu; over 0 the world has a floor at its world mode's GetWorldBounds().MinZ
	 */
	static double GetUndergroundDepth(const UVoxelWorldConfiguration& Config);

	/**
	 * The warnings for cave layers that reach under the world's lower bound on a plane or an island, smooth or block, with
	 * caves on and no underground depth (G575). A generated layer with a greatest depth warns when, under ground standing
	 * at the water's level (WaterLevel where the world has water, else SeaLevel + BaseHeight), it carves under the bound:
	 * it acts down to MaxDepth + DepthFadeWidth voxels, its fade lying below the greatest depth, and the sentence names that
	 * sum. A layer with no greatest depth has the settings warning of CollectSettingsWarnings instead. Lives here because
	 * VoxelCore cannot ask for the bounds; the chunk manager logs the sentences at a world's start.
	 *
	 * @param Config World configuration
	 * @param WorldMode The world mode made from Config (Create), whose bounds and depth are read; null: a mode is made from
	 *        Config for its bounds
	 * @return One sentence per layer that reaches under the bound, in the layers' order; empty when none does, or the world
	 *         is a planet, has a depth, or has no caves
	 */
	static TArray<FString> CollectCaveBoundWarnings(const UVoxelWorldConfiguration& Config,
		const IVoxelWorldMode* WorldMode = nullptr);

	/**
	 * Fill a generation request's world-mode fields: WorldMode, WorldOrigin, the terrain params (the planet's for a
	 * planet), the island or planet params, and the floor (D228): bCaveFloor where the world mode's GetUndergroundDepth()
	 * is over 0 (GetUndergroundDepth(Config) when no mode is given), with CaveFloorZ the world mode's GetWorldBounds().MinZ;
	 * false and 0 otherwise. Leaves every other field alone.
	 *
	 * @param Config World configuration
	 * @param Request Generation request to fill
	 * @param WorldMode The world mode made from Config (Create), whose bounds give the floor; null: a mode is made from
	 *        Config for its bounds when the world has a floor
	 */
	static void FillGenerationRequest(const UVoxelWorldConfiguration& Config, FVoxelNoiseGenerationRequest& Request,
		const IVoxelWorldMode* WorldMode = nullptr);

	/**
	 * The world's fingerprint for saves (WM-A4, KI7; SP-G9): the world mode, the mode's shape params (island: shape,
	 * radius, size Y for a rectangle, falloff width and curve, centre, edge height; planet: radius, shell, centre), the
	 * voxel grid (voxel size, chunk size, world origin: edits are stored per chunk) and GenerationVersion. Terrain
	 * tuning (noise, height scale, biomes) is left out on purpose: the save key already holds the seed, and refusing a
	 * save on every tuning change would get in the way more than it protects.
	 *
	 * @param Config World configuration
	 * @return The fingerprint; equal configs give equal fingerprints
	 */
	static FVoxelWorldFingerprint MakeFingerprint(const UVoxelWorldConfiguration& Config);
};
