// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkShowcase.h"

#include "Animation/TransformProviderData.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "ProceduralMeshComponent.h"
#include "VoxelBiomeLookup.h"
#include "VoxelLocalVertexFactory.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelRegionBuilder.h"
#include "VoxelScatterConfiguration.h"
#include "VoxelScatterRenderer.h"
#include "VoxelWorldConfiguration.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxelShowcase, Log, All);

namespace VoxelChunkShowcasePrivate
{
	/** How far past the tile's corners a front starts and ends, and over which it raises the ground and grows a plant (20 m) */
	constexpr double Band = 2000.0;

	/** How far the walls go under the tile's lowest ground */
	constexpr double WallDepth = 2000.0;

	/** How far under its place a neighbour starts: so deep that a camera looking down at the tile does not see it appear */
	constexpr double RiseFrom = 120000.0;

	/** How far the walls go on past their foot, black: a rising neighbour must not show the hollow under a standing tile */
	constexpr double WallSkirt = RiseFrom + 50000.0;

	/** The second ring leaves out plants that the world itself stops drawing nearer than this (the grass) */
	constexpr float FarPlantCullDistance = 25000.0f;

	/**
	 * How far under the terrain the looks before it lie. At one depth they would draw over each other's hidden halves: with a
	 * depth pre-pass the base pass clips nothing again, it only asks for the depth that is there.
	 */
	constexpr double BiomeDrop = 1.0;
	constexpr double HeightDrop = 2.0;

	/** The plants keep their meshes this much further out: past them come the packs' billboards, black from so far above */
	constexpr float PlantLODDistanceScale = 4.0f;

	/** The brightness outside the window (the materials' WindowDim) */
	constexpr double DarkOutside = 0.06;

	/** A front that has passed everything; negated, nothing (the materials' own default) */
	constexpr float Far = 1.0e7f;

	/** Where a world position lies along the sweep: X and Y only, so nothing moves as the ground rises. */
	double AlongSweep(const FVector& Position, const FVector& Origin)
	{
		return ((Position.X - Origin.X) + (Position.Y - Origin.Y)) * UE_DOUBLE_INV_SQRT_2;
	}

	/** The arrays a procedural mesh section takes. */
	struct FSection
	{
		TArray<FVector> Positions;
		TArray<FVector> Normals;
		TArray<FVector2D> UV0;
		TArray<FVector2D> UV1;
		TArray<FColor> Colors;
		TArray<FProcMeshTangent> Tangents;
		TArray<int32> Triangles;

		void Put(UProceduralMeshComponent* Component, UMaterialInterface* Material) const
		{
			const TArray<FVector2D> NoUV;
			Component->CreateMeshSection(0, Positions, Triangles, Normals, UV0, UV1, NoUV, NoUV, Colors, Tangents, /*bCreateCollision=*/false);
			Component->SetMaterial(0, Material);
		}
	};

	/** A chunk mesh with the vertices the chunk renderer gives the terrain's material. */
	FSection TerrainSection(const FChunkMeshData& Mesh)
	{
		TArray<FVoxelVertex> Packed;
		FBox Bounds;
		FChunkMeshData::ConvertToVoxelVertices(Mesh, Packed, Bounds);

		FSection Out;
		const int32 Count = Packed.Num();
		Out.Positions.Reserve(Count);
		Out.Normals.Reserve(Count);
		Out.UV0.Reserve(Count);
		Out.UV1.Reserve(Count);
		Out.Colors.Reserve(Count);
		Out.Tangents.Reserve(Count);
		for (const FVoxelVertex& Vertex : Packed)
		{
			const FVoxelLocalVertex Local = FVoxelLocalVertex::FromVoxelVertex(Vertex);
			Out.Positions.Add(FVector(Local.Position));
			Out.Normals.Add(Local.TangentZ.ToFVector());
			Out.Tangents.Add(FProcMeshTangent(Local.TangentX.ToFVector(), /*bFlipTangentY=*/false));
			Out.UV0.Add(FVector2D(Local.TexCoord));
			Out.UV1.Add(FVector2D(Local.TexCoord1));
			Out.Colors.Add(Local.Color);
		}
		Out.Triangles.Reserve(Mesh.Indices.Num());
		for (const uint32 Index : Mesh.Indices)
		{
			Out.Triangles.Add(static_cast<int32>(Index));
		}
		return Out;
	}

	/**
	 * Moves the ground's open border onto the tile's square: the mesher's own ends a fraction of a cell off it, here a cell
	 * further, there a cell less, which shows as notches against black.
	 * @param Mesh The tile's ground, from its corner
	 * @param Size The tile's side
	 * @return The border's edges, as pairs of vertices, in the order their triangles walk them
	 */
	TArray<FIntPoint> StraightenBorder(FChunkMeshData& Mesh, double Size, double VoxelSize)
	{
		// The same place is several vertices (chunks, seams, material borders): one ID a place, to half a unit
		TMap<FIntVector, int32> Places;
		TArray<int32> PlaceOf;
		PlaceOf.Reserve(Mesh.Positions.Num());
		for (const FVector3f& P : Mesh.Positions)
		{
			PlaceOf.Add(Places.FindOrAdd(FIntVector(FMath::RoundToInt32(P.X * 2.0f), FMath::RoundToInt32(P.Y * 2.0f), FMath::RoundToInt32(P.Z * 2.0f)), Places.Num()));
		}

		// An edge walked one way only is open
		TMap<TPair<int32, int32>, FIntPoint> Edges;
		for (int32 i = 0; i + 2 < Mesh.Indices.Num(); i += 3)
		{
			for (int32 k = 0; k < 3; ++k)
			{
				const int32 A = Mesh.Indices[i + k];
				const int32 B = Mesh.Indices[i + (k + 1) % 3];
				if (PlaceOf[A] != PlaceOf[B] && Edges.Remove(TPair<int32, int32>(PlaceOf[B], PlaceOf[A])) == 0)
				{
					Edges.Add(TPair<int32, int32>(PlaceOf[A], PlaceOf[B]), FIntPoint(A, B));
				}
			}
		}

		const float Reach = 3.0f * VoxelSize, Corner = 0.75f * VoxelSize, Side = Size;
		const auto ToSide = [Side](float V) { return V < Side * 0.5f ? 0.0f : Side; };
		TArray<FIntPoint> Border;
		TSet<int32> OnBorder;
		for (const TPair<TPair<int32, int32>, FIntPoint>& Edge : Edges)
		{
			const auto Near = [&](int32 Vertex)
			{
				const FVector3f& P = Mesh.Positions[Vertex];
				return FMath::Min(FMath::Abs(P.X - ToSide(P.X)), FMath::Abs(P.Y - ToSide(P.Y))) < Reach;
			};
			if (Near(Edge.Value.X) && Near(Edge.Value.Y))
			{
				Border.Add(Edge.Value);
				OnBorder.Add(Edge.Key.Key);
				OnBorder.Add(Edge.Key.Value);
			}
		}
		for (int32 i = 0; i < Mesh.Positions.Num(); ++i)
		{
			if (OnBorder.Contains(PlaceOf[i]))
			{
				// To the side it is nearest to, and to the other one as well at a corner
				FVector3f& P = Mesh.Positions[i];
				const float X = FMath::Abs(P.X - ToSide(P.X)), Y = FMath::Abs(P.Y - ToSide(P.Y));
				P.X = X <= Y || X < Corner ? ToSide(P.X) : P.X;
				P.Y = Y < X || Y < Corner ? ToSide(P.Y) : P.Y;
			}
		}
		return Border;
	}

	/**
	 * A tile's sides: a quad down from each edge of its ground's border. UV0.X is 1 at the ground and 0 at the foot, so that
	 * the material raises the top alone. Under the foot they go on by WallSkirt.
	 * @param FootZ Where the walls end, in the mesh's own space
	 */
	FSection WallSection(const FChunkMeshData& Mesh, const TArray<FIntPoint>& Border, double Size, double FootZ)
	{
		FSection Out;
		for (const FIntPoint& Edge : Border)
		{
			const FVector3f& A = Mesh.Positions[Edge.X];
			const FVector3f& B = Mesh.Positions[Edge.Y];
			const FVector Middle = (FVector(A) + FVector(B)) * 0.5 - FVector(Size * 0.5, Size * 0.5, 0.0);
			const FVector Outward = FMath::Abs(Middle.X) > FMath::Abs(Middle.Y) ? FVector(FMath::Sign(Middle.X), 0.0, 0.0) : FVector(0.0, FMath::Sign(Middle.Y), 0.0);
			const int32 First = Out.Positions.Num();
			const double SkirtZ = FootZ - WallSkirt;
			for (const FVector& P : { FVector(A), FVector(B), FVector(B.X, B.Y, FootZ), FVector(A.X, A.Y, FootZ), FVector(B.X, B.Y, SkirtZ), FVector(A.X, A.Y, SkirtZ) })
			{
				Out.Positions.Add(P);
				Out.Normals.Add(Outward);
				Out.Colors.Add(FColor::Black);
				Out.Tangents.Add(FProcMeshTangent(FVector::UpVector, false));
				Out.UV1.Add(FVector2D::ZeroVector);
			}
			Out.UV0.Append({ FVector2D(1.0, 0.0), FVector2D(1.0, 0.0), FVector2D(0.0, 0.0), FVector2D(0.0, 0.0), FVector2D(0.0, 0.0), FVector2D(0.0, 0.0) });
			Out.Triangles.Append({ First, First + 1, First + 2, First, First + 2, First + 3, First + 3, First + 2, First + 4, First + 3, First + 4, First + 5 });
		}
		return Out;
	}

	/** Twelve thin boxes along a box's edges. */
	FSection OutlineSection(const FBox& Box, double Thickness)
	{
		FSection Out;
		const auto AddBox = [&Out](const FVector& Min, const FVector& Max)
		{
			const FVector Corners[2] = { Min, Max };
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				for (int32 Side = 0; Side < 2; ++Side)
				{
					const int32 U = (Axis + 1) % 3, V = (Axis + 2) % 3;
					FVector Normal = FVector::ZeroVector;
					Normal[Axis] = Side ? 1.0 : -1.0;
					const int32 First = Out.Positions.Num();
					for (const FIntPoint Corner : { FIntPoint(0, 0), FIntPoint(1, 0), FIntPoint(1, 1), FIntPoint(0, 1) })
					{
						FVector P;
						P[Axis] = Corners[Side][Axis];
						P[U] = Corners[Corner.X][U];
						P[V] = Corners[Corner.Y][V];
						Out.Positions.Add(P);
						Out.Normals.Add(Normal);
						Out.UV0.Add(FVector2D::ZeroVector);
						Out.UV1.Add(FVector2D::ZeroVector);
						Out.Colors.Add(FColor::White);
						Out.Tangents.Add(FProcMeshTangent());
					}
					// Unreal's front faces are clockwise seen from outside
					Out.Triangles.Append(Side ? TArray<int32>{ First, First + 2, First + 1, First, First + 3, First + 2 }
						: TArray<int32>{ First, First + 1, First + 2, First, First + 2, First + 3 });
				}
			}
		};
		const FVector Half(Thickness * 0.5);
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 k = 0; k < 4; ++k)
			{
				FVector From, To;
				From[Axis] = Box.Min[Axis];
				To[Axis] = Box.Max[Axis];
				From[(Axis + 1) % 3] = To[(Axis + 1) % 3] = (k & 1) ? Box.Max[(Axis + 1) % 3] : Box.Min[(Axis + 1) % 3];
				From[(Axis + 2) % 3] = To[(Axis + 2) % 3] = (k & 2) ? Box.Max[(Axis + 2) % 3] : Box.Min[(Axis + 2) % 3];
				AddBox(From - Half, To + Half);
			}
		}
		return Out;
	}

	/** Each plant type's instances of a region, relative to a place. */
	TMap<int32, TArray<FTransform>> PlantsByType(const FVoxelRegion& Region, const UVoxelScatterConfiguration* Scatter, const FVector& Origin)
	{
		TMap<int32, TArray<FTransform>> Out;
		if (!Scatter)
		{
			return Out;
		}
		for (const auto& Chunk : Region.Plants)
		{
			for (const FScatterSpawnPoint& Point : Chunk.Value)
			{
				const FScatterDefinition* Definition = Scatter->ScatterDefinitions.FindByPredicate(
					[&Point](const FScatterDefinition& D) { return D.ScatterID == Point.ScatterTypeID; });
				if (Definition)
				{
					FTransform Transform = Point.GetTransform(Definition->bAlignToSurfaceNormal, Definition->SurfaceOffset);
					Transform.AddToTranslation(-Origin);
					Out.FindOrAdd(Point.ScatterTypeID).Add(Transform);
				}
			}
		}
		return Out;
	}

	const FScatterDefinition* FindDefinition(const UVoxelScatterConfiguration* Scatter, int32 ScatterID)
	{
		return Scatter->ScatterDefinitions.FindByPredicate([ScatterID](const FScatterDefinition& D) { return D.ScatterID == ScatterID; });
	}
}

AVoxelChunkShowcase::AVoxelChunkShowcase()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork; // after the sequence has set the floats
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

	// The project's biomes by ID: Coast, Meadow, Temperate Forest, Taiga, Tundra, Snowfield, Marsh, Savanna, Desert, Alpine, Ashlands
	BiomeColors = {
		FLinearColor(0.76f, 0.62f, 0.38f), FLinearColor(0.30f, 0.55f, 0.10f), FLinearColor(0.05f, 0.27f, 0.07f),
		FLinearColor(0.04f, 0.26f, 0.25f), FLinearColor(0.40f, 0.40f, 0.28f), FLinearColor(0.85f, 0.90f, 0.95f),
		FLinearColor(0.17f, 0.22f, 0.07f), FLinearColor(0.64f, 0.43f, 0.09f), FLinearColor(0.80f, 0.48f, 0.17f),
		FLinearColor(0.33f, 0.33f, 0.36f), FLinearColor(0.12f, 0.06f, 0.06f),
	};
}

void AVoxelChunkShowcase::BeginPlay()
{
	Super::BeginPlay();
	FString Error;
	bBuilt = Build(Error);
	if (!bBuilt)
	{
		UE_LOG(LogVoxelShowcase, Error, TEXT("[Showcase] FAILED: %s"), *Error);
		return;
	}
	Apply();
}

void AVoxelChunkShowcase::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	Apply();
}

void AVoxelChunkShowcase::ShowAt(float InStage, float InWindow, float InGrid)
{
	Stage = InStage;
	Window = InWindow;
	Grid = InGrid;
	Apply();
}

bool AVoxelChunkShowcase::Build(FString& OutError)
{
	using namespace VoxelChunkShowcasePrivate;
	const double Start = FPlatformTime::Seconds();
	const TPair<const TCHAR*, const UObject*> Needed[] = {
		{ TEXT("Configuration"), Configuration }, { TEXT("MaterialAtlas"), MaterialAtlas }, { TEXT("TerrainMaterial"), TerrainMaterial },
		{ TEXT("HeightMaterial"), HeightMaterial }, { TEXT("WireMaterial"), WireMaterial }, { TEXT("BiomeMaterial"), BiomeMaterial },
		{ TEXT("WallMaterial"), WallMaterial }, { TEXT("LineMaterial"), LineMaterial },
	};
	for (const TPair<const TCHAR*, const UObject*>& Pair : Needed)
	{
		if (!Pair.Value)
		{
			OutError = FString::Printf(TEXT("%s is not set"), Pair.Key);
			return false;
		}
	}
	// What the configuration switches on and does not have would be left out of the picture without a word
	const TPair<const TCHAR*, bool> Missing[] = {
		{ TEXT("the configuration has plants on and no ScatterConfiguration"), Configuration->bEnableScatter && !Configuration->ScatterConfiguration },
		{ TEXT("the configuration has biomes on and no BiomeConfiguration"), Configuration->bEnableBiomes && !Configuration->BiomeConfiguration },
		{ TEXT("the configuration has water on and no WaterMeshMaterial"), Configuration->bEnableWaterLevel && !Configuration->WaterMeshMaterial },
		{ TEXT("MaterialAtlas has no texture arrays"), !MaterialAtlas->EnsureTextureArrays() },
	};
	for (const TPair<const TCHAR*, bool>& Pair : Missing)
	{
		if (Pair.Value)
		{
			OutError = Pair.Key;
			return false;
		}
	}
	const FIntRect Tile(TileMin, TileMin + FIntPoint(TileChunks));
	if (!Tile.Contains(FIntPoint(FocusChunk.X, FocusChunk.Y)))
	{
		OutError = FString::Printf(TEXT("the focus chunk (%d,%d) is not in the tile"), FocusChunk.X, FocusChunk.Y);
		return false;
	}

	// Every tile before any component: a failure leaves nothing half drawn
	struct FTile
	{
		FVoxelRegion Region;
		int32 Ring = 0;
	};
	TArray<FTile> Tiles;
	for (int32 Ring = 0; Ring <= Rings; ++Ring)
	{
		for (int32 Y = -Ring; Y <= Ring; ++Y)
		{
			for (int32 X = -Ring; X <= Ring; ++X)
			{
				if (FMath::Max(FMath::Abs(X), FMath::Abs(Y)) != Ring)
				{
					continue;
				}
				FVoxelRegionRequest Request;
				Request.Configuration = Configuration;
				Request.Atlas = MaterialAtlas;
				Request.Columns = Tile + FIntPoint(X, Y) * TileChunks;
				Request.MinPlantCullDistance = Ring >= 2 ? FarPlantCullDistance : 0.0f;
				FTile& Built = Tiles.AddDefaulted_GetRef();
				Built.Ring = Ring;
				if (!FVoxelRegionBuilder::Build(Request, Built.Region, OutError))
				{
					OutError = FString::Printf(TEXT("tile (%d,%d): %s"), X, Y, *OutError);
					return false;
				}
			}
		}
	}

	FTotals Totals;
	AddMiddle(Tiles[0].Region, Totals);
	for (int32 i = 1; i < Tiles.Num(); ++i)
	{
		AddNeighbour(Tiles[i].Region, Tiles[i].Ring, Totals);
	}
	UE_LOG(LogVoxelShowcase, Display, TEXT("[Showcase] built tiles=%d chunks=%d triangles=%d plants=%d seconds=%.1f"),
		Tiles.Num(), Totals.Chunks, Totals.Triangles, Totals.Plants, FPlatformTime::Seconds() - Start);
	return true;
}

void AVoxelChunkShowcase::AddMiddle(const FVoxelRegion& Region, FTotals& Totals)
{
	using namespace VoxelChunkShowcasePrivate;
	ChunkWorldSize = Region.ChunkWorldSize;
	TileSize = ChunkWorldSize * TileChunks;
	FChunkMeshData Ground = Region.Merge();
	const TArray<FIntPoint> Border = StraightenBorder(Ground, TileSize, Configuration->VoxelSize);
	TileOrigin = FVector(Region.Origin.X, Region.Origin.Y, Region.Ground.Min);

	HeightInstance = MakeInstance(HeightMaterial);
	WireInstance = MakeInstance(WireMaterial);
	BiomeInstance = MakeInstance(BiomeMaterial);
	WallInstance = MakeInstance(WallMaterial);
	LineInstance = MakeInstance(LineMaterial);
	TerrainInstance = MakeTerrainInstance();
	OuterInstance = MakeTerrainInstance();

	// The four looks: the same triangles
	FSection Section = TerrainSection(Ground);
	Section.Put(AddMesh(TEXT("Terrain"), RootComponent, Region.Origin, /*bLit=*/true), TerrainInstance);

	const TArray<FColor> TerrainColors = Section.Colors;
	for (int32 i = 0; i < Section.Colors.Num(); ++i)
	{
		// The mesher's own colour holds the biome of every vertex; the terrain's holds a third material at a soft border
		const int32 Biome = Ground.Colors[i].G;
		Section.Colors[i] = (BiomeColors.IsValidIndex(Biome) ? BiomeColors[Biome] : FLinearColor(1.0f, 0.0f, 1.0f)).ToFColor(/*bSRGB=*/false);
	}
	BiomeMesh = AddMesh(TEXT("Biomes"), RootComponent, Region.Origin - FVector(0.0, 0.0, BiomeDrop), /*bLit=*/true);
	Section.Put(BiomeMesh, BiomeInstance);

	const double Height = FMath::Max(1.0, static_cast<double>(Region.Ground.Size()));
	for (int32 i = 0; i < Section.UV0.Num(); ++i)
	{
		Section.UV0[i] = FVector2D((Region.Origin.Z + Section.Positions[i].Z - Region.Ground.Min) / Height, 0.0);
	}
	HeightMesh = AddMesh(TEXT("Heights"), RootComponent, Region.Origin - FVector(0.0, 0.0, HeightDrop), /*bLit=*/false);
	Section.Put(HeightMesh, HeightInstance);
	WireMesh = AddMesh(TEXT("Wire"), RootComponent, Region.Origin - FVector(0.0, 0.0, HeightDrop), /*bLit=*/false);
	Section.Put(WireMesh, WireInstance);

	WallSection(Ground, Border, TileSize, Region.Ground.Min - WallDepth - Region.Origin.Z)
		.Put(AddMesh(TEXT("Walls"), RootComponent, Region.Origin, /*bLit=*/false), WallInstance);

	const FVector FocusMin = Region.Origin + FVector(FocusChunk - FIntVector(TileMin.X, TileMin.Y, 0)) * ChunkWorldSize;
	OutlineMesh = AddMesh(TEXT("Outline"), RootComponent, FocusMin, /*bLit=*/false);
	OutlineSection(FBox(FVector::ZeroVector, FVector(ChunkWorldSize)), /*Thickness=*/16.0).Put(OutlineMesh, LineInstance);

	// The plants, in the order the front meets them
	const UVoxelScatterConfiguration* Scatter = Configuration->ScatterConfiguration;
	for (TPair<int32, TArray<FTransform>>& Pair : PlantsByType(Region, Scatter, FVector::ZeroVector))
	{
		FPlantType Type;
		Pair.Value.Sort([this](const FTransform& A, const FTransform& B)
		{
			return AlongSweep(A.GetLocation(), TileOrigin) < AlongSweep(B.GetLocation(), TileOrigin);
		});
		UPrimitiveComponent* Component = AddPlants(*FindDefinition(Scatter, Pair.Key), RootComponent, Pair.Value);
		if (!Component)
		{
			continue;
		}
		Type.Static = Cast<UInstancedStaticMeshComponent>(Component);
		Type.Skinned = Cast<UInstancedSkinnedMeshComponent>(Component);
		Type.Transforms = MoveTemp(Pair.Value);
		for (const FTransform& Transform : Type.Transforms)
		{
			Type.Distances.Add(AlongSweep(Transform.GetLocation(), TileOrigin));
		}
		Type.Scales.Init(1.0f, Type.Transforms.Num());
		Totals.Plants += Type.Transforms.Num();
		PlantTypes.Add(MoveTemp(Type));
	}
	Totals.Chunks += Region.Chunks.Num();
	Totals.Triangles += Ground.Indices.Num() / 3;
}

void AVoxelChunkShowcase::AddNeighbour(const FVoxelRegion& Region, int32 Ring, FTotals& Totals)
{
	using namespace VoxelChunkShowcasePrivate;
	const FString Name = FString::Printf(TEXT("Tile_%d_%d"), Region.FirstColumn.X, Region.FirstColumn.Y);
	USceneComponent* Root = NewObject<USceneComponent>(this, *Name, RF_Transient);
	Root->SetMobility(EComponentMobility::Movable);
	Root->SetupAttachment(RootComponent);
	Root->RegisterComponent();

	FChunkMeshData Ground = Region.Merge();
	const TArray<FIntPoint> Border = StraightenBorder(Ground, TileSize, Configuration->VoxelSize);
	TerrainSection(Ground).Put(AddMesh(*(Name + TEXT("_Terrain")), Root, Region.Origin, /*bLit=*/true), OuterInstance);

	// The walls' window and rise are the middle tile's: a neighbour's stand as they are
	UMaterialInstanceDynamic* Walls = UMaterialInstanceDynamic::Create(WallMaterial, this);
	WallSection(Ground, Border, TileSize, Region.Ground.Min - WallDepth - Region.Origin.Z)
		.Put(AddMesh(*(Name + TEXT("_Walls")), Root, Region.Origin, /*bLit=*/false), Walls);

	if (Configuration->bEnableWaterLevel && Configuration->WaterMeshMaterial && Region.Ground.Min < Configuration->WaterLevel)
	{
		FSection Water;
		Water.Positions = { FVector::ZeroVector, FVector(0.0, TileSize, 0.0), FVector(TileSize, TileSize, 0.0), FVector(TileSize, 0.0, 0.0) };
		Water.Normals.Init(FVector::UpVector, 4);
		Water.UV0 = { FVector2D(0.0, 0.0), FVector2D(0.0, 1.0), FVector2D(1.0, 1.0), FVector2D(1.0, 0.0) };
		Water.UV1 = Water.UV0;
		Water.Colors.Init(FColor::White, 4);
		Water.Tangents.Init(FProcMeshTangent(1.0f, 0.0f, 0.0f), 4);
		Water.Triangles = { 0, 1, 2, 0, 2, 3 };
		Water.Put(AddMesh(*(Name + TEXT("_Water")), Root, FVector(Region.Origin.X, Region.Origin.Y, Configuration->WaterLevel), /*bLit=*/false),
			Configuration->WaterMeshMaterial);
	}

	const UVoxelScatterConfiguration* Scatter = Configuration->ScatterConfiguration;
	for (const TPair<int32, TArray<FTransform>>& Pair : PlantsByType(Region, Scatter, FVector::ZeroVector))
	{
		if (AddPlants(*FindDefinition(Scatter, Pair.Key), Root, Pair.Value))
		{
			Totals.Plants += Pair.Value.Num();
		}
	}
	Neighbours.Add({ Root, Ring });
	Totals.Chunks += Region.Chunks.Num();
	Totals.Triangles += Ground.Indices.Num() / 3;
}

void AVoxelChunkShowcase::Apply()
{
	using namespace VoxelChunkShowcasePrivate;
	if (!bBuilt)
	{
		return;
	}
	const double Sweep = TileSize * UE_DOUBLE_SQRT_2;
	const FVoxelShowcaseState State = FVoxelShowcaseState::At(Stage, Sweep, Band);

	// The window, from the tile's corner: the focus chunk's square to the tile's, a little past its edge at 1 so that the
	// border itself is not in the window's soft edge
	const FVector2D FocusMin = FVector2D(FocusChunk.X - TileMin.X, FocusChunk.Y - TileMin.Y) * ChunkWorldSize;
	const double Open = FMath::Clamp(static_cast<double>(Window), 0.0, 1.0);
	const FVector2D WindowMin = FMath::Lerp(FocusMin, FVector2D(-500.0), Open);
	const FVector2D WindowMax = FMath::Lerp(FocusMin + FVector2D(ChunkWorldSize), FVector2D(TileSize + 500.0), Open);
	const FLinearColor WindowRect(WindowMin.X, WindowMin.Y, WindowMax.X, WindowMax.Y);

	const auto Set = [&](UMaterialInstanceDynamic* Instance, double ShowFront, double HideFront)
	{
		Instance->SetScalarParameterValue(TEXT("ShowFront"), ShowFront);
		Instance->SetScalarParameterValue(TEXT("HideFront"), HideFront);
		Instance->SetScalarParameterValue(TEXT("RiseFront"), State.Rise);
		Instance->SetScalarParameterValue(TEXT("Grid"), Grid);
		Instance->SetVectorParameterValue(TEXT("WindowRect"), WindowRect);
	};
	Set(HeightInstance, Far, State.Biome);
	Set(WireInstance, Far, State.Biome);
	Set(BiomeInstance, State.Biome, State.Terrain);
	Set(TerrainInstance, State.Terrain, -Far);
	Set(WallInstance, Far, -Far);
	WallInstance->SetVectorParameterValue(TEXT("WindowRect"), FLinearColor(Far, Far, -Far, -Far));
	WallInstance->SetScalarParameterValue(TEXT("WindowDim"), FVoxelShowcaseState::SideLight(Open, DarkOutside));
	OuterInstance->SetScalarParameterValue(TEXT("Grid"), Grid);
	LineInstance->SetScalarParameterValue(TEXT("GlowScale"), Glow * (1.0 - Open));

	// A look that is over is taken out. One still to come stays in, though its material draws no pixel of it yet: the first
	// frame the engine draws a material in, it may show a grey stand-in
	HeightMesh->SetVisibility(State.Biome <= Sweep);
	WireMesh->SetVisibility(State.Biome <= Sweep);
	BiomeMesh->SetVisibility(State.Terrain <= Sweep);
	OutlineMesh->SetVisibility(Open < 1.0);

	for (FPlantType& Type : PlantTypes)
	{
		int32 First = INDEX_NONE, Last = INDEX_NONE;
		for (int32 i = 0; i < Type.Transforms.Num(); ++i)
		{
			double Scale = FVoxelShowcaseState::PlantScale(Type.Distances[i], State.Plants, Band);
			if (Scale > 0.0)
			{
				// Outside the window there are none; they grow over its last 3 m
				const FVector2D P(Type.Transforms[i].GetLocation() - TileOrigin);
				const double Inside = FMath::Min(FMath::Min(P.X - WindowMin.X, P.Y - WindowMin.Y), FMath::Min(WindowMax.X - P.X, WindowMax.Y - P.Y));
				Scale *= FMath::Clamp(Inside / 300.0, 0.0, 1.0);
			}
			if (Type.Scales[i] != static_cast<float>(Scale))
			{
				Type.Scales[i] = static_cast<float>(Scale);
				First = First == INDEX_NONE ? i : First;
				Last = i;
			}
		}
		if (First == INDEX_NONE)
		{
			continue;
		}
		TArray<FTransform> Changed;
		Changed.Reserve(Last - First + 1);
		for (int32 i = First; i <= Last; ++i)
		{
			FTransform& Transform = Changed.Add_GetRef(Type.Transforms[i]);
			Transform.SetScale3D(Transform.GetScale3D() * Type.Scales[i]);
		}
		if (Type.Static)
		{
			Type.Static->BatchUpdateInstancesTransforms(First, Changed, /*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/true, /*bTeleport=*/true);
		}
		else
		{
			for (int32 i = 0; i < Changed.Num(); ++i)
			{
				Type.Skinned->SetInstanceTransform(FPrimitiveInstanceId{ First + i }, Changed[i]);
			}
		}
	}

	for (const FNeighbour& Neighbour : Neighbours)
	{
		const double In = FVoxelShowcaseState::RingIn(Stage, Neighbour.Ring, Rings);
		Neighbour.Root->SetVisibility(In > 0.0, /*bPropagateToChildren=*/true);
		Neighbour.Root->SetRelativeLocation(FVector(0.0, 0.0, (In - 1.0) * RiseFrom));
	}
}

TArray<float> AVoxelChunkShowcase::GetPlantScales() const
{
	TArray<float> Out;
	for (const FPlantType& Type : PlantTypes)
	{
		Out.Append(Type.Scales);
	}
	return Out;
}

TArray<float> AVoxelChunkShowcase::GetDrawnPlantScales() const
{
	TArray<float> Out;
	for (const FPlantType& Type : PlantTypes)
	{
		for (int32 i = 0; i < Type.Transforms.Num(); ++i)
		{
			FTransform Drawn;
			const bool bFound = Type.Static ? Type.Static->GetInstanceTransform(i, Drawn) : Type.Skinned->GetInstanceTransform(FPrimitiveInstanceId{ i }, Drawn);
			const double Ratio = bFound ? Drawn.GetScale3D().X / Type.Transforms[i].GetScale3D().X : -1.0;
			Out.Add(FMath::IsNearlyEqual(Ratio, static_cast<double>(Type.Scales[i]), 1.0e-3) ? Type.Scales[i] : static_cast<float>(Ratio));
		}
	}
	return Out;
}

UProceduralMeshComponent* AVoxelChunkShowcase::AddMesh(const TCHAR* Name, USceneComponent* Parent, const FVector& Offset, bool bLit)
{
	UProceduralMeshComponent* Component = NewObject<UProceduralMeshComponent>(this, Name, RF_Transient);
	Component->SetMobility(EComponentMobility::Movable);
	Component->SetupAttachment(Parent);
	Component->SetRelativeLocation(Offset);
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Component->SetCanEverAffectNavigation(false);
	Component->SetGenerateOverlapEvents(false);
	Component->SetCastShadow(bLit);
	Component->SetVisibleInRayTracing(bLit);
	Component->bUseAsyncCooking = false;
	Component->RegisterComponent();
	return Component;
}

UPrimitiveComponent* AVoxelChunkShowcase::AddPlants(const FScatterDefinition& Definition, USceneComponent* Parent, const TArray<FTransform>& Transforms)
{
	UMeshComponent* Component = nullptr;
	if (Definition.IsSkeletal())
	{
		if (USkeletalMesh* Mesh = Definition.SkeletalMesh.LoadSynchronous())
		{
			UInstancedSkinnedMeshComponent* Skinned = NewObject<UInstancedSkinnedMeshComponent>(this, NAME_None, RF_Transient);
			Skinned->PrimaryComponentTick.bCanEverTick = false;
			Skinned->PrimaryComponentTick.bStartWithTickEnabled = false;
			Skinned->SetSkinnedAssetAndUpdate(Mesh);
			if (UClass* ProviderClass = UVoxelScatterRenderer::GetSkinnedTransformProviderClass())
			{
				Skinned->SetTransformProvider(NewObject<UTransformProviderData>(Skinned, ProviderClass, NAME_None, RF_Transient));
			}
			Skinned->bReceivesDecals = Definition.bReceivesDecals;
			Component = Skinned;
		}
	}
	else if (UStaticMesh* Mesh = Definition.MeshType == EScatterMeshType::StaticMesh ? Definition.Mesh.LoadSynchronous() : nullptr)
	{
		UInstancedStaticMeshComponent* Static = NewObject<UInstancedStaticMeshComponent>(this, NAME_None, RF_Transient);
		Static->SetStaticMesh(Mesh);
		Static->bReceivesDecals = Definition.bReceivesDecals;
		Static->SetLODDistanceScale(VoxelChunkShowcasePrivate::PlantLODDistanceScale);
		Component = Static;
	}
	if (!Component)
	{
		UE_LOG(LogVoxelShowcase, Warning, TEXT("[Showcase] plant type %d (%s) has no mesh to draw: %d left out"),
			Definition.ScatterID, *Definition.Name, Transforms.Num());
		return nullptr;
	}

	for (int32 i = 0; i < Definition.OverrideMaterials.Num(); ++i)
	{
		if (UMaterialInterface* Material = Definition.OverrideMaterials[i].LoadSynchronous())
		{
			Component->SetMaterial(i, Material);
		}
		else if (!Definition.OverrideMaterials[i].IsNull())
		{
			UE_LOG(LogVoxelShowcase, Warning, TEXT("[Showcase] plant type %d (%s) has no material %s: drawn in its mesh's own"),
				Definition.ScatterID, *Definition.Name, *Definition.OverrideMaterials[i].ToString());
		}
	}
	Component->SetMobility(EComponentMobility::Movable);
	Component->SetupAttachment(Parent);
	Component->SetCastShadow(Definition.bCastShadows);
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Component->SetCanEverAffectNavigation(false);
	Component->RegisterComponent();
	if (UInstancedStaticMeshComponent* Static = Cast<UInstancedStaticMeshComponent>(Component))
	{
		Static->AddInstances(Transforms, /*bShouldReturnIndices=*/false);
	}
	else
	{
		TArray<int32> AnimationIndices;
		AnimationIndices.Init(0, Transforms.Num());
		CastChecked<UInstancedSkinnedMeshComponent>(Component)->AddInstances(Transforms, AnimationIndices, /*bShouldReturnIds=*/false);
	}
	return Component;
}

UMaterialInstanceDynamic* AVoxelChunkShowcase::MakeInstance(UMaterialInterface* Material)
{
	UMaterialInstanceDynamic* Instance = UMaterialInstanceDynamic::Create(Material, this);
	Instance->SetVectorParameterValue(TEXT("TileOrigin"), FLinearColor(TileOrigin.X, TileOrigin.Y, TileOrigin.Z, 0.0f));
	Instance->SetScalarParameterValue(TEXT("Band"), VoxelChunkShowcasePrivate::Band);
	Instance->SetScalarParameterValue(TEXT("ChunkWorldSize"), ChunkWorldSize);
	Instance->SetScalarParameterValue(TEXT("GlowScale"), Glow);
	return Instance;
}

UMaterialInstanceDynamic* AVoxelChunkShowcase::MakeTerrainInstance()
{
	UMaterialInstanceDynamic* Instance = MakeInstance(TerrainMaterial);
	Instance->SetScalarParameterValue(TEXT("bSmoothTerrain"), 1.0f);
	Instance->SetVectorParameterValue(TEXT("LocalUpCenter"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
	if (!BiomeLookup)
	{
		BiomeLookup = FVoxelBiomeLookup::Build(Configuration->bEnableBiomes ? Configuration->BiomeConfiguration.Get() : nullptr);
	}
	if (MaterialAtlas->IsLUTDirty() || !MaterialAtlas->GetMaterialLUT())
	{
		MaterialAtlas->BuildMaterialLUT();
	}
	const TPair<FName, UTexture*> Textures[] = {
		{ FVoxelBiomeLookup::ParameterName, BiomeLookup },
		{ TEXT("MaterialLUT"), MaterialAtlas->GetMaterialLUT() },
		{ TEXT("PackedAlbedoAtlas"), MaterialAtlas->PackedAlbedoAtlas },
		{ TEXT("PackedNormalAtlas"), MaterialAtlas->PackedNormalAtlas },
		{ TEXT("PackedRoughnessAtlas"), MaterialAtlas->PackedRoughnessAtlas },
		{ TEXT("AlbedoArray"), MaterialAtlas->AlbedoArray },
		{ TEXT("NormalArray"), MaterialAtlas->NormalArray },
		{ TEXT("RoughnessArray"), MaterialAtlas->RoughnessArray },
	};
	for (const TPair<FName, UTexture*>& Pair : Textures)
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
