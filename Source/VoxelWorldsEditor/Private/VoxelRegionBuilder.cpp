// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelRegionBuilder.h"

#include "Async/ParallelFor.h"
#include "IVoxelWorldMode.h"
#include "VoxelCPUDualContourMesher.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelData.h"
#include "VoxelHydrology.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelMeshingTypes.h"
#include "VoxelScatterConfiguration.h"
#include "VoxelScatterExtraction.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterPlacement.h"
#include "VoxelSeamRegistry.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include <atomic>

namespace VoxelRegionBuilderPrivate
{
	using FVoxels = TSharedPtr<const TArray<FVoxelData>>;

	/** Append a mesh, its positions moved by Offset; the material blends padded so there is one a vertex. */
	void Append(FChunkMeshData& Into, const FChunkMeshData& Mesh, const FVector3f& Offset)
	{
		if (!Mesh.IsValid())
		{
			return;
		}
		const uint32 Base = Into.Positions.Num();
		Into.Positions.Reserve(Base + Mesh.Positions.Num());
		for (const FVector3f& P : Mesh.Positions)
		{
			Into.Positions.Add(P + Offset);
		}
		Into.Normals.Append(Mesh.Normals);
		Into.UVs.Append(Mesh.UVs);
		Into.UV1s.Append(Mesh.UV1s);
		Into.Colors.Append(Mesh.Colors);
		Into.MaterialBlends.Append(Mesh.MaterialBlends);
		Into.MaterialBlends.SetNumZeroed(Into.Positions.Num());
		Into.Indices.Reserve(Into.Indices.Num() + Mesh.Indices.Num());
		for (const uint32 Index : Mesh.Indices)
		{
			Into.Indices.Add(Base + Index);
		}
		Into.bHasMaskedMaterial |= Mesh.bHasMaskedMaterial;
	}

	/** @return The setting of a world the builder does not cover, with why; empty when it covers the world */
	FString Unsupported(const UVoxelWorldConfiguration& Config)
	{
		if (Config.WorldMode != EWorldMode::InfinitePlane && Config.WorldMode != EWorldMode::IslandBowl)
		{
			return TEXT("WorldMode: only the infinite plane and the island are supported");
		}
		if (Config.MeshingMode != EMeshingMode::DualContouring)
		{
			return TEXT("MeshingMode: only Dual Contouring is supported");
		}
		if (Config.bEnableCaves)
		{
			return TEXT("bEnableCaves: caves are not supported");
		}
		if (FVoxelHydrology::IsEnabled(Config))
		{
			return TEXT("HydrologyConfiguration: generated rivers and lakes are not supported");
		}
		return FString();
	}

	/** Everything a chunk's job reads. */
	struct FContext
	{
		const UVoxelWorldConfiguration& Config;
		TSharedRef<IVoxelWorldMode> Mode;
		FVoxelWaterLevels Water;
		FVoxelNoiseParams Noise;
		TSharedPtr<const FVoxelMaterialTable> Materials;
		TArray<FScatterDefinition> Definitions;

		FVector CornerOf(const FIntVector& Coord) const
		{
			return Config.WorldOrigin + FVector(Coord) * Config.GetChunkWorldSize();
		}
	};

	/** The chunk manager's request (UVoxelChunkManager::BuildChunkGenerationRequest) for a world Unsupported lets through. */
	FVoxelNoiseGenerationRequest MakeGenerationRequest(const FContext& C, const FIntVector& Coord)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = Coord;
		Request.LODLevel = 0;
		Request.ChunkSize = C.Config.ChunkSize;
		Request.VoxelSize = C.Config.VoxelSize;
		Request.NoiseParams = C.Noise;
		FVoxelWorldModeFactory::FillGenerationRequest(C.Config, Request, &C.Mode.Get());
		Request.Valleys = C.Mode->GetValleyNetwork();
		Request.bEnableBiomes = C.Config.bEnableBiomes;
		Request.BiomeConfiguration = C.Config.BiomeConfiguration;
		const FVector Corner = C.CornerOf(Coord);
		const FVoxelWaterLevelRange Water = C.Water.GetRange(FBox(Corner, Corner + FVector(C.Config.GetChunkWorldSize())));
		Request.bEnableWaterLevel = Water.bAny;
		Request.WaterLevel = static_cast<float>(Water.GetLevel());
		return Request;
	}

	/** The seams a chunk owns, in the seam bucket's order (faces, edges, the corner); those past the top layer hold no surface. */
	void BuildSeams(const FContext& C, FVoxelCPUDualContourMesher& Mesher, const TMap<FIntVector, FVoxels>& Voxels, const FIntVector& Owner, FChunkMeshData& Out)
	{
		const auto Gather = [&](EVoxelSeamType Type, uint8 Axis, TArrayView<FVoxels> OutVoxels)
		{
			const TArray<FIntVector> Coords = FVoxelSeamRegistry::GetParticipants(FVoxelSeamKey(Owner, Type, Axis));
			for (int32 i = 0; i < OutVoxels.Num(); ++i)
			{
				const FVoxels* Found = Voxels.Find(Coords[i]);
				if (!Found)
				{
					return false;
				}
				OutVoxels[i] = *Found;
			}
			return true;
		};
		const auto Fill = [&](auto& Request)
		{
			Request.OwnerChunkCoord = Owner;
			Request.ChunkSize = C.Config.ChunkSize;
			Request.VoxelSize = C.Config.VoxelSize;
			Request.WorldOrigin = C.Config.WorldOrigin;
		};
		for (uint8 Axis = 0; Axis < 3; ++Axis)
		{
			FVoxels Pair[2];
			if (Gather(EVoxelSeamType::Face, Axis, Pair))
			{
				FVoxelFaceSeamRequest Request;
				Fill(Request);
				Request.Axis = Axis;
				Request.VoxelDataA = Pair[0];
				Request.VoxelDataB = Pair[1];
				FChunkMeshData Mesh;
				Mesher.GenerateFaceSeamMeshCPU(Request, Mesh);
				Append(Out, Mesh, FVector3f::ZeroVector);
			}
		}
		for (uint8 Axis = 0; Axis < 3; ++Axis)
		{
			FVoxelEdgeSeamRequest Request;
			if (Gather(EVoxelSeamType::Edge, Axis, Request.VoxelData))
			{
				Fill(Request);
				Request.EdgeAxis = Axis;
				FChunkMeshData Mesh;
				Mesher.GenerateEdgeSeamMeshCPU(Request, Mesh);
				Append(Out, Mesh, FVector3f::ZeroVector);
			}
		}
		FVoxelCornerSeamRequest Request;
		if (Gather(EVoxelSeamType::Corner, 0, Request.VoxelData))
		{
			Fill(Request);
			FChunkMeshData Mesh;
			Mesher.GenerateCornerSeamMeshCPU(Request, Mesh);
			Append(Out, Mesh, FVector3f::ZeroVector);
		}
	}

	/** The scatter manager's extraction and placement for a chunk with no edits, conditioning or cleared volumes. */
	void BuildPlants(const FContext& C, const FIntVector& Coord, const TArray<FVoxelData>& Voxels, float Spacing, TArray<FScatterSpawnPoint>& Out)
	{
		FScatterExtractionContext Context;
		Context.WorldMode = &C.Mode.Get();
		Context.WorldModeOwner = C.Mode;
		Context.Materials = C.Materials;
		Context.NoiseParams = C.Noise;
		Context.Water = C.Water;
		Context.bEnableBiomes = C.Config.bEnableBiomes;
		FChunkSurfaceData Surface;
		UVoxelScatterManager::ExtractChunkSurfacePoints(/*bCubic*/ false, Voxels, Coord, C.CornerOf(Coord), C.Config.ChunkSize, C.Config.VoxelSize,
			Spacing, {}, Context, Surface);
		if (Surface.bIsValid && Surface.SurfacePoints.Num() > 0)
		{
			FChunkScatterData Placed;
			FVoxelScatterPlacement::GenerateSpawnPoints(Surface, C.Definitions, FVoxelScatterPlacement::ComputeChunkSeed(Coord, C.Config.WorldSeed), Placed);
			Out = MoveTemp(Placed.SpawnPoints);
		}
	}
}

FChunkMeshData FVoxelRegion::Merge() const
{
	FChunkMeshData Merged;
	for (const TMap<FIntVector, FChunkMeshData>* Map : { &Chunks, &Seams })
	{
		for (const auto& Pair : *Map)
		{
			// Relative to the origin before the narrowing to float, so a tile far from the world's origin keeps its precision
			const FVector Corner(FVector(Pair.Key - FirstColumn) * ChunkWorldSize);
			VoxelRegionBuilderPrivate::Append(Merged, Pair.Value, FVector3f(Corner));
		}
	}
	return Merged;
}

bool FVoxelRegionBuilder::Build(const FVoxelRegionRequest& Request, FVoxelRegion& Out, FString& OutError)
{
	using namespace VoxelRegionBuilderPrivate;
	check(IsInGameThread());
	Out = FVoxelRegion();
	OutError.Reset();
	if (!Request.Configuration)
	{
		OutError = TEXT("Configuration: none given");
		return false;
	}
	const UVoxelWorldConfiguration& Config = *Request.Configuration;
	OutError = Unsupported(Config);
	if (OutError.IsEmpty() && Request.Columns.Area() <= 0)
	{
		OutError = TEXT("Columns: an empty rectangle");
	}
	if (!OutError.IsEmpty())
	{
		return false;
	}

	FContext Context{ Config, FVoxelWorldModeFactory::Create(Config), FVoxelWaterLevels::FromConfig(Config), Config.GetNoiseParams() };
	if (Context.Mode->GetRelief3D())
	{
		OutError = TEXT("Relief3D: the 3D relief is not supported");
		return false;
	}
	if (Request.Atlas)
	{
		Context.Materials = Request.Atlas->MakeMaterialTable();
	}
	const UVoxelScatterConfiguration* Scatter = Request.bPlants && Config.bEnableScatter ? Config.ScatterConfiguration.Get() : nullptr;
	if (Scatter)
	{
		// Each type has a seed of its own (GenerateSpawnPoints), so leaving one out moves no other
		Context.Definitions = Scatter->ScatterDefinitions.FilterByPredicate(
			[&Request](const FScatterDefinition& Def) { return Def.bEnabled && Def.CullDistance >= Request.MinPlantCullDistance; });
	}

	// The layers: every column's surface range and 1.5 chunks to spare on both sides, the streaming's own window (the surface
	// slab in LOD_AND_FAR_FIELD.md): half a chunk of slack, then a layer the ground must not reach. The seams on +X and +Y
	// read a column more.
	const double ChunkWorldSize = Config.GetChunkWorldSize();
	FIntRect Generated = Request.Columns;
	Generated.Max += FIntPoint(1, 1);
	float Low = UE_BIG_NUMBER, High = -UE_BIG_NUMBER;
	for (int32 Y = Generated.Min.Y; Y < Generated.Max.Y; ++Y)
	{
		for (int32 X = Generated.Min.X; X < Generated.Max.X; ++X)
		{
			const FVector2D Min(Context.CornerOf(FIntVector(X, Y, 0)));
			const FFloatInterval Range = Context.Mode->GetSurfaceRange(Min, Min + FVector2D(ChunkWorldSize), Context.Noise);
			Low = FMath::Min(Low, Range.Min);
			High = FMath::Max(High, Range.Max);
		}
	}
	const int32 Bottom = FMath::FloorToInt32((Low - Config.WorldOrigin.Z) / ChunkWorldSize - 0.5) - 1;
	const int32 Top = FMath::FloorToInt32((High - Config.WorldOrigin.Z) / ChunkWorldSize + 0.5) + 1;

	struct FChunkJob
	{
		FIntVector Coord;
		FVoxels Voxels;
		FChunkMeshData Mesh, Seams;
		TArray<FScatterSpawnPoint> Plants;
	};
	TArray<FChunkJob> Jobs;
	for (int32 Z = Bottom; Z <= Top; ++Z)
	{
		for (int32 Y = Generated.Min.Y; Y < Generated.Max.Y; ++Y)
		{
			for (int32 X = Generated.Min.X; X < Generated.Max.X; ++X)
			{
				Jobs.AddDefaulted_GetRef().Coord = FIntVector(X, Y, Z);
			}
		}
	}

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	std::atomic<int32> Failed{ INDEX_NONE };
	std::atomic<int32> Outside{ INDEX_NONE };
	ParallelFor(Jobs.Num(), [&](int32 i)
	{
		TSharedRef<TArray<FVoxelData>> Voxels = MakeShared<TArray<FVoxelData>>();
		if (!Generator.GenerateChunkCPU(MakeGenerationRequest(Context, Jobs[i].Coord), *Voxels))
		{
			Failed = i;
			return;
		}
		// The lowest layer is rock through and through and the highest is air: the ground lies between them
		const int32 Z = Jobs[i].Coord.Z;
		if (Z == Bottom || Z == Top)
		{
			for (const FVoxelData& Voxel : *Voxels)
			{
				if (Voxel.IsSolid() != (Z == Bottom))
				{
					Outside = i;
					break;
				}
			}
		}
		Jobs[i].Voxels = Voxels;
	}, EParallelForFlags::Unbalanced);
	Generator.Shutdown();
	if (Failed != INDEX_NONE || Outside != INDEX_NONE)
	{
		OutError = Failed != INDEX_NONE
			? FString::Printf(TEXT("chunk %s was not generated"), *Jobs[Failed].Coord.ToString())
			: FString::Printf(TEXT("chunk %s: the ground leaves the layers %d to %d chosen from the height samples"), *Jobs[Outside].Coord.ToString(), Bottom, Top);
		return false;
	}

	TMap<FIntVector, FVoxels> VoxelsByChunk;
	for (const FChunkJob& Job : Jobs)
	{
		VoxelsByChunk.Add(Job.Coord, Job.Voxels);
	}

	// The chunk manager's mesher settings (UVoxelChunkManager::Initialize)
	FVoxelMeshingConfig MeshConfig;
	MeshConfig.IsoLevel = 0.5f;
	MeshConfig.bCalculateAO = Config.bCalculateAO;
	MeshConfig.UVScale = Config.UVScale;
	MeshConfig.bUseTransvoxel = false;
	FVoxelCPUDualContourMesher Mesher;
	Mesher.Initialize();
	Mesher.SetConfig(MeshConfig);
	const float Spacing = Scatter && Scatter->SurfacePointSpacing > 0.0f ? Scatter->SurfacePointSpacing : 100.0f;
	ParallelFor(Jobs.Num(), [&](int32 i)
	{
		FChunkJob& Job = Jobs[i];
		if (!Request.Columns.Contains(FIntPoint(Job.Coord.X, Job.Coord.Y)))
		{
			return;
		}
		FVoxelMeshingRequest MeshRequest;
		MeshRequest.ChunkCoord = Job.Coord;
		MeshRequest.LODLevel = 0;
		MeshRequest.ChunkSize = Config.ChunkSize;
		MeshRequest.VoxelSize = Config.VoxelSize;
		MeshRequest.WorldOrigin = Config.WorldOrigin;
		MeshRequest.VoxelData = *Job.Voxels;
		MeshRequest.MeshCellDomain = EVoxelMeshCellDomain::Interior;
		if (!Mesher.GenerateMeshCPU(MeshRequest, Job.Mesh))
		{
			Failed = i;
			return;
		}
		BuildSeams(Context, Mesher, VoxelsByChunk, Job.Coord, Job.Seams);
		if (Context.Definitions.Num() > 0)
		{
			BuildPlants(Context, Job.Coord, *Job.Voxels, Spacing, Job.Plants);
		}
	}, EParallelForFlags::Unbalanced);
	Mesher.Shutdown();
	if (Failed != INDEX_NONE)
	{
		OutError = FString::Printf(TEXT("chunk %s was not meshed"), *Jobs[Failed].Coord.ToString());
		return false;
	}

	Out.FirstColumn = FIntVector(Request.Columns.Min.X, Request.Columns.Min.Y, 0);
	Out.Origin = Context.CornerOf(Out.FirstColumn);
	Out.ChunkWorldSize = static_cast<float>(ChunkWorldSize);
	double Lowest = UE_BIG_NUMBER, Highest = -UE_BIG_NUMBER;
	for (FChunkJob& Job : Jobs)
	{
		if (!Request.Columns.Contains(FIntPoint(Job.Coord.X, Job.Coord.Y)))
		{
			continue;
		}
		const double CornerZ = Context.CornerOf(Job.Coord).Z;
		for (const FChunkMeshData* Mesh : { &Job.Mesh, &Job.Seams })
		{
			for (const FVector3f& P : Mesh->Positions)
			{
				Lowest = FMath::Min(Lowest, CornerZ + P.Z);
				Highest = FMath::Max(Highest, CornerZ + P.Z);
			}
		}
		if (Job.Seams.IsValid())
		{
			Out.Seams.Add(Job.Coord, MoveTemp(Job.Seams));
		}
		if (Job.Plants.Num() > 0)
		{
			Out.Plants.Add(Job.Coord, MoveTemp(Job.Plants));
		}
		Out.Chunks.Add(Job.Coord, MoveTemp(Job.Mesh));
	}
	Out.Ground = FFloatInterval(static_cast<float>(Lowest), static_cast<float>(Highest));
	return true;
}
