// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "VoxelChunkShowcase.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class UProceduralMeshComponent;
class UTexture2D;
class UVoxelMaterialAtlas;
class UVoxelWorldConfiguration;
struct FVoxelRegion;

/**
 * The chunk showcase of the demo videos: a square of chunks of a real world (FVoxelRegionBuilder), at its real position,
 * outside any streaming, drawn with the materials of Scripts/setup_chunk_video.py. Builds in BeginPlay, blocking, and logs
 * one line: "[Showcase] built ..." or "[Showcase] FAILED: <why>". Editor-only, as the module is.
 */
UCLASS()
class VOXELWORLDSEDITOR_API AVoxelChunkShowcase : public AActor
{
	GENERATED_BODY()

public:
	AVoxelChunkShowcase();

	/** The world the chunks are taken from */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	TObjectPtr<UVoxelWorldConfiguration> Configuration;

	/** The world's material atlas */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	TObjectPtr<UVoxelMaterialAtlas> MaterialAtlas;

	/** The terrain's own look: MI_Showcase_Terrain */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> TerrainMaterial;

	/** The tile's lowest chunk column */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	FIntPoint TileMin = FIntPoint::ZeroValue;

	/** The tile's side, in chunks */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase", meta = (ClampMin = "1", ClampMax = "16"))
	int32 TileChunks = 8;

protected:
	virtual void BeginPlay() override;

private:
	/** Builds everything. @param OutError Why it failed @return Whether it was built */
	bool Build(FString& OutError);

	/** A mesh component of this actor's, at a world position, with no collision. */
	UProceduralMeshComponent* AddMeshComponent(const TCHAR* Name, const FVector& Location);

	/** @return A dynamic instance of a terrain material with the atlas' parameters, as UVoxelRegionComponent sets them. */
	UMaterialInstanceDynamic* MakeTerrainInstance(UMaterialInterface* Material);

	/** The world's biome lookup, which the terrain's material reads (FVoxelBiomeLookup) */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> BiomeLookup;
};
