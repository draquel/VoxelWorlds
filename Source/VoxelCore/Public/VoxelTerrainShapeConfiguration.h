// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "VoxelTerrainShapeConfiguration.generated.h"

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

	/** @return True when any setting that changes a voxel is on */
	bool ChangesGeneration() const;

	/**
	 * The settings that change a voxel, as one line of text, in a fixed order and format: the fingerprint's term holds
	 * a hash of it.
	 * @return The line ("SlopeDensity=1" when the flag is on), empty when no setting is on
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
