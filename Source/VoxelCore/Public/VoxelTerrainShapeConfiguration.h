// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelTerrainShapeConfiguration.generated.h"

/**
 * The 3D relief (the terrain variety plan): a 3D noise displaces the ground's surface off the height, so rock stands
 * over the height (outcrops, overhangs) and is cut under it. Plain values, read on any thread. The relief is on when
 * bEnabled and Amplitude > 0; every member that changes a voxel is part of the fingerprint's term (DescribeGeneration):
 * all of them but FarFieldRockShare, which changes the far field's look alone.
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelRelief3DSettings
{
	GENERATED_BODY()

	/** The 3D relief is on. On a smooth world it brings the steep-face density with it; a block world takes it alone */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief")
	bool bEnabled = false;

	/** The most the relief moves the ground, in uu. The reach, Amplitude * (1 + |Bias|), is at most 64 voxels: more is clamped */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float Amplitude = 1800.0f;

	/** The wavelength of the noise's first octave, in uu */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "100"))
	float Wavelength = 3300.0f;

	/** The noise's octaves */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "1", ClampMax = "5"))
	int32 Octaves = 3;

	/** Z is scaled by it before the noise reads it: over 1 the features are taller and narrower in z, under 1 flatter */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0.25", ClampMax = "4"))
	float VerticalScale = 1.0f;

	/** Over zero the relief adds rock above the height, under zero it carves */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "-1", ClampMax = "1"))
	float Bias = 0.0f;

	/** The factor on a voxel's distance over the height: holds floating rock down */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "1", ClampMax = "4"))
	float AboveHeightPull = 1.5f;

	/** Added to the world's seed for the relief's noise */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	int32 SeedOffset = 7919;

	/** Where: the relief is only in outcrop regions, a large-scale noise decides, the rest is ordinary ground */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	bool bRegionMask = true;

	/** The wavelength of the region mask's noise, in uu */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "1000"))
	float MaskWavelength = 60000.0f;

	/** The mask's noise (mapped to 0..1) above which a region is an outcrop region */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0", ClampMax = "1"))
	float MaskThreshold = 0.55f;

	/** The width of the mask's edge, either side of the threshold */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0.01", ClampMax = "0.5"))
	float MaskFade = 0.1f;

	/**
	 * Crags on cliffs, less on meadows: the amplitude follows the height's slope, from MinSlopeWeight on gentle ground to
	 * the full amplitude on steep ground. On by default: with the region mask alone, gentle ground in an outcrop region
	 * takes the full amplitude and leaves pieces of rock hanging in the air (D231)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	bool bSlopeWeight = true;

	/** The height's slope (rise over run) where the weight leaves MinSlopeWeight */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	float SlopeWeightStart = 0.5f;

	/** The slope where the weight reaches 1 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	float SlopeWeightFull = 1.5f;

	/**
	 * The weight on the gentlest ground (slopes up to SlopeWeightStart): the share of the amplitude a meadow keeps. It
	 * trades the relief on flat ground against floating rock: higher keeps more knolls and hollows on meadows and leaves
	 * more pieces of rock hanging in the air, lower the reverse. The default, 0.5, keeps half the amplitude there (D231)
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0", ClampMax = "1"))
	float MinSlopeWeight = 0.5f;

	/** The distance outside a water body's footprint, in uu, over which the amplitude returns from 0 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0"))
	float WaterMargin = 800.0f;

	/** No relief on ground under the world's water level */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled"))
	bool bSuppressUnderSea = false;

	/**
	 * The share of rock in the far field's surface where the relief is at its full amplitude, in proportion to a column's
	 * amplitude below it. The far field (the terrain drawn beyond the loaded chunks) draws the height, not the relief, so
	 * from afar a region of cliffs and overhangs would read as its surface's grass and turn to rock as its chunks load; with
	 * a share the far field carries the rock the relief exposes (the material of an overhang's underside) in its material
	 * mix there. It changes the far field's look only: no voxel, and it is not part of the fingerprint's term. 0, the
	 * default, turns it off: with a Bias of 0 too the far field then computes no column amplitude and builds bit for bit
	 * as it does with no relief (D224 (a), decided with the default at 0: at 0.5 the rock moved about a fifth of the land
	 * by a few levels of colour, for a patch build 43 % slower). A world that wants the rock sets it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief", meta = (EditCondition = "bEnabled", ClampMin = "0", ClampMax = "1"))
	float FarFieldRockShare = 0.0f;

	/** @return True when the relief changes a voxel: bEnabled and Amplitude > 0 */
	bool IsActive() const { return bEnabled && Amplitude > 0.0f; }

	/**
	 * Every member that changes a voxel as one line of text, in declaration order, floats as %.6g: the fingerprint's hash
	 * covers it. FarFieldRockShare is left out: it changes no voxel, so two worlds differing in it alone share their saves.
	 * @return "Relief3D=..." when IsActive, empty otherwise (a relief with no amplitude is the plain world)
	 */
	FString DescribeGeneration() const;
};

/**
 * What shapes a world's terrain beyond its height (the terrain variety plan; D220, D222). Plain values, read on any
 * thread. Every setting that changes a voxel is part of the save fingerprint's term, as a hash (GetGenerationHash).
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelTerrainShapeSettings
{
	GENERATED_BODY()

	/**
	 * The density ramps across a steep face, not straight up (D222): the signed distance over sqrt(1 + slope^2). Read
	 * when a world starts: the world mode takes it when it is created and each generation request reads the asset, so
	 * changing it while a world is live is not supported.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Steep faces")
	bool bSlopeCorrectedDensity = false;

	/**
	 * The 3D relief: rock stands over the height and is cut under it. On a smooth world it brings the steep-face density
	 * with it; a block world takes the relief alone (D435).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "3D relief")
	FVoxelRelief3DSettings Relief3D;

	/** @return True when any setting that changes a voxel is on */
	bool ChangesGeneration() const;

	/**
	 * The settings that change a voxel, as one line of text, in a fixed order and format: the fingerprint's term holds
	 * a hash of it.
	 * @return The line ("SlopeDensity=1" when the flag or the relief is on, then ";" and the relief's line when the
	 *         relief is on), empty when no setting is on
	 */
	FString DescribeGeneration() const;

	/** @return A hash of DescribeGeneration */
	uint32 GetGenerationHash() const;
};

/**
 * The terrain shape of a voxel world: an asset a world configuration names
 * (UVoxelWorldConfiguration::TerrainShapeConfiguration) to opt in to the settings above. A world with none, or with
 * every setting off, generates what it did before the plan.
 *
 * Naming one with a setting on changes the world's terrain, so the saves made without it are refused: the save
 * fingerprint gains a term (FVoxelWorldModeFactory::MakeFingerprint).
 *
 * Create it in the Content Browser: right-click, Miscellaneous, Data Asset, VoxelTerrainShapeConfiguration.
 */
UCLASS(BlueprintType)
class VOXELCORE_API UVoxelTerrainShapeConfiguration : public UDataAsset
{
	GENERATED_BODY()

public:
	/** What shapes the terrain */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Terrain shape", meta = (ShowOnlyInnerProperties))
	FVoxelTerrainShapeSettings Settings;
};
