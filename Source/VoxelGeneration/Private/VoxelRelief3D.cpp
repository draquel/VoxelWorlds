// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelRelief3D.h"
#include "VoxelTerrainShape.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelGenerationShared.ush"

float FVoxelRelief3DParams::ReachBelow() const
{
	return Amplitude * (1.0f + FMath::Abs(Bias));
}

float FVoxelRelief3DParams::ReachAbove() const
{
	return ReachBelow() / AboveHeightPull;
}

bool FVoxelRelief3D::UsesRelief3D(const UVoxelWorldConfiguration& Config)
{
	return Config.TerrainShapeConfiguration != nullptr
		&& Config.TerrainShapeConfiguration->Settings.Relief3D.IsActive()
		&& FVoxelTerrainShape::AppliesToWorld(Config);
}

FVoxelRelief3DParams FVoxelRelief3D::MakeParams(const UVoxelWorldConfiguration& Config, bool* bOutAmplitudeClamped)
{
	if (bOutAmplitudeClamped)
	{
		*bOutAmplitudeClamped = false;
	}
	FVoxelRelief3DParams Params;
	if (!UsesRelief3D(Config))
	{
		return Params;
	}
	const FVoxelRelief3DSettings& S = Config.TerrainShapeConfiguration->Settings.Relief3D;

	Params.bEnabled = true;
	Params.Bias = FMath::Clamp(S.Bias, -1.0f, 1.0f);
	Params.AboveHeightPull = FMath::Clamp(S.AboveHeightPull, 1.0f, 4.0f);
	Params.VerticalScale = FMath::Clamp(S.VerticalScale, 0.25f, 4.0f);
	Params.Octaves = FMath::Clamp(S.Octaves, 1, 5);
	Params.Frequency = 1.0f / FMath::Max(S.Wavelength, 100.0f);
	Params.Seed = Config.GetNoiseParams().Seed + S.SeedOffset;
	Params.MaskSeed = Params.Seed + 1;

	// The relief's band is a bounded number of voxels around the height: a larger amplitude is cut to it
	const float MaxReach = VOXELGEN_RELIEF_MAX_REACH_VOXELS * Config.VoxelSize;
	Params.Amplitude = S.Amplitude;
	if (Params.ReachBelow() > MaxReach)
	{
		Params.Amplitude = MaxReach / (1.0f + FMath::Abs(Params.Bias));
		if (bOutAmplitudeClamped)
		{
			*bOutAmplitudeClamped = true;
		}
	}

	Params.bRegionMask = S.bRegionMask;
	Params.MaskFrequency = 1.0f / FMath::Max(S.MaskWavelength, 1000.0f);
	Params.MaskThreshold = FMath::Clamp(S.MaskThreshold, 0.0f, 1.0f);
	Params.MaskFade = FMath::Clamp(S.MaskFade, 0.01f, 0.5f);
	Params.bSlopeWeight = S.bSlopeWeight;
	Params.SlopeWeightStart = S.SlopeWeightStart;
	// Over the start, so the weight's smoothstep never divides by zero
	Params.SlopeWeightFull = FMath::Max(S.SlopeWeightFull, S.SlopeWeightStart + 0.01f);
	Params.MinSlopeWeight = FMath::Clamp(S.MinSlopeWeight, 0.0f, 1.0f);
	Params.WaterMargin = FMath::Max(S.WaterMargin, 0.0f);
	Params.bSuppressUnderSea = S.bSuppressUnderSea;
	return Params;
}
