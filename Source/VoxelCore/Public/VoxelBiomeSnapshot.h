// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelBiomeDefinition.h"
#include "VoxelBiomeBlendDither.h"

class UVoxelBiomeConfiguration;

/**
 * Plain-value, UObject-free snapshot of the biome-configuration data the terrain pipeline needs:
 * continentalness height modulation (noise field parameters + baked modulation curves) and the
 * biome/material selection data (biome definitions, blend width, underwater + height-rule settings,
 * temperature/moisture noise parameters).
 *
 * Captured once on the game thread via FromConfig() and then copyable into worker threads or
 * long-lived async tasks that may outlive the world (e.g. VoxelMap tile generation), where holding
 * the UVoxelBiomeConfiguration* is unsafe — the UObject can be GC'd under a running task.
 *
 * World modes store this by value (see IVoxelWorldMode::SetBiomeContext), which makes the analytic
 * GetTerrainHeightAt query safe to share into background tasks while still applying the exact same
 * height modulation as chunk generation.
 *
 * SINGLE SOURCE OF TRUTH: the biome blend / material selection algorithms live in the static
 * Compute- / Select- / Apply- functions below. UVoxelBiomeConfiguration's GetBiomeBlend,
 * GetBlendedMaterial[WithWater] and ApplyHeightMaterialRules delegate to the same statics with the
 * UObject's own members (zero copies on the hot generation path), so the UObject and snapshot
 * paths cannot drift.
 */
struct VOXELCORE_API FVoxelBiomeSnapshot
{
	// ==================== Validity ====================

	/** Mirrors (Config != null && Config->IsValid()) at capture time. False (default) = no biome data. */
	bool bIsValid = false;

	// ==================== Continentalness (height modulation) ====================

	/** Mirrors UVoxelBiomeConfiguration::bEnableContinentalness. False (default) = no modulation. */
	bool bEnableContinentalness = false;

	/** Mirrors UVoxelBiomeConfiguration::ContinentalnessSeedOffset (added to the world seed). */
	int32 ContinentalnessSeedOffset = 9012;

	/** Mirrors UVoxelBiomeConfiguration::ContinentalnessNoiseFrequency. */
	float ContinentalnessNoiseFrequency = 0.00002f;

	/** Baked continentalness→height-offset curve samples (evenly spaced over [-1,1]; 32, or 256 with the fine bake). */
	TArray<float> BakedHeightCurve;

	/** Baked continentalness→HeightScale-multiplier curve samples (evenly spaced over [-1,1]; 32, or 256 with the fine bake). */
	TArray<float> BakedHeightScaleCurve;

	// ==================== Erosion (relief per region, D225) ====================
	// Code that changes this section's or the noise shape's flags or tables on a snapshot by hand (FromConfig does it
	// itself) calls RefreshTerrainNoiseGain() afterwards: the height bounds read the cached TerrainNoiseGain.

	/** Mirrors UVoxelBiomeConfiguration::bEnableErosion. False (default) = no erosion field: the height is unchanged. */
	bool bEnableErosion = false;

	/** Mirrors UVoxelBiomeConfiguration::ErosionSeedOffset (added to the world seed). */
	int32 ErosionSeedOffset = 3456;

	/** Mirrors UVoxelBiomeConfiguration::ErosionNoiseFrequency. */
	float ErosionNoiseFrequency = 0.00001f;

	/** Mirrors UVoxelBiomeConfiguration::bEqualizeErosion. */
	bool bEqualizeErosion = false;

	/** Mirrors UVoxelBiomeConfiguration::BakedErosionHeightScale (copied only with bEnableErosion). */
	TArray<float> BakedErosionHeightScale;

	/** Mirrors UVoxelBiomeConfiguration::BakedErosionRidge (copied only with bEnableErosion). */
	TArray<float> BakedErosionRidge;

	/** Mirrors UVoxelBiomeConfiguration::BakedErosionShapeWeight (copied only with bEnableErosion). */
	TArray<float> BakedErosionShapeWeight;

	/** The gain GetTerrainNoiseGain returns (RefreshTerrainNoiseGain); 1 with erosion and the noise shape off. */
	float TerrainNoiseGain = 1.0f;

	// ==================== Terrain noise shape (D234) ====================

	/** Mirrors UVoxelBiomeConfiguration::bEnableNoiseShape. False (default) = the hill noise is not reshaped. */
	bool bEnableNoiseShape = false;

	/** Mirrors UVoxelBiomeConfiguration::BakedNoiseShape (copied only with bEnableNoiseShape). */
	TArray<float> BakedNoiseShape;

	// ==================== Biome / material selection ====================

	/** Biome definitions, in the config's array order (the blend visits them in the same order). */
	TArray<FBiomeDefinition> Biomes;

	/** Mirrors UVoxelBiomeConfiguration::BiomeBlendWidth. */
	float BiomeBlendWidth = 0.15f;

	/** Mirrors UVoxelBiomeConfiguration::bEnableUnderwaterMaterials. */
	bool bEnableUnderwaterMaterials = true;

	/** Mirrors UVoxelBiomeConfiguration::DefaultUnderwaterMaterial. */
	uint8 DefaultUnderwaterMaterial = 3;

	/** Mirrors UVoxelBiomeConfiguration::bEnableHeightMaterials. */
	bool bEnableHeightMaterials = true;

	/** Height material rules, PRIORITY-SORTED at capture (mirrors the config's SortedHeightRules cache). */
	TArray<FHeightMaterialRule> SortedHeightRules;

	// ==================== Deep rock (G407) ====================

	/** Mirrors UVoxelBiomeConfiguration::bEnableDeepRock. False (default) = no voxel takes the deep rock. */
	bool bEnableDeepRock = false;

	/** Mirrors UVoxelBiomeConfiguration::DeepRockMaterialID. */
	uint8 DeepRockMaterialID = 2;

	/** Mirrors UVoxelBiomeConfiguration::DeepRockMinDepth (voxels under the surface). */
	float DeepRockMinDepth = 80.0f;

	/** Mirrors UVoxelBiomeConfiguration::DeepRockBlendDepth (voxels; 0 = a sharp line). */
	float DeepRockBlendDepth = 4.0f;

	// Temperature / moisture noise parameters. Defaults match both the config defaults and the
	// CPU generator's no-config fallback (seed +1234 / freq 0.00005, seed +5678 / freq 0.00007),
	// so a default snapshot reproduces the legacy fallback climate sampling.
	int32 TemperatureSeedOffset = 1234;
	float TemperatureNoiseFrequency = 0.00005f;
	int32 MoistureSeedOffset = 5678;
	float MoistureNoiseFrequency = 0.00007f;

	// ==================== Climate shaping ====================

	/** Mirrors UVoxelBiomeConfiguration::bEqualizeClimate (temperature and moisture through the fields' CDF). */
	bool bEqualizeClimate = false;

	/** Mirrors UVoxelBiomeConfiguration::bEqualizeContinentalness. */
	bool bEqualizeContinentalness = false;

	/** Mirrors UVoxelBiomeConfiguration::TemperatureLatitudeWeight (planets only). */
	float TemperatureLatitudeWeight = 0.0f;

	/** Mirrors UVoxelBiomeConfiguration::TemperatureLapseRate (temperature per 10,000 uu above the datum). */
	float TemperatureLapseRate = 0.0f;

	// ==================== Capture ====================

	/**
	 * Build a snapshot from a configuration. Null (or a config with continentalness disabled)
	 * yields the default snapshot, which is a no-op for height modulation and invalid for
	 * biome/material selection.
	 * Game-thread only (reads the UObject); the returned value is thread-safe to copy and share.
	 */
	static FVoxelBiomeSnapshot FromConfig(const UVoxelBiomeConfiguration* Config);

	// ==================== Climate shaping ====================
	// Every reader of the climate (generation on the CPU, the surface queries, the far field, the map, the editor's
	// field viewer) samples the raw fields and passes them through these, as the GPU's ClimateShaping.ush does, so the
	// paths cannot drift.

	/**
	 * A raw 2-octave field value remapped through the fields' fixed CDF (VOXELGEN_CLIMATE_CDF): uniform on [-1, 1].
	 * @param RawValue The field's value, about [-1, 1]
	 * @return The equalised value, in [-1, 1]
	 */
	static float EqualizeField(float RawValue);

	/**
	 * The temperature the biome blend reads: the raw field, equalised when bEqualizeClimate, leaned toward latitude
	 * on a planet, less the lapse over the column's surface altitude. Not clamped (the blend clamps).
	 * @param RawTemperature The temperature field's value at the column
	 * @param SurfaceAltitude The column's terrain surface: world Z on a heightmap, the altitude over the datum on a planet
	 * @param SinLatitude sin(latitude) of the column's direction from the planet's centre (its Z); ignored without latitude
	 * @param bHasLatitude True on a planet
	 * @return The shaped temperature
	 */
	float ShapeTemperature(float RawTemperature, float SurfaceAltitude, float SinLatitude, bool bHasLatitude) const;

	/**
	 * The moisture the biome blend reads: the raw field, equalised when bEqualizeClimate.
	 * @param RawMoisture The moisture field's value at the column
	 * @return The shaped moisture
	 */
	float ShapeMoisture(float RawMoisture) const
	{
		return bEqualizeClimate ? EqualizeField(RawMoisture) : RawMoisture;
	}

	/**
	 * The continentalness the height curves and the biome gate read: the raw field, equalised when
	 * bEqualizeContinentalness.
	 * @param RawContinentalness The continentalness field's value at the column
	 * @return The shaped continentalness
	 */
	float ShapeContinentalness(float RawContinentalness) const
	{
		return bEqualizeContinentalness ? EqualizeField(RawContinentalness) : RawContinentalness;
	}

	/**
	 * The erosion the curves and the biome gate read: the raw field, equalised when bEqualizeErosion.
	 * @param RawErosion The erosion field's value at the column
	 * @return The shaped erosion
	 */
	float ShapeErosion(float RawErosion) const
	{
		return bEqualizeErosion ? EqualizeField(RawErosion) : RawErosion;
	}

	/**
	 * The largest factor the region terms multiply the hill noise's amplitude by, kept in TerrainNoiseGain: the height
	 * scale table's maximum with erosion on, times max(1, the largest |sample| of the noise shape table) with the shape
	 * on; exactly 1 with both off. The height bounds multiply their amplitude by it
	 * (FInfinitePlaneWorldMode::GetTerrainHeightBounds).
	 * @return The gain, at least 0
	 */
	float GetTerrainNoiseGain() const { return TerrainNoiseGain; }

	/**
	 * Works out TerrainNoiseGain from the flags and tables the snapshot holds now. FromConfig calls it; call it again
	 * after changing a flag or a table by hand.
	 */
	void RefreshTerrainNoiseGain();

	// ==================== Continentalness queries ====================

	/**
	 * Map continentalness [-1,1] to terrain height offset and HeightScale multiplier by lerping the
	 * baked curve samples — identical math to UVoxelBiomeConfiguration::GetContinentalnessTerrainParams
	 * (both delegate to EvalBakedCurves, so the two paths cannot drift).
	 */
	void GetContinentalnessTerrainParams(float Continentalness, float& OutHeightOffset, float& OutHeightScaleMultiplier) const
	{
		EvalBakedCurves(BakedHeightCurve, BakedHeightScaleCurve, Continentalness, OutHeightOffset, OutHeightScaleMultiplier);
	}

	/**
	 * The extremes continentalness can apply anywhere: the lowest and highest height offset and the largest height-scale
	 * multiplier in the baked curves. The identity (0, 0, 1) when continentalness is off or a curve is missing. The
	 * height bounds build on it: FInfinitePlaneWorldMode::GetTerrainHeightBounds, the planet's displacement bounds and
	 * the world configuration's shell check (spherical SP-A5, SP-B5).
	 *
	 * @param OutMinOffset Lowest height offset
	 * @param OutMaxOffset Highest height offset
	 * @param OutMaxScaleMult Largest height-scale multiplier (at least 0)
	 */
	void GetContinentalnessExtremes(float& OutMinOffset, float& OutMaxOffset, float& OutMaxScaleMult) const;

	/**
	 * Shared baked-curve lerp core (the single implementation behind both this snapshot and
	 * UVoxelBiomeConfiguration::GetContinentalnessTerrainParams). Returns the identity modulation
	 * (offset 0, multiplier 1) when either curve has fewer than 2 samples.
	 */
	static void EvalBakedCurves(
		const TArray<float>& HeightCurve,
		const TArray<float>& ScaleCurve,
		float Continentalness,
		float& OutHeightOffset,
		float& OutHeightScaleMultiplier);

	// ==================== Biome / material queries (instance wrappers) ====================

	/**
	 * Blended biome selection for smooth transitions, on a heightmap column. See UVoxelBiomeConfiguration::GetBiomeBlend.
	 * With bEnableErosion each biome's ErosionRange gates its weight at Erosion; without it Erosion is not read.
	 * @param Temperature Normalized temperature (-1 to 1)
	 * @param Moisture Normalized moisture (-1 to 1)
	 * @param Continentalness Normalized continentalness (-1 to 1) (no default: a caller states the erosion it means, so it states this too)
	 * @param Erosion The column's erosion (FInfinitePlaneWorldMode::SampleErosion; 0 with the field off)
	 * @return The blend
	 */
	FBiomeBlend GetBiomeBlend(float Temperature, float Moisture, float Continentalness, float Erosion) const
	{
		return ComputeBiomeBlend(Biomes, BiomeBlendWidth, Temperature, Moisture, Continentalness, Erosion, bEnableErosion);
	}

	/**
	 * The blend on a world that has no erosion field whatever the configuration says (a planet): no biome's ErosionRange
	 * is read, as with bEnableErosion off.
	 * @param Temperature Normalized temperature (-1 to 1)
	 * @param Moisture Normalized moisture (-1 to 1)
	 * @param Continentalness Normalized continentalness (-1 to 1)
	 * @return The blend
	 */
	FBiomeBlend GetBiomeBlendWithoutErosion(float Temperature, float Moisture, float Continentalness = 0.0f) const
	{
		return ComputeBiomeBlend(Biomes, BiomeBlendWidth, Temperature, Moisture, Continentalness);
	}

	/** Material from a biome blend (dithered weighted selection at Dither's voxel). See UVoxelBiomeConfiguration::GetBlendedMaterial. */
	uint8 GetBlendedMaterial(const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey()) const
	{
		return SelectBlendedMaterial(Biomes, Blend, DepthBelowSurface, Dither);
	}

	/** Material from a biome blend with underwater handling. See UVoxelBiomeConfiguration::GetBlendedMaterialWithWater. */
	uint8 GetBlendedMaterialWithWater(const FBiomeBlend& Blend, float DepthBelowSurface,
		float TerrainSurfaceHeight, float WaterLevel, const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey()) const
	{
		return SelectBlendedMaterialWithWater(Biomes, Blend, DepthBelowSurface,
			TerrainSurfaceHeight, WaterLevel, bEnableUnderwaterMaterials, DefaultUnderwaterMaterial, Dither);
	}

	/**
	 * A blend's materials and their shares of the voxels (SelectBlendedMaterialShares), with the underwater variant when
	 * bWater and the surface lies under WaterLevel.
	 *
	 * @param Blend The blend
	 * @param DepthBelowSurface Depth under the surface, in voxels
	 * @param bWater Whether the world has a sea (the underwater variant applies below WaterLevel)
	 * @param TerrainSurfaceHeight The terrain's surface height (an altitude on a planet)
	 * @param WaterLevel The sea's level in the same terms
	 * @param OutMaterials MAX_BIOME_BLEND material IDs, largest share first
	 * @param OutShares Their shares (summing to 1)
	 * @return The number of distinct materials written (1 or more)
	 */
	int32 GetBlendedMaterialShares(const FBiomeBlend& Blend, float DepthBelowSurface, bool bWater, float TerrainSurfaceHeight, float WaterLevel,
		uint8* OutMaterials, float* OutShares) const
	{
		return SelectBlendedMaterialShares(Biomes, Blend, DepthBelowSurface, TerrainSurfaceHeight, bWater ? WaterLevel : -TNumericLimits<float>::Max(),
			bEnableUnderwaterMaterials, DefaultUnderwaterMaterial, OutMaterials, OutShares);
	}

	/** Height-rule material override (first applicable wins, priority order). See UVoxelBiomeConfiguration::ApplyHeightMaterialRules. */
	uint8 ApplyHeightMaterialRules(uint8 CurrentMaterial, float WorldHeight, float DepthBelowSurface) const
	{
		return (bEnableHeightMaterials && SortedHeightRules.Num() > 0)
			? ApplyHeightRules(SortedHeightRules, CurrentMaterial, WorldHeight, DepthBelowSurface)
			: CurrentMaterial;
	}

	// ==================== Shared algorithm cores (statics — the single implementations) ====================

	/** Find a biome definition by ID (linear scan — biome counts are single-digit in practice). */
	static const FBiomeDefinition* FindBiome(const TArray<FBiomeDefinition>& InBiomes, uint8 BiomeID);

	/**
	 * Tiered biome blend: continentalness soft gate (× erosion soft gate with bUseErosion) × temperature/moisture
	 * smoothstep × priority boost, the top MAX_BIOME_BLEND by weight, normalized. Each gate excludes a biome further than
	 * the blend width outside its range and smoothsteps its factor from 0 to 1 across the width on each side of the range's
	 * ends. Mirrored by SampleGpuBiomeBlend (BiomeMaterial.ush). Without bUseErosion the erosion is not read and the
	 * blend is the one before biomes had an erosion range, bit for bit.
	 * @param InBiomes The biomes, in order
	 * @param InBiomeBlendWidth The blend width (at least 0.01 is used)
	 * @param Temperature Normalized temperature (clamped to -1 to 1)
	 * @param Moisture Normalized moisture (clamped to -1 to 1)
	 * @param Continentalness Normalized continentalness (clamped to -1 to 1)
	 * @param Erosion The column's erosion (clamped to -1 to 1); read only with bUseErosion
	 * @param bUseErosion Whether the world has an erosion field: then each biome's ErosionRange gates its weight
	 * @return The blend (the first biome alone when none has weight)
	 */
	static FBiomeBlend ComputeBiomeBlend(
		const TArray<FBiomeDefinition>& InBiomes, float InBiomeBlendWidth,
		float Temperature, float Moisture, float Continentalness, float Erosion = 0.0f, bool bUseErosion = false);

	/**
	 * Which of a blend's biomes a voxel takes: the dominant one when it holds over 0.9 of the weight, else a weighted pick by
	 * FVoxelBiomeBlendDither at the voxel, walking the biomes in BiomeID order (G39). Mirrored by GpuBlendedMaterial
	 * (BiomeMaterial.ush).
	 *
	 * @param Blend The blend
	 * @param DepthBelowSurface Depth under the surface, in voxels (unused since G39's dither; the GPU twin's signature keeps it)
	 * @param Dither The voxel's key and the world seed
	 * @return An index into Blend.BiomeIDs
	 */
	static int32 PickBlendIndex(const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither);

	/** Dithered weighted material selection from a blend (PickBlendIndex). */
	static uint8 SelectBlendedMaterial(
		const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface,
		const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey());

	/** Dithered weighted material selection with underwater material handling (PickBlendIndex). */
	static uint8 SelectBlendedMaterialWithWater(
		const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface,
		float TerrainSurfaceHeight, float WaterLevel,
		bool bInEnableUnderwaterMaterials, uint8 InDefaultUnderwaterMaterial,
		const FVoxelBlendDitherKey& Dither = FVoxelBlendDitherKey());

	/**
	 * A blend's materials with their shares of the voxels, what SelectBlendedMaterialWithWater's picks cover on average
	 * (G45: the planet far field draws a blend zone's mix, not one voxel's pick): each biome's material at the depth (its
	 * underwater variant below the water) with the biome's weight, summed per material; a biome holding over 0.9 of the
	 * weight takes it alone, as PickBlendIndex does.
	 *
	 * @param InBiomes The biome definitions
	 * @param Blend The blend
	 * @param DepthBelowSurface Depth under the surface, in voxels
	 * @param TerrainSurfaceHeight The terrain's surface height (an altitude on a planet)
	 * @param WaterLevel The sea's level in the same terms (the lowest float: no sea)
	 * @param bInEnableUnderwaterMaterials Whether the underwater variants apply
	 * @param InDefaultUnderwaterMaterial The material under water where a biome is missing
	 * @param OutMaterials MAX_BIOME_BLEND material IDs, largest share first
	 * @param OutShares Their shares (summing to 1)
	 * @return The number of distinct materials written (1 or more)
	 */
	static int32 SelectBlendedMaterialShares(
		const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface,
		float TerrainSurfaceHeight, float WaterLevel,
		bool bInEnableUnderwaterMaterials, uint8 InDefaultUnderwaterMaterial,
		uint8* OutMaterials, float* OutShares);

	/** Height-rule override. Rules MUST be pre-sorted by priority descending (first applicable wins). */
	static uint8 ApplyHeightRules(
		const TArray<FHeightMaterialRule>& InSortedRules, uint8 CurrentMaterial,
		float WorldHeight, float DepthBelowSurface);
};
