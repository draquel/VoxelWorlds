// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UVoxelWorldConfiguration;

/**
 * The 3D relief as generation reads it: the settings of the terrain shape asset resolved for one world (the terrain
 * variety plan). Plain values, read on any thread. bEnabled false is no relief.
 */
struct VOXELGENERATION_API FVoxelRelief3DParams
{
	/** The world has a relief */
	bool bEnabled = false;
	/** The most the relief moves the ground, in uu (clamped to the reach limit) */
	float Amplitude = 0.0f;
	/** 1 / the first octave's wavelength, per uu */
	float Frequency = 0.0f;
	/** Z is scaled by it before the noise reads it */
	float VerticalScale = 1.0f;
	/** Over zero the relief adds rock above the height, under zero it carves */
	float Bias = 0.0f;
	/** The factor on a voxel's distance over the height */
	float AboveHeightPull = 1.0f;
	/** The noise's octaves */
	int32 Octaves = 0;
	/** The relief's noise seed: the world's plus the offset */
	int32 Seed = 0;
	/** The region mask's noise seed: Seed + 1 */
	int32 MaskSeed = 0;

	/** Only outcrop regions have the relief */
	bool bRegionMask = false;
	/** 1 / the mask's wavelength, per uu */
	float MaskFrequency = 0.0f;
	/** The mask's noise (mapped to 0..1) above which a region has the relief */
	float MaskThreshold = 0.0f;
	/** The width of the mask's edge, either side of the threshold */
	float MaskFade = 0.0f;

	/** The amplitude follows the height's slope */
	bool bSlopeWeight = false;
	/** The slope where the weight leaves MinSlopeWeight */
	float SlopeWeightStart = 0.0f;
	/** The slope where the weight reaches 1 */
	float SlopeWeightFull = 0.0f;
	/** The weight on the gentlest ground */
	float MinSlopeWeight = 1.0f;

	/** The distance outside a water body's footprint over which the amplitude returns, in uu */
	float WaterMargin = 0.0f;
	/** No relief on ground under the world's water level */
	bool bSuppressUnderSea = false;

	/** @return Amplitude * (1 + |Bias|): how far under the height the relief reaches */
	float ReachBelow() const;
	/** @return ReachBelow() / AboveHeightPull: how far over the height the relief reaches */
	float ReachAbove() const;
};

/** Where the 3D relief applies and how its settings resolve into parameters (the terrain variety plan). */
struct VOXELGENERATION_API FVoxelRelief3D
{
	/**
	 * @param Config The world's configuration
	 * @return True when an asset is named with Relief3D.bEnabled and Amplitude > 0, on a world the terrain shape applies to
	 *         (FVoxelTerrainShape::AppliesToWorld: InfinitePlane or IslandBowl, MeshingMode not Cubic)
	 */
	static bool UsesRelief3D(const UVoxelWorldConfiguration& Config);

	/**
	 * Resolves the asset's relief settings for one world. Frequency = 1 / Wavelength; Seed = the world's noise seed plus
	 * SeedOffset; MaskSeed = Seed + 1. The amplitude is clamped so ReachBelow() is at most VOXELGEN_RELIEF_MAX_REACH_VOXELS
	 * voxels, and SlopeWeightFull is kept over SlopeWeightStart.
	 * @param Config The world's configuration
	 * @param bOutAmplitudeClamped Optional: set true when the amplitude was clamped to the reach limit, false otherwise.
	 *        MakeParams itself logs nothing (the request is filled for every chunk); the caller that makes the world mode warns.
	 * @return The parameters; bEnabled false unless UsesRelief3D
	 */
	static FVoxelRelief3DParams MakeParams(const UVoxelWorldConfiguration& Config, bool* bOutAmplitudeClamped = nullptr);
};
