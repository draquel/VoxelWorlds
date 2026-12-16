// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelCaveTypes.h"
#include "VoxelCaveConfiguration.generated.h"

/**
 * Data asset for configuring cave generation in a voxel world.
 *
 * Defines cave layers (cheese caverns, spaghetti tunnels, noodle passages),
 * per-biome overrides, and cave wall material settings.
 *
 * Create this asset in the Content Browser:
 *   Right-click -> Miscellaneous -> Data Asset -> VoxelCaveConfiguration
 *
 * @see UVoxelWorldConfiguration
 * @see FCaveLayerConfig
 */
UCLASS(BlueprintType)
class VOXELCORE_API UVoxelCaveConfiguration : public UDataAsset
{
	GENERATED_BODY()

public:
	UVoxelCaveConfiguration();

	// ==================== Cave Layers ====================

	/** Enable cave generation */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves")
	bool bEnableCaves = true;

	/**
	 * Cave layers to compose. Each layer generates a different type of cave.
	 * Layers are composited via union (max carve density) — overlapping caves merge naturally.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves")
	TArray<FCaveLayerConfig> CaveLayers;

	// ==================== Biome Overrides ====================

	/**
	 * Per-biome cave scaling and depth overrides.
	 * Use to disable caves in deserts, increase in mountains, etc.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves|Biome Overrides")
	TArray<FBiomeCaveOverride> BiomeOverrides;

	// ==================== Underwater Suppression ====================

	/**
	 * Minimum depth below seabed for caves when terrain surface is below water level.
	 * Applied regardless of biome — catches transition zones where ocean biome
	 * isn't assigned but terrain is still underwater. Set to 0 to disable.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves|Underwater", meta = (ClampMin = "0"))
	float UnderwaterMinDepth = 0.0f;

	/**
	 * Whether any generated layer (GetGeneratedLayers) can carve at a depth under the ground (voxels) for some biome, under
	 * the sea or not: its depth window (MinDepth less the fade, MaxDepth plus it), the minimum depth the shallowest of the layer's own, a biome
	 * override's and the underwater one (CalculateCaveDensity replaces the layer's with those). Outside every layer's window
	 * the carve is 0 for any biome, so a reader need not find the biome first (world modes review G72).
	 *
	 * @param DepthBelowSurface Depth under the generated ground, in voxels
	 * @return True when a layer's window holds the depth
	 */
	bool AnyLayerReachesDepth(float DepthBelowSurface) const;

	// ==================== Cave Wall Material ====================

	/** Override material on cave wall surfaces */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves|Materials")
	bool bOverrideCaveWallMaterial = false;

	/** Material ID to apply on cave walls (index into material atlas) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves|Materials", meta = (EditCondition = "bOverrideCaveWallMaterial"))
	uint8 CaveWallMaterialID = 2;

	/** Minimum depth below surface for cave wall material override (in voxels) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Caves|Materials", meta = (ClampMin = "0", EditCondition = "bOverrideCaveWallMaterial"))
	float CaveWallMaterialMinDepth = 10.0f;

	// ==================== Entrances ====================

	/** Tunnels from the surface that end in a cave (heightmap worlds with smooth meshing; off by default) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Caves|Entrances")
	FVoxelCaveEntranceSettings Entrances;

	// ==================== Methods ====================

	/**
	 * Initialize default cave layers (Cheese, Spaghetti, Noodle).
	 * Called by constructor. Can be called manually to reset to defaults.
	 */
	void InitializeDefaults();

	/**
	 * Get the biome cave scale for a given biome ID.
	 * @param BiomeID Biome to look up
	 * @return Cave scale factor (0 = no caves, 1 = normal)
	 */
	float GetBiomeCaveScale(uint8 BiomeID) const;

	/**
	 * Get the minimum depth override for a given biome ID.
	 * @param BiomeID Biome to look up
	 * @return MinDepth override, or -1 if no override
	 */
	float GetBiomeMinDepthOverride(uint8 BiomeID) const;

	/** Check if any cave layers are enabled */
	bool HasEnabledLayers() const;

	/**
	 * The layers a world generates (D243): the first VOXELGEN_MAX_GPU_CAVE_LAYERS entries of CaveLayers with bEnabled, in
	 * array order. The one decider every reader takes: the CPU's cave carve (CalculateCaveDensity, and through it the
	 * chunk generators and the single-voxel reader), AnyLayerReachesDepth and the GPU generator's packing, whose lane k is
	 * the k-th entry of OutGenerated. An enabled layer after those is left out by both generators.
	 *
	 * @param OutGenerated Filled with the indices into CaveLayers of the generated layers, at most VOXELGEN_MAX_GPU_CAVE_LAYERS
	 * @param OutLeftOut When given, filled with the indices of the enabled layers left out (empty at or under the limit)
	 */
	void GetGeneratedLayers(TArray<int32, TInlineAllocator<4>>& OutGenerated, TArray<int32>* OutLeftOut = nullptr) const;

	/**
	 * A configuration that enables more layers than a world generates, in one sentence: the asset, the count of enabled
	 * layers, the limit, the layers taken and the layers left out. The text a world's settings warnings, the error at a
	 * world's start and the asset's validation report (D243).
	 *
	 * @return The sentence; empty when no enabled layer is left out
	 */
	FString DescribeLayersOverLimit() const;

#if WITH_EDITOR
	/**
	 * Validates the asset: a configuration that enables more layers than a world generates is an error (the sentence of
	 * DescribeLayersOverLimit).
	 *
	 * @param Context The validation context the error is added to
	 * @return Invalid with layers over the limit, else Valid (or what the base class returns, when that is worse)
	 */
	virtual EDataValidationResult IsDataValid(class FDataValidationContext& Context) const override;
#endif
};
