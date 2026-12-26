// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelGenerationShared.ush"
#include "VoxelCaveTypes.generated.h"

/**
 * Type of cave geometry to generate.
 * Each type uses different noise field composition for distinct shapes.
 */
UENUM(BlueprintType)
enum class ECaveType : uint8
{
	/** Large, open caverns created by single noise threshold carving */
	Cheese,

	/** Winding tunnel networks created by dual-noise field intersection */
	Spaghetti,

	/** Thin, narrow passages created by tight dual-noise intersection */
	Noodle
};

// The GPU reads the same integers (VoxelGenerationShared.ush).
static_assert(static_cast<int32>(ECaveType::Cheese) == VOXELGEN_CAVE_TYPE_CHEESE, "ECaveType and the shader disagree");
static_assert(static_cast<int32>(ECaveType::Spaghetti) == VOXELGEN_CAVE_TYPE_SPAGHETTI, "ECaveType and the shader disagree");
static_assert(static_cast<int32>(ECaveType::Noodle) == VOXELGEN_CAVE_TYPE_NOODLE, "ECaveType and the shader disagree");

/**
 * Configuration for a single cave generation layer.
 * Multiple layers compose to create varied underground cave networks.
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FCaveLayerConfig
{
	GENERATED_BODY()

	/** Enable this cave layer */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer")
	bool bEnabled = true;

	/** Type of cave geometry this layer generates */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer")
	ECaveType CaveType = ECaveType::Cheese;

	/** Seed offset added to world seed for this layer's noise (ensures unique patterns per layer) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer")
	int32 SeedOffset = 0;

	// ==================== Noise Parameters ====================

	/** Base frequency of cave noise (lower = larger caves) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Noise", meta = (ClampMin = "0.00001", ClampMax = "0.1"))
	float Frequency = 0.005f;

	/** Number of fBm octaves */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Noise", meta = (ClampMin = "1", ClampMax = "8"))
	int32 Octaves = 3;

	/** Amplitude falloff per octave */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Noise", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Persistence = 0.5f;

	/** Frequency multiplier per octave */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Noise", meta = (ClampMin = "1.0", ClampMax = "4.0"))
	float Lacunarity = 2.0f;

	// ==================== Carving Parameters ====================

	/**
	 * Noise threshold for carving.
	 * Cheese: noise above this value is carved (higher = less caves).
	 * Spaghetti/Noodle: both noise fields must be within [-Threshold, Threshold] to carve.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Carving", meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float Threshold = 0.5f;

	/** Strength of density subtraction when carving [0, 1] */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Carving", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float CarveStrength = 1.0f;

	/** Falloff smoothness at cave edges. Higher = softer edges. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Carving", meta = (ClampMin = "0.01", ClampMax = "1.0"))
	float CarveFalloff = 0.1f;

	// ==================== Depth Constraints ====================

	/** Minimum depth below surface for caves (in voxels). Prevents surface breakout. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Depth", meta = (ClampMin = "0"))
	float MinDepth = 5.0f;

	/** Maximum depth below surface for caves (in voxels, 0 = no limit) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Depth")
	float MaxDepth = 0.0f;

	/** Width of depth fade zone at MinDepth and MaxDepth boundaries (in voxels) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Depth", meta = (ClampMin = "1.0", ClampMax = "20.0"))
	float DepthFadeWidth = 4.0f;

	// ==================== Shape Control ====================

	/**
	 * Vertical scale factor for cave noise sampling: the noise is sampled at Z * VerticalScale (the altitude scaled so on a
	 * planet). Values < 1.0 stretch the caves vertically (taller), > 1.0 flatten them (more horizontal).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Shape", meta = (ClampMin = "0.1", ClampMax = "3.0"))
	float VerticalScale = 0.5f;

	// ==================== Dual-Noise (Spaghetti/Noodle only) ====================

	/** Seed offset for the second noise field (Spaghetti/Noodle only) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Dual Noise", meta = (EditCondition = "CaveType != ECaveType::Cheese"))
	int32 SecondNoiseSeedOffset = 7777;

	/** Frequency scale multiplier for the second noise field relative to the first */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Cave Layer|Dual Noise", meta = (ClampMin = "0.5", ClampMax = "3.0", EditCondition = "CaveType != ECaveType::Cheese"))
	float SecondNoiseFrequencyScale = 1.2f;

	FCaveLayerConfig() = default;
};

/**
 * The settings of cave entrances (D227, D241): seeded tunnels from the surface that end in a cave, one site a cell of a
 * lattice, placed on the steepest ground the cell offers. Heightmap worlds (smooth or block, D435) with caves on only;
 * a planet ignores them. Off by default: a world that has not turned them on generates what it did.
 * Held on UVoxelCaveConfiguration (Entrances). Every value is read through Sanitized, so an odd setting is held in range
 * and the fingerprint term hashes the held values.
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelCaveEntranceSettings
{
	GENERATED_BODY()

	/** Whether the world's caves have entrances: tunnels from the surface down to a cave */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances")
	bool bEnableEntrances = false;

	/** Side of a lattice cell, in world units: a cell holds at most one entrance (held to 5000 .. 400000) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "5000", ClampMax = "400000", EditCondition = "bEnableEntrances"))
	float CellSize = 30000.0f;

	/**
	 * How many places a cell tries for its entrance, the steepest first (held to 1 .. 32). 32 by default: the walk widened
	 * so that a cell keeps its mouth on its steep ground with the floor rule (D246)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "1", ClampMax = "32", EditCondition = "bEnableEntrances"))
	int32 Candidates = 32;

	/** Chance that a cell has an entrance at all, 0 to 1 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "1", EditCondition = "bEnableEntrances"))
	float Probability = 1.0f;

	/** How steeply a tunnel descends, in degrees under the horizontal (held to 10 .. 60) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "10", ClampMax = "60", EditCondition = "bEnableEntrances"))
	float DescentAngle = 30.0f;

	/** The longest a tunnel may run before it reaches a cave, in world units (held to 600 .. 60000) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "600", ClampMax = "60000", EditCondition = "bEnableEntrances"))
	float MaxLength = 20000.0f;

	/**
	 * Width of a tunnel, in world units (held to two voxels .. 1600). 350 by default, a 3.5 m tube: narrowed so that a cell
	 * keeps its mouth on its steep ground with the floor rule (D246)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "1600", EditCondition = "bEnableEntrances"))
	float Width = 350.0f;

	/** The gentlest ground, in degrees, a mouth may open on */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "90", EditCondition = "bEnableEntrances"))
	float SlopeMin = 0.0f;

	/** The steepest ground, in degrees, a mouth may open on (a range given upside down is swapped) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "90", EditCondition = "bEnableEntrances"))
	float SlopeMax = 90.0f;

	/** From this slope, in degrees, a tunnel heads up the slope, into the rising ground, rather than where its seed points */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "90", EditCondition = "bEnableEntrances"))
	float IntoSlopeMinAngle = 10.0f;

	/**
	 * The most a cave's floor may lie under or over a tunnel's floor where the tunnel meets it, in world units (held to half
	 * a voxel .. 400): a tunnel arrives only where its walker can step down into the cave and back up, and a heading whose
	 * floor opens onto a greater drop on the way is refused (D245). 100 by default, under a pawn's jump
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "400", EditCondition = "bEnableEntrances"))
	float ArrivalDrop = 100.0f;

	/**
	 * How many headings a candidate's tunnel is walked on, the arrival that lies deepest kept (D246; held to 1 .. 8): the
	 * first heading, then turned 40 degrees to one side and the other, then 80, and so on. 8 by default: the walk widened so
	 * that a cell keeps its mouth on its steep ground with the floor rule
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "1", ClampMax = "8", EditCondition = "bEnableEntrances"))
	int32 Headings = 8;

	/**
	 * The radius, in world units on the ground's plane, inside which scatter places nothing on the ground about a mouth:
	 * the cleared area is a capsule along the tunnel's first 8 m, from the mouth along the tube's first step in XY
	 * (ScatterEntranceClearLength; D249), so the mouth and the ground over the tunnel's start read as bare ground (held to
	 * 0 .. 3000; 0 = nothing cleared). Held to MaxLength less 800 uu too, and to at least 0 (G441): scatter finds the
	 * mouths in the store's cells about a chunk, which are sure to hold only those within the longest tunnel of it, and the
	 * capsule reaches its radius past its 8 m segment's far end. On a block world no voxel tree is planted inside it either
	 * (D435). It shapes no tunnel, and the voxel trees' settings are not in the save fingerprint, so it is not in Describe
	 * and not in the fingerprint
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "3000", EditCondition = "bEnableEntrances"))
	float ClearRadius = 600.0f;

	/**
	 * The width, in world units on the ground's plane, of a band past ClearRadius in which scatter thins toward the
	 * capsule's edge instead of stopping at it (G417): a point on the ground at a distance d from the clear segment, with
	 * ClearRadius <= d < ClearRadius + ClearFeather, keeps its spawn weight times the smoothstep of
	 * (d - ClearRadius) / ClearFeather, rising from 0 at the radius to 1 at the band's outer edge. 0 by default: the edge is
	 * hard, as before. Held to 0 .. 3000 and so that ClearRadius plus it is at most MaxLength less 800 uu, for the reason
	 * ClearRadius is (G441). Nothing is thinned when ClearRadius is 0. Scatter's alone: it changes no voxel, so it is not
	 * in Describe and not in the save fingerprint
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances", meta = (ClampMin = "0", ClampMax = "3000", EditCondition = "bEnableEntrances"))
	float ClearFeather = 0.0f;

	/**
	 * These settings held in their ranges.
	 *
	 * @param VoxelSize The world's voxel size in world units (the least width is two voxels)
	 * @return The settings with every value clamped, the slope range swapped when upside down
	 */
	FVoxelCaveEntranceSettings Sanitized(float VoxelSize) const;

	/**
	 * A text of the values that shape the entrances, for the save fingerprint (not ClearRadius or ClearFeather, which shape
	 * no tunnel).
	 * Call it on the sanitised settings: two settings that sanitise alike then describe alike.
	 *
	 * @return Empty when entrances are off, else the values in a fixed format
	 */
	FString Describe() const;
};

/**
 * Per-biome override for cave generation.
 * Allows scaling or disabling caves in specific biomes.
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FBiomeCaveOverride
{
	GENERATED_BODY()

	/** Biome ID to override (index into biome configuration) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome Cave Override")
	uint8 BiomeID = 0;

	/** Cave density scale for this biome (0 = no caves, 1 = normal, >1 = more caves) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome Cave Override", meta = (ClampMin = "0.0", ClampMax = "3.0"))
	float CaveScale = 1.0f;

	/** Override MinDepth for this biome (-1 = use layer default) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome Cave Override")
	float MinDepthOverride = -1.0f;

	FBiomeCaveOverride() = default;
};
