// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveConfiguration.h"

UVoxelCaveConfiguration::UVoxelCaveConfiguration()
{
	InitializeDefaults();
}

void UVoxelCaveConfiguration::InitializeDefaults()
{
	CaveLayers.Empty();

	// Layer 0: Cheese caves — large open caverns deep underground
	{
		FCaveLayerConfig Cheese;
		Cheese.bEnabled = true;
		Cheese.CaveType = ECaveType::Cheese;
		Cheese.SeedOffset = 3001;
		Cheese.Frequency = 0.00025f;
		Cheese.Threshold = 0.33f;
		Cheese.CarveFalloff = 0.2f;
		Cheese.MinDepth = 27.0f;
		Cheese.DepthFadeWidth = 6.0f;
		Cheese.VerticalScale = 0.6f;
		CaveLayers.Add(Cheese);
	}

	// Layer 1: Spaghetti caves — winding traversable tunnels
	{
		FCaveLayerConfig Spaghetti;
		Spaghetti.bEnabled = true;
		Spaghetti.CaveType = ECaveType::Spaghetti;
		Spaghetti.SeedOffset = 4001;
		Spaghetti.Frequency = 0.0002f;
		Spaghetti.MinDepth = 10.0f;
		Spaghetti.MaxDepth = 30.0f;
		CaveLayers.Add(Spaghetti);
	}

	// Layer 2: Noodle caves — narrow passages with occasional surface openings
	{
		FCaveLayerConfig Noodle;
		Noodle.bEnabled = true;
		Noodle.CaveType = ECaveType::Noodle;
		Noodle.SeedOffset = 5001;
		Noodle.Frequency = 0.0003f;
		Noodle.Octaves = 2;
		Noodle.Threshold = 0.16f;
		Noodle.CarveFalloff = 0.06f;
		Noodle.MinDepth = 2.0f;
		Noodle.MaxDepth = 15.0f;
		Noodle.DepthFadeWidth = 3.0f;
		Noodle.VerticalScale = 0.45f;
		Noodle.SecondNoiseSeedOffset = 8888;
		Noodle.SecondNoiseFrequencyScale = 1.5f;
		CaveLayers.Add(Noodle);
	}
}

float UVoxelCaveConfiguration::GetBiomeCaveScale(uint8 BiomeID) const
{
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.BiomeID == BiomeID)
		{
			return Override.CaveScale;
		}
	}
	return 1.0f;
}

float UVoxelCaveConfiguration::GetBiomeMinDepthOverride(uint8 BiomeID) const
{
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.BiomeID == BiomeID)
		{
			return Override.MinDepthOverride;
		}
	}
	return -1.0f;
}

bool UVoxelCaveConfiguration::HasEnabledLayers() const
{
	for (const FCaveLayerConfig& Layer : CaveLayers)
	{
		if (Layer.bEnabled)
		{
			return true;
		}
	}
	return false;
}

bool UVoxelCaveConfiguration::AnyLayerReachesDepth(float DepthBelowSurface) const
{
	float ShallowestOverride = UnderwaterMinDepth > 0.0f ? UnderwaterMinDepth : TNumericLimits<float>::Max();
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.MinDepthOverride >= 0.0f)
		{
			ShallowestOverride = FMath::Min(ShallowestOverride, Override.MinDepthOverride);
		}
	}
	for (const FCaveLayerConfig& Layer : CaveLayers)
	{
		if (!Layer.bEnabled)
		{
			continue;
		}
		const float MinDepth = FMath::Min(Layer.MinDepth, ShallowestOverride);
		if (DepthBelowSurface < MinDepth - Layer.DepthFadeWidth)
		{
			continue;
		}
		if (Layer.MaxDepth > 0.0f && DepthBelowSurface > Layer.MaxDepth + Layer.DepthFadeWidth)
		{
			continue;
		}
		return true;
	}
	return false;
}

FVoxelCaveEntranceSettings FVoxelCaveEntranceSettings::Sanitized(float VoxelSize) const
{
	FVoxelCaveEntranceSettings Held = *this;
	Held.CellSize = FMath::Clamp(CellSize, 5000.0f, 400000.0f);
	Held.Candidates = FMath::Clamp(Candidates, 1, 32);
	Held.Probability = FMath::Clamp(Probability, 0.0f, 1.0f);
	Held.DescentAngle = FMath::Clamp(DescentAngle, 10.0f, 60.0f);
	Held.MaxLength = FMath::Clamp(MaxLength, 600.0f, 60000.0f);
	const float LeastWidth = 2.0f * FMath::Max(VoxelSize, 0.0f);
	Held.Width = FMath::Clamp(Width, LeastWidth, FMath::Max(LeastWidth, 1600.0f));
	Held.SlopeMin = FMath::Clamp(SlopeMin, 0.0f, 90.0f);
	Held.SlopeMax = FMath::Clamp(SlopeMax, 0.0f, 90.0f);
	if (Held.SlopeMin > Held.SlopeMax)
	{
		Swap(Held.SlopeMin, Held.SlopeMax);
	}
	Held.IntoSlopeMinAngle = FMath::Clamp(IntoSlopeMinAngle, 0.0f, 90.0f);
	return Held;
}

FString FVoxelCaveEntranceSettings::Describe() const
{
	if (!bEnableEntrances)
	{
		return FString();
	}
	return FString::Printf(
		TEXT("Cell=%.1f;Candidates=%d;Probability=%.4f;Angle=%.2f;Length=%.1f;Width=%.1f;Slope=%.2f-%.2f;Into=%.2f"),
		CellSize, Candidates, Probability, DescentAngle, MaxLength, Width, SlopeMin, SlopeMax, IntoSlopeMinAngle);
}
