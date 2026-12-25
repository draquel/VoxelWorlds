// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkShowcase.h"

#include "Components/SceneComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "VoxelBiomeLookup.h"
#include "VoxelLocalVertexFactory.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelRegionBuilder.h"
#include "VoxelWorldConfiguration.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxelShowcase, Log, All);

namespace VoxelChunkShowcasePrivate
{
	/** Put a mesh into a component's section with the vertices the chunk renderer gives the terrain's material. */
	void SetTerrainSection(UProceduralMeshComponent* Component, int32 Section, const FChunkMeshData& Mesh, UMaterialInterface* Material)
	{
		TArray<FVoxelVertex> Packed;
		FBox Bounds;
		FChunkMeshData::ConvertToVoxelVertices(Mesh, Packed, Bounds);

		const int32 Count = Packed.Num();
		TArray<FVector> Positions, Normals;
		TArray<FVector2D> UV0, UV1;
		TArray<FColor> Colors;
		TArray<FProcMeshTangent> Tangents;
		Positions.Reserve(Count);
		Normals.Reserve(Count);
		UV0.Reserve(Count);
		UV1.Reserve(Count);
		Colors.Reserve(Count);
		Tangents.Reserve(Count);
		for (const FVoxelVertex& Vertex : Packed)
		{
			const FVoxelLocalVertex Local = FVoxelLocalVertex::FromVoxelVertex(Vertex);
			Positions.Add(FVector(Local.Position));
			Normals.Add(Local.TangentZ.ToFVector());
			Tangents.Add(FProcMeshTangent(Local.TangentX.ToFVector(), /*bFlipTangentY=*/false));
			UV0.Add(FVector2D(Local.TexCoord));
			UV1.Add(FVector2D(Local.TexCoord1));
			Colors.Add(Local.Color);
		}
		TArray<int32> Triangles;
		Triangles.Reserve(Mesh.Indices.Num());
		for (const uint32 Index : Mesh.Indices)
		{
			Triangles.Add(static_cast<int32>(Index));
		}
		const TArray<FVector2D> NoUV;
		Component->CreateMeshSection(Section, Positions, Triangles, Normals, UV0, UV1, NoUV, NoUV, Colors, Tangents, /*bCreateCollision=*/false);
		Component->SetMaterial(Section, Material);
	}
}

AVoxelChunkShowcase::AVoxelChunkShowcase()
{
	PrimaryActorTick.bCanEverTick = false;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
}

void AVoxelChunkShowcase::BeginPlay()
{
	Super::BeginPlay();
	FString Error;
	if (!Build(Error))
	{
		UE_LOG(LogVoxelShowcase, Error, TEXT("[Showcase] FAILED: %s"), *Error);
	}
}

bool AVoxelChunkShowcase::Build(FString& OutError)
{
	const double Start = FPlatformTime::Seconds();
	if (!Configuration || !MaterialAtlas || !TerrainMaterial)
	{
		OutError = FString::Printf(TEXT("%s is not set"), !Configuration ? TEXT("Configuration")
			: !MaterialAtlas ? TEXT("MaterialAtlas") : TEXT("TerrainMaterial"));
		return false;
	}

	FVoxelRegionRequest Request;
	Request.Configuration = Configuration;
	Request.Atlas = MaterialAtlas;
	Request.Columns = FIntRect(TileMin, TileMin + FIntPoint(TileChunks));
	Request.bPlants = false;
	FVoxelRegion Region;
	if (!FVoxelRegionBuilder::Build(Request, Region, OutError))
	{
		return false;
	}

	const FChunkMeshData Ground = Region.Merge();
	UProceduralMeshComponent* Mesh = AddMeshComponent(TEXT("Terrain"), Region.Origin);
	VoxelChunkShowcasePrivate::SetTerrainSection(Mesh, 0, Ground, MakeTerrainInstance(TerrainMaterial));

	UE_LOG(LogVoxelShowcase, Display, TEXT("[Showcase] built tiles=1 chunks=%d triangles=%d plants=0 seconds=%.1f"),
		Region.Chunks.Num(), Ground.Indices.Num() / 3, FPlatformTime::Seconds() - Start);
	return true;
}

UProceduralMeshComponent* AVoxelChunkShowcase::AddMeshComponent(const TCHAR* Name, const FVector& Location)
{
	UProceduralMeshComponent* Component = NewObject<UProceduralMeshComponent>(this, Name, RF_Transient);
	Component->SetUsingAbsoluteLocation(true);
	Component->SetUsingAbsoluteRotation(true);
	Component->SetUsingAbsoluteScale(true);
	Component->SetupAttachment(RootComponent);
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Component->SetCanEverAffectNavigation(false);
	Component->SetGenerateOverlapEvents(false);
	Component->bUseAsyncCooking = false;
	Component->SetWorldLocationAndRotation(Location, FRotator::ZeroRotator);
	Component->RegisterComponent();
	return Component;
}

UMaterialInstanceDynamic* AVoxelChunkShowcase::MakeTerrainInstance(UMaterialInterface* Material)
{
	UMaterialInstanceDynamic* Instance = UMaterialInstanceDynamic::Create(Material, this);
	Instance->SetScalarParameterValue(TEXT("bSmoothTerrain"), 1.0f);
	Instance->SetVectorParameterValue(TEXT("LocalUpCenter"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
	if (!BiomeLookup)
	{
		BiomeLookup = FVoxelBiomeLookup::Build(Configuration->bEnableBiomes ? Configuration->BiomeConfiguration.Get() : nullptr);
	}
	if (BiomeLookup)
	{
		Instance->SetTextureParameterValue(FVoxelBiomeLookup::ParameterName, BiomeLookup);
	}
	if (MaterialAtlas->IsLUTDirty() || !MaterialAtlas->GetMaterialLUT())
	{
		MaterialAtlas->BuildMaterialLUT();
	}
	MaterialAtlas->EnsureTextureArrays();
	const TPair<const TCHAR*, UTexture*> Textures[] = {
		{ TEXT("MaterialLUT"), MaterialAtlas->GetMaterialLUT() },
		{ TEXT("PackedAlbedoAtlas"), MaterialAtlas->PackedAlbedoAtlas },
		{ TEXT("PackedNormalAtlas"), MaterialAtlas->PackedNormalAtlas },
		{ TEXT("PackedRoughnessAtlas"), MaterialAtlas->PackedRoughnessAtlas },
		{ TEXT("AlbedoArray"), MaterialAtlas->AlbedoArray },
		{ TEXT("NormalArray"), MaterialAtlas->NormalArray },
		{ TEXT("RoughnessArray"), MaterialAtlas->RoughnessArray },
	};
	for (const TPair<const TCHAR*, UTexture*>& Pair : Textures)
	{
		if (Pair.Value)
		{
			Instance->SetTextureParameterValue(Pair.Key, Pair.Value);
		}
	}
	Instance->SetScalarParameterValue(TEXT("AtlasColumns"), static_cast<float>(MaterialAtlas->AtlasColumns));
	Instance->SetScalarParameterValue(TEXT("AtlasRows"), static_cast<float>(MaterialAtlas->AtlasRows));
	return Instance;
}
