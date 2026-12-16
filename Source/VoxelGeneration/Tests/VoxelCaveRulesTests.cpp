// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "IVoxelWorldMode.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWaterLevels.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

// ---------------------------------------------------------------------------
// The cave layers' rules (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7).
//
// - Generation.Caves.LayerLimit: the generated layers are the first VOXELGEN_MAX_GPU_CAVE_LAYERS enabled ones (D243). With
//   five enabled layers, the fifth a wide cheese layer that carves where the first four do not, every chunk the CPU
//   generator makes and the single-voxel reader's density at 200 points are, byte for byte, the ones with the fifth
//   disabled; a disabled layer in front is not counted; the configuration over the limit is described, invalid as an
//   asset and in the world's settings warnings, and one at the limit is none of these.
// ---------------------------------------------------------------------------

namespace VoxelCaveRulesTests
{
	using namespace VoxelGenerationTestRequests;

	/**
	 * A plane for the cave layer tests: GPUvsCPUCavesParity's terrain (chunks of 16 voxels of 100, Simplex seed 4325 at
	 * 0.0025, 4 octaves, height scale 4000) with the biomes and the water off and the caves on.
	 * @param Caves The cave configuration
	 * @return The world, rooted (the caller removes it from the root)
	 */
	UVoxelWorldConfiguration* MakeLayerWorld(UVoxelCaveConfiguration* Caves)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->ChunkSize = 16;
		Config->VoxelSize = 100.0f;
		Config->SeaLevel = 0.0f;
		Config->BaseHeight = 0.0f;
		Config->HeightScale = 4000.0f;
		Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Config->NoiseParams.Seed = 4325;
		Config->NoiseParams.Frequency = 0.0025f;
		Config->NoiseParams.Octaves = 4;
		Config->NoiseParams.Lacunarity = 2.0f;
		Config->NoiseParams.Persistence = 0.5f;
		Config->bEnableBiomes = false;
		Config->BiomeConfiguration = nullptr;
		Config->bEnableCaves = true;
		Config->CaveConfiguration = Caves;
		Config->bEnableWaterLevel = false;
		return Config;
	}

	/**
	 * Enables the layers of a configuration by a list of flags.
	 * @param Caves The configuration
	 * @param Enabled One flag a layer, in CaveLayers' order
	 */
	void SetEnabled(UVoxelCaveConfiguration& Caves, std::initializer_list<bool> Enabled)
	{
		int32 Index = 0;
		for (const bool bOn : Enabled)
		{
			if (Caves.CaveLayers.IsValidIndex(Index))
			{
				Caves.CaveLayers[Index].bEnabled = bOn;
			}
			++Index;
		}
	}

	/**
	 * Joins indices for a test's message.
	 * @param Indices The indices
	 * @return "1, 2, 3"
	 */
	template<typename ArrayType>
	FString JoinIndices(const ArrayType& Indices)
	{
		FString Out;
		for (const int32 Index : Indices)
		{
			Out += Out.IsEmpty() ? FString::FromInt(Index) : FString::Printf(TEXT(", %d"), Index);
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesLayerLimitTest, "VoxelWorlds.Generation.Caves.LayerLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesLayerLimitTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;

	UVoxelCaveConfiguration* Caves = MakeCavesFiveLayersCaves();
	UVoxelWorldConfiguration* World = MakeLayerWorld(Caves);
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*World);
	const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(*World);
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	const int32 ChunkSize = World->ChunkSize;
	const float VoxelSize = World->VoxelSize;
	auto Generate = [&Generator, World](const FIntVector& Coord)
	{
		TArray<FVoxelData> Voxels;
		Generator.GenerateChunkCPU(MakeWorldRequest(*World, Coord), Voxels);
		return Voxels;
	};

	// 64 chunks. In each: the five layers, the first four (the fifth disabled) and the fifth alone. The fifth alone opens
	// cave air (the underground flag on air) in rock the first four leave solid somewhere, or the comparison is vacuous.
	int32 ChunksCompared = 0;
	int32 ChunksDiffering = 0;
	int32 VoxelsDiffering = 0;
	int32 ChunksFifthCarves = 0;
	TArray<FVector> FifthOnlyPoints;
	for (int32 Z = -2; Z <= 1; ++Z)
	{
		for (int32 Y = 0; Y < 4; ++Y)
		{
			for (int32 X = 0; X < 4; ++X)
			{
				const FIntVector Coord(X, Y, Z);
				SetEnabled(*Caves, { true, true, true, true, true });
				const TArray<FVoxelData> Five = Generate(Coord);
				SetEnabled(*Caves, { true, true, true, true, false });
				const TArray<FVoxelData> FirstFour = Generate(Coord);
				SetEnabled(*Caves, { false, false, false, false, true });
				const TArray<FVoxelData> FifthAlone = Generate(Coord);
				SetEnabled(*Caves, { true, true, true, true, true });
				if (!TestEqual(TEXT("The three chunks have the same size"), Five.Num(), FirstFour.Num())
					|| !TestEqual(TEXT("The three chunks have the same size"), FifthAlone.Num(), FirstFour.Num()))
				{
					continue;
				}
				++ChunksCompared;
				int32 Differing = 0;
				for (int32 Index = 0; Index < Five.Num(); ++Index)
				{
					Differing += FMemory::Memcmp(&Five[Index], &FirstFour[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
				}
				ChunksDiffering += Differing > 0 ? 1 : 0;
				VoxelsDiffering += Differing;

				const FVector ChunkOrigin = MakeWorldRequest(*World, Coord).GetChunkWorldPosition();
				int32 FifthOnly = 0;
				for (int32 Index = 0; Index < FirstFour.Num(); ++Index)
				{
					if (FifthAlone[Index].IsAir() && FifthAlone[Index].HasUndergroundFlag() && FirstFour[Index].IsSolid())
					{
						++FifthOnly;
						const int32 LX = Index % ChunkSize;
						const int32 LY = (Index / ChunkSize) % ChunkSize;
						const int32 LZ = Index / (ChunkSize * ChunkSize);
						FifthOnlyPoints.Add(ChunkOrigin + FVector(LX, LY, LZ) * VoxelSize);
					}
				}
				ChunksFifthCarves += FifthOnly > 0 ? 1 : 0;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Layer limit: %d chunks compared, %d where the fifth layer alone opens cave air in rock the first four leave solid (%d voxels); with five layers %d chunks and %d voxels differ from the first four"),
		ChunksCompared, ChunksFifthCarves, FifthOnlyPoints.Num(), ChunksDiffering, VoxelsDiffering));
	TestEqual(TEXT("64 chunks compared"), ChunksCompared, 64);
	TestTrue(TEXT("The fifth layer alone carves rock the first four leave solid in some chunk of the 64 (non-vacuous)"), ChunksFifthCarves > 0);
	TestEqual(TEXT("Every chunk with five enabled layers is, byte for byte, the chunk with the fifth disabled"), VoxelsDiffering, 0);

	// The single-voxel reader at 200 of those points, spread over them: with five layers it reads what it reads with the
	// fifth disabled, byte for byte, and with the fifth alone it reads a different density at most of them (non-vacuous).
	TestTrue(TEXT("At least 200 points where the fifth layer alone carves (non-vacuous)"), FifthOnlyPoints.Num() >= 200);
	int32 ReaderCompared = 0;
	int32 ReaderDiffering = 0;
	int32 ReaderFifthDiffers = 0;
	if (FifthOnlyPoints.Num() >= 200)
	{
		const double Stride = static_cast<double>(FifthOnlyPoints.Num()) / 200.0;
		for (int32 Probe = 0; Probe < 200; ++Probe)
		{
			const FVector& Point = FifthOnlyPoints[FMath::Min(FMath::FloorToInt32(Probe * Stride), FifthOnlyPoints.Num() - 1)];
			auto Read = [&Mode, &Point, VoxelSize, World, Caves, &Water]()
			{
				return FVoxelSurfaceQuery::GenerateVoxelAt(*Mode, Point, VoxelSize, World->NoiseParams, nullptr, Caves, Water, false, 0);
			};
			SetEnabled(*Caves, { true, true, true, true, true });
			const FVoxelData Five = Read();
			SetEnabled(*Caves, { true, true, true, true, false });
			const FVoxelData FirstFour = Read();
			SetEnabled(*Caves, { false, false, false, false, true });
			const FVoxelData FifthAlone = Read();
			SetEnabled(*Caves, { true, true, true, true, true });
			++ReaderCompared;
			ReaderDiffering += FMemory::Memcmp(&Five, &FirstFour, sizeof(FVoxelData)) != 0 ? 1 : 0;
			ReaderFifthDiffers += FifthAlone.Density != FirstFour.Density ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("Layer limit, the single-voxel reader: %d points, %d where five layers differ from the first four, %d where the fifth alone reads another density than the first four"),
		ReaderCompared, ReaderDiffering, ReaderFifthDiffers));
	TestEqual(TEXT("The single-voxel reader with five enabled layers reads, byte for byte, what it reads with the fifth disabled"), ReaderDiffering, 0);
	TestTrue(TEXT("The single-voxel reader with the fifth layer alone reads another density at most of the points (non-vacuous)"), ReaderFifthDiffers > 100);
	Generator.Shutdown();

	// The generated layers: the first four enabled, in array order, and the enabled ones after them left out
	{
		TArray<int32, TInlineAllocator<4>> Generated;
		TArray<int32> LeftOut;
		Caves->GetGeneratedLayers(Generated, &LeftOut);
		TestEqual(TEXT("Five enabled layers: the generated layers are 0, 1, 2, 3"), JoinIndices(Generated), FString(TEXT("0, 1, 2, 3")));
		TestEqual(TEXT("Five enabled layers: layer 4 is left out"), JoinIndices(LeftOut), FString(TEXT("4")));
		Generated.Reset();
		Caves->GetGeneratedLayers(Generated);
		TestEqual(TEXT("Without the left-out list the generated layers are the same"), JoinIndices(Generated), FString(TEXT("0, 1, 2, 3")));
	}
	{
		// A disabled layer in front: 0 off, 1 to 5 on
		UVoxelCaveConfiguration* Six = MakeCavesFiveLayersCaves();
		const FCaveLayerConfig Extra = Six->CaveLayers[1];
		Six->CaveLayers.Add(Extra);
		SetEnabled(*Six, { false, true, true, true, true, true });
		TArray<int32, TInlineAllocator<4>> Generated;
		TArray<int32> LeftOut;
		Six->GetGeneratedLayers(Generated, &LeftOut);
		TestEqual(TEXT("A disabled layer in front: the generated layers are 1, 2, 3, 4"), JoinIndices(Generated), FString(TEXT("1, 2, 3, 4")));
		TestEqual(TEXT("A disabled layer in front: layer 5 is left out"), JoinIndices(LeftOut), FString(TEXT("5")));
		TestTrue(TEXT("A disabled layer in front: the description names layer 5 as left out"), Six->DescribeLayersOverLimit().Contains(TEXT("leaves out layer 5")));
		Six->RemoveFromRoot();
	}

	// The description, the asset's validation and the world's settings warnings, at four enabled layers and at five
	SetEnabled(*Caves, { true, true, true, true, false });
	const FString AtFour = Caves->DescribeLayersOverLimit();
	TestTrue(TEXT("Four enabled layers: no description"), AtFour.IsEmpty());
	const TArray<FString> WarningsAtFour = World->GetLoadWarnings();
	World->CaveConfiguration = nullptr;
	const TArray<FString> WarningsWithoutCaves = World->GetLoadWarnings();
	World->CaveConfiguration = Caves;
	TestTrue(TEXT("Four enabled layers: the settings warnings are the ones without a cave configuration"), WarningsAtFour == WarningsWithoutCaves);
#if WITH_EDITOR
	{
		FDataValidationContext Context;
		TestTrue(TEXT("Four enabled layers: the asset is valid"), Caves->IsDataValid(Context) == EDataValidationResult::Valid);
		TestEqual(TEXT("Four enabled layers: no validation error"), static_cast<int32>(Context.GetNumErrors()), 0);
	}
#endif

	SetEnabled(*Caves, { true, true, true, true, true });
	const FString AtFive = Caves->DescribeLayersOverLimit();
	AddInfo(FString::Printf(TEXT("Five enabled layers: \"%s\""), *AtFive));
	TestFalse(TEXT("Five enabled layers: a description"), AtFive.IsEmpty());
	TestTrue(TEXT("Five enabled layers: the description names the asset"), AtFive.Contains(Caves->GetName()));
	TestTrue(TEXT("Five enabled layers: the description names layer 4 as left out"), AtFive.Contains(TEXT("leaves out layer 4")));
	TestTrue(TEXT("Five enabled layers: the description names the layers taken"), AtFive.Contains(TEXT("0, 1, 2, 3")));
	const TArray<FString> WarningsAtFive = World->GetLoadWarnings();
	TestTrue(TEXT("Five enabled layers: the settings warnings carry the description"), WarningsAtFive.Contains(AtFive));
	TestEqual(TEXT("Five enabled layers: one warning more than at four"), WarningsAtFive.Num(), WarningsAtFour.Num() + 1);
#if WITH_EDITOR
	{
		FDataValidationContext Context;
		TestTrue(TEXT("Five enabled layers: the asset is invalid"), Caves->IsDataValid(Context) == EDataValidationResult::Invalid);
		TestEqual(TEXT("Five enabled layers: one validation error"), static_cast<int32>(Context.GetNumErrors()), 1);
	}
#endif

	World->RemoveFromRoot();
	Caves->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
