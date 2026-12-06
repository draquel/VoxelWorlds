// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelGenerationShared.ush"
#include "VoxelCoreTypes.generated.h"

/**
 * World generation mode determining terrain shape and coordinate system.
 */
UENUM(BlueprintType)
enum class EWorldMode : uint8
{
	/** Infinite flat plane extending in X/Y, height in Z */
	InfinitePlane,

	/** Spherical planet with radial coordinates */
	SphericalPlanet,

	/** Island with bowl-shaped falloff at edges */
	IslandBowl
};

// The GPU reads the same integers (VoxelGenerationShared.ush).
static_assert(static_cast<int32>(EWorldMode::InfinitePlane) == VOXELGEN_WORLD_MODE_INFINITE_PLANE, "EWorldMode and the shader disagree");
static_assert(static_cast<int32>(EWorldMode::SphericalPlanet) == VOXELGEN_WORLD_MODE_SPHERICAL_PLANET, "EWorldMode and the shader disagree");
static_assert(static_cast<int32>(EWorldMode::IslandBowl) == VOXELGEN_WORLD_MODE_ISLAND_BOWL, "EWorldMode and the shader disagree");

/**
 * Meshing algorithm for converting voxels to renderable geometry.
 */
UENUM(BlueprintType)
enum class EMeshingMode : uint8
{
	/** Block-style cubic voxels with face culling */
	Cubic,

	/** Marching Cubes isosurface extraction for smooth terrain */
	MarchingCubes,

	/** Smooth terrain using Dual Contouring with QEF vertex placement.
	 *  Produces seamless LOD transitions without Transvoxel transition cells. */
	DualContouring
};

/**
 * Whether a world's terrain (chunk interiors and seam buckets) is drawn through Nanite (D158): the meshes encoded as Nanite
 * resources at runtime, for a world built around Nanite content or virtual shadow maps. Without it the terrain is drawn as
 * it always was, with no encode and no cost.
 */
UENUM(BlueprintType)
enum class EVoxelNaniteTerrain : uint8
{
	/** Never: the terrain's own renderer */
	Off,

	/** Always, where the platform supports Nanite */
	On,

	/** When the project draws its shadows with virtual shadow maps (r.Shadow.Virtual.Enable when the world starts), which
	 *  need the terrain on Nanite to cache its shadow; otherwise as Off */
	Auto
};

/**
 * What a world's Nanite setting asks for, before what the machine can draw: the setting's part of
 * ResolveVoxelNaniteTerrain (VoxelRendering), which the runtime adds the platform and the process to, and what a cook
 * reads to know whether a world needs its Nanite material (UVoxelWorldConfiguration::NeedsNaniteMaterialAtCook, G349).
 *
 * @param Setting         The world's setting (UVoxelWorldConfiguration::NaniteTerrain)
 * @param Override        voxel.Render.Nanite: -1 = the setting, 0 = off, 1 = on
 * @param bVirtualShadows Whether virtual shadow maps are on (what Auto follows)
 * @return True if the setting puts the terrain on Nanite
 */
inline bool ResolveVoxelNaniteSetting(EVoxelNaniteTerrain Setting, int32 Override, bool bVirtualShadows)
{
	if (Override >= 0)
	{
		return Override != 0;
	}
	switch (Setting)
	{
	case EVoxelNaniteTerrain::On:
		return true;
	case EVoxelNaniteTerrain::Auto:
		return bVirtualShadows;
	case EVoxelNaniteTerrain::Off:
	default:
		return false;
	}
}

/**
 * The shadow method a world asks for while it runs (D164): the project's, or virtual shadow maps or shadow maps for this
 * world alone. A planet seen from altitude draws the terrain's distant cast shadows only with virtual shadow maps, at
 * about the GPU time of shadow maps (with its terrain on Nanite, which EVoxelNaniteTerrain::Auto then gives it); a plane
 * world pays more for them. The shadow method is a project-wide setting (r.Shadow.Virtual.Enable), so a world's choice
 * holds from its renderer's start to its end.
 */
UENUM(BlueprintType)
enum class EVoxelShadowMethod : uint8
{
	/** The project's setting, untouched */
	Project,

	/** Virtual shadow maps while the world runs */
	VirtualShadowMaps,

	/** Shadow maps (cascades) while the world runs */
	ShadowMaps
};

/**
 * Edit operation mode for terrain modifications.
 */
UENUM(BlueprintType)
enum class EEditMode : uint8
{
	/** Set voxel to specific value */
	Set,

	/** Add density (build terrain) */
	Add,

	/** Subtract density (dig terrain) */
	Subtract,

	/** Change material without affecting density */
	Paint
};

/**
 * Face direction for cubic voxels.
 */
UENUM(BlueprintType)
enum class EVoxelFace : uint8
{
	Top,      // +Z
	Bottom,   // -Z
	North,    // +Y
	South,    // -Y
	East,     // +X
	West      // -X
};

/**
 * How a scatter definition's mesh is rendered.
 */
UENUM(BlueprintType)
enum class EScatterMeshType : uint8
{
	/** Standard: assigned static mesh via HISM */
	StaticMesh,

	/** Runtime cross-billboard (2 intersecting quads) for grass/flowers */
	CrossBillboard,

	/** Trees stamped directly into VoxelData (editable terrain) */
	VoxelInjection
};

/**
 * How scatter positions are determined on the surface.
 */
UENUM(BlueprintType)
enum class EScatterPlacementMode : uint8
{
	/** Default: density-interpolated positions (smooth terrain) */
	SurfaceInterpolated,

	/** Snap to block face center (cubic terrain) */
	BlockFaceSnap
};

/**
 * Chunk state in the streaming lifecycle.
 */
UENUM(BlueprintType)
enum class EChunkState : uint8
{
	/** Chunk is not loaded */
	Unloaded,

	/** Chunk is queued for generation */
	PendingGeneration,

	/** Voxel data is being generated */
	Generating,

	/** Chunk is queued for meshing */
	PendingMeshing,

	/** Mesh is being generated */
	Meshing,

	/** Chunk is fully loaded and visible */
	Loaded,

	/** Chunk is queued for unloading */
	PendingUnload
};

/**
 * Residency of a chunk's voxel payload — the form the ChunkSize^3 FVoxelData array is held in.
 *
 * Far-chunk compression keeps a settled far chunk's voxel data in a compact form and
 * materializes the raw array on demand through FChunkDescriptor::EnsureResident(). This accessor
 * funnel (PR A) is established up front so later tiers add states without re-touching call sites;
 * until the uniform (PR B) and compressed (PR C) tiers land, only Empty and Resident occur.
 */
UENUM()
enum class EVoxelDataResidency : uint8
{
	/** No voxel payload (never generated, or unloaded/freed). */
	Empty,

	/** Raw ChunkSize^3 FVoxelData array is present in FChunkDescriptor::VoxelData. */
	Resident,

	/** Uniform chunk collapsed to a single value (PR B); raw array is empty. */
	Uniform,

	/** Payload held compressed in a side buffer (PR C); raw array is empty. */
	Compressed
};

/** Voxel density threshold - values below are air, at or above are solid (the GPU's value too: VoxelGenerationShared.ush) */
constexpr uint8 VOXEL_SURFACE_THRESHOLD = VOXELGEN_SURFACE_THRESHOLD;

/** Maximum supported LOD levels */
constexpr int32 VOXEL_MAX_LOD_LEVELS = 8;

/** Default chunk size (voxels per edge) */
constexpr int32 VOXEL_DEFAULT_CHUNK_SIZE = 32;

/** Maximum material types supported */
constexpr int32 VOXEL_MAX_MATERIALS = 256;

/** Maximum biome types supported */
constexpr int32 VOXEL_MAX_BIOMES = 256;

/**
 * Type of noise algorithm to use for terrain generation.
 */
UENUM(BlueprintType)
enum class EVoxelNoiseType : uint8
{
	/** Classic Perlin noise - smooth gradient noise */
	Perlin,

	/** Simplex noise - faster and less directional artifacts than Perlin */
	Simplex,

	/** Cellular (Worley) noise - organic cell patterns, F1 distance */
	Cellular,

	/** Voronoi noise - cell edge patterns, F2-F1 distance */
	Voronoi
};

// The GPU reads the same integers (VoxelGenerationShared.ush).
static_assert(static_cast<int32>(EVoxelNoiseType::Perlin) == VOXELGEN_NOISE_TYPE_PERLIN, "EVoxelNoiseType and the shader disagree");
static_assert(static_cast<int32>(EVoxelNoiseType::Simplex) == VOXELGEN_NOISE_TYPE_SIMPLEX, "EVoxelNoiseType and the shader disagree");
static_assert(static_cast<int32>(EVoxelNoiseType::Cellular) == VOXELGEN_NOISE_TYPE_CELLULAR, "EVoxelNoiseType and the shader disagree");
static_assert(static_cast<int32>(EVoxelNoiseType::Voronoi) == VOXELGEN_NOISE_TYPE_VORONOI, "EVoxelNoiseType and the shader disagree");

/**
 * Parameters controlling noise-based terrain generation.
 *
 * fBm (Fractal Brownian Motion) combines multiple octaves of noise
 * to create natural-looking terrain with both large features and fine detail.
 * The result is normalised to about [-1, 1] (the octave sum over the sum of the octave weights, the first weight 1);
 * callers scale it themselves (HeightScale for the terrain). There is no amplitude: one divided out (G88).
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelNoiseParams
{
	GENERATED_BODY()

	/** Type of noise algorithm */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	EVoxelNoiseType NoiseType = EVoxelNoiseType::Simplex;

	/** Random seed for noise generation (0 = use world seed) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	int32 Seed = 0;

	/** Number of noise layers to combine (more = more detail, slower) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "1", ClampMax = "16"))
	int32 Octaves = 6;

	/** Base frequency of noise (lower = larger features) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "0.00000001", ClampMax = "1.0"))
	float Frequency = 0.001f;

	/** Frequency multiplier per octave (typically 2.0) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "1.0", ClampMax = "4.0"))
	float Lacunarity = 2.0f;

	/** Amplitude multiplier per octave (typically 0.5) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Persistence = 0.5f;

	/**
	 * Ridged fBm: each octave's sample n becomes (1 - |n|)^2, so its zero crossings turn into sharp crests, and the
	 * normalised sum [0, 1] is mapped back to [-1, 1] (the terrain's mountain ranges). Off for every field but the
	 * terrain's, which a world opts into; the noise type and the lattice are unchanged.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	bool bRidged = false;

	FVoxelNoiseParams() = default;
};
