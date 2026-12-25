// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelShowcaseSurvey.h"

#include "Async/ParallelFor.h"
#include "Engine/Engine.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelRegionBuilder.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

namespace VoxelShowcaseSurveyPrivate
{
	constexpr double SampleSpacing = 400.0;
	constexpr double MinOverSea = 300.0;
	constexpr double MinRange = 3000.0;
	constexpr double MaxRange = 12000.0;
	constexpr double FocusSpare = 100.0;
	constexpr float SteepDegrees = 30.0f;
	constexpr float MaxSteepShare = 0.2f;

	struct FSample
	{
		float Height;
		uint8 Biome;
		uint8 Material;
		bool bSteep;
	};

	/** The values holding at least MinShare of Total samples, the widest first, with their shares. */
	TArray<TPair<int32, float>> Shares(const int32 (&Counts)[256], int32 Total, float MinShare)
	{
		TArray<TPair<int32, float>> Out;
		for (int32 i = 0; i < 256; ++i)
		{
			const float Share = static_cast<float>(Counts[i]) / Total;
			if (Share >= MinShare)
			{
				Out.Emplace(i, Share);
			}
		}
		Out.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value; });
		return Out;
	}
}

TArray<FVoxelShowcaseSite> UVoxelShowcaseSurvey::FindTiles(const UVoxelWorldConfiguration* Config, int32 TileChunks, float Radius, int32 MaxResults)
{
	using namespace VoxelShowcaseSurveyPrivate;
	TArray<FVoxelShowcaseSite> Out;
	if (!Config || TileChunks < 1 || Radius <= 0.0f)
	{
		return Out;
	}
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
	if (!Mode->IsHeightmapBased())
	{
		return Out;
	}
	const FVoxelNoiseParams Noise = Config->GetNoiseParams();
	const FVoxelBiomeSnapshot Biomes = FVoxelBiomeSnapshot::FromConfig(Config->bEnableBiomes ? Config->BiomeConfiguration : nullptr);
	const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(*Config);
	const double ChunkSize = Config->GetChunkWorldSize();
	const int32 PerChunk = FMath::Max(1, FMath::RoundToInt32(ChunkSize / SampleSpacing));
	const double Step = ChunkSize / PerChunk;
	const int32 Reach = FMath::CeilToInt32(Radius / ChunkSize); // chunk columns from -Reach to Reach - 1
	const int32 Side = 2 * Reach * PerChunk;
	const double SeaZ = Config->bEnableWaterLevel ? Config->WaterLevel : -UE_BIG_NUMBER;

	TArray<FSample> Samples;
	Samples.SetNumUninitialized(Side * Side);
	ParallelFor(Side, [&](int32 Y)
	{
		for (int32 X = 0; X < Side; ++X)
		{
			const FVector P = Config->WorldOrigin + FVector((X + 0.5) * Step - Reach * ChunkSize, (Y + 0.5) * Step - Reach * ChunkSize, 0.0);
			const FVoxelSurfaceSample S = FVoxelSurfaceQuery::SampleSurfacePoint(*Mode, P, Config->VoxelSize, Noise, Biomes, Water);
			Samples[Y * Side + X] = { static_cast<float>(S.Position.Z), S.BiomeID, S.MaterialID, S.SlopeDegrees > SteepDegrees };
		}
	});

	const int32 Tiles = 2 * Reach - TileChunks + 1;
	TArray<TArray<FVoxelShowcaseSite>> Found;
	Found.SetNum(FMath::Max(Tiles, 0));
	ParallelFor(Found.Num(), [&](int32 TileY)
	{
		for (int32 TileX = 0; TileX < Tiles; ++TileX)
		{
			int32 BiomeCounts[256] = {}, MaterialCounts[256] = {};
			int32 Steep = 0;
			float Low = UE_BIG_NUMBER, High = -UE_BIG_NUMBER;
			const int32 TileSamples = TileChunks * PerChunk;
			for (int32 Y = 0; Y < TileSamples; ++Y)
			{
				const FSample* Row = &Samples[(TileY * PerChunk + Y) * Side + TileX * PerChunk];
				for (int32 X = 0; X < TileSamples; ++X)
				{
					Low = FMath::Min(Low, Row[X].Height);
					High = FMath::Max(High, Row[X].Height);
					++BiomeCounts[Row[X].Biome];
					++MaterialCounts[Row[X].Material];
					Steep += Row[X].bSteep ? 1 : 0;
				}
			}
			const float SteepShare = static_cast<float>(Steep) / (TileSamples * TileSamples);
			if (SteepShare > MaxSteepShare || Low < SeaZ + MinOverSea || High - Low < MinRange || High - Low > MaxRange)
			{
				continue;
			}
			const TArray<TPair<int32, float>> TileBiomes = Shares(BiomeCounts, TileSamples * TileSamples, 0.15f);
			const TArray<TPair<int32, float>> TileMaterials = Shares(MaterialCounts, TileSamples * TileSamples, 0.05f);
			if (TileBiomes.Num() < 2 || TileMaterials.Num() < 3)
			{
				continue;
			}

			FVoxelShowcaseSite Site;
			bool bFocus = false;
			double BestSpare = FocusSpare;
			const int32 First = FMath::Max(0, TileChunks / 2 - 2), Last = FMath::Min(TileChunks - 1, TileChunks / 2 + 1);
			for (int32 CY = First; CY <= Last; ++CY)
			{
				for (int32 CX = First; CX <= Last; ++CX)
				{
					float ChunkLow = UE_BIG_NUMBER, ChunkHigh = -UE_BIG_NUMBER;
					for (int32 Y = 0; Y < PerChunk; ++Y)
					{
						for (int32 X = 0; X < PerChunk; ++X)
						{
							const float H = Samples[((TileY + CY) * PerChunk + Y) * Side + (TileX + CX) * PerChunk + X].Height;
							ChunkLow = FMath::Min(ChunkLow, H);
							ChunkHigh = FMath::Max(ChunkHigh, H);
						}
					}
					const int32 Layer = FMath::FloorToInt32((ChunkLow - Config->WorldOrigin.Z) / ChunkSize);
					const double Floor = Config->WorldOrigin.Z + Layer * ChunkSize;
					const double Spare = FMath::Min(ChunkLow - Floor, Floor + ChunkSize - ChunkHigh);
					if (Spare >= BestSpare)
					{
						BestSpare = Spare;
						bFocus = true;
						Site.FocusChunk = FIntVector(TileX - Reach + CX, TileY - Reach + CY, Layer);
					}
				}
			}
			if (!bFocus)
			{
				continue;
			}
			Site.TileMin = FIntPoint(TileX - Reach, TileY - Reach);
			Site.LowZ = Low;
			Site.HighZ = High;
			for (const auto& Pair : TileBiomes) { Site.Biomes.Add(Pair.Key); }
			for (const auto& Pair : TileMaterials) { Site.Materials.Add(Pair.Key); }
			Site.Score = TileBiomes[1].Value + TileMaterials[2].Value + FMath::Min((High - Low) / 6000.0f, 1.0f) - 2.0f * SteepShare;
			Site.SteepShare = SteepShare;
			Found[TileY].Add(MoveTemp(Site));
		}
	});

	TArray<FVoxelShowcaseSite> All;
	for (TArray<FVoxelShowcaseSite>& Row : Found)
	{
		All.Append(MoveTemp(Row));
	}
	All.StableSort([](const FVoxelShowcaseSite& A, const FVoxelShowcaseSite& B) { return A.Score > B.Score; });
	for (const FVoxelShowcaseSite& Site : All)
	{
		if (Out.Num() >= MaxResults)
		{
			break;
		}
		const bool bOverlaps = Out.ContainsByPredicate([&](const FVoxelShowcaseSite& Taken)
		{
			return FMath::Abs(Taken.TileMin.X - Site.TileMin.X) < TileChunks && FMath::Abs(Taken.TileMin.Y - Site.TileMin.Y) < TileChunks;
		});
		if (!bOverlaps)
		{
			// What the showcase would build there; ground the builder refuses is no place for it
			FVoxelRegionRequest Request;
			Request.Configuration = Config;
			Request.Columns = FIntRect(Site.TileMin, Site.TileMin + FIntPoint(TileChunks));
			FVoxelRegion Region;
			FString Error;
			if (FVoxelRegionBuilder::Build(Request, Region, Error))
			{
				FVoxelShowcaseSite& Added = Out.Add_GetRef(Site);
				for (const auto& Pair : Region.Plants) { Added.Plants += Pair.Value.Num(); }
			}
		}
	}
	return Out;
}

bool UVoxelShowcaseSurvey::CopyAssetProperties(const UObject* Source, UObject* Target)
{
	if (!Source || !Target || Source == Target || Source->GetClass() != Target->GetClass())
	{
		return false;
	}
	UEngine::FCopyPropertiesForUnrelatedObjectsParams Params;
	Params.bDoDelta = false; // the target may hold a value the source has at its default
	UEngine::CopyPropertiesForUnrelatedObjects(const_cast<UObject*>(Source), Target, Params);
	Target->MarkPackageDirty();
	return true;
}
