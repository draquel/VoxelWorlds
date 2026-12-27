// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelNoise.h"

class UVoxelWorldConfiguration;
class IVoxelWorldMode;
class FVoxelWaterLevels;
struct FVoxelConditioning;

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

	/**
	 * The far field's share of rock at a column of the full Amplitude, in [0, 1] (FVoxelRelief3DSettings::FarFieldRockShare):
	 * read by the far field's terrain patches alone, never by generation; 0 (the settings' default too) is no rock
	 */
	float FarFieldRockShare = 0.0f;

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
	 * @return True when an asset is named with Relief3D.bEnabled and Amplitude > 0, on an InfinitePlane or an IslandBowl in
	 *         any meshing mode (a block world has the relief without the steep-face density, D435); false on a planet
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

	/**
	 * The relief's noise at a point, in the cave layers' origin + offset form (FVoxelNoise::FBM3D(Origin, Offset)), which
	 * the shader samples: simplex, Octaves octaves at Frequency, VOXELGEN_RELIEF_LACUNARITY and _PERSISTENCE, seed Seed,
	 * on (x, y, z * VerticalScale): the scale multiplies the origin's Z and the offset's Z.
	 * @param Relief The parameters
	 * @param Origin The chunk's origin (a double position)
	 * @param Offset The point's offset from the origin
	 * @return The noise, clamped to [-1, 1]
	 */
	static float Noise(const FVoxelRelief3DParams& Relief, const FVector& Origin, const FVector3f& Offset);

	/**
	 * Noise about one origin, for a caller that samples many offsets from it (a column's walk): the origin's octaves are
	 * split once, and At(Offset) is Noise(Relief, Origin, Offset).
	 */
	class VOXELGENERATION_API FNoiseAbout
	{
	public:
		/**
		 * @param Relief The parameters
		 * @param Origin The origin (a double position)
		 */
		FNoiseAbout(const FVoxelRelief3DParams& Relief, const FVector& Origin);

		/**
		 * @param Offset The point's offset from the origin
		 * @return The noise, clamped to [-1, 1]
		 */
		float At(const FVector3f& Offset) const;

	private:
		FVoxelNoiseParams Params;
		float VerticalScale;
		FVoxelNoise::FFBMOrigin Split;
	};

	/**
	 * A column's region mask: M = 0.5 + 0.5 * fBm(x, y, 0; MaskFrequency, VOXELGEN_RELIEF_MASK_OCTAVES, MaskSeed) and the
	 * mask is smoothstep(MaskThreshold - MaskFade, MaskThreshold + MaskFade, M).
	 * @param Relief The parameters
	 * @param Origin The chunk's origin
	 * @param Offset The column's offset from the origin (its Z is ignored)
	 * @return The mask in [0, 1]; 1 without bRegionMask
	 */
	static float RegionMask(const FVoxelRelief3DParams& Relief, const FVector& Origin, const FVector3f& Offset);

	/**
	 * @param Relief The parameters
	 * @param Slope The height's gradient magnitude at the column
	 * @return 1 without bSlopeWeight; else lerp(MinSlopeWeight, 1, smoothstep(SlopeWeightStart, SlopeWeightFull, Slope))
	 */
	static float SlopeWeight(const FVoxelRelief3DParams& Relief, float Slope);

	/**
	 * @param Relief The parameters
	 * @param Height The column's height
	 * @param bWaterLevel The world has a water level
	 * @param WaterLevel The water level (read only with bWaterLevel)
	 * @return 1 unless bSuppressUnderSea and the world has a water level; else saturate((Height - WaterLevel) / WaterMargin)
	 */
	static float SeaKeep(const FVoxelRelief3DParams& Relief, float Height, bool bWaterLevel, float WaterLevel);

	/**
	 * The keep weight from its four terms, in this order: ZoneKeep (each zone's 1 - profile, multiplied); * (1 - LineProfile);
	 * * (1 - smoothstep(VOXELGEN_RELIEF_VALLEY_FLOOR_WEIGHT, 1, ValleyWeight)); * smoothstep(0, WaterMargin, WaterDistance).
	 * With a WaterMargin of 0 the water's term is 0 inside a body and 1 outside it.
	 * @param Relief The parameters (WaterMargin)
	 * @param ZoneKeep The product of 1 - FVoxelConditioningZone::GetProfileAt over the zones
	 * @param LineProfile The lines' largest profile (FVoxelConditioning::GetLineProfileAt)
	 * @param ValleyWeight The valleys' and the ravines' largest carve weight (FVoxelValleyNetwork::GetCarveWeightAt)
	 * @param WaterDistance The distance to the nearest water body (FVoxelWaterLevels::GetDistanceToBodies)
	 * @return 0 where the relief is suppressed, 1 where nothing stands
	 */
	static float KeepFromTerms(const FVoxelRelief3DParams& Relief, float ZoneKeep, float LineProfile, float ValleyWeight, float WaterDistance);

	/**
	 * The keep weight at a point, from the point forms (the zones' and the lines' of the conditioning, the world mode's
	 * valley network, the water levels' distance to their bodies): what FVoxelChunkReliefColumns holds at that column.
	 * @param WorldMode The world mode (its relief and its valley network)
	 * @param X World X
	 * @param Y World Y
	 * @param Conditioning The conditioning there (null: none)
	 * @param Water The water levels there (the sea alone: no body). It must hold every body within WaterMargin of the
	 *        point, as the chunk's generation request does: gathered over the points' box grown by GrowWaterGatherBox. A
	 *        narrower gather misses a body near the point and gives a weight the generated chunk does not have
	 * @return The weight; 1 when the world mode has no relief
	 */
	static float KeepAt(const IVoxelWorldMode& WorldMode, double X, double Y, const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water);

	/**
	 * Amplitude * RegionMask * KeepAt at a column: the most its amplitude can be (the slope weight and the sea term only
	 * lower it). A column's amplitude (FVoxelColumnHeights::ReliefAmplitudes) is this times SlopeWeight and SeaKeep. The
	 * keep weight is not read where the mask is 0.
	 * @param WorldMode The world mode (its relief and its valley network)
	 * @param X World X of the column
	 * @param Y World Y of the column
	 * @param Conditioning The conditioning there (null: none)
	 * @param Water The water levels there (the sea alone: no body); only its bodies are read here (the keep weight's
	 *        distance to them), not its sea: the sea term is the caller's (SeaKeep). Gathered as KeepAt's: every body
	 *        within WaterMargin of the column (GrowWaterGatherBox)
	 * @return The bound, in uu; 0 on a world with no relief
	 */
	static float AmplitudeBoundAt(const IVoxelWorldMode& WorldMode, double X, double Y,
		const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water);

	/**
	 * The water term's MaxDistance, as KeepFromTerms reads it: the margin, and at least a unit so a point outside a body
	 * is told from one inside with a margin of 0.
	 * @param Relief The parameters
	 * @return The distance to pass to FVoxelWaterLevels::GetDistanceToBodies
	 */
	static float WaterMaxDistance(const FVoxelRelief3DParams& Relief) { return FMath::Max(Relief.WaterMargin, 1.0f); }

	/**
	 * The box to gather the water levels over for points inside PointsBox, so that KeepAt, AmplitudeBoundAt and
	 * FVoxelSurfaceQuery::GenerateVoxelAt see every body within the relief's water margin of each point: PointsBox grown
	 * by WaterMargin in X and Y. The one rule of a chunk's generation request and of a reader of its voxels
	 * (UVoxelChunkManager::GatherWaterLevelsForChunkReader), so both weigh a column with the same bodies.
	 * @param PointsBox The box holding every point the water will be read at
	 * @param Relief The world mode's relief (IVoxelWorldMode::GetRelief3D), or null
	 * @return PointsBox grown by Relief->WaterMargin in X and Y; PointsBox itself when Relief is null
	 */
	static FBox GrowWaterGatherBox(const FBox& PointsBox, const FVoxelRelief3DParams* Relief)
	{
		return Relief ? PointsBox.ExpandBy(FVector(Relief->WaterMargin, Relief->WaterMargin, 0.0)) : PointsBox;
	}

	/**
	 * Whether samples a distance apart resolve the relief: they lie at most a quarter of its first octave's wavelength
	 * apart. The one rule of the readers that sample a block world's surface at a spacing of their own, the far field's
	 * patches and the map's tiles (D435): closer than that they read the made top (FVoxelSurfaceQuery::GetReliefBlockTop),
	 * farther apart the height, where the relief's tops would be points picked out of its noise.
	 * @param Relief The parameters (Frequency)
	 * @param SampleSpacing The distance between neighbouring samples, in uu
	 * @return SampleSpacing <= 0.25 / Frequency, the exact quarter in it; false without a relief
	 */
	static bool Resolves(const FVoxelRelief3DParams& Relief, double SampleSpacing)
	{
		// The frequency is the wavelength's float reciprocal, a rounding (6e-8) to either side: the exact quarter resolves
		return Relief.bEnabled && SampleSpacing * static_cast<double>(Relief.Frequency) <= 0.25 * (1.0 + 1.0e-6);
	}

	/**
	 * A column's reach: how far under its height the relief's band goes, and how far over it once the distance over the
	 * height is multiplied by AboveHeightPull.
	 * @param Relief The parameters (Bias)
	 * @param Amplitude The column's amplitude
	 * @return Amplitude * (1 + |Bias|)
	 */
	static float Reach(const FVoxelRelief3DParams& Relief, float Amplitude) { return Amplitude * (1.0f + FMath::Abs(Relief.Bias)); }

	/**
	 * Whether a voxel takes the relief: its column's amplitude is over 0 and the voxel lies within the column's reach,
	 * Reach = Amplitude * (1 + |Bias|), under the height and within Reach over it once the distance over the height is
	 * multiplied by AboveHeightPull.
	 * @param Relief The parameters (Bias, AboveHeightPull)
	 * @param Height The column's height
	 * @param Z The voxel's Z
	 * @param Amplitude The column's amplitude (FVoxelColumnHeights::ReliefAmplitudes)
	 * @return Amplitude > 0, Height - Z <= Reach and (Z - Height) * AboveHeightPull <= Reach
	 */
	static bool InBand(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude);

	/**
	 * The field whose zero is the relief's surface, positive inside the ground: Vertical = Height - Z, multiplied by
	 * AboveHeightPull where it is under 0; Field = Vertical + Amplitude * (NoiseValue + Bias).
	 * @param Relief The parameters (Bias, AboveHeightPull)
	 * @param Height The column's height
	 * @param Z The voxel's Z
	 * @param Amplitude The column's amplitude
	 * @param NoiseValue The relief's noise at the voxel (Noise), in [-1, 1]
	 * @return The field, in uu
	 */
	static float Field(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude, float NoiseValue);

	/**
	 * Where the relief's ground lies on average in a column: Field's zero with the noise at its mean, 0. Field multiplies
	 * the vertical distance by AboveHeightPull over the height, so a positive bias raises the zero by
	 * Amplitude * Bias / AboveHeightPull; a negative one lowers it by Amplitude * |Bias| (no pull under the height). With a
	 * bias of 0 it is the height itself, with no arithmetic on it (a reader that stands on it stays bit for bit on the
	 * height). A pull of 0 or less, which MakeParams never gives (it clamps the pull to [1, 4]), is read as the clamp's
	 * floor, 1, rather than divided by.
	 * @param Relief The parameters (Bias, AboveHeightPull)
	 * @param Height The column's height
	 * @param Amplitude The column's amplitude
	 * @return The Z where Field(Relief, Height, Z, Amplitude, 0) is 0
	 */
	static float MeanSurfaceZ(const FVoxelRelief3DParams& Relief, float Height, float Amplitude);

	/**
	 * The field's gradient. With P = (Z > Height ? AboveHeightPull : 1), the factor on the vertical distance (Field):
	 * (P * HeightGradient.X + Amplitude * NoiseGradient.X, P * HeightGradient.Y + Amplitude * NoiseGradient.Y,
	 * -P + Amplitude * NoiseGradient.Z). Over the height the pull scales the height's horizontal terms as it scales the
	 * vertical one. The amplitude's own gradient is left out.
	 * @param Relief The parameters (AboveHeightPull)
	 * @param Height The column's height
	 * @param Z The voxel's Z
	 * @param Amplitude The column's amplitude
	 * @param HeightGradient The height's gradient at the column (FVoxelColumnHeights::HeightGradients)
	 * @param NoiseGradient The noise's gradient at the voxel, per uu
	 * @return The gradient
	 */
	static FVector3f FieldGradient(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude,
		const FVector2f& HeightGradient, const FVector3f& NoiseGradient);

	/**
	 * What the density divides the field by, so it ramps across the surface whatever its slope.
	 * @param Gradient The field's gradient (FieldGradient)
	 * @return clamp(|Gradient|, VOXELGEN_RELIEF_MIN_GRADIENT, sqrt(1 + VOXELGEN_MAX_DENSITY_SLOPE^2))
	 */
	static float GradientDivisor(const FVector3f& Gradient);

	/**
	 * The depth a material reads in the band, in voxels: the depth under the relief's surface rather than under the
	 * height, so ground the relief raised takes the surface materials and ground it carved does not expose deep ones.
	 * Within the density's reach of the surface: Field / (GradientDivisor * VoxelSize) where the surface faces up
	 * (Gradient.Z < 0), and the greater of that and VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS where it faces down, so an
	 * overhang's underside takes the deep material. Beyond the reach (no gradient is taken): Field / VoxelSize.
	 * @param Field The relief's field at the voxel (Field), in uu
	 * @param Gradient The field's gradient at the voxel (FieldGradient); null beyond the density's reach
	 * @param VoxelSize The voxel size, in uu
	 * @return The depth, in voxels
	 */
	static float MaterialDepthVoxels(float Field, const FVector3f* Gradient, float VoxelSize);

	/**
	 * The depth a cave reads in a column with the relief, in voxels: the depth under the lowest ground the relief can make
	 * in the column, Height - Amplitude * (1 - Bias). Under the height the field is never less than the vertical distance
	 * less Amplitude * (1 - Bias), so this depth is never more than the distance down to the relief's surface: a cave stays
	 * its layer's minimum depth under the relief's surface, in the band and under it, with no noise sampled.
	 * @param Relief The parameters (Bias)
	 * @param DepthUnderHeightVoxels The voxel's vertical depth under its column's height, in voxels
	 * @param Amplitude The column's amplitude, in uu
	 * @param VoxelSize The voxel size, in uu
	 * @return DepthUnderHeightVoxels - Amplitude * (1 - Bias) / VoxelSize
	 */
	static float CaveDepthVoxels(const FVoxelRelief3DParams& Relief, float DepthUnderHeightVoxels, float Amplitude, float VoxelSize);

	/**
	 * The solid components of a volume that are not joined (6-connected) to its bottom layer and do not touch a side face:
	 * rock that floats (the survey's count). Solid[X + Y * Size.X + Z * Size.X * Size.Y]; OutSizes gets one voxel count per
	 * component. A component touching the top face is counted: the survey's volume reaches over the highest ground.
	 * @param Solid One byte per voxel, non-zero where the voxel is solid
	 * @param Size The volume's size in voxels
	 * @param OutSizes Reset, then one voxel count per floating component
	 * @return The number of floating components (OutSizes.Num())
	 */
	static int32 CountFloatingComponents(TConstArrayView<uint8> Solid, const FIntVector& Size, TArray<int32>& OutSizes);

	/**
	 * CountFloatingComponents' search, with each component's voxels and an optional set of anchoring voxels: a component is
	 * held (not floating) when it touches the bottom layer or a side face, or holds a voxel with Anchored non-zero.
	 * @param Solid One byte per voxel, non-zero where the voxel is solid (indexed as CountFloatingComponents)
	 * @param Size The volume's size in voxels
	 * @param Anchored Empty, or one byte per voxel: a solid voxel with a non-zero byte holds its component (ground known to be joined to the world)
	 * @param OutComponents Reset, then one array of voxel indices per floating component, in the order the search finds them (by lowest index)
	 * @return The number of floating components (OutComponents.Num())
	 */
	static int32 FindFloatingComponents(TConstArrayView<uint8> Solid, const FIntVector& Size, TConstArrayView<uint8> Anchored,
		TArray<TArray<int32>>& OutComponents);
};
