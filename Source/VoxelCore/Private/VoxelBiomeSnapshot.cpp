// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelBiomeSnapshot.h"
#include "VoxelBiomeConfiguration.h"

FVoxelBiomeSnapshot FVoxelBiomeSnapshot::FromConfig(const UVoxelBiomeConfiguration* Config)
{
	FVoxelBiomeSnapshot Snapshot;
	if (Config)
	{
		Snapshot.bIsValid = Config->IsValid();

		// Continentalness (height modulation)
		Snapshot.bEnableContinentalness = Config->bEnableContinentalness;
		Snapshot.ContinentalnessSeedOffset = Config->ContinentalnessSeedOffset;
		Snapshot.ContinentalnessNoiseFrequency = Config->ContinentalnessNoiseFrequency;
		Snapshot.BakedHeightCurve = Config->BakedHeightCurve;
		Snapshot.BakedHeightScaleCurve = Config->BakedHeightScaleCurve;

		// Erosion (relief per region): the tables only when the field is on, so a world without it copies nothing more
		Snapshot.bEnableErosion = Config->bEnableErosion;
		Snapshot.ErosionSeedOffset = Config->ErosionSeedOffset;
		Snapshot.ErosionNoiseFrequency = Config->ErosionNoiseFrequency;
		Snapshot.bEqualizeErosion = Config->bEqualizeErosion;
		if (Config->bEnableErosion)
		{
			Snapshot.BakedErosionHeightScale = Config->BakedErosionHeightScale;
			Snapshot.BakedErosionRidge = Config->BakedErosionRidge;
			Snapshot.BakedErosionShapeWeight = Config->BakedErosionShapeWeight;
		}

		// The noise shape (D234): the table only when it is on
		Snapshot.bEnableNoiseShape = Config->bEnableNoiseShape;
		if (Config->bEnableNoiseShape)
		{
			Snapshot.BakedNoiseShape = Config->BakedNoiseShape;
		}

		// Biome / material selection
		Snapshot.Biomes = Config->Biomes;
		Snapshot.BiomeBlendWidth = Config->BiomeBlendWidth;
		Snapshot.bEnableUnderwaterMaterials = Config->bEnableUnderwaterMaterials;
		Snapshot.DefaultUnderwaterMaterial = Config->DefaultUnderwaterMaterial;
		Snapshot.bEnableHeightMaterials = Config->bEnableHeightMaterials;
		if (Config->bEnableHeightMaterials)
		{
			// Priority-sorted at capture — mirrors RebuildHeightRulesCache so ApplyHeightMaterialRules
			// picks the same winner as the config's cached path when rules overlap.
			Snapshot.SortedHeightRules = Config->HeightMaterialRules;
			Snapshot.SortedHeightRules.Sort([](const FHeightMaterialRule& A, const FHeightMaterialRule& B) {
				return A.Priority > B.Priority;
			});
		}

		// The deep rock (G407)
		Snapshot.bEnableDeepRock = Config->bEnableDeepRock;
		Snapshot.DeepRockMaterialID = Config->DeepRockMaterialID;
		Snapshot.DeepRockMinDepth = Config->DeepRockMinDepth;
		Snapshot.DeepRockBlendDepth = Config->DeepRockBlendDepth;

		// Temperature / moisture noise
		Snapshot.TemperatureSeedOffset = Config->TemperatureSeedOffset;
		Snapshot.TemperatureNoiseFrequency = Config->TemperatureNoiseFrequency;
		Snapshot.MoistureSeedOffset = Config->MoistureSeedOffset;
		Snapshot.MoistureNoiseFrequency = Config->MoistureNoiseFrequency;

		// Climate shaping
		Snapshot.bEqualizeClimate = Config->bEqualizeClimate;
		Snapshot.bEqualizeContinentalness = Config->bEqualizeContinentalness;
		Snapshot.TemperatureLatitudeWeight = Config->TemperatureLatitudeWeight;
		Snapshot.TemperatureLapseRate = Config->TemperatureLapseRate;
	}
	Snapshot.RefreshTerrainNoiseGain();
	return Snapshot;
}

float FVoxelBiomeSnapshot::EqualizeField(float RawValue)
{
	// The raw field's CDF at evenly spaced values over [-1, 1], linear between them (ClimateShaping.ush: the same).
	static constexpr float Cdf[VOXELGEN_CLIMATE_CDF_COUNT] = VOXELGEN_CLIMATE_CDF;
	const float Position = (FMath::Clamp(RawValue, -1.0f, 1.0f) + 1.0f) * 0.5f * static_cast<float>(VOXELGEN_CLIMATE_CDF_COUNT - 1);
	const int32 Index = FMath::Min(static_cast<int32>(Position), VOXELGEN_CLIMATE_CDF_COUNT - 2);
	const float Fraction = Position - static_cast<float>(Index);
	const float Quantile = Cdf[Index] + (Cdf[Index + 1] - Cdf[Index]) * Fraction;
	return Quantile * 2.0f - 1.0f;
}

float FVoxelBiomeSnapshot::ShapeTemperature(float RawTemperature, float SurfaceAltitude, float SinLatitude, bool bHasLatitude) const
{
	float Temperature = bEqualizeClimate ? EqualizeField(RawTemperature) : RawTemperature;
	if (bHasLatitude && TemperatureLatitudeWeight > 0.0f)
	{
		const float LatitudeTemperature = 1.0f - 2.0f * FMath::Min(FMath::Abs(SinLatitude), 1.0f);
		Temperature += (LatitudeTemperature - Temperature) * TemperatureLatitudeWeight;
	}
	if (TemperatureLapseRate > 0.0f)
	{
		Temperature -= TemperatureLapseRate * FMath::Max(SurfaceAltitude, 0.0f) * (1.0f / 10000.0f);
	}
	return Temperature;
}

void FVoxelBiomeSnapshot::EvalBakedCurves(
	const TArray<float>& HeightCurve,
	const TArray<float>& ScaleCurve,
	float Continentalness,
	float& OutHeightOffset,
	float& OutHeightScaleMultiplier)
{
	// Identity modulation when the baked arrays are absent/degenerate (matches the former
	// UVoxelBiomeConfiguration::GetContinentalnessTerrainParams fallback).
	const int32 N = FMath::Min(HeightCurve.Num(), ScaleCurve.Num());
	if (N < 2)
	{
		OutHeightOffset = 0.0f;
		OutHeightScaleMultiplier = 1.0f;
		return;
	}

	// Map continentalness [-1,1] to float index [0, N-1], lerp between adjacent samples.
	// Deliberately no clamp on the input — bit-identical to the original generator math (an
	// out-of-range value extrapolates off the end samples exactly as before).
	const float FIdx = (Continentalness + 1.0f) * 0.5f * static_cast<float>(N - 1);
	const int32 Idx0 = FMath::Clamp(FMath::FloorToInt(FIdx), 0, N - 2);
	const float Frac = FIdx - static_cast<float>(Idx0);

	OutHeightOffset = FMath::Lerp(HeightCurve[Idx0], HeightCurve[Idx0 + 1], Frac);
	OutHeightScaleMultiplier = FMath::Lerp(ScaleCurve[Idx0], ScaleCurve[Idx0 + 1], Frac);
}

void FVoxelBiomeSnapshot::RefreshTerrainNoiseGain()
{
	// The lookups lerp between neighbouring samples, so no value they give exceeds the table's largest sample; a table of
	// fewer than 2 samples reads as its missing value (FVoxelCurveBake::Eval): 1 for the scale, the identity for the shape
	float Gain = 1.0f;
	if (bEnableErosion && BakedErosionHeightScale.Num() >= 2)
	{
		Gain = FMath::Max(0.0f, FMath::Max(BakedErosionHeightScale));
	}
	if (bEnableNoiseShape && BakedNoiseShape.Num() >= 2)
	{
		// The shape's output is at most its largest |sample|, and never less than the noise's own 1 (a weight under 1
		// blends toward the input)
		float ShapeReach = 1.0f;
		for (const float Sample : BakedNoiseShape)
		{
			ShapeReach = FMath::Max(ShapeReach, FMath::Abs(Sample));
		}
		Gain *= ShapeReach;
	}
	TerrainNoiseGain = Gain;
}

void FVoxelBiomeSnapshot::GetContinentalnessExtremes(float& OutMinOffset, float& OutMaxOffset, float& OutMaxScaleMult) const
{
	OutMinOffset = 0.0f;
	OutMaxOffset = 0.0f;
	OutMaxScaleMult = 1.0f; // no continentalness => full HeightScale amplitude

	if (bEnableContinentalness && BakedHeightCurve.Num() > 0 && BakedHeightScaleCurve.Num() > 0)
	{
		OutMinOffset = FMath::Min(BakedHeightCurve);
		OutMaxOffset = FMath::Max(BakedHeightCurve);
		// Amplitude scales by the LARGEST multiplier any point can take. Guard a degenerate curve.
		OutMaxScaleMult = FMath::Max(0.0f, FMath::Max(BakedHeightScaleCurve));
	}
}

// ---------------------------------------------------------------------------
// Biome / material selection cores — moved verbatim from UVoxelBiomeConfiguration
// (which now delegates here). Any algorithm change happens in THIS file only.
// ---------------------------------------------------------------------------

const FBiomeDefinition* FVoxelBiomeSnapshot::FindBiome(const TArray<FBiomeDefinition>& InBiomes, uint8 BiomeID)
{
	for (const FBiomeDefinition& Biome : InBiomes)
	{
		if (Biome.BiomeID == BiomeID)
		{
			return &Biome;
		}
	}
	return nullptr;
}

FBiomeBlend FVoxelBiomeSnapshot::ComputeBiomeBlend(
	const TArray<FBiomeDefinition>& InBiomes, float InBiomeBlendWidth,
	float Temperature, float Moisture, float Continentalness, float Erosion, bool bUseErosion)
{
	if (InBiomes.Num() == 0)
	{
		return FBiomeBlend(0);
	}

	// Clamp values to valid range
	Temperature = FMath::Clamp(Temperature, -1.0f, 1.0f);
	Moisture = FMath::Clamp(Moisture, -1.0f, 1.0f);
	Continentalness = FMath::Clamp(Continentalness, -1.0f, 1.0f);
	if (bUseErosion)
	{
		Erosion = FMath::Clamp(Erosion, -1.0f, 1.0f);
	}

	// Ensure minimum blend width
	const float EffectiveBlendWidth = FMath::Max(InBiomeBlendWidth, 0.01f);

	// Tiered blending: continentalness is a hard gate with soft edges,
	// temperature/moisture is the selector within the filtered set.
	struct FBiomeWeight
	{
		uint8 BiomeID;
		float Weight;
	};
	TArray<FBiomeWeight> CandidateBiomes;
	CandidateBiomes.Reserve(InBiomes.Num());

	for (const FBiomeDefinition& Biome : InBiomes)
	{
		// Step 1: Continentalness gate — hard exclusion outside blend zone
		const float ContDist = Biome.GetContinentalnessSignedDistance(Continentalness);
		if (ContDist < -EffectiveBlendWidth)
		{
			continue; // Excluded by continentalness gate
		}

		// Step 2: Continentalness factor — smoothstep from 0 at -BlendWidth to 1 at +BlendWidth
		float ContFactor;
		if (ContDist >= EffectiveBlendWidth)
		{
			ContFactor = 1.0f;
		}
		else
		{
			const float T = (ContDist + EffectiveBlendWidth) / (2.0f * EffectiveBlendWidth);
			ContFactor = T * T * (3.0f - 2.0f * T); // smoothstep
		}

		// Step 2b: the erosion gate, on a world with an erosion field: the continentalness gate's arithmetic on the biome's
		// erosion range, its factor multiplying the continentalness one. Without the field the gate factor is the
		// continentalness factor alone (the weight's operations are then those of the blend before the erosion gate).
		float GateFactor = ContFactor;
		if (bUseErosion)
		{
			const float ErosionDist = Biome.GetErosionSignedDistance(Erosion);
			if (ErosionDist < -EffectiveBlendWidth)
			{
				continue; // Excluded by the erosion gate
			}
			if (ErosionDist < EffectiveBlendWidth)
			{
				const float T = (ErosionDist + EffectiveBlendWidth) / (2.0f * EffectiveBlendWidth);
				GateFactor = ContFactor * (T * T * (3.0f - 2.0f * T)); // smoothstep
			}
		}

		// Step 3: Temperature/Moisture weight — 2D signed distance with smoothstep
		const float TMDist = Biome.GetSignedDistanceToEdge2D(Temperature, Moisture);
		float TMWeight;
		if (TMDist >= EffectiveBlendWidth)
		{
			TMWeight = 1.0f;
		}
		else if (TMDist > -EffectiveBlendWidth)
		{
			const float T = (TMDist + EffectiveBlendWidth) / (2.0f * EffectiveBlendWidth);
			TMWeight = T * T * (3.0f - 2.0f * T); // smoothstep
		}
		else
		{
			TMWeight = 0.0f;
		}

		// Step 4: Combined weight = TM selection * the gates (continentalness, erosion) * priority boost
		// Priority boost ensures higher-priority biomes dominate in blend zones.
		// Uses exponential scaling so high-priority biomes strongly outweigh low-priority
		// in contested blend regions. Priority 0 → 1.0x, Priority 10 → 4.0x.
		const float PriorityBoost = FMath::Pow(2.0f, Biome.SelectionPriority * 0.2f);
		const float FinalWeight = TMWeight * GateFactor * PriorityBoost;

		if (FinalWeight > 0.001f)
		{
			CandidateBiomes.Add({ Biome.BiomeID, FinalWeight });
		}
	}

	// If no biomes match, return the first biome
	if (CandidateBiomes.Num() == 0)
	{
		return FBiomeBlend(InBiomes[0].BiomeID);
	}

	// Sort by weight (descending)
	CandidateBiomes.Sort([](const FBiomeWeight& A, const FBiomeWeight& B) {
		return A.Weight > B.Weight;
	});

	// Build the blend result (limited to MAX_BIOME_BLEND)
	FBiomeBlend Result;
	Result.BiomeCount = FMath::Min(CandidateBiomes.Num(), MAX_BIOME_BLEND);

	for (int32 i = 0; i < Result.BiomeCount; ++i)
	{
		Result.BiomeIDs[i] = CandidateBiomes[i].BiomeID;
		Result.Weights[i] = CandidateBiomes[i].Weight;
	}

	// Normalize weights to sum to 1.0
	Result.NormalizeWeights();

	return Result;
}

int32 FVoxelBiomeSnapshot::PickBlendIndex(const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither)
{
	// A single biome, or one holding over 0.9 of the weight, takes the voxel outright.
	if (Blend.BiomeCount <= 1 || Blend.Weights[0] > 0.9f)
	{
		return 0;
	}
	const int32 Count = FMath::Min(Blend.BiomeCount, MAX_BIOME_BLEND);

	// The lattice dither at the voxel (uniform on [0, 1), constant in patches a few voxels across), walking the biomes in
	// BiomeID order: by weight the order changes where the dominant biome does, inside a zone, and a patch there would
	// change biome along that line. Before G39 a value of the weights and the depth picked in weight order; across a zone
	// it followed the depth, which cycles with the voxel grid on a slope: bands of two materials along the grid.
	int32 Order[MAX_BIOME_BLEND] = { 0, 1, 2, 3 };
	for (int32 i = 1; i < Count; ++i)
	{
		for (int32 j = i; j > 0 && Blend.BiomeIDs[Order[j]] < Blend.BiomeIDs[Order[j - 1]]; --j)
		{
			Swap(Order[j], Order[j - 1]);
		}
	}
	const float RandomValue = FVoxelBiomeBlendDither::Sample(Dither);
	float CumulativeWeight = 0.0f;
	for (int32 k = 0; k < Count; ++k)
	{
		CumulativeWeight += Blend.Weights[Order[k]];
		if (RandomValue < CumulativeWeight)
		{
			return Order[k];
		}
	}
	return 0; // the weights summed short of the value by rounding: the dominant biome
}

uint8 FVoxelBiomeSnapshot::SelectBlendedMaterial(
	const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither)
{
	// The dominant biome, or a dithered weighted pick in blend zones (PickBlendIndex)
	const FBiomeDefinition* Biome = FindBiome(InBiomes, Blend.BiomeIDs[PickBlendIndex(Blend, DepthBelowSurface, Dither)]);
	return Biome ? Biome->GetMaterialAtDepth(DepthBelowSurface) : 0;
}

uint8 FVoxelBiomeSnapshot::SelectBlendedMaterialWithWater(
	const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface,
	float TerrainSurfaceHeight, float WaterLevel,
	bool bInEnableUnderwaterMaterials, uint8 InDefaultUnderwaterMaterial, const FVoxelBlendDitherKey& Dither)
{
	// Determine if terrain surface is underwater
	const bool bIsUnderwater = bInEnableUnderwaterMaterials && (TerrainSurfaceHeight < WaterLevel);

	// The dominant biome, or a dithered weighted pick in blend zones (PickBlendIndex)
	const FBiomeDefinition* Biome = FindBiome(InBiomes, Blend.BiomeIDs[PickBlendIndex(Blend, DepthBelowSurface, Dither)]);
	if (Biome)
	{
		return Biome->GetMaterialAtDepth(DepthBelowSurface, bIsUnderwater);
	}
	return bIsUnderwater ? InDefaultUnderwaterMaterial : 0;
}

int32 FVoxelBiomeSnapshot::SelectBlendedMaterialShares(
	const TArray<FBiomeDefinition>& InBiomes, const FBiomeBlend& Blend, float DepthBelowSurface,
	float TerrainSurfaceHeight, float WaterLevel,
	bool bInEnableUnderwaterMaterials, uint8 InDefaultUnderwaterMaterial,
	uint8* OutMaterials, float* OutShares)
{
	const bool bIsUnderwater = bInEnableUnderwaterMaterials && (TerrainSurfaceHeight < WaterLevel);
	auto MaterialOf = [&](uint8 BiomeID)
	{
		const FBiomeDefinition* Biome = FindBiome(InBiomes, BiomeID);
		return Biome ? Biome->GetMaterialAtDepth(DepthBelowSurface, bIsUnderwater) : (bIsUnderwater ? InDefaultUnderwaterMaterial : static_cast<uint8>(0));
	};
	// A single biome, or one holding over 0.9 of the weight, takes every voxel (PickBlendIndex).
	const int32 Count = FMath::Min(Blend.BiomeCount, MAX_BIOME_BLEND);
	if (Count <= 1 || Blend.Weights[0] > 0.9f)
	{
		OutMaterials[0] = MaterialOf(Blend.BiomeIDs[0]);
		OutShares[0] = 1.0f;
		return 1;
	}
	int32 Num = 0;
	float Total = 0.0f;
	for (int32 i = 0; i < Count; ++i)
	{
		const uint8 Material = MaterialOf(Blend.BiomeIDs[i]);
		const float Weight = FMath::Max(0.0f, Blend.Weights[i]);
		Total += Weight;
		int32 Slot = 0;
		while (Slot < Num && OutMaterials[Slot] != Material)
		{
			++Slot;
		}
		if (Slot == Num)
		{
			OutMaterials[Num] = Material;
			OutShares[Num] = 0.0f;
			++Num;
		}
		OutShares[Slot] += Weight;
	}
	// Normalised, largest share first.
	for (int32 i = 0; i < Num; ++i)
	{
		OutShares[i] = Total > 0.0f ? OutShares[i] / Total : (i == 0 ? 1.0f : 0.0f);
	}
	for (int32 i = 1; i < Num; ++i)
	{
		for (int32 j = i; j > 0 && OutShares[j] > OutShares[j - 1]; --j)
		{
			Swap(OutShares[j], OutShares[j - 1]);
			Swap(OutMaterials[j], OutMaterials[j - 1]);
		}
	}
	return Num;
}

uint8 FVoxelBiomeSnapshot::ApplyHeightRules(
	const TArray<FHeightMaterialRule>& InSortedRules, uint8 CurrentMaterial,
	float WorldHeight, float DepthBelowSurface)
{
	// Check rules in priority order (caller guarantees the sort)
	for (const FHeightMaterialRule& Rule : InSortedRules)
	{
		if (Rule.Applies(WorldHeight, DepthBelowSurface))
		{
			return Rule.MaterialID;
		}
	}
	return CurrentMaterial;
}
