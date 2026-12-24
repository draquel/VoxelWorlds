// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "Curves/CurveFloat.h"
#include "VoxelBiomeDefinition.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelGenerationShared.ush"
#include "VoxelBiomeConfiguration.generated.h"

/**
 * Data asset for configuring biomes in a voxel world.
 *
 * Defines all biomes with their climate ranges (temperature/moisture),
 * material assignments, and blending parameters.
 *
 * Create this asset in the Content Browser, configure biomes,
 * and assign it to your VoxelWorldConfiguration.
 *
 * @see UVoxelWorldConfiguration
 * @see FBiomeDefinition
 */
UCLASS(BlueprintType)
class VOXELCORE_API UVoxelBiomeConfiguration : public UDataAsset
{
	GENERATED_BODY()

public:
	UVoxelBiomeConfiguration();

	/** Rebuild caches after deserialization loads actual property values */
	virtual void PostLoad() override;

	// ==================== Biome Definitions ====================

	/**
	 * All biome definitions for this world.
	 * Biomes are selected based on temperature and moisture values.
	 * Order matters for priority when ranges overlap.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biomes")
	TArray<FBiomeDefinition> Biomes;

	// ==================== Blending Settings ====================

	/**
	 * Width of biome blend zone in temperature/moisture space.
	 * Higher values create smoother transitions between biomes.
	 * Range: 0.01 (sharp edges) to 0.5 (very gradual blending)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Blending", meta = (ClampMin = "0.01", ClampMax = "0.5"))
	float BiomeBlendWidth = 0.15f;

	// ==================== Height Material Overrides ====================

	/**
	 * Enable height-based material overrides (snow at peaks, rock at altitude, etc.)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Height Materials")
	bool bEnableHeightMaterials = true;

	/**
	 * Rules for overriding materials based on world height.
	 * Applied after biome selection. Checked in priority order (highest first).
	 * Example: Snow above 5000 units, exposed rock between 3000-4000 units.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Height Materials", meta = (EditCondition = "bEnableHeightMaterials"))
	TArray<FHeightMaterialRule> HeightMaterialRules;

	// ==================== Ore Vein Settings ====================

	/**
	 * Enable ore vein generation.
	 * When enabled, ore deposits are placed using 3D noise patterns.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ore Veins")
	bool bEnableOreVeins = true;

	/**
	 * Global ore vein configurations.
	 * These ores spawn in all biomes (unless overridden by biome-specific ores).
	 * Checked in priority order (highest first).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Ore Veins", meta = (EditCondition = "bEnableOreVeins"))
	TArray<FOreVeinConfig> GlobalOreVeins;

	// ==================== Deep rock (G407) ====================

	/**
	 * A rock of its own below a depth under the surface: a solid voxel at DeepRockMinDepth or deeper takes DeepRockMaterialID
	 * in place of the material the biome, the height rules, a conditioning line's band and the cave wall override gave it,
	 * and an entrance tube's wall takes it in place of the cave wall material there; the ores still win over it. Read by
	 * both generators on heightmap worlds (the plane, the island, a block world) and by the surface readers; a planet
	 * ignores it. Off by default: no voxel changes (VoxelDeepRock::Applies).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Biomes|Deep rock")
	bool bEnableDeepRock = false;

	/** The deep rock's material */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Biomes|Deep rock", meta = (EditCondition = "bEnableDeepRock"))
	uint8 DeepRockMaterialID = 2;

	/**
	 * The depth the deep rock starts at, in voxels under the surface: the depth the materials read (in the 3D relief's band
	 * the depth under the relief's surface). With a minimum under half of DeepRockBlendDepth the deep rock reaches the
	 * surface in the generated chunks and in the surface conditions, while the surface material shares that the far field
	 * and the map read do not take it, so keep the minimum at or above half the blend.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Biomes|Deep rock", meta = (ClampMin = "0", EditCondition = "bEnableDeepRock"))
	float DeepRockMinDepth = 80.0f;

	/**
	 * The band about DeepRockMinDepth over which the change is dithered, in voxels: a voxel's start depth is DeepRockMinDepth
	 * plus up to half of this either way, by a hash of its position. 0: a sharp line at DeepRockMinDepth
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Biomes|Deep rock", meta = (ClampMin = "0", EditCondition = "bEnableDeepRock"))
	float DeepRockBlendDepth = 4.0f;

	// ==================== Underwater Material Settings ====================

	/**
	 * Enable underwater material overrides.
	 * When enabled and terrain is below water level, use biome's underwater materials.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Underwater")
	bool bEnableUnderwaterMaterials = true;

	/**
	 * Default underwater material ID (used when biome doesn't specify one).
	 * Typically Sand (3) for a beach-like underwater appearance.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Underwater", meta = (EditCondition = "bEnableUnderwaterMaterials"))
	uint8 DefaultUnderwaterMaterial = 3; // EVoxelMaterial::Sand

	// ==================== Noise Parameters ====================

	/**
	 * Frequency for temperature noise (lower = larger biome regions).
	 * This controls how quickly temperature varies across the world.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "0.000000001", ClampMax = "0.001"))
	float TemperatureNoiseFrequency = 0.00005f;

	/**
	 * Frequency for moisture noise (lower = larger biome regions).
	 * This controls how quickly moisture varies across the world.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "0.000000001", ClampMax = "0.001"))
	float MoistureNoiseFrequency = 0.00007f;

	/**
	 * Seed offset for temperature noise (added to world seed).
	 * Change this to get different temperature patterns with the same world seed.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	int32 TemperatureSeedOffset = 1234;

	/**
	 * Seed offset for moisture noise (added to world seed).
	 * Change this to get different moisture patterns with the same world seed.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	int32 MoistureSeedOffset = 5678;

	// ==================== Climate shaping ====================

	/**
	 * Remap temperature and moisture through the fields' fixed distribution (VOXELGEN_CLIMATE_CDF), so each is uniform
	 * on [-1, 1]: a biome's box then covers its share of the world (a box of width 0.5 on one axis, a quarter). The raw
	 * 2-octave fields cluster near 0, so without it a box near +-1 is nearly empty. Moves every biome border of a world
	 * that turns it on.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate")
	bool bEqualizeClimate = false;

	/**
	 * Planets: how far temperature leans toward latitude, 0 (the noise field alone) to 1 (latitude alone). The latitude
	 * temperature is 1 at the equator and -1 at the poles, linear in sin(latitude), so it is uniform by area like an
	 * equalised field. Ignored on heightmap worlds.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate", meta = (ClampMin = "0", ClampMax = "1"))
	float TemperatureLatitudeWeight = 0.0f;

	/**
	 * Temperature lost per 10,000 uu (100 m) of terrain above the datum (world Z 0 on a heightmap, the datum radius on a
	 * planet, as the height rules measure it), so high ground turns to the colder biomes. 0 = off. Applied after the
	 * latitude blend; the result is clamped to [-1, 1] with the other axes.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Climate", meta = (ClampMin = "0", ClampMax = "10"))
	float TemperatureLapseRate = 0.0f;

	// ==================== Continentalness ====================

	/**
	 * Enable continentalness as a biome selection axis and terrain height modulator.
	 * When enabled, a third noise axis controls large-scale land/water distribution.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Continentalness")
	bool bEnableContinentalness = false;

	/**
	 * Frequency for continentalness noise (lower = larger land masses).
	 * Default is very low for continental-scale features.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (ClampMin = "0.000000001", ClampMax = "0.001", EditCondition = "bEnableContinentalness"))
	float ContinentalnessNoiseFrequency = 0.00002f;

	/**
	 * Seed offset for continentalness noise (added to world seed).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (EditCondition = "bEnableContinentalness"))
	int32 ContinentalnessSeedOffset = 9012;

	/**
	 * Remap continentalness through the fields' fixed distribution, uniform on [-1, 1], before the height curves and
	 * the biome gate read it: a curve key at c then sits at the (c + 1) / 2 quantile of the land. Moves the coasts and
	 * the heights of a world that turns it on.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Continentalness", meta = (EditCondition = "bEnableContinentalness"))
	bool bEqualizeContinentalness = false;

	/**
	 * Maps continentalness [-1,1] to height offset in world units.
	 * Use the curve editor to shape continental shelves, coastline drops, plateaus, etc.
	 * Default keys: (-1, -3000), (0, 0), (1, 1000) for backward-compatible 3-point linear.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Continentalness", meta = (EditCondition = "bEnableContinentalness"))
	FRuntimeFloatCurve ContinentalnessHeightCurve;

	/**
	 * Maps continentalness [-1,1] to HeightScale multiplier.
	 * Controls terrain roughness: ocean floors are flat (low multiplier), inland has full variation.
	 * Default keys: (-1, 0.2), (1, 1.0) for backward-compatible linear interpolation.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Continentalness", meta = (EditCondition = "bEnableContinentalness"))
	FRuntimeFloatCurve ContinentalnessHeightScaleCurve;

	/**
	 * Bake the two continentalness curves to 256 samples in place of 32: a step in a curve can be an eighth as wide.
	 * Changes the terrain a little everywhere, so the save fingerprint gains a term.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Continentalness", meta = (EditCondition = "bEnableContinentalness"))
	bool bFineContinentalnessCurves = false;

	/** Number of samples in the baked continentalness curves without the fine bake */
	static constexpr int32 CONTINENTALNESS_CURVE_SAMPLE_COUNT = 32;

	/**
	 * Map continentalness value to terrain height offset and height scale multiplier.
	 * Interpolates from baked curve arrays for efficient per-voxel evaluation.
	 * @param Continentalness Input value in [-1, 1]
	 * @param OutHeightOffset Output height offset in world units
	 * @param OutHeightScaleMultiplier Output multiplier for HeightScale
	 */
	void GetContinentalnessTerrainParams(float Continentalness, float& OutHeightOffset, float& OutHeightScaleMultiplier) const;

	/**
	 * Rebuild baked curve arrays from the FRuntimeFloatCurve properties (FVoxelCurveBake::Bake): the continentalness
	 * curves to VOXELGEN_FINE_CURVE_SAMPLES samples with bFineContinentalnessCurves, CONTINENTALNESS_CURVE_SAMPLE_COUNT
	 * without; the erosion curves always to VOXELGEN_FINE_CURVE_SAMPLES, a curve with no keys to its identity (scale 1,
	 * ridge 0, shape weight 1), then clamped (scale at least 0, ridge and shape weight in [0, 1]). Call after curves change.
	 */
	void RebuildBakedCurves();

	/**
	 * Baked height curve samples, evenly spaced over [-1,1]: CONTINENTALNESS_CURVE_SAMPLE_COUNT entries, or
	 * VOXELGEN_FINE_CURVE_SAMPLES with the fine bake
	 */
	TArray<float> BakedHeightCurve;

	/**
	 * Baked height scale curve samples, evenly spaced over [-1,1]: CONTINENTALNESS_CURVE_SAMPLE_COUNT entries, or
	 * VOXELGEN_FINE_CURVE_SAMPLES with the fine bake
	 */
	TArray<float> BakedHeightScaleCurve;

	// ==================== Erosion ====================

	/**
	 * A second field beside continentalness that sets how rugged the ground is from region to region (D225). Off: the
	 * terrain is today's. Heightmap worlds only: a planet ignores it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion")
	bool bEnableErosion = false;

	/** The field's frequency (1 / wavelength in uu) */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (ClampMin = "0.000000001", ClampMax = "0.001", EditCondition = "bEnableErosion"))
	float ErosionNoiseFrequency = 0.00001f;

	/** Added to the world's seed for the field */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (EditCondition = "bEnableErosion"))
	int32 ErosionSeedOffset = 3456;

	/** The field through the fields' fixed CDF: uniform on [-1, 1], so a band of the curves' axis is that share of the world */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (EditCondition = "bEnableErosion"))
	bool bEqualizeErosion = true;

	/**
	 * Erosion to a multiplier of the height scale: gentle ground under 1, rugged over it. Baked samples under 0 are 0.
	 * Default keys (-1, 0.35), (0, 1), (1, 1.6)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (EditCondition = "bEnableErosion"))
	FRuntimeFloatCurve ErosionHeightScaleCurve;

	/**
	 * Erosion to the hill noise's ridge weight: 0 the noise as the world sets it, 1 its ridged form, between them a blend.
	 * Baked samples are clamped to [0, 1]. Default keys (-1, 0), (0.2, 0), (0.7, 1), (1, 1)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (EditCondition = "bEnableErosion"))
	FRuntimeFloatCurve ErosionRidgeCurve;

	/**
	 * Erosion to the shape curve's weight (D234): 0 leaves the hill noise as it is, 1 puts it through the shape curve.
	 * Read only with the shape curve on. Baked samples are clamped to [0, 1]. Default keys (-1, 1), (1, 1)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Erosion", meta = (EditCondition = "bEnableErosion"))
	FRuntimeFloatCurve ErosionShapeWeightCurve;

	/** ErosionHeightScaleCurve baked by RebuildBakedCurves: VOXELGEN_FINE_CURVE_SAMPLES samples over [-1, 1], each at least 0 */
	TArray<float> BakedErosionHeightScale;

	/** ErosionRidgeCurve baked by RebuildBakedCurves: VOXELGEN_FINE_CURVE_SAMPLES samples over [-1, 1], each in [0, 1] */
	TArray<float> BakedErosionRidge;

	/** ErosionShapeWeightCurve baked by RebuildBakedCurves: VOXELGEN_FINE_CURVE_SAMPLES samples over [-1, 1], each in [0, 1] */
	TArray<float> BakedErosionShapeWeight;

	/**
	 * Whether the erosion field blends the hill noise toward its ridged form anywhere: the field on and a sample of the
	 * baked ridge weight over 0 (the save fingerprint's RidgedNoise term reads it, FVoxelWorldModeFactory::ReachesRidgedNoise;
	 * D235). Reads the baked table, so call it after RebuildBakedCurves.
	 * @return True when some erosion value gives a ridge weight over 0
	 */
	bool ErosionReachesRidgedForm() const;

	// ==================== Terrain noise shape ====================

	/**
	 * Reshapes the hill noise before it is scaled into a height (D234): the noise's value goes through NoiseShapeCurve,
	 * blended by the erosion's shape weight where the erosion field is on (everywhere with it off). Steps in the curve
	 * give terraces and mesas. Heightmap worlds only: a planet ignores it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Terrain noise shape")
	bool bEnableNoiseShape = false;

	/**
	 * The hill noise's value, in [-1, 1], to the value that is scaled into a height. Not clamped: a curve may reach
	 * beyond [-1, 1] and the terrain's bounds widen to hold it. A curve with no keys is the identity. Default keys
	 * (-1, -1), (1, 1): the identity
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Terrain noise shape", meta = (EditCondition = "bEnableNoiseShape"))
	FRuntimeFloatCurve NoiseShapeCurve;

	/** NoiseShapeCurve baked by RebuildBakedCurves: VOXELGEN_FINE_CURVE_SAMPLES samples over [-1, 1], unclamped */
	TArray<float> BakedNoiseShape;

	/**
	 * The settings of this configuration that reshape the terrain beyond the continentalness curves' 32-sample bake, as
	 * one line in a fixed order and format; empty when none is on. The save fingerprint's TerrainRegions term is its CRC
	 * (FVoxelWorldModeFactory::MakeFingerprint).
	 * @param bHeightmapWorld Whether the world's surface is the heightmap function (the plane, the island, a block world).
	 *        A planet ignores the erosion field and the noise shape, so for it they are left out: switching them on
	 *        changes no voxel and must not refuse a save
	 * @return The line's parts joined by ';' (none leading): "FineCont=1" with the continentalness and its fine bake on
	 *         (every world); with bHeightmapWorld, "Erosion=1;EroFreq=...;EroSeed=...;EroEq=...;EroCurves=..." with the
	 *         erosion field on (EroCurves the three erosion tables' hash, chained) and "NoiseShape=<hash>" with the noise
	 *         shape on (the shape table's hash); empty when none is on
	 */
	FString DescribeTerrainRegions(bool bHeightmapWorld) const;

	// ==================== GPU Generation Data (Phase B) ====================
	// Baked, GPU-uploadable mirror of the biome/height-rule/ore-vein data for the density compute shader.
	// Each record is a fixed run of FVector4f (float4) so it can upload as StructuredBuffer<float4> with a
	// bulletproof layout (material IDs 0-255 round-trip exactly through float). Kept in the SAME order and
	// sort as the CPU path (Biomes array order; height rules + ores pre-sorted by priority) so the shader's
	// blend/selection matches VoxelCPUNoiseGenerator bit-for-bit. Read on the render thread by
	// FVoxelGPUNoiseGenerator::BuildDensityShaderParameters (config outlives generation, like BakedHeightCurve).

	/** float4s per baked record. Biome layout (5): [TempMin,TempMax,MoistMin,MoistMax][ContMin,ContMax,
	 *  SurfaceDepth,SubsurfaceDepth][SurfMat,SubMat,DeepMat,UwSurfMat][UwSubMat,Priority,OreStart,OreCount]
	 *  [BiomeID,ErosionMin,ErosionMax,0]. */
	static constexpr int32 GPU_BIOME_FLOAT4_STRIDE = VOXELGEN_BIOME_FLOAT4_STRIDE;
	/** Height-rule layout (2): [MinHeight,MaxHeight,MaxDepthBelowSurface,MaterialID][bSurfaceOnly,0,0,0]. */
	static constexpr int32 GPU_HEIGHTRULE_FLOAT4_STRIDE = VOXELGEN_HEIGHTRULE_FLOAT4_STRIDE;
	/** Ore-vein layout (3): [MaterialID,MinDepth,MaxDepth,Shape][Frequency,Threshold,SeedOffset,Rarity][StreakStretch,0,0,0]. */
	static constexpr int32 GPU_OREVEIN_FLOAT4_STRIDE = VOXELGEN_OREVEIN_FLOAT4_STRIDE;

	/** Baked biomes (Biomes.Num() records × GPU_BIOME_FLOAT4_STRIDE float4s), in Biomes array order. */
	TArray<FVector4f> BakedGpuBiomes;
	/** Baked height rules (priority-sorted), GPU_HEIGHTRULE_FLOAT4_STRIDE float4s each. */
	TArray<FVector4f> BakedGpuHeightRules;
	/** Baked ore veins, flattened per-biome (each biome's OreStart/OreCount indexes into here). */
	TArray<FVector4f> BakedGpuOreVeins;
	/**
	 * The tables the density shader reads when a fine or a region curve is on: VOXELGEN_CURVE_TABLE_COUNT tables of
	 * VOXELGEN_FINE_CURVE_SAMPLES floats, four to a float4, in the tables' order (VOXELGEN_CURVE_TABLE_*); empty when
	 * none is on (the fine bake, the erosion field, the noise shape). The two continentalness tables are zero without
	 * the fine bake (the shader then reads the 32-sample curves). Built by BuildGpuData.
	 */
	TArray<FVector4f> BakedGpuCurveTables;

	/** Element counts (records, not float4s) for the baked GPU arrays above. */
	int32 BakedGpuBiomeCount = 0;
	int32 BakedGpuHeightRuleCount = 0;
	int32 BakedGpuOreVeinCount = 0;

	/**
	 * Bake Biomes / HeightMaterialRules / ore veins into the BakedGpu* float4 arrays for GPU generation.
	 * Mirrors the CPU order + sort + per-biome ore resolution (GetOreVeinsForBiome) so GPU == CPU.
	 * Call after the biome/ore/height caches are rebuilt (PostLoad / PostEditChangeProperty).
	 */
	void BuildGpuData();

	/**
	 * Writes a baked table into a curve tables array of BakedGpuCurveTables' layout (VOXELGEN_CURVE_TABLE_COUNT tables of
	 * VOXELGEN_FINE_CURVE_SAMPLES floats, four to a float4): its samples, the first VOXELGEN_FINE_CURVE_SAMPLES of them.
	 * A table of fewer samples is padded with that table's identity, the value the CPU's lookup (FVoxelCurveBake::Eval)
	 * gives a missing table: 1 for the erosion's height scale and shape weight, 0 for its ridge, the input (-1 + 2 i /
	 * (VOXELGEN_FINE_CURVE_SAMPLES - 1)) for the noise shape; the two continentalness tables are left as they are (zero
	 * in a zeroed array). BuildGpuData and the GPU generator's per-chunk fallback both pack through it.
	 * @param Tables The tables, already VOXELGEN_CURVE_TABLE_COUNT x VOXELGEN_FINE_CURVE_SAMPLES / 4 float4s
	 * @param Table Which table (VOXELGEN_CURVE_TABLE_*)
	 * @param Samples The baked samples
	 * @return Whether the table was written (false when Tables is too small or Table is out of range)
	 */
	static bool PackGpuCurveTable(TArray<FVector4f>& Tables, int32 Table, const TArray<float>& Samples);

	// ==================== API ====================

	/**
	 * Initialize biomes with default definitions (Plains, Forest, Mountain, Ocean).
	 * Call this to populate a new configuration with standard biomes.
	 */
	UFUNCTION(BlueprintCallable, CallInEditor, Category = "Voxel|Biome")
	void InitializeDefaults();

	/**
	 * Rebuild every derived cache after the biomes, height rules or ore veins were changed in code: the biome index, the
	 * sorted height rules and global ores, the baked continentalness curves and the GPU data (what PostLoad does after
	 * loading). Without it a configuration edited after InitializeDefaults keeps generating the default ores.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Biome")
	void RebuildCaches();

	/**
	 * Multiply every continentalness height offset (ContinentalnessHeightCurve's key values and tangents) by Factor and
	 * rebuild the caches: the same continents with deeper basins and higher plateaus, for a planet of another size
	 * (spherical Phase 6's test planets, Scripts/setup_planet_test.py). The height-scale multiplier curve is unchanged.
	 * @param Factor Scale for the offsets
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Biome")
	void ScaleContinentalnessHeights(float Factor);

	/**
	 * Get the number of configured biomes.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Biome")
	int32 GetBiomeCount() const { return Biomes.Num(); }

	/**
	 * Get a biome definition by ID (C++ only, returns pointer).
	 * @param BiomeID The biome ID to look up
	 * @return Pointer to the biome definition, or nullptr if not found
	 */
	const FBiomeDefinition* GetBiome(uint8 BiomeID) const;

	/**
	 * Select the appropriate biome for given climate values.
	 * Uses simple priority-based selection (first matching biome wins). It takes no erosion, so it does not honour a
	 * biome's ErosionRange: a reader that must agree with generation calls GetBiomeBlend.
	 * @param Temperature Normalized temperature (-1 to 1)
	 * @param Moisture Normalized moisture (-1 to 1)
	 * @param Continentalness Normalized continentalness (-1 to 1), default 0 for backward compat
	 * @return Pointer to the selected biome definition, or first biome as fallback
	 */
	const FBiomeDefinition* SelectBiome(float Temperature, float Moisture, float Continentalness = 0.0f) const;

	/**
	 * Select the biome ID for given climate values. It takes no erosion, so it does not honour a biome's ErosionRange:
	 * a reader that must agree with generation calls GetBiomeBlend.
	 * @param Temperature Normalized temperature (-1 to 1)
	 * @param Moisture Normalized moisture (-1 to 1)
	 * @param Continentalness Normalized continentalness (-1 to 1), default 0 for backward compat
	 * @return Biome ID
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Biome")
	uint8 SelectBiomeID(float Temperature, float Moisture, float Continentalness = 0.0f) const;

	/**
	 * Calculate blended biome selection for smooth transitions, on a heightmap column.
	 * Uses distance-based weighting from biome boundaries (FVoxelBiomeSnapshot::ComputeBiomeBlend). With bEnableErosion
	 * each biome's ErosionRange gates its weight at Erosion; without it Erosion is not read.
	 * @param Temperature Normalized temperature (-1 to 1)
	 * @param Moisture Normalized moisture (-1 to 1)
	 * @param Continentalness Normalized continentalness (-1 to 1), default 0 for backward compat
	 * @param Erosion The column's erosion (FInfinitePlaneWorldMode::SampleErosion; 0 with the field off)
	 * @return Blend result with up to MAX_BIOME_BLEND biomes and their weights
	 */
	FBiomeBlend GetBiomeBlend(float Temperature, float Moisture, float Continentalness = 0.0f, float Erosion = 0.0f) const;

	/**
	 * Get material ID considering biome blending.
	 * Performs weighted selection based on blend weights.
	 * @param Blend The biome blend result
	 * @param DepthBelowSurface Depth below terrain surface
	 * @param Dither The voxel's key and the world seed: the blend zone's dither (G39, FVoxelBiomeBlendDither)
	 * @return Material ID selected based on blend weights
	 */
	uint8 GetBlendedMaterial(const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey()) const;

	/**
	 * Get material ID considering biome blending and water level.
	 * Uses underwater materials when terrain surface is below water level.
	 * @param Blend The biome blend result
	 * @param DepthBelowSurface Depth below terrain surface
	 * @param TerrainSurfaceHeight The height of the terrain surface at this X,Y
	 * @param WaterLevel The water level height (or radius for spherical)
	 * @param Dither The voxel's key and the world seed: the blend zone's dither (G39, FVoxelBiomeBlendDither)
	 * @return Material ID selected based on blend weights and water state
	 */
	uint8 GetBlendedMaterialWithWater(const FBiomeBlend& Blend, float DepthBelowSurface,
		float TerrainSurfaceHeight, float WaterLevel, const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey()) const;

	/**
	 * Apply height material rules to override a material based on elevation.
	 * @param CurrentMaterial The material ID from biome selection
	 * @param WorldHeight The world Z coordinate
	 * @param DepthBelowSurface Depth below terrain surface
	 * @return Final material ID (may be overridden by height rules)
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Biome")
	uint8 ApplyHeightMaterialRules(uint8 CurrentMaterial, float WorldHeight, float DepthBelowSurface) const;

	/**
	 * Get the applicable ore veins for a biome.
	 * Returns biome-specific ores if configured, otherwise global ores.
	 * @param BiomeID The biome to get ores for
	 * @param OutOres Output array of applicable ore configs
	 */
	void GetOreVeinsForBiome(uint8 BiomeID, TArray<FOreVeinConfig>& OutOres) const;

	/**
	 * Check if ore veins are enabled and configured.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Ore")
	bool HasOreVeins() const { return bEnableOreVeins && GlobalOreVeins.Num() > 0; }

	/**
	 * Check if this configuration is valid for use.
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Biome")
	bool IsValid() const;

	/**
	 * Log all configuration values to the output log for debugging.
	 * Dumps biome definitions, height rules, and ore vein configs.
	 */
	void LogConfiguration() const;

#if WITH_EDITOR
	/**
	 * Validate the configuration and report any issues.
	 */
	virtual EDataValidationResult IsDataValid(class FDataValidationContext& Context) const override;

	/**
	 * Called when a property changes in the editor.
	 */
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

private:
	/** Cached mapping from BiomeID to array index for fast lookup */
	mutable TMap<uint8, int32> BiomeIDToIndex;
	mutable bool bBiomeIndexCacheDirty = true;

	/** Rebuild the BiomeID to index cache */
	void RebuildBiomeIndexCache() const;

	/** Cached sorted height rules (sorted by priority descending) */
	mutable TArray<FHeightMaterialRule> SortedHeightRules;
	mutable bool bHeightRulesCacheDirty = true;

	/** Rebuild the sorted height rules cache */
	void RebuildHeightRulesCache() const;

	/** Cached sorted global ore veins (sorted by priority descending) */
	mutable TArray<FOreVeinConfig> SortedGlobalOres;
	mutable bool bOreVeinsCacheDirty = true;

	/** Rebuild the sorted ore veins cache */
	void RebuildOreVeinsCache() const;
};
