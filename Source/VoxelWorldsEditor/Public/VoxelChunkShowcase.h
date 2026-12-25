// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "VoxelShowcaseState.h"
#include "VoxelChunkShowcase.generated.h"

class UInstancedSkinnedMeshComponent;
class UInstancedStaticMeshComponent;
class UMaterialInstanceDynamic;
class UMaterialInterface;
class UProceduralMeshComponent;
class UTexture2D;
class UVoxelMaterialAtlas;
class UVoxelWorldConfiguration;
struct FScatterDefinition;
struct FVoxelRegion;

/**
 * The chunk showcase of the demo videos: a tile of chunks of a real world (FVoxelRegionBuilder), at its real position,
 * outside any streaming, shown in stages: a flat map of the noise, the ground it makes, the biomes, the terrain's
 * materials, the plants, and the tiles around it. Three floats say what is drawn, for a Level Sequence to key; the
 * picture follows from them alone, whatever was drawn before.
 *
 * Draws with the materials of Scripts/setup_chunk_video.py. Builds in BeginPlay, blocking, and logs one line:
 * "[Showcase] built ..." or "[Showcase] FAILED: <why>". Editor-only, as the module is.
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

	/** The tile's lowest chunk column */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	FIntPoint TileMin = FIntPoint::ZeroValue;

	/** The chunk the window opens on, inside the tile */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	FIntVector FocusChunk = FIntVector::ZeroValue;

	/** The tile's side, in chunks */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase", meta = (ClampMin = "1", ClampMax = "16"))
	int32 TileChunks = 8;

	/** How many rings of tiles stand around the middle one at stage 5 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase", meta = (ClampMin = "0", ClampMax = "3"))
	int32 Rings = 2;

	/** The biomes' colours at stage 2, by biome ID (linear). Presentation only: the engine has none */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	TArray<FLinearColor> BiomeColors;

	/** Brightness of everything unlit (the map, the wire, the lines, the fronts): it follows the level's exposure */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase")
	float Glow = 1.0f;

	/** The terrain's own look: MI_Showcase_Terrain */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> TerrainMaterial;

	/** The colours by height: M_Showcase_Height */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> HeightMaterial;

	/** The mesh's edges on them: M_Showcase_Wire */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> WireMaterial;

	/** The colours by biome: M_Showcase_Biome */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> BiomeMaterial;

	/** The tile's sides: M_Showcase_Dark */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> WallMaterial;

	/** The focus chunk's outline: M_Showcase_Line */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Showcase|Materials")
	TObjectPtr<UMaterialInterface> LineMaterial;

	/** What stands, 0 to 5: 0 the flat map, 1 the ground, 2 the biomes, 3 the materials, 4 the plants, 5 the neighbours */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Interp, Category = "Showcase|Picture", meta = (ClampMin = "0", ClampMax = "5"))
	float Stage = 0.0f;

	/** How much of the tile is lit: 0 the focus chunk's column alone (outlined), 1 all of it */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Interp, Category = "Showcase|Picture", meta = (ClampMin = "0", ClampMax = "1"))
	float Window = 1.0f;

	/** The strength of the lines between the chunks */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Interp, Category = "Showcase|Picture", meta = (ClampMin = "0", ClampMax = "1"))
	float Grid = 1.0f;

	/** Set the three floats and draw them now (Tick does the same after a sequence has set them). */
	UFUNCTION(BlueprintCallable, Category = "Showcase")
	void ShowAt(float InStage, float InWindow, float InGrid);

	/** @return The scale asked for of every plant of the middle tile, 0 to 1, type by type along the sweep. */
	TArray<float> GetPlantScales() const;

	/** @return The same read back from the components' instances. */
	TArray<float> GetDrawnPlantScales() const;

	virtual void Tick(float DeltaSeconds) override;

protected:
	virtual void BeginPlay() override;

private:
	/** The middle tile's plants of one type, sorted along the sweep */
	struct FPlantType
	{
		UInstancedStaticMeshComponent* Static = nullptr;
		UInstancedSkinnedMeshComponent* Skinned = nullptr;
		TArray<FTransform> Transforms;
		TArray<double> Distances;
		TArray<float> Scales;
	};

	/** A tile beside the middle one; it moves as a whole */
	struct FNeighbour
	{
		USceneComponent* Root = nullptr;
		int32 Ring = 1;
	};

	/** What a built tile added to the totals */
	struct FTotals
	{
		int32 Chunks = 0;
		int32 Triangles = 0;
		int32 Plants = 0;
	};

	/** Builds everything. @param OutError Why it failed @return Whether it was built */
	bool Build(FString& OutError);

	/** The middle tile: every look, its walls, its plants, the focus chunk's outline. */
	void AddMiddle(const FVoxelRegion& Region, FTotals& Totals);

	/** A tile beside it: the terrain's look, walls, plants, water where the ground goes under. */
	void AddNeighbour(const FVoxelRegion& Region, int32 Ring, FTotals& Totals);

	/** Draws the present Stage, Window and Grid. */
	void Apply();

	/** A mesh component of this actor's, movable, with no collision. @param bLit Whether it casts shadows and is in the ray tracing scene */
	UProceduralMeshComponent* AddMesh(const TCHAR* Name, USceneComponent* Parent, const FVector& Offset, bool bLit);

	/** A plant type's component, set up as UVoxelScatterRenderer sets its own, with no culling; null without a mesh. */
	UPrimitiveComponent* AddPlants(const FScatterDefinition& Definition, USceneComponent* Parent, const TArray<FTransform>& Transforms);

	/** @return A dynamic instance with the sweep's fixed parameters. */
	UMaterialInstanceDynamic* MakeInstance(UMaterialInterface* Material);

	/** @return The same of the terrain's material, with the atlas' parameters as UVoxelRegionComponent sets them. */
	UMaterialInstanceDynamic* MakeTerrainInstance();

	/** The world's biome lookup, which the terrain's material reads (FVoxelBiomeLookup) */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> BiomeLookup;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> HeightInstance;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> WireInstance;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> BiomeInstance;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> TerrainInstance;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> WallInstance;

	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> LineInstance;

	/** The neighbours' terrain: every front passed, no window */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> OuterInstance;

	/** The components that come and go; this actor owns them */
	UProceduralMeshComponent* HeightMesh = nullptr;
	UProceduralMeshComponent* WireMesh = nullptr;
	UProceduralMeshComponent* BiomeMesh = nullptr;
	UProceduralMeshComponent* TerrainMesh = nullptr;
	UProceduralMeshComponent* OutlineMesh = nullptr;

	TArray<FPlantType> PlantTypes;
	TArray<FNeighbour> Neighbours;

	/** The middle tile's corner (its Z the lowest ground) and side */
	FVector TileOrigin = FVector::ZeroVector;
	double TileSize = 0.0;
	double ChunkWorldSize = 0.0;
	bool bBuilt = false;
};
