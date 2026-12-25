// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "VoxelShowcaseSurvey.generated.h"

class UVoxelWorldConfiguration;

/** A square of chunk columns that would show well in the chunk showcase. */
USTRUCT(BlueprintType)
struct FVoxelShowcaseSite
{
	GENERATED_BODY()

	/** The square's lowest chunk column */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	FIntPoint TileMin = FIntPoint::ZeroValue;

	/** A chunk near the square's middle whose column's ground lies inside it */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	FIntVector FocusChunk = FIntVector::ZeroValue;

	/** The lowest ground, world Z */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	float LowZ = 0.0f;

	/** The highest ground, world Z */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	float HighZ = 0.0f;

	/** The biomes covering at least 15% of it, the widest first */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	TArray<int32> Biomes;

	/** The surface materials covering at least 5% of it, the widest first */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	TArray<int32> Materials;

	/** The share of it steeper than 30 degrees, where the slope's rock shows and little grows */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	float SteepShare = 0.0f;

	/** The plants that stand on it (FVoxelRegionBuilder) */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	int32 Plants = 0;

	/** The second biome's share, plus the third material's, plus the height range over 60 m (1 at most), less twice the steep share */
	UPROPERTY(BlueprintReadOnly, Category = "Voxel|Showcase")
	float Score = 0.0f;
};

/** Finds places for the chunk showcase (AVoxelChunkShowcase) in a heightmap world; called from Scripts/video/survey_tile.py. */
UCLASS()
class VOXELWORLDSEDITOR_API UVoxelShowcaseSurvey : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * The best squares of a world around its origin: ground at least 3 m over the sea and 30 to 120 m from lowest to
	 * highest, at most a fifth of it steep, two biomes, three materials and a focus chunk. The ground is sampled every 4 m, conditioning (POIs, roads)
	 * not included. No two squares returned overlap.
	 *
	 * @param Config The world (an infinite plane or an island)
	 * @param TileChunks The square's side in chunks
	 * @param Radius How far from the world's origin to look, in uu
	 * @param MaxResults The most squares to return
	 * @return The squares, the best first; none for a world that is not a heightmap
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Showcase")
	static TArray<FVoxelShowcaseSite> FindTiles(const UVoxelWorldConfiguration* Config, int32 TileChunks, float Radius, int32 MaxResults);

	/**
	 * Give an asset every property of another of its class, so a script's copy follows its source at each run.
	 *
	 * @param Source The asset to read
	 * @param Target The asset to write; its package is marked dirty, not saved
	 * @return False when either is null, they are the same, or their classes differ
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Showcase")
	static bool CopyAssetProperties(const UObject* Source, UObject* Target);
};
