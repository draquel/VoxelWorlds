// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelTreeInjector.h"
#include "VoxelCoreTypes.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelBlockSurface.h"
#include "VoxelRelief3D.h"
#include "VoxelSeaSurface.h"
#include "VoxelWaterLevels.h"
#include "VoxelTerrainConditioning.h"

int32 FVoxelTreeInjector::GetSourceChunkRadius(const TArray<FVoxelTreeTemplate>& Templates, int32 ChunkSize)
{
	int32 MaxExtent = 0;
	for (const FVoxelTreeTemplate& Tmpl : Templates)
	{
		MaxExtent = FMath::Max(MaxExtent, Tmpl.GetMaxHorizontalExtent());
	}
	return FMath::Max(1, FMath::CeilToInt(static_cast<float>(MaxExtent) / FMath::Max(ChunkSize, 1)));
}

void FVoxelTreeInjector::InjectTrees(
	const FIntVector& ChunkCoord,
	int32 ChunkSize, float VoxelSize,
	const FVector& WorldOrigin, int32 WorldSeed,
	const TArray<FVoxelTreeTemplate>& Templates,
	const FVoxelNoiseParams& NoiseParams,
	const IVoxelWorldMode& WorldMode,
	float TreeDensity,
	const UVoxelBiomeConfiguration* BiomeConfig,
	bool bEnableWaterLevel, float WaterLevel,
	TArray<FVoxelData>& InOutVoxelData,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels* WaterOver,
	const FVoxelTreeClearings* Clearings)
{
	if (Templates.Num() == 0 || TreeDensity <= 0.0f)
	{
		return;
	}

	// Neighbor search radius in chunks (how far a tree from a neighbor could reach into this chunk)
	const int32 SearchRadiusChunks = GetSourceChunkRadius(Templates, ChunkSize);

	// Iterate over this chunk and XY neighbor chunks
	// Tree placement is 2D (terrain height determines Z), so no DZ loop needed
	const FIntVector ChunkMin = ChunkCoord * ChunkSize;
	const FIntVector ChunkMax = ChunkMin + FIntVector(ChunkSize, ChunkSize, ChunkSize);

	for (int32 DX = -SearchRadiusChunks; DX <= SearchRadiusChunks; ++DX)
	{
		for (int32 DY = -SearchRadiusChunks; DY <= SearchRadiusChunks; ++DY)
		{
			// Source chunk uses target's Z (irrelevant since seed is 2D)
			const FIntVector SourceChunk(ChunkCoord.X + DX, ChunkCoord.Y + DY, ChunkCoord.Z);

			TArray<FIntVector> TreePositions;
			TArray<int32> TemplateIDs;
			TArray<uint32> TreeSeeds;

			ComputeTreePositionsForChunk(
				SourceChunk,
				ChunkSize, VoxelSize,
				WorldOrigin, WorldSeed,
				NoiseParams, WorldMode,
				TreeDensity, Templates,
				BiomeConfig, bEnableWaterLevel, WaterLevel,
				TreePositions, TemplateIDs, TreeSeeds, Conditioning, WaterOver, Clearings);

			// Stamp each tree that could overlap this chunk
			for (int32 i = 0; i < TreePositions.Num(); ++i)
			{
				const int32 TmplIdx = TemplateIDs[i];
				if (TmplIdx < 0 || TmplIdx >= Templates.Num())
				{
					continue;
				}

				const FVoxelTreeTemplate& Tmpl = Templates[TmplIdx];
				const FIntVector& BasePos = TreePositions[i];

				// Quick bounding box check: does tree potentially overlap this chunk?
				const int32 Extent = Tmpl.GetMaxHorizontalExtent();
				const int32 Height = Tmpl.GetMaxHeight();

				if (BasePos.X + Extent < ChunkMin.X || BasePos.X - Extent >= ChunkMax.X)
				{
					continue;
				}
				if (BasePos.Y + Extent < ChunkMin.Y || BasePos.Y - Extent >= ChunkMax.Y)
				{
					continue;
				}
				if (BasePos.Z >= ChunkMax.Z || BasePos.Z + Height < ChunkMin.Z)
				{
					continue;
				}

				// Underground check: skip trees whose base is under an overhang or cave roof.
				// Scan upward from the air voxel above the base looking for any solid. The scan sees this chunk alone, so a
				// tree it skips here is still stamped in the other chunks it reaches. On a world with the 3D relief it is not
				// run: ComputeTreePositionsForChunk roots a tree at the highest ground of its column and decides there
				// whether the ground takes it, the same for every chunk (D435).
				if (!WorldMode.GetRelief3D())
				{
					const FIntVector LocalBase = FIntVector(BasePos.X, BasePos.Y, BasePos.Z + 1) - ChunkMin;
					if (LocalBase.X >= 0 && LocalBase.X < ChunkSize &&
						LocalBase.Y >= 0 && LocalBase.Y < ChunkSize &&
						LocalBase.Z >= 0 && LocalBase.Z < ChunkSize)
					{
						bool bIsUnderground = false;
						const int32 BaseIdx = LocalBase.X + LocalBase.Y * ChunkSize + LocalBase.Z * ChunkSize * ChunkSize;

						// Fast path: check generation-time underground flag
						if (InOutVoxelData[BaseIdx].HasUndergroundFlag())
						{
							bIsUnderground = true;
						}
						else
						{
							// Column scan: look for solid above within this chunk
							for (int32 ScanZ = LocalBase.Z + 1; ScanZ < ChunkSize; ++ScanZ)
							{
								const int32 ScanIdx = LocalBase.X + LocalBase.Y * ChunkSize + ScanZ * ChunkSize * ChunkSize;
								if (InOutVoxelData[ScanIdx].IsSolid())
								{
									bIsUnderground = true;
									break;
								}
							}
						}

						if (bIsUnderground)
						{
							continue;
						}
					}
				}

				StampTree(BasePos, Tmpl, TreeSeeds[i], ChunkCoord, ChunkSize, InOutVoxelData);
			}
		}
	}
}

int32 FVoxelTreeInjector::DrawTreeCount(uint32& InOutSeed, float TreeDensity)
{
	// Integer part guaranteed, fractional part is probability
	const int32 GuaranteedTrees = FMath::FloorToInt(TreeDensity);
	const float FractionalChance = TreeDensity - GuaranteedTrees;
	int32 NumTrees = GuaranteedTrees;
	if (FractionalChance > 0.0f && RandomFromSeed(InOutSeed) < FractionalChance)
	{
		++NumTrees;
	}
	return NumTrees;
}

int32 FVoxelTreeInjector::CountDrawnPositions(const FIntVector& SourceChunkCoord, int32 WorldSeed, float TreeDensity)
{
	uint32 ChunkSeed = ComputeTreeChunkSeed(SourceChunkCoord, WorldSeed);
	return TreeDensity > 0.0f ? DrawTreeCount(ChunkSeed, TreeDensity) : 0;
}

void FVoxelTreeInjector::ComputeTreePositionsForChunk(
	const FIntVector& SourceChunkCoord,
	int32 ChunkSize, float VoxelSize,
	const FVector& WorldOrigin, int32 WorldSeed,
	const FVoxelNoiseParams& NoiseParams,
	const IVoxelWorldMode& WorldMode,
	float TreeDensity,
	const TArray<FVoxelTreeTemplate>& Templates,
	const UVoxelBiomeConfiguration* BiomeConfig,
	bool bEnableWaterLevel, float WaterLevel,
	TArray<FIntVector>& OutGlobalVoxelPositions,
	TArray<int32>& OutTemplateIDs,
	TArray<uint32>& OutSeeds,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels* WaterOver,
	const FVoxelTreeClearings* Clearings)
{
	if (Templates.Num() == 0 || TreeDensity <= 0.0f)
	{
		return;
	}
	// A world with no conditioning here plants exactly the trees it planted before conditioning was read (G206).
	const bool bConditioned = Conditioning && !Conditioning->IsEmpty();
	const bool bLines = bConditioned && Conditioning->Lines.Num() > 0;

	uint32 ChunkSeed = ComputeTreeChunkSeed(SourceChunkCoord, WorldSeed);
	const int32 NumTrees = DrawTreeCount(ChunkSeed, TreeDensity);
	if (NumTrees <= 0)
	{
		return;
	}

	// Chunk origin in global voxel coordinates
	const FIntVector ChunkVoxelOrigin = SourceChunkCoord * ChunkSize;

	// Hoisted biome snapshot for the per-tree surface queries below (plain data; same lifetime
	// contract as the generator's own use of the config — it outlives generation).
	const FVoxelBiomeSnapshot BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(BiomeConfig);
	// A ravine's wall reads its layers at the depth under the ground it was cut from, as generation does (D240): the
	// network where the world has ravines, null elsewhere (no depth of its own is passed)
	const TSharedPtr<const FVoxelValleyNetwork> Ravines = FVoxelSurfaceQuery::GetRavineNetwork(WorldMode);
	// A world with the 3D relief (D435): the trees root at the made top, whose amplitude reads the sea and the bodies near
	// the column. The levels gathered for the trees, or without them the sea the caller's scalar gives.
	const bool bRelief = WorldMode.GetRelief3D() != nullptr;
	const FVoxelWaterLevels SeaAlone = bRelief && !WaterOver && bEnableWaterLevel ? FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(WaterLevel)) : FVoxelWaterLevels();
	const FVoxelWaterLevels& ReliefWater = WaterOver ? *WaterOver : SeaAlone;

	for (int32 TreeIdx = 0; TreeIdx < NumTrees; ++TreeIdx)
	{
		// Random X,Y within source chunk (in local voxel coords)
		const int32 LocalX = RandomIntFromSeed(ChunkSeed, 0, ChunkSize - 1);
		const int32 LocalY = RandomIntFromSeed(ChunkSeed, 0, ChunkSize - 1);

		// Random template selection
		const int32 TemplateIdx = RandomIntFromSeed(ChunkSeed, 0, Templates.Num() - 1);

		// Per-tree seed (for height/radius variation in StampTree)
		const uint32 TreeSeed = ChunkSeed ^ (TreeIdx * 2654435761u);

		const float WorldX = WorldOrigin.X + (ChunkVoxelOrigin.X + LocalX) * VoxelSize;
		const float WorldY = WorldOrigin.Y + (ChunkVoxelOrigin.Y + LocalY) * VoxelSize;

		// Sample terrain height at this XY position using world mode. The tree roots at the generated height, or on a world
		// with the 3D relief at the made top (below, once the position is not refused).
		float TerrainHeight = static_cast<float>(WorldMode.GetSurfaceOnUpLine(FVector(WorldX, WorldY, 0.0), NoiseParams).Position.Z);

		// Advance seed state to maintain determinism (must happen before any continue)
		RandomFromSeed(ChunkSeed);

		// The conditioning: no tree inside a line's clear width, and where a line or a zone moves the ground (a road, a
		// POI's pad and its ring) the tree stands on the ground generation makes there, the lines' blend and then the
		// zones' (G206: with the natural height a tree on a pad cut into a slope began in the air over it, and one on a
		// raised pad under its ground). Nor inside a zone's clear radius: a POI that keeps its pad bare (G222).
		if (bConditioned)
		{
			if ((bLines && Conditioning->IsClearedAt(WorldX, WorldY)) || Conditioning->IsZoneClearedAt(WorldX, WorldY))
			{
				continue;
			}
			TerrainHeight = Conditioning->ApplyToHeight(WorldX, WorldY, TerrainHeight);
		}

		// Nor inside a cave entrance's clearing, on a world with conditioning or without (D435)
		if (Clearings && Clearings->IsClearedAt(WorldX, WorldY))
		{
			continue;
		}

		// The 3D relief: the ground is the made top, the highest block of the column (a roof over a hollow included), so no
		// ground lies over a tree. Its water, elevation, material and biome are read at that top. A top of one block with air
		// under it holds no tree: the trunk replaces the block it roots in and would stand on nothing. Both are the
		// generator's own answers, from no chunk's voxels, so every chunk the tree reaches decides the same.
		float ColumnHeight = TerrainHeight;
		FVoxelReliefTop Top;
		int32 TopLayer = 0;
		if (bRelief)
		{
			// The column asked at its middle, so its corner is found whatever the rounding far from the origin
			const FVector Middle(WorldOrigin.X + (ChunkVoxelOrigin.X + LocalX + 0.5) * VoxelSize, WorldOrigin.Y + (ChunkVoxelOrigin.Y + LocalY + 0.5) * VoxelSize, 0.0);
			Top = FVoxelSurfaceQuery::GetReliefBlockTop(WorldMode, Middle.X, Middle.Y, VoxelSize, NoiseParams, Conditioning, ReliefWater,
				WorldOrigin.X, WorldOrigin.Y, WorldOrigin.Z);
			TerrainHeight = Top.Z;
			ColumnHeight = Top.Height;
			TopLayer = FMath::RoundToInt32((Top.Z - WorldOrigin.Z) / VoxelSize) - 1;
			if (Top.Amplitude > 0.0f)
			{
				const FVector Under(FVoxelBlockSurface::ColumnCorner(Middle.X, WorldOrigin.X, VoxelSize), FVoxelBlockSurface::ColumnCorner(Middle.Y, WorldOrigin.Y, VoxelSize),
					WorldOrigin.Z + (TopLayer - 1.0) * VoxelSize);
				if (!FVoxelSurfaceQuery::GenerateVoxelAt(WorldMode, Under, VoxelSize, NoiseParams, Conditioning, nullptr, ReliefWater, false).IsSolid())
				{
					continue;
				}
			}
		}

		// ==================== Placement Filtering ====================
		const FVoxelTreeTemplate& Tmpl = Templates[TemplateIdx];

		// The water over the tree's own column where a lake or a river reach is gathered (the hydrology plan's section
		// 5.4): a pond's level holds over its footprint and nowhere else. With the sea alone it is the chunk's scalar.
		bool bTreeWater = bEnableWaterLevel;
		float TreeWaterLevel = WaterLevel;
		if (WaterOver && !WaterOver->IsSeaAlone())
		{
			FVoxelWaterSample Over;
			bTreeWater = WaterOver->Sample(FVector(WorldX, WorldY, TerrainHeight), Over);
			TreeWaterLevel = static_cast<float>(Over.SurfaceLevel);
		}

		// Water level check: skip trees below water
		if (bTreeWater && TerrainHeight < TreeWaterLevel)
		{
			continue;
		}

		// Compute slope at tree position (shared surface-query utility); with the relief, the made top's own
		const float SlopeAngle = bRelief
			? FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)))
			: FVoxelSurfaceQuery::ComputeSlopeDegrees(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams);

		// Query surface material and biome (shared surface-query utility)
		uint8 SurfaceMaterial = 0;
		uint8 BiomeID = 0;
		FVoxelSurfaceQuery::QuerySurfaceConditions(WorldX, WorldY, TerrainHeight, VoxelSize,
			BiomeSnapshot, WorldSeed, bTreeWater, TreeWaterLevel,
			SurfaceMaterial, BiomeID, nullptr, 0.0f,
			Ravines.IsValid() ? FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Ravines, WorldX, WorldY, ColumnHeight, VoxelSize) : 0.0f);

		// Check per-template placement rules
		if (!Tmpl.CanSpawnAt(TerrainHeight, SlopeAngle, SurfaceMaterial, BiomeID))
		{
			continue;
		}

		// Convert world height to global voxel Z; with the relief, the made top's own layer
		const float LocalZ = (TerrainHeight - WorldOrigin.Z) / VoxelSize;
		const int32 GlobalZ = bRelief ? TopLayer : FMath::FloorToInt(LocalZ);

		// Verify the tree base is on solid ground (Z is the last solid voxel, tree starts on top)
		const FIntVector GlobalVoxelPos(ChunkVoxelOrigin.X + LocalX, ChunkVoxelOrigin.Y + LocalY, GlobalZ);

		OutGlobalVoxelPositions.Add(GlobalVoxelPos);
		OutTemplateIDs.Add(TemplateIdx);
		OutSeeds.Add(TreeSeed);
	}
}

void FVoxelTreeInjector::StampTree(
	const FIntVector& BaseGlobalVoxel,
	const FVoxelTreeTemplate& Template,
	uint32 TreeSeed,
	const FIntVector& ChunkCoord,
	int32 ChunkSize,
	TArray<FVoxelData>& InOutVoxelData)
{
	const FIntVector ChunkMin = ChunkCoord * ChunkSize;

	// Write a voxel if it's within this chunk's bounds. Leaves (bTrunk false) only replace air, or another tree's blocks
	// (leaves from neighbouring trees), never natural terrain; the trunk is written over anything.
	ForEachTreeVoxel(BaseGlobalVoxel, Template, TreeSeed, [&](int32 GX, int32 GY, int32 GZ, uint8 MaterialID, bool bTrunk)
	{
		const int32 LX = GX - ChunkMin.X;
		const int32 LY = GY - ChunkMin.Y;
		const int32 LZ = GZ - ChunkMin.Z;

		if (LX < 0 || LX >= ChunkSize || LY < 0 || LY >= ChunkSize || LZ < 0 || LZ >= ChunkSize)
		{
			return;
		}

		const int32 Index = LX + LY * ChunkSize + LZ * ChunkSize * ChunkSize;
		FVoxelData& Voxel = InOutVoxelData[Index];

		if (!bTrunk && Voxel.IsSolid())
		{
			// Allow overwriting other tree materials (leaves from neighboring trees)
			// but don't overwrite natural terrain
			const bool bIsTreeMaterial = (Voxel.MaterialID == Template.TrunkMaterialID || Voxel.MaterialID == Template.LeafMaterialID);
			if (!bIsTreeMaterial)
			{
				return; // Don't overwrite existing terrain
			}
		}

		Voxel.Density = 255; // Fully solid
		Voxel.MaterialID = MaterialID;
	});
}

void FVoxelTreeInjector::ForEachTreeVoxel(const FIntVector& BaseGlobalVoxel, const FVoxelTreeTemplate& Template, uint32 TreeSeed,
	TFunctionRef<void(int32 GX, int32 GY, int32 GZ, uint8 MaterialID, bool bTrunk)> Visit)
{
	// Compute actual tree dimensions from template + variance
	uint32 VarianceSeed = TreeSeed;
	const int32 ActualTrunkHeight = Template.TrunkHeight +
		RandomIntFromSeed(VarianceSeed, -Template.TrunkHeightVariance, Template.TrunkHeightVariance);
	const int32 ActualCanopyRadius = Template.CanopyRadius +
		RandomIntFromSeed(VarianceSeed, -Template.CanopyRadiusVariance, Template.CanopyRadiusVariance);

	const int32 TrunkH = FMath::Max(1, ActualTrunkHeight);
	const int32 CanopyR = FMath::Max(1, ActualCanopyRadius);

	// ==================== Canopy (stamped first so trunk can punch through) ====================
	const FIntVector CanopyCenter(
		BaseGlobalVoxel.X,
		BaseGlobalVoxel.Y,
		BaseGlobalVoxel.Z + TrunkH + Template.CanopyVerticalOffset
	);

	const float CanopyRSq = static_cast<float>(CanopyR * CanopyR);

	for (int32 DX = -CanopyR; DX <= CanopyR; ++DX)
	{
		for (int32 DY = -CanopyR; DY <= CanopyR; ++DY)
		{
			for (int32 DZ = -CanopyR; DZ <= CanopyR; ++DZ)
			{
				bool bInside = false;

				switch (Template.CanopyShape)
				{
				case ETreeCanopyShape::Sphere:
				{
					const float DistSq = static_cast<float>(DX * DX + DY * DY + DZ * DZ);
					bInside = DistSq <= CanopyRSq;
					break;
				}
				case ETreeCanopyShape::Cone:
				{
					// Cone: wider at bottom (DZ = -CanopyR), narrows at top (DZ = +CanopyR)
					const float T = static_cast<float>(DZ + CanopyR) / static_cast<float>(2 * CanopyR);
					const float RadiusAtZ = CanopyR * (1.0f - T * 0.8f); // 80% taper
					const float DistXY = FMath::Sqrt(static_cast<float>(DX * DX + DY * DY));
					bInside = DistXY <= RadiusAtZ;
					break;
				}
				case ETreeCanopyShape::FlatDisc:
				{
					const float DistXY = FMath::Sqrt(static_cast<float>(DX * DX + DY * DY));
					bInside = DistXY <= CanopyR && FMath::Abs(DZ) <= 1;
					break;
				}
				case ETreeCanopyShape::RoundedCube:
				{
					// Manhattan distance check with slight rounding
					const int32 Manhattan = FMath::Abs(DX) + FMath::Abs(DY) + FMath::Abs(DZ);
					bInside = FMath::Abs(DX) <= CanopyR && FMath::Abs(DY) <= CanopyR &&
						FMath::Abs(DZ) <= CanopyR && Manhattan <= CanopyR + (CanopyR / 2);
					break;
				}
				}

				if (bInside)
				{
					Visit(CanopyCenter.X + DX, CanopyCenter.Y + DY, CanopyCenter.Z + DZ, Template.LeafMaterialID, /*bTrunk=*/false);
				}
			}
		}
	}

	// ==================== Trunk (stamped second to punch through canopy) ====================
	// Trunk extends from ground up to the canopy center so it pokes into the leaf ball
	const int32 TotalTrunkH = TrunkH + Template.CanopyVerticalOffset + 1;
	for (int32 Z = 0; Z < TotalTrunkH; ++Z)
	{
		const int32 GZ = BaseGlobalVoxel.Z + Z;

		if (Template.TrunkRadius == 0)
		{
			// 1x1 trunk
			Visit(BaseGlobalVoxel.X, BaseGlobalVoxel.Y, GZ, Template.TrunkMaterialID, /*bTrunk=*/true);
		}
		else
		{
			// Cross pattern (3x3 minus corners for radius 1)
			for (int32 DX = -Template.TrunkRadius; DX <= Template.TrunkRadius; ++DX)
			{
				for (int32 DY = -Template.TrunkRadius; DY <= Template.TrunkRadius; ++DY)
				{
					// Skip corners for cross pattern
					if (FMath::Abs(DX) + FMath::Abs(DY) > Template.TrunkRadius)
					{
						continue;
					}
					Visit(BaseGlobalVoxel.X + DX, BaseGlobalVoxel.Y + DY, GZ, Template.TrunkMaterialID, /*bTrunk=*/true);
				}
			}
		}
	}
}

void FVoxelTreeInjector::CollectTreeVoxels(const FIntVector& BaseGlobalVoxel, const FVoxelTreeTemplate& Template, uint32 TreeSeed,
	TArray<FVoxelTreeVoxel>& OutVoxels)
{
	ForEachTreeVoxel(BaseGlobalVoxel, Template, TreeSeed, [&OutVoxels](int32 GX, int32 GY, int32 GZ, uint8 MaterialID, bool bTrunk)
	{
		FVoxelTreeVoxel& Voxel = OutVoxels.AddDefaulted_GetRef();
		Voxel.GlobalVoxel = FIntVector(GX, GY, GZ);
		Voxel.MaterialID = MaterialID;
		Voxel.bTrunk = bTrunk;
	});
}

void FVoxelTreeInjector::FindTreesWithTrunkAt(
	const FIntVector& GlobalVoxel,
	int32 ChunkSize, float VoxelSize,
	const FVector& WorldOrigin, int32 WorldSeed,
	const TArray<FVoxelTreeTemplate>& Templates,
	const FVoxelNoiseParams& NoiseParams,
	const IVoxelWorldMode& WorldMode,
	float TreeDensity,
	const UVoxelBiomeConfiguration* BiomeConfig,
	bool bEnableWaterLevel, float WaterLevel,
	TArray<FVoxelTreeInstance>& OutTrees,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels* WaterOver,
	const FVoxelTreeClearings* Clearings)
{
	if (Templates.Num() == 0 || TreeDensity <= 0.0f || ChunkSize <= 0)
	{
		return;
	}

	// A trunk stands within its template's trunk radius of its base, so its tree's base lies in this voxel's chunk or the
	// chunks beside it (a cross trunk reaches TrunkRadius <= 2 voxels).
	int32 MaxTrunkRadius = 0;
	for (const FVoxelTreeTemplate& Tmpl : Templates)
	{
		MaxTrunkRadius = FMath::Max(MaxTrunkRadius, Tmpl.TrunkRadius);
	}
	const int32 SearchRadiusChunks = FMath::Max(1, FMath::CeilToInt(static_cast<float>(MaxTrunkRadius) / ChunkSize));
	const FIntVector Chunk(
		FMath::FloorToInt(static_cast<float>(GlobalVoxel.X) / ChunkSize),
		FMath::FloorToInt(static_cast<float>(GlobalVoxel.Y) / ChunkSize),
		FMath::FloorToInt(static_cast<float>(GlobalVoxel.Z) / ChunkSize));

	TArray<FVoxelTreeVoxel> Voxels;
	for (int32 DX = -SearchRadiusChunks; DX <= SearchRadiusChunks; ++DX)
	{
		for (int32 DY = -SearchRadiusChunks; DY <= SearchRadiusChunks; ++DY)
		{
			TArray<FIntVector> TreePositions;
			TArray<int32> TemplateIDs;
			TArray<uint32> TreeSeeds;
			ComputeTreePositionsForChunk(FIntVector(Chunk.X + DX, Chunk.Y + DY, Chunk.Z), ChunkSize, VoxelSize, WorldOrigin, WorldSeed,
				NoiseParams, WorldMode, TreeDensity, Templates, BiomeConfig, bEnableWaterLevel, WaterLevel,
				TreePositions, TemplateIDs, TreeSeeds, Conditioning, WaterOver, Clearings);

			for (int32 i = 0; i < TreePositions.Num(); ++i)
			{
				if (!Templates.IsValidIndex(TemplateIDs[i]))
				{
					continue;
				}
				const FVoxelTreeTemplate& Tmpl = Templates[TemplateIDs[i]];
				const FIntVector& Base = TreePositions[i];
				if (FMath::Abs(GlobalVoxel.X - Base.X) + FMath::Abs(GlobalVoxel.Y - Base.Y) > Tmpl.TrunkRadius
					|| GlobalVoxel.Z < Base.Z || GlobalVoxel.Z > Base.Z + Tmpl.GetMaxHeight())
				{
					continue;
				}
				Voxels.Reset();
				CollectTreeVoxels(Base, Tmpl, TreeSeeds[i], Voxels);
				if (Voxels.ContainsByPredicate([&GlobalVoxel](const FVoxelTreeVoxel& V) { return V.bTrunk && V.GlobalVoxel == GlobalVoxel; }))
				{
					FVoxelTreeInstance& Tree = OutTrees.AddDefaulted_GetRef();
					Tree.BaseVoxel = Base;
					Tree.TemplateIndex = TemplateIDs[i];
					Tree.Seed = TreeSeeds[i];
				}
			}
		}
	}
}

uint32 FVoxelTreeInjector::ComputeTreeChunkSeed(const FIntVector& ChunkCoord, int32 WorldSeed)
{
	// FNV-1a hash using only X,Y — tree placement is 2D (determined by terrain height)
	// Including Z would create different tree sets per Z-level chunk, causing phantom trees
	uint32 Seed = static_cast<uint32>(WorldSeed) ^ 0xDEADBEEFu;
	Seed ^= static_cast<uint32>(ChunkCoord.X);
	Seed *= 16777619u;
	Seed ^= static_cast<uint32>(ChunkCoord.Y);
	Seed *= 16777619u;
	return Seed;
}

float FVoxelTreeInjector::RandomFromSeed(uint32& Seed)
{
	Seed = Seed * 1664525u + 1013904223u;
	return static_cast<float>(Seed & 0x7FFFFFFF) / static_cast<float>(0x80000000u);
}

int32 FVoxelTreeInjector::RandomIntFromSeed(uint32& Seed, int32 Min, int32 Max)
{
	if (Min >= Max)
	{
		return Min;
	}
	const float T = RandomFromSeed(Seed);
	return Min + FMath::FloorToInt(T * (Max - Min + 1));
}
