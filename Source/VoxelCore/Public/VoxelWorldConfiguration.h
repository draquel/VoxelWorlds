// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelCoreTypes.h"
#include "VoxelTreeTypes.h"
#include "LODTypes.h"
#include "VoxelWorldConfiguration.generated.h"

class UMaterialInterface;
class UVoxelBiomeConfiguration;
class UVoxelCaveConfiguration;
class UVoxelHydrologyConfiguration;
class UVoxelScatterConfiguration;
class UVoxelValleyConfiguration;
class UVoxelTerrainShapeConfiguration;
class URuntimeVirtualTexture;
class FVoxelMaterialTable;

/**
 * Configuration data asset for a voxel world.
 *
 * Contains all settings needed to initialize a voxel world instance.
 * Create as a Data Asset in the editor for reusable configurations.
 *
 * @see Documentation/ARCHITECTURE.md
 */
UCLASS(BlueprintType)
class VOXELCORE_API UVoxelWorldConfiguration : public UDataAsset
{
	GENERATED_BODY()

public:
	// ==================== World Settings ====================

	/** World generation mode (Infinite, Spherical, Island) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World")
	EWorldMode WorldMode = EWorldMode::InfinitePlane;

	/** Meshing style (Cubic blocks or Smooth terrain) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World")
	EMeshingMode MeshingMode = EMeshingMode::Cubic;

	/** World origin position */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World")
	FVector WorldOrigin = FVector::ZeroVector;

	/**
	 * Block pawns, NPCs and physics bodies at the edge of a bounded world: invisible walls at the world mode's bounds
	 * (an island's R + falloff), so nothing walks, swims or rolls off into the void beyond it (world modes review WM-I5,
	 * decision D9). Unbounded worlds and planets have no walls. The cvar voxel.World.Boundary 0 turns their collision
	 * off at runtime.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World")
	bool bWorldBoundary = true;

	/** World radius for spherical/island modes (world units) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World", meta = (ClampMin = "1000", EditCondition = "WorldMode != EWorldMode::InfinitePlane"))
	float WorldRadius = 100000.0f;

	/**
	 * How far under the terrain's lowest ground the world goes, in metres (D228): the world's bounds, and through them the
	 * streaming window, reach this much deeper, so a viewer in deep caves holds the chunks about it. 0 (the default) keeps
	 * the bounds at the lowest ground. Applies to a plane or an island, smooth or block
	 * (FVoxelWorldModeFactory::GetUndergroundDepth, which clamps it to 0 .. 1000); a planet ignores it, with a settings
	 * warning. Over 0 it joins the save fingerprint.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "World", meta = (ClampMin = "0", ClampMax = "1000"))
	float UndergroundDepth = 0.0f;

	// ==================== Island Bowl Mode Settings ====================

	/**
	 * Island shape type:
	 * 0 = Circular (radial distance from center)
	 * 1 = Rectangle (axis-aligned box with separate X/Y sizes)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "0", ClampMax = "1", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	int32 IslandShape = 0;  // Default: Circular

	/** Radius/SizeX of the island in world units (distance from center to edge start) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "1000", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandRadius = 50000.0f;

	/** Size Y of the island (only used when IslandShape = Rectangle) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "1000", EditCondition = "WorldMode == EWorldMode::IslandBowl && IslandShape == 1"))
	float IslandSizeY = 50000.0f;

	/** Width of the falloff zone where terrain fades to nothing */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "100", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandFalloffWidth = 10000.0f;

	/**
	 * Type of falloff curve for island edges:
	 * 0 = Linear (simple but sharp)
	 * 1 = Smooth (hermite, gradual and natural-looking)
	 * 2 = Squared (faster drop near edge)
	 * 3 = Exponential (gradual then sharp drop)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "0", ClampMax = "3", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	int32 IslandFalloffType = 1;  // Default: Smooth

	/** Center X offset for the island (relative to WorldOrigin) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandCenterX = 0.0f;

	/** Center Y offset for the island (relative to WorldOrigin) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandCenterY = 0.0f;

	/**
	 * Terrain height the falloff fades to at the island's edge (R + falloff width). Beyond the edge the seabed keeps
	 * sloping down (IslandSeabedDepth, IslandSeabedSlopeWidth) instead of dropping to a flat floor.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandEdgeHeight = -1000.0f;

	/**
	 * How far below IslandEdgeHeight the open sea's floor lies beyond the island's edge. Past R + falloff width the
	 * seabed slopes down by this much over IslandSeabedSlopeWidth (a smoothstep, flat where it meets the falloff), then
	 * stays flat, so the island stands on a slope into deep water instead of a cliff (world modes review WM-E1, KI2).
	 * Generation (CPU and GPU), the analytic height and the far ocean's seabed (bIslandFarOcean) all use it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "0", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandSeabedDepth = 6000.0f;

	/**
	 * Horizontal distance past the island's edge over which the seabed slopes down to IslandSeabedDepth (world units).
	 * 0 gives a step at the edge (the floor 1,000 uu down was such a step before WM-E1).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "0", EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	float IslandSeabedSlopeWidth = 20000.0f;

	/**
	 * Draw the open sea beyond a bounded world's edge (world modes review WM-E1): a water surface from every chunk
	 * column the streaming has not loaded out to IslandFarOceanDistance past the edge, over a seabed that continues
	 * the generated slope. Without it the island floats in a void seen from outside the loaded ring. The water needs
	 * bEnableWaterLevel and WaterMeshMaterial; the seabed is drawn either way. The cvar voxel.World.FarOcean 0 hides
	 * it at runtime.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (EditCondition = "WorldMode == EWorldMode::IslandBowl"))
	bool bIslandFarOcean = true;

	/** How far past the island's edge the far ocean reaches (world units): far enough that its rim sits at the horizon */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Island", meta = (ClampMin = "10000", EditCondition = "WorldMode == EWorldMode::IslandBowl && bIslandFarOcean"))
	float IslandFarOceanDistance = 2000000.0f;

	// ==================== Spherical Planet Mode Settings ====================

	/**
	 * Maximum terrain height above the planet's base radius.
	 * Mountains and peaks can rise this high above WorldRadius. Must cover BaseHeight + PlanetHeightScale / 2,
	 * plus continentalness's highest offset with the scale at its largest multiplier: the highest the terrain
	 * reaches. Terrain above the shell is not streamed and is cut off (GetSettingsWarnings checks it). Up to 10 km
	 * (1,000,000 uu, spherical Phase 6 D24: mountains of a few km on planets up to about 1,000 km).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "100", ClampMax = "1000000", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	float PlanetMaxTerrainHeight = 5000.0f;

	/**
	 * Maximum terrain depth below the planet's base radius.
	 * Valleys and caves can descend this deep below WorldRadius. Must cover PlanetHeightScale / 2 - BaseHeight,
	 * plus continentalness's lowest offset with the scale at its largest multiplier: the deepest the terrain
	 * reaches (GetSettingsWarnings checks it). Up to 10 km (spherical Phase 6 D24).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "100", ClampMax = "1000000", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	float PlanetMaxTerrainDepth = 2000.0f;

	/**
	 * Height scale for planetary terrain features: the surface sits at WorldRadius + BaseHeight + noise *
	 * PlanetHeightScale / 2, with noise in [-1, 1], and continentalness (the biome configuration's curves) offsets
	 * BaseHeight and scales PlanetHeightScale as it does BaseHeight and HeightScale in heightmap modes. Planets use
	 * this instead of HeightScale. Up to 10 km (spherical Phase 6 D24).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "100", ClampMax = "1000000", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	float PlanetHeightScale = 5000.0f;

	/**
	 * Spawn location on the planet surface.
	 * 0 = +X (Equator East), 1 = +Y (Equator North), 2 = +Z (North Pole), 3 = -Z (South Pole)
	 * The spawn position will be at WorldOrigin + Direction * (WorldRadius + SpawnAltitude)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "0", ClampMax = "3", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	int32 PlanetSpawnLocation = 2;  // Default: North Pole (+Z)

	/**
	 * Altitude above the planet surface for spawn point.
	 * Added to WorldRadius to place spawn slightly above terrain.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "0", ClampMax = "10000", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	float PlanetSpawnAltitude = 500.0f;

	/**
	 * How far above the datum a planet's world reaches (spherical Phase 6, D18/D20: orbit and back): the outer
	 * out-of-world bound sits this altitude above WorldRadius, and KillZ one chunk below the planet centre minus it, so a
	 * pawn flying anywhere around the planet up to it is never killed by the engine's Z plane. 0 = 3 x WorldRadius (the
	 * whole planet in view from about 2 R up). See FSphericalPlanetParams::OrbitCeiling.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "0", EditCondition = "WorldMode == EWorldMode::SphericalPlanet"))
	float PlanetOrbitCeiling = 0.0f;

	/**
	 * The voxel cut-over (spherical Phase 6, WM-BP10, D18: orbit and back). Above this altitude over the surface under the
	 * streaming viewer (the terrain along its direction, or the sea where that is higher) a planet's voxel window unloads
	 * and the far field alone draws the planet; it streams back, fading in over the far field, once the viewer is below
	 * 0.85 of it (FDistanceBandLODStrategy::CutoverResumeFraction). 0 = three times the view distance
	 * (FDistanceBandLODStrategy::DefaultCutoverViewDistances): from there the window's ground disk is a narrow cone under
	 * the viewer, and a descent at 5,000 uu/s still has about 20 s to stream it back before landing (at the view distance
	 * a 50 km planet's window was 5 s short). voxel.Stream.VoxelCutover overrides it.
	 *
	 * Heightmap worlds too (world modes review WM-MP2, D38): the same altitude over the generated ground or the sea under
	 * the streaming viewer, in force only while the far field draws the world beyond the window (voxel.World.FarField).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Planet", meta = (ClampMin = "0"))
	float VoxelCutoverAltitude = 0.0f;

	// ==================== Far field (every world mode with voxel.World.FarField) ====================
	// The world's own far-field budgets (code review CR4, the plan's §10.4): each has a console variable of the same meaning
	// that overrides it once something sets the variable.

	/** Screen-space error budget in pixels: a far-field patch splits while its geometric error projects to more (voxel.World.FarFieldError) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field", meta = (ClampMin = "0.25"))
	float FarFieldScreenError = 2.0f;

	/** The same budget on a heightmap world (a plane has no horizon); <= 0 = FarFieldScreenError (voxel.World.FarFieldHeightmapError) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field")
	float FarFieldHeightmapScreenError = 4.0f;

	/** Quads along a far-field patch's edge, a power of two from 4 to 64 (voxel.World.FarFieldQuads) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field", meta = (ClampMin = "4", ClampMax = "64"))
	int32 FarFieldPatchQuads = 16;

	/** Heightmap worlds: chunks along a root tile's edge, a power of two from 4 to 4096; 0 = from the far distance (voxel.World.FarFieldRootChunks) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field", meta = (ClampMin = "0", ClampMax = "4096"))
	int32 FarFieldRootChunks = 0;

	/** Heightmap worlds: how far from the camera the far field draws (uu; a bounded world also stops at its bounds) (voxel.World.FarFieldDistance) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field", meta = (ClampMin = "0"))
	float FarFieldDistance = 2000000.0f;

	/** Far-field patch builds in flight on the thread pool at once (voxel.World.FarFieldMaxBuilds) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Far Field", meta = (ClampMin = "1"))
	int32 FarFieldMaxBuilds = 6;

	// ==================== Water Settings ====================

	/**
	 * Enable water level for the world.
	 * When enabled, terrain below the water level uses underwater materials.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water")
	bool bEnableWaterLevel = false;

	/**
	 * Water level height in world units.
	 * Used for InfinitePlane and IslandBowl world modes.
	 * Terrain surface below this height will use underwater materials.
	 * On a planet the sea is WaterRadius instead, for every water consumer (FVoxelSeaSurface: generation, swimming,
	 * scatter, navigation, NPC spawning, the map and the PCG sampler; SPHERICAL_PLANET_REQUIREMENTS.md SP-E1).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water", meta = (EditCondition = "bEnableWaterLevel && WorldMode != EWorldMode::SphericalPlanet"))
	float WaterLevel = 0.0f;

	/**
	 * Water radius for spherical planet mode.
	 * Used instead of WaterLevel for SphericalPlanet world mode.
	 * Terrain surface below this radius from planet center will use underwater materials.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water", meta = (ClampMin = "1000", EditCondition = "bEnableWaterLevel && WorldMode == EWorldMode::SphericalPlanet"))
	float WaterRadius = 100000.0f;

	/**
	 * Material for per-chunk water surface rendering.
	 * Should use translucent or Single Layer Water shading model.
	 * When set, each chunk generates its own cave-aware water mesh (no water inside caves).
	 * If null, no water is drawn (the demo actor's fallback plane aside: AVoxelDemoActor::bShowWaterPlane).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water", meta = (EditCondition = "bEnableWaterLevel"))
	TObjectPtr<UMaterialInterface> WaterMeshMaterial;

	/**
	 * Material for a river reach's drawn surface (the hydrology plan's D147): an instance of the water's master whose
	 * ripples move downstream along the ribbon (its tangent) at the reach's speed in place of the wind's direction. If
	 * null a river reach draws with WaterMeshMaterial, as a lake does; with neither, no lake and no river reach is drawn.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water")
	TObjectPtr<UMaterialInterface> RiverMeshMaterial;

	/**
	 * The world's generated hydrology (Documentation/HYDROLOGY_PLAN.md, D145 and D146): with an asset named, ponds and
	 * brooks are generated from the seed: springs run downhill over the natural ground, a run long and gentle enough is
	 * kept as a brook with its bed, and a hollow one meets fills to its rim as a pond. Null (the default): the sea, and the
	 * rivers and lakes a level's actors place by hand. Naming one changes the world's terrain, its POIs and its roads, so
	 * the saves made without it are refused (the fingerprint's Hydrology term). Read in every world mode: on a planet
	 * the generator walks the cube sphere's cells, on a block world a pond stands at a block layer's top and a bed steps
	 * a block a column at most (the plan's H8).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Water")
	TObjectPtr<UVoxelHydrologyConfiguration> HydrologyConfiguration;

	// ==================== Terrain Generation Settings ====================

	/** Sea level height - base elevation of terrain (world units) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Terrain", meta = (EditCondition = "WorldMode != EWorldMode::SphericalPlanet"))
	float SeaLevel = 0.0f;

	/** Height scale - multiplier for noise-to-height conversion (world units) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Terrain", meta = (ClampMin = "100", ClampMax = "50000", EditCondition = "WorldMode != EWorldMode::SphericalPlanet"))
	float HeightScale = 5000.0f;

	/**
	 * Base height - additional offset added to terrain height (world units).
	 * On a planet: a radial offset of the whole surface from WorldRadius (SeaLevel and HeightScale are not used there).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Terrain")
	float BaseHeight = 0.0f;

	/**
	 * The world's valleys (Documentation/VALLEYS_PLAN.md, D176: a setting per world): with an asset named, a valley
	 * network made from the seed over the natural ground (FVoxelValleyNetwork) is carved into the natural height, a
	 * wide floor falling to the sea between the hills. Null (the default): the natural height as before the plan.
	 * Naming one changes the world's terrain, so the saves made without it are refused (the fingerprint's Valleys
	 * term). Read on the plane and the island, smooth meshing; block worlds and planets later (the plan's V5).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Terrain", meta = (EditCondition = "WorldMode != EWorldMode::SphericalPlanet"))
	TObjectPtr<UVoxelValleyConfiguration> ValleyConfiguration;

	/**
	 * The world's terrain shape (the terrain variety plan, D220: a setting per world): with an asset named and its
	 * steep-face flag on, the density ramps across a steep face, not straight up (D222). Null (the default): the
	 * terrain as before the plan. Naming one with the flag on changes the world's terrain, so the saves made without
	 * it are refused (the fingerprint's TerrainShape term). Read on the plane and the island: the steep-face flag with
	 * smooth meshing only, the asset's 3D relief in any meshing mode (block worlds included, D435).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World|Terrain", meta = (EditCondition = "WorldMode != EWorldMode::SphericalPlanet"))
	TObjectPtr<UVoxelTerrainShapeConfiguration> TerrainShapeConfiguration;

	// ==================== Voxel Settings ====================

	/** Size of one voxel in world units (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel", meta = (ClampMin = "1", ClampMax = "1000"))
	float VoxelSize = 100.0f;

	/** Number of voxels per chunk edge (typically 32) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel", meta = (ClampMin = "8", ClampMax = "128"))
	int32 ChunkSize = VOXEL_DEFAULT_CHUNK_SIZE;

	/** Random seed for world generation (0 = random) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Voxel")
	int32 WorldSeed = 0;

	// ==================== Noise Generation Settings ====================

	/**
	 * Parameters for noise-based terrain generation. Frequency is per world unit in every mode: heightmap modes sample
	 * the noise at (X, Y), a planet at the point on its datum sphere (direction from the centre x WorldRadius), so a
	 * feature is about 1 / Frequency uu across whatever the planet's radius (spherical SP-B1).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise Generation")
	FVoxelNoiseParams NoiseParams;

	/**
	 * The noise parameters generation and every query use: NoiseParams, its Seed replaced by WorldSeed when it is 0 (the
	 * field's documented meaning, "0 = use world seed"; code review CR2, D-CR19: one seed). Every reader of a
	 * configuration's noise goes through this (the chunk manager, the LOD slab, the far field, scatter, the map, PCG, the
	 * POIs); a configuration that sets a noise seed of its own keeps it, and the fingerprint records the seed in use.
	 * @return The effective noise parameters
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Noise")
	FVoxelNoiseParams GetNoiseParams() const
	{
		FVoxelNoiseParams Params = NoiseParams;
		if (Params.Seed == 0)
		{
			Params.Seed = WorldSeed;
		}
		return Params;
	}

	/**
	 * Use GPU compute shaders for terrain generation (true) or CPU fallback (false), in every world mode: spherical
	 * planets generate on the GPU since spherical Phase 2 (ShouldUseGPUGeneration; SPHERICAL_PLANET_REQUIREMENTS.md
	 * SP-B4).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise Generation")
	bool bUseGPUGeneration = true;

	// ==================== Biome Settings ====================

	/** Enable biome-based material selection (temperature/moisture driven) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome")
	bool bEnableBiomes = true;

	/**
	 * Biome configuration data asset.
	 * Defines biomes, blending parameters, and height-based material rules.
	 * Create a UVoxelBiomeConfiguration asset and assign it here.
	 * If null, default biomes (Plains, Forest, Mountain, Ocean) will be used.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome", meta = (EditCondition = "bEnableBiomes"))
	TObjectPtr<UVoxelBiomeConfiguration> BiomeConfiguration;

	// ==================== Cave Settings ====================

	/** Enable cave generation (underground caverns, tunnels, and passages) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves")
	bool bEnableCaves = false;

	/**
	 * Cave configuration data asset.
	 * Defines cave layers (cheese caverns, spaghetti tunnels, noodle passages),
	 * per-biome overrides, and cave wall material settings.
	 * Create a UVoxelCaveConfiguration asset and assign it here.
	 * Null carves nothing, even with bEnableCaves set: a world with caves needs a configuration (G89).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves", meta = (EditCondition = "bEnableCaves"))
	TObjectPtr<UVoxelCaveConfiguration> CaveConfiguration;

	// ==================== LOD Settings ====================

	/**
	 * Enable Level of Detail system.
	 * When disabled, all chunks render at LOD 0 (full detail).
	 * Useful for debugging LOD seams or when view distance is small.
	 * Ignored in cubic meshing mode, which always runs without LOD: greedy meshing is cubic's
	 * answer to distance. Read the effective value through IsLODEnabled().
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (EditCondition = "MeshingMode != EMeshingMode::Cubic"))
	bool bEnableLOD = true;

	/**
	 * LOD distance bands configuration. With the LOD system off (bEnableLOD off, or cubic meshing)
	 * the bands still describe distance: the far-band surface slab starts past band 0, and far-chunk
	 * compression applies from the band whose stride reaches voxel.FarCompression.MinStride.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (EditCondition = "bEnableLOD"))
	TArray<FLODBand> LODBands;

	/**
	 * Enable LOD seam handling (skirts, Transvoxel, etc.).
	 * When disabled, no seam geometry is generated between LOD levels.
	 * Useful for debugging or when LOD is disabled entirely.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (EditCondition = "bEnableLOD"))
	bool bEnableLODSeams = true;

	/** Enable view frustum culling for chunks */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD")
	bool bEnableFrustumCulling = true;

	/** Maximum view distance for chunk loading (world units) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (ClampMin = "1000"))
	float ViewDistance = 10000.0f;

	/**
	 * Surface-slab culling (heightmap worlds: InfinitePlane and IslandBowl): every column loads only the chunks around
	 * its OWN analytic surface height (± 1.5 chunks of slack, and up to the water plane) at every distance, instead of
	 * the world's full min–max height range, plus the viewer's own layer ± 2 in the columns near the viewer (the first
	 * LOD band plus two chunk widths), for caves, dungeons and digging. That cuts a column from the 8 layers of the
	 * demo's height range to 4-5 and keeps the ground streamed whatever the viewer's altitude (world modes review D8).
	 * Cave interiors and edits deeper than the slab load only near the viewer (edited chunks are also pinned within the
	 * view distance). Off: every column loads the whole height range. The name predates D8, when the slab applied
	 * beyond the first band only.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD")
	bool bSurfaceSlabCulling = true;

	/**
	 * LOD refine (detail-increasing) hysteresis deadband, in chunk-width units. A chunk
	 * upgrades to a finer LOD once the viewer crosses the band's inner edge by this many
	 * chunk widths. Keep small (eager) so detail lands at/just-before you reach a chunk;
	 * the asymmetry with LODCoarsenHysteresis still prevents flip/flop at the boundary.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (ClampMin = "0", EditCondition = "bEnableLOD"))
	float LODRefineHysteresis = 0.25f;

	/**
	 * LOD coarsen (detail-decreasing) hysteresis deadband, in chunk-width units. A chunk
	 * downgrades to a coarser LOD only once the viewer is this many chunk widths past the
	 * band's outer edge. Keep larger (damped) so terrain you just left doesn't flicker.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "LOD", meta = (ClampMin = "0", EditCondition = "bEnableLOD"))
	float LODCoarsenHysteresis = 0.5f;

	// ==================== Streaming Settings ====================

	/** Maximum chunks to load per frame (generation, meshing, render submit).
	 * Lower values reduce stuttering but slow initial loading. Mesh generation is expensive. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Streaming", meta = (ClampMin = "1", ClampMax = "64"))
	int32 MaxChunksToLoadPerFrame = 2;

	/** Maximum chunks to unload per frame */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Streaming", meta = (ClampMin = "1", ClampMax = "64"))
	int32 MaxChunksToUnloadPerFrame = 16;

	/** Time budget for streaming operations per frame (milliseconds) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Streaming", meta = (ClampMin = "0.5", ClampMax = "16"))
	float StreamingTimeSliceMS = 4.0f;

	// There is no chunk-count cap (MaxLoadedChunks was never read; world modes review WM-S3). Residency is bounded by
	// geometry: the view distance (unload at ViewDistance x 1.2, measured horizontally in heightmap worlds), each
	// column's vertical window (its surface slab, plus the viewer's layer +-2 near the viewer; the terrain's height
	// bounds), the island's footprint (R + falloff + a chunk diagonal), and edited chunks pinned out to the unload
	// distance. See Documentation/Features/LOD_SYSTEM.md, "What Bounds Residency".

	// ==================== Meshing Settings ====================

	/**
	 * Use greedy meshing to merge adjacent faces with the same material.
	 * Reduces triangle count by 40-60% but requires special material handling for texture atlases.
	 * When disabled, each voxel face is a separate quad with 0-1 UVs (simpler material setup).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Meshing")
	bool bUseGreedyMeshing = false;

	/**
	 * Calculate per-vertex ambient occlusion.
	 * Adds subtle shadowing in corners and crevices.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Meshing")
	bool bCalculateAO = true;

	/**
	 * UV scale multiplier for texture coordinates.
	 * With greedy meshing: UVs scale with merged quad size (e.g., 5x3 quad = UV 0-5, 0-3).
	 * Without greedy meshing: Each face is 0-1 * UVScale.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Meshing", meta = (ClampMin = "0.01", ClampMax = "10.0"))
	float UVScale = 1.0f;

	// ==================== Rendering Settings ====================

	/** Generate collision meshes */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	bool bGenerateCollision = true;

	/** LOD level to use for collision (higher = simpler) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering", meta = (ClampMin = "0", ClampMax = "4", EditCondition = "bGenerateCollision"))
	int32 CollisionLODLevel = 0;

	/** Chunks along a render region's edge: each region is drawn relative to its own origin, for float precision far from the world's (voxel.Render.RegionChunks; 0 = one region) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering", meta = (ClampMin = "0"))
	int32 RenderRegionChunks = 16;

	/** Chunks along a scatter region's edge (its HISMs per region); -1 = 4 in every world mode, 0 = the render regions' (voxel.Scatter.RegionChunks) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering", meta = (ClampMin = "-1"))
	int32 ScatterRegionChunks = -1;

	/**
	 * Chunks along the edge of a dense scatter type's HISM regions (D198): a static type whose density over a chunk's
	 * surface points is at least ScatterDenseMinPerChunk keeps its HISMs in regions of this many chunks, so each HISM holds
	 * fewer instances and each of its writes copies fewer (the engine's tree build copies them all); the other types keep
	 * ScatterRegionChunks'. 0 = every type in ScatterRegionChunks' regions (voxel.Scatter.DenseRegionChunks; read when the
	 * scatter manager initializes)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering", meta = (ClampMin = "0"))
	int32 ScatterDenseRegionChunks = 2;

	/**
	 * The instances a chunk that makes a scatter type dense (ScatterDenseRegionChunks): its Density times a chunk's surface
	 * points ((chunk size / surface point spacing)^2) at least this (voxel.Scatter.DenseMinPerChunk)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering", meta = (ClampMin = "0", EditCondition = "ScatterDenseRegionChunks > 0"))
	float ScatterDenseMinPerChunk = 256.0f;

	/**
	 * Whether the terrain is drawn through Nanite (D158): Auto when the project uses virtual shadow maps, On for a world
	 * built around Nanite content, Off never. Needs a platform with Nanite; never on a dedicated server.
	 * voxel.Render.Nanite overrides it for every world (-1 = this setting).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	EVoxelNaniteTerrain NaniteTerrain = EVoxelNaniteTerrain::Auto;

	/**
	 * The shadow method this world asks for while it runs (D164): Project leaves the project's; VirtualShadowMaps for a
	 * planet seen from altitude (its terrain then goes on Nanite under NaniteTerrain Auto); ShadowMaps the cascades. Set
	 * when the world's renderer starts, before NaniteTerrain's Auto reads it, and restored when the last world that set it
	 * ends; a value typed at the console wins over it. Never on a dedicated server.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	EVoxelShadowMethod ShadowMethod = EVoxelShadowMethod::Project;

	/**
	 * The material the terrain's Nanite meshes draw their opaque section with, when the terrain is on Nanite
	 * (NaniteTerrain). None: voxel.Render.Nanite.Material's (MI_VoxelMaster_Nanite, an Opaque instance of the master).
	 * MI_VoxelMaster_Tessellated displaces the terrain by each material's height map (D163: a tessellated variant of the
	 * master, a few milliseconds of GPU, so a world's choice and never a default). It is given the terrain material's
	 * parameters and the atlas's height array at runtime.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering")
	TSoftObjectPtr<UMaterialInterface> NaniteMaterial;

	/**
	 * The Nanite material a cook recorded for this world (G349): voxel.Render.Nanite.Material's at the cook, when the
	 * world's terrain is on Nanite there and it names no NaniteMaterial (RecordNaniteMaterialForCook). The cvar names a
	 * path, which is no reference the cooker follows; this soft reference in the cooked asset is, so a packaged game has
	 * the material. Only a cook writes it (PreSave with a target platform); an editor save clears it, so it is None in
	 * every asset on disk. At runtime the region component takes it for the cvar's material while the cvar is at its
	 * default (UVoxelRegionComponent::ResolveNaniteMaterialPath): a world's NaniteMaterial and a cvar set by anything
	 * come first.
	 */
	UPROPERTY()
	TSoftObjectPtr<UMaterialInterface> CookedNaniteMaterial;

	/**
	 * Runtime Virtual Textures the terrain writes into.
	 *
	 * The UVoxelRegionComponent is created at runtime by the custom-VF renderer; this list is
	 * copied onto OriginRegionComponent->RuntimeVirtualTextures BEFORE RegisterComponent() so the voxel
	 * scene proxy (created during registration) opts into the RVT pass and emits a mesh batch per
	 * RuntimeVirtualTextureMaterialType into these pages. Leave empty to disable RVT writes
	 * (zero overhead — the emission loop is a no-op when no RVT is assigned).
	 *
	 * The same URuntimeVirtualTexture asset(s) are referenced by an ARuntimeVirtualTextureVolume
	 * (defines the capture region) and sampled back by read-back materials via the
	 * "Runtime Virtual Texture Sample" node.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rendering|Runtime Virtual Texture")
	TArray<TObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;

	// ==================== Scatter Settings ====================

	/** Enable scatter system (vegetation, rocks, etc.) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter")
	bool bEnableScatter = true;

	/**
	 * Scatter configuration data asset.
	 * Defines scatter types (grass, rocks, trees) with meshes and placement rules.
	 * Create a UVoxelScatterConfiguration asset and assign it here.
	 * Null = no scatter (the manager's built-in defaults went in code review CR1, D-CR18).
	 *
	 * To create: Right-click in Content Browser -> Miscellaneous -> Data Asset -> VoxelScatterConfiguration
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter", meta = (EditCondition = "bEnableScatter"))
	TObjectPtr<UVoxelScatterConfiguration> ScatterConfiguration;

	/** Maximum distance for scatter placement (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter", meta = (ClampMin = "1000.0", EditCondition = "bEnableScatter"))
	float ScatterRadius = 10000.0f;

	/**
	 * Automatically override scatter definitions to use BlockFaceSnap placement
	 * and cubic-appropriate defaults when MeshingMode is Cubic.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Cubic", meta = (EditCondition = "bEnableScatter"))
	bool bAutoCubicScatterDefaults = true;

	// ==================== Scatter | Tree Settings ====================

	/**
	 * How voxel trees are rendered in cubic mode.
	 * VoxelData = injected into terrain (editable), HISM = mesh instances, Both = near/far split.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Trees", meta = (EditCondition = "bEnableScatter"))
	EVoxelTreeMode TreeMode = EVoxelTreeMode::VoxelData;

	/**
	 * Distance threshold for Both mode: VoxelData trees within this distance, HISM beyond.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Trees", meta = (ClampMin = "1000.0", EditCondition = "bEnableScatter && TreeMode == EVoxelTreeMode::Both"))
	float VoxelTreeMaxDistance = 10000.0f;

	/**
	 * Tree templates defining tree shapes for voxel injection.
	 * Index into this array using FScatterDefinition::TreeTemplateID.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Trees", meta = (EditCondition = "bEnableScatter"))
	TArray<FVoxelTreeTemplate> TreeTemplates;

	/**
	 * Trees per chunk (fractional part is probability).
	 * E.g., 1.5 = 1 guaranteed tree + 50% chance of a second.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Trees", meta = (ClampMin = "0.0", ClampMax = "10.0", EditCondition = "bEnableScatter"))
	float TreeDensity = 1.5f;

	/** Enable scatter debug visualization (spheres at spawn points) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Scatter|Debug", meta = (EditCondition = "bEnableScatter"))
	bool bScatterDebugVisualization = false;

	// ==================== Performance Tuning ====================

	/** Maximum concurrent async noise generation tasks (1-8). Generation runs on thread pool to avoid game thread stalls. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "8"))
	int32 MaxAsyncGenerationTasks = 2;

	/** Maximum concurrent async mesh generation tasks (1-16) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "16"))
	int32 MaxAsyncMeshTasks = 8;

	/** Maximum LOD level change remeshes queued per frame (1-8) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "8"))
	int32 MaxLODRemeshPerFrame = 4;

	/** Maximum pending meshes before throttling generation (2-16) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "2", ClampMax = "16"))
	int32 MaxPendingMeshes = 8;

	/**
	 * Maximum GPU mesh DISPATCHES launched per frame — the mesh-consumer drain rate (1-32).
	 * Was hardcoded to 2, which was far too conservative: A/B on the demo showed 2->6 cuts
	 * post-traverse queue drain ~2.5x and peak mesh backlog ~35% at zero frame cost (the
	 * per-dispatch render/game-thread cost is small vs frame time at moderate traversal).
	 * Each dispatch builds an RDG graph + ~150KB upload + 4 compute passes, so very high
	 * values trade render-thread frame time for drain rate — raise MaxAsyncMeshTasks /
	 * MaxPendingMeshes alongside it or the in-flight caps bind first. Runtime override:
	 * voxel.Stream.MaxMeshDispatchPerFrame.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "32"))
	int32 MaxMeshDispatchPerFrame = 6;

	/** Target frame rate for adaptive throttling (0 = disabled) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "0", ClampMax = "240"))
	float TargetFrameRate = 60.0f;

	/** Reduce generation work when FPS drops below target */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance")
	bool bAdaptiveThrottling = true;

	/** Maximum concurrent async scatter generation tasks (1-4). Scatter extraction and placement run on thread pool. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "4"))
	int32 MaxAsyncScatterTasks = 2;

	/** Maximum concurrent async collision cooking tasks (1-4). Collision mesh generation runs on thread pool. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "1", ClampMax = "4"))
	int32 MaxAsyncCollisionTasks = 2;

public:
	UVoxelWorldConfiguration();

	/** Get the world size of a single chunk */
	FORCEINLINE float GetChunkWorldSize() const
	{
		return ChunkSize * VoxelSize;
	}

	/**
	 * Whether the LOD system runs for this world: bEnableLOD, except that cubic meshing always runs
	 * without LOD (greedy meshing is its LOD mechanism, so cubic chunks mesh at full detail at every
	 * distance). Read this instead of bEnableLOD.
	 *
	 * @return True when chunks get distance-band LOD levels, false when every chunk is LOD 0.
	 */
	UFUNCTION(BlueprintPure, Category = "LOD")
	bool IsLODEnabled() const
	{
		return bEnableLOD && MeshingMode != EMeshingMode::Cubic;
	}

	/**
	 * Whether terrain generation can run on the GPU: bUseGPUGeneration, in every world mode. Spherical planets were
	 * held on the CPU until the GPU generator had a planet branch (SP-B3: it fell through to generic 3D noise, blobs
	 * instead of a planet); since spherical Phase 2 the GPU generates the CPU's planet (SP-B4), locked by
	 * VoxelWorlds.Generation.GPUvsCPUSphericalParity (WORLD_MODES_REVIEW_PLAN.md §16).
	 * The chunk manager also honours -VoxelForceCPU and voxel.Stream.GPUGeneration on top of this.
	 *
	 * @return True when the configuration allows GPU generation.
	 */
	UFUNCTION(BlueprintPure, Category = "Noise Generation")
	bool ShouldUseGPUGeneration() const
	{
		return bUseGPUGeneration;
	}

	/** Validate configuration and log any issues (including GetSettingsWarnings) */
	bool ValidateConfiguration() const;

	/**
	 * A planet's terrain extent over and under WorldRadius: BaseHeight with continentalness's offsets and PlanetHeightScale
	 * at its largest multiplier, the numbers GetSettingsWarnings checks the shell (PlanetMaxTerrainHeight / Depth)
	 * against (FSphericalPlanetWorldMode::GetDisplacementBounds). Spherical Phase 6's test planets size their shells
	 * from it (Scripts/setup_planet_test.py).
	 * @param OutHighest How far above WorldRadius the terrain can reach
	 * @param OutDeepest How far below WorldRadius it can reach
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	void GetPlanetTerrainExtent(float& OutHighest, float& OutDeepest) const;

	/**
	 * Settings that load and run but produce wrong results, one readable line each: a tree template using a
	 * material id the material registry does not define (KC10); on a planet, a terrain shell that does not cover
	 * the terrain's real amplitude, and water enabled while consumers still read the Z-plane WaterLevel
	 * (SPHERICAL_PLANET_REQUIREMENTS.md SP-A5). The tree templates are checked against the built-in material IDs; a
	 * world starting with the asset checks them against its own atlas (GetSettingsWarningsAgainst), and the asset's load
	 * logs only what needs no material table (GetLoadWarnings, G223).
	 *
	 * @return The warnings; empty when nothing is wrong.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Configuration")
	TArray<FString> GetSettingsWarnings() const;

	/**
	 * GetSettingsWarnings without the tree templates' materials, which only a world's material table can judge: what the
	 * asset logs when it loads (PostLoad) and when it is edited (ValidateConfiguration). A world whose atlas defines more
	 * materials than the built-in ones (the Megascans block world's trees on ids past 21) logged false warnings at every
	 * load before (G223).
	 * @return The warnings; empty when nothing is wrong.
	 */
	TArray<FString> GetLoadWarnings() const;

	/**
	 * GetSettingsWarnings with the tree templates' materials checked against a world's material table (its atlas's)
	 * instead of the registry's defaults: what a world starting with this configuration reports (UVoxelChunkManager, G101).
	 * The asset itself knows no atlas, so GetSettingsWarnings checks the built-in IDs.
	 * @param Materials The world's material table
	 * @return The warnings; empty when nothing is wrong.
	 */
	TArray<FString> GetSettingsWarningsAgainst(const FVoxelMaterialTable& Materials) const;

private:
	/**
	 * The warnings of GetSettingsWarnings, the trees' materials checked against Materials when there is one.
	 * @param Materials The material table to check the tree templates against; null skips them
	 * @return The warnings; empty when nothing is wrong.
	 */
	TArray<FString> CollectSettingsWarnings(const FVoxelMaterialTable* Materials) const;

public:

	/**
	 * Get the spawn position for spherical planet mode over the datum (no terrain: the configuration has no world mode).
	 * Returns WorldOrigin + SpawnDirection * (WorldRadius + PlanetSpawnAltitude). For the point over the terrain use
	 * UVoxelChunkManager::GetSpawnPosition (spherical SP-B11).
	 *
	 * PlanetSpawnLocation values:
	 *   0 = +X (Equator East)
	 *   1 = +Y (Equator North)
	 *   2 = +Z (North Pole) - Default
	 *   3 = -Z (South Pole)
	 *
	 * Only valid when WorldMode == SphericalPlanet.
	 */
	FVector GetPlanetSpawnPosition() const;

	/**
	 * Object path of a configuration that replaces the one assigned to the voxel world actor, or an
	 * empty string when none is set. Lets benchmarks and reviews A/B world modes and meshing modes on
	 * one map without editing it.
	 *
	 * Sources, in priority order: the -VoxelConfig=<ObjectPath> command-line switch (headless and
	 * standalone runs), then the voxel.World.ConfigOverride console variable (set it in the editor before
	 * pressing Play). Read when a voxel world initializes, so a change applies to the next PIE session.
	 *
	 * @return Object path such as /Game/PluginTesting/Tests/Review/Review_Cubic, or empty.
	 */
	static FString GetOverridePath();

	/** Logs GetLoadWarnings, so a bad asset is reported when it loads. */
	virtual void PostLoad() override;

	/** At a cook, records the Nanite material the world needs (RecordNaniteMaterialForCook); an editor save clears the record */
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;

	/**
	 * Whether a cook must take this world's Nanite material by reference: its terrain is on Nanite by its setting as the
	 * cooking process reads it (G349). NaniteTerrain through ResolveVoxelNaniteSetting, with voxel.Render.Nanite as the
	 * override, and for Auto the virtual shadow maps the world will run with: ShadowMethod's when it names them,
	 * r.Shadow.Virtual.Enable's (the project's renderer setting) for Project. What only the playing machine knows (a
	 * platform without Nanite, a dedicated server) is not asked: a cook takes the material where the setting wants it.
	 *
	 * @return True if the setting puts the terrain on Nanite
	 */
	bool NeedsNaniteMaterialAtCook() const;

	/**
	 * Record the Nanite material a cook must take (G349): when NeedsNaniteMaterialAtCook and the world names no
	 * NaniteMaterial, CookedNaniteMaterial becomes voxel.Render.Nanite.Material's value (the project's, as the cook reads
	 * it), if that asset exists; otherwise it is cleared. PreSave calls it at a cook only.
	 *
	 * @return True if a material was recorded
	 */
	bool RecordNaniteMaterialForCook();

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
};
