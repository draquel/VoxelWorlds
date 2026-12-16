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
// - Generation.Caves.OverridesDeepen: with bOverridesOnlyDeepen a minimum-depth override only raises a layer's own (D244).
//   CombineMinDepth's table; on a layer 60 voxels down under a sea whose underwater minimum is 18.75, and under a biome
//   override of 8: the flag off opens cave air between the override and 60 (searched over 64 chunks), the flag on none
//   above 60 less the fade and the same bytes as the flag off from 60 plus the fade down (but the underground flag of the
//   chunk's column scan, which reads the column higher up, counted apart); a conditioning line's minimum
//   of 80 wins under both; the flag off is the configuration built without touching it.
// - Generation.Caves.Fingerprint: the flag off adds nothing to a world's fingerprint, the flag on adds
//   ";CaveOverridesDeepen=1", and a world with caves off has no term.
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesOverridesDeepenTest, "VoxelWorlds.Generation.Caves.OverridesDeepen",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesOverridesDeepenTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;

	// The combine: no override keeps the layer's own; an override replaces it with the flag off and only raises it on
	TestEqual(TEXT("CombineMinDepth(60, none, off) is 60"), UVoxelCaveConfiguration::CombineMinDepth(60.0f, -1.0f, false), 60.0f);
	TestEqual(TEXT("CombineMinDepth(60, none, on) is 60"), UVoxelCaveConfiguration::CombineMinDepth(60.0f, -1.0f, true), 60.0f);
	TestEqual(TEXT("CombineMinDepth(60, 18.75, off) is 18.75"), UVoxelCaveConfiguration::CombineMinDepth(60.0f, 18.75f, false), 18.75f);
	TestEqual(TEXT("CombineMinDepth(60, 18.75, on) is 60"), UVoxelCaveConfiguration::CombineMinDepth(60.0f, 18.75f, true), 60.0f);
	TestEqual(TEXT("CombineMinDepth(4, 25, off) is 25"), UVoxelCaveConfiguration::CombineMinDepth(4.0f, 25.0f, false), 25.0f);
	TestEqual(TEXT("CombineMinDepth(4, 25, on) is 25"), UVoxelCaveConfiguration::CombineMinDepth(4.0f, 25.0f, true), 25.0f);

	// The one layer, 60 voxels down with a fade of 4, in a world whose flag is toggled, and the same layer in a second world
	// whose configuration is never told about the flag (the base)
	UVoxelCaveConfiguration* Caves = MakeCavesDeepLayerCaves();
	UVoxelWorldConfiguration* World = MakeLayerWorld(Caves);
	UVoxelCaveConfiguration* BaseCaves = MakeCavesDeepLayerCaves();
	UVoxelWorldConfiguration* BaseWorld = MakeLayerWorld(BaseCaves);
	TestFalse(TEXT("The flag is off by default"), BaseCaves->bOverridesOnlyDeepen);
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*World);
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	const int32 ChunkSize = World->ChunkSize;
	const float VoxelSize = World->VoxelSize;
	const float LayerMin = Caves->CaveLayers[0].MinDepth;
	const float Fade = Caves->CaveLayers[0].DepthFadeWidth;
	constexpr float Margin = 1.0f; // one voxel either side of a depth bound: the test's height is not the generator's own read
	constexpr float LinesMin = 80.0f;

	// Sets the scenario on both configurations: the water level over every column with an underwater minimum depth, or a
	// biome override for biome 0 (the biomes are off) with the water off
	auto SetScenarioOn = [](UVoxelWorldConfiguration& InWorld, UVoxelCaveConfiguration& InCaves, bool bUnderSea, float Override)
	{
		InWorld.bEnableWaterLevel = bUnderSea;
		InWorld.WaterLevel = bUnderSea ? 6000.0f : 0.0f; // over the highest ground of a height scale of 4000
		InCaves.UnderwaterMinDepth = bUnderSea ? Override : 0.0f;
		InCaves.BiomeOverrides.Empty();
		if (!bUnderSea)
		{
			FBiomeCaveOverride Biome;
			Biome.BiomeID = 0; Biome.CaveScale = 1.0f; Biome.MinDepthOverride = Override;
			InCaves.BiomeOverrides.Add(Biome);
		}
	};
	auto SetScenario = [&SetScenarioOn, World, BaseWorld, Caves, BaseCaves](bool bUnderSea, float Override)
	{
		SetScenarioOn(*World, *Caves, bUnderSea, Override);
		SetScenarioOn(*BaseWorld, *BaseCaves, bUnderSea, Override);
	};

	auto RunScenario = [&](const TCHAR* Name, bool bUnderSea, float Override)
	{
		SetScenario(bUnderSea, Override);
		int32 ChunksWithBandAir = 0;
		int32 BandAirOff = 0;
		int32 ShallowAirOn = 0;
		int32 DeepCompared = 0;
		int32 DeepDiffering = 0;
		int32 DeepFlagOnly = 0;
		int32 DeepAir = 0;
		int32 BaseDiffering = 0;
		// 64 chunks from 16 to 96 voxels under the datum, where the ground is within 40 voxels of it
		for (int32 Z = -5; Z <= -2; ++Z)
		{
			for (int32 Y = 0; Y < 4; ++Y)
			{
				for (int32 X = 0; X < 4; ++X)
				{
					const FIntVector Coord(X, Y, Z);
					const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(*World, Coord);
					TArray<FVoxelData> Off;
					TArray<FVoxelData> On;
					TArray<FVoxelData> Base;
					Caves->bOverridesOnlyDeepen = false;
					Generator.GenerateChunkCPU(Request, Off);
					Caves->bOverridesOnlyDeepen = true;
					Generator.GenerateChunkCPU(Request, On);
					Caves->bOverridesOnlyDeepen = false;
					Generator.GenerateChunkCPU(MakeWorldRequest(*BaseWorld, Coord), Base);
					if (!TestEqual(TEXT("The chunks have the same size"), On.Num(), Off.Num()) || !TestEqual(TEXT("The chunks have the same size"), Base.Num(), Off.Num()))
					{
						continue;
					}
					const FVector ChunkOrigin = Request.GetChunkWorldPosition();
					TArray<float> Heights;
					Heights.SetNum(ChunkSize * ChunkSize);
					for (int32 LY = 0; LY < ChunkSize; ++LY)
					{
						for (int32 LX = 0; LX < ChunkSize; ++LX)
						{
							const FVector Column = ChunkOrigin + FVector(LX, LY, 0) * VoxelSize;
							Heights[LX + LY * ChunkSize] = static_cast<float>(Mode->GetSurfacePoint(FVector(Column.X, Column.Y, 0.0), World->NoiseParams).Position.Z);
						}
					}
					int32 ChunkBandAir = 0;
					for (int32 Index = 0; Index < Off.Num(); ++Index)
					{
						const int32 LX = Index % ChunkSize;
						const int32 LY = (Index / ChunkSize) % ChunkSize;
						const int32 LZ = Index / (ChunkSize * ChunkSize);
						const float Depth = (Heights[LX + LY * ChunkSize] - static_cast<float>(ChunkOrigin.Z + LZ * VoxelSize)) / VoxelSize;
						const bool bOffAir = Off[Index].IsAir() && Off[Index].HasUndergroundFlag();
						const bool bOnAir = On[Index].IsAir() && On[Index].HasUndergroundFlag();
						BaseDiffering += FMemory::Memcmp(&Off[Index], &Base[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
						if (bOffAir && Depth > Override + Margin && Depth < LayerMin - Fade - Margin)
						{
							++ChunkBandAir;
						}
						if (bOnAir && Depth < LayerMin - Fade - Margin)
						{
							++ShallowAirOn;
						}
						if (Depth > LayerMin + Fade + Margin)
						{
							// The underground flag of an air voxel is the chunk's column scan's (ApplyUndergroundClassificationPass:
							// air under 3 solid voxels after air seen higher in the same chunk), so a cave the flag off opens
							// higher in the column can set it where the flag on leaves it to the carve. Every other bit is
							// compared, and the flag's differences are counted apart.
							FVoxelData OffSameFlag = Off[Index];
							OffSameFlag.SetUndergroundFlag(On[Index].HasUndergroundFlag());
							++DeepCompared;
							DeepDiffering += FMemory::Memcmp(&OffSameFlag, &On[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
							DeepFlagOnly += (Off[Index].HasUndergroundFlag() != On[Index].HasUndergroundFlag()) ? 1 : 0;
							DeepAir += bOnAir ? 1 : 0;
						}
					}
					BandAirOff += ChunkBandAir;
					ChunksWithBandAir += ChunkBandAir > 0 ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s (override %.2f, layer %.0f, fade %.0f): %d chunks with cave air between the override and the layer's minimum with the flag off (%d voxels); with the flag on %d voxels of cave air above the layer's minimum less the fade; under it %d voxels compared, %d differing in any bit but the underground flag, %d in that flag alone (the chunk's column scan), %d of them cave air; the flag off against the base %d voxels differing"),
			Name, Override, LayerMin, Fade, ChunksWithBandAir, BandAirOff, ShallowAirOn, DeepCompared, DeepDiffering, DeepFlagOnly, DeepAir, BaseDiffering));
		TestTrue(FString::Printf(TEXT("%s: the flag off opens cave air between the override and the layer's minimum in some chunk of 64 (non-vacuous)"), Name), ChunksWithBandAir > 0);
		TestEqual(FString::Printf(TEXT("%s: the flag on opens no cave air above the layer's minimum less its fade"), Name), ShallowAirOn, 0);
		TestTrue(FString::Printf(TEXT("%s: cave air under the layer's minimum plus its fade (non-vacuous)"), Name), DeepAir > 0);
		TestEqual(FString::Printf(TEXT("%s: under the layer's minimum plus its fade the flag on gives the bytes of the flag off but the column scan's underground flag"), Name), DeepDiffering, 0);
		TestEqual(FString::Printf(TEXT("%s: the flag off gives the bytes of the configuration built without touching it"), Name), BaseDiffering, 0);

		// A conditioning line's minimum of 80 wins under both: no carve at 70 voxels down where the layer carves without
		// the line, and at 90 down (under the line's minimum, past the fade) the carve the layer makes without the line
		int32 CarvesAt70 = 0;
		int32 CarvesAt70UnderLine = 0;
		int32 CarvesAt90 = 0;
		int32 DifferAt90UnderLine = 0;
		const int32 Seed = World->NoiseParams.Seed;
		for (const bool bFlag : { false, true })
		{
			Caves->bOverridesOnlyDeepen = bFlag;
			for (int32 Point = 0; Point < 200; ++Point)
			{
				const double PX = 50.0 + (Point % 20) * 137.0;
				const double PY = 50.0 + (Point / 20) * 251.0;
				const double Height = Mode->GetSurfacePoint(FVector(PX, PY, 0.0), World->NoiseParams).Position.Z;
				const FVector At70(PX, PY, Height - 70.0 * VoxelSize);
				const FVector At90(PX, PY, Height - 90.0 * VoxelSize);
				const float Without70 = FVoxelCPUNoiseGenerator::CalculateCaveDensity(At70, 70.0f, 0, Caves, Seed, bUnderSea);
				const float With70 = FVoxelCPUNoiseGenerator::CalculateCaveDensity(At70, 70.0f, 0, Caves, Seed, bUnderSea, nullptr, LinesMin);
				const float Without90 = FVoxelCPUNoiseGenerator::CalculateCaveDensity(At90, 90.0f, 0, Caves, Seed, bUnderSea);
				const float With90 = FVoxelCPUNoiseGenerator::CalculateCaveDensity(At90, 90.0f, 0, Caves, Seed, bUnderSea, nullptr, LinesMin);
				CarvesAt70 += Without70 > 0.0f ? 1 : 0;
				CarvesAt70UnderLine += With70 > 0.0f ? 1 : 0;
				CarvesAt90 += Without90 > 0.0f ? 1 : 0;
				DifferAt90UnderLine += With90 != Without90 ? 1 : 0;
			}
		}
		Caves->bOverridesOnlyDeepen = false;
		AddInfo(FString::Printf(TEXT("%s, a line's minimum of %.0f, the flag off and on at 200 points each: %d carve at 70 voxels down without the line, %d with it; %d carve at 90 down, %d differ there with the line"),
			Name, LinesMin, CarvesAt70, CarvesAt70UnderLine, CarvesAt90, DifferAt90UnderLine));
		TestTrue(FString::Printf(TEXT("%s: the layer carves at 70 voxels down without a line (non-vacuous)"), Name), CarvesAt70 > 0);
		TestEqual(FString::Printf(TEXT("%s: a line's minimum of 80 leaves no carve at 70 down, flag off and on"), Name), CarvesAt70UnderLine, 0);
		TestTrue(FString::Printf(TEXT("%s: the layer carves at 90 voxels down (non-vacuous)"), Name), CarvesAt90 > 0);
		TestEqual(FString::Printf(TEXT("%s: under a line's minimum of 80 the carve at 90 down is the one without the line, flag off and on"), Name), DifferAt90UnderLine, 0);
	};

	RunScenario(TEXT("Under the sea"), true, 18.75f);
	RunScenario(TEXT("Biome override"), false, 8.0f);

	Generator.Shutdown();
	World->RemoveFromRoot();
	BaseWorld->RemoveFromRoot();
	Caves->RemoveFromRoot();
	BaseCaves->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesFingerprintTest, "VoxelWorlds.Generation.Caves.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesFingerprintTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;

	UVoxelCaveConfiguration* Caves = MakeCavesParityCaves();
	UVoxelWorldConfiguration* World = MakeLayerWorld(Caves);

	// The fingerprint of the world built without touching the flag
	const FVoxelWorldFingerprint Bare = FVoxelWorldModeFactory::MakeFingerprint(*World);
	AddInfo(FString::Printf(TEXT("Fingerprint without the flag: \"%s\""), *Bare.Shape));
	TestFalse(TEXT("No deepen term without the flag"), Bare.Shape.Contains(TEXT("CaveOverridesDeepen")));

	Caves->bOverridesOnlyDeepen = true;
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*World);
	AddInfo(FString::Printf(TEXT("Fingerprint with the flag: \"%s\""), *On.Shape));
	TestEqual(TEXT("The flag on adds ;CaveOverridesDeepen=1 to the fingerprint without it"), On.Shape, Bare.Shape + TEXT(";CaveOverridesDeepen=1"));
	TestEqual(TEXT("The flag on keeps the generation version"), On.GenerationVersion, Bare.GenerationVersion);
	TestFalse(TEXT("The flag on refuses a save made without it"), On.Shape == Bare.Shape);

	Caves->bOverridesOnlyDeepen = false;
	const FVoxelWorldFingerprint Off = FVoxelWorldModeFactory::MakeFingerprint(*World);
	TestEqual(TEXT("The flag off is the fingerprint built without the flag"), Off.Shape, Bare.Shape);
	TestEqual(TEXT("The flag off keeps the generation version"), Off.GenerationVersion, Bare.GenerationVersion);

	// Caves off on the world, with the flag on: no term
	World->bEnableCaves = false;
	const FVoxelWorldFingerprint CavesOffFlagOff = FVoxelWorldModeFactory::MakeFingerprint(*World);
	Caves->bOverridesOnlyDeepen = true;
	const FVoxelWorldFingerprint CavesOffFlagOn = FVoxelWorldModeFactory::MakeFingerprint(*World);
	TestEqual(TEXT("A world with caves off has no deepen term with the flag on"), CavesOffFlagOn.Shape, CavesOffFlagOff.Shape);
	TestFalse(TEXT("A world with caves off: no deepen term"), CavesOffFlagOn.Shape.Contains(TEXT("CaveOverridesDeepen")));

	// The cave configuration's own caves off, with the flag on: no term
	World->bEnableCaves = true;
	Caves->bEnableCaves = false;
	const FVoxelWorldFingerprint AssetOff = FVoxelWorldModeFactory::MakeFingerprint(*World);
	TestFalse(TEXT("A cave configuration with its caves off has no deepen term with the flag on"), AssetOff.Shape.Contains(TEXT("CaveOverridesDeepen")));

	// No cave configuration: no term
	Caves->bEnableCaves = true;
	World->CaveConfiguration = nullptr;
	const FVoxelWorldFingerprint NoConfig = FVoxelWorldModeFactory::MakeFingerprint(*World);
	TestFalse(TEXT("A world naming no cave configuration has no deepen term"), NoConfig.Shape.Contains(TEXT("CaveOverridesDeepen")));

	World->RemoveFromRoot();
	Caves->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
