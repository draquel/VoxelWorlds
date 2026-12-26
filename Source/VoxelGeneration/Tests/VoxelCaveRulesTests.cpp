// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Count.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "IVoxelWorldMode.h"
#include "VoxelCaveEntrances.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainShapeConfiguration.h"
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
//   ";CaveOverridesDeepen=1", and a world with caves off has no term. The underground depth (D228): 0 is the fingerprint
//   built without it, 200 m adds ";UndergroundDepth=" and the factory's number for 200 after the entrance and deepen
//   terms, 5000 m is clamped to 1000 in it, a block world has the term as a smooth one does, and a planet with a
//   depth has none.
// - Generation.Caves.ChunkSkip: the chunk skip (FVoxelCaveLayerSkip) changes no byte. Every chunk of a set is generated
//   with voxel.Gen.CaveLayerSkip 0 and 1 and compared byte for byte, flags included. The set holds, by construction, the
//   classes of the plan's review focus, each of at least 8 chunks, at least one of them with cave air: chunks the surface
//   crosses; chunks straddling each layer's minimum and maximum fade (the deep draft's four layers); a sea with an
//   underwater minimum of 5 over layers of 40, and a biome override of 3 over layers of 40, the deepen-only flag off and
//   on; a world with the 3D relief; layers with no maximum depth (the deep draft's last, MakeCavesParityCaves' two);
//   chunks at LOD 1 and 2; chunks a cave entrance's tunnel crosses (a world with entrances on), and among them, with the
//   layers ending 4 voxels down, chunks that hold the tube's rows and skip every layer. Over the set some chunk skips a
//   layer and some chunk skips every layer (the mask read through FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip).
// - Generation.Caves.SkipTiming: a measure, no time asserted. "[CaveSkipTiming] <class> ..." lines: the CPU generator's
//   milliseconds a chunk, the median of five passes alternating the cvar 0 and 1 and the caves off per chunk, on 64
//   chunks 200 m and more under VoxelDemo's terrain with today's caves (nothing carves under 50 m: the class no layer
//   reaches) and 64 chunks of the deep draft, 16 at each of four depths; the bytes with the cvar 0 and 1 compared.
// - Generation.Caves.Floor: the caves end above a world's floor (D228). A plane with the deep draft and an
//   underground depth of 200 m, meshed smooth and as a block world, the 8 by 8 columns of chunks at the three lowest
//   chunk layers, LOD 0: the requests carry the floor; at and under it every voxel is the voxel of the world with the
//   caves off (solid ground, no cave flag); a chunk wholly under it skips every layer; more than 8 voxels over it
//   every voxel's density, material and biome are the floor off's, and more than 10 every byte (the underground
//   classification flags solid voxels within 2 of cave air); the fade between holds voxels whose density lies
//   strictly between the two. The same window under a sea (the water level at 0, an underwater minimum depth of 260
//   voxels; CPU only): more than 10 voxels over the floor every byte is the floor off's, and the sea changes some of
//   those voxels. The same window with the entrances on (the world's own store): nothing at or under the floor is
//   carved. A cave entrance's tube (the entrance world's store) with a floor half its radius under an arrival:
//   without the floor's clip the tube carves under the floor, with it nothing there and still over it. An underground
//   depth of 0: the requests carry no floor and the chunks are those with the floor off (and hold cave air).
// - Generation.Caves.FloorReader: the single-voxel reader (FVoxelSurfaceQuery::GenerateVoxelAt) against the generated
//   chunks at 500 voxels within two voxels under the floor to ten over it, most where the floor changes the chunk: solid
//   and air and the density agree at every one, on the smooth plane and on the block one. Logs the reader's cost a call
//   against the same world at a depth of 0 (the plane, and VoxelDemo's terrain with its biomes), with no assertion on a time.
// - Generation.Caves.BlockDepthKeepsGround: a depth does not move the ground the CPU generator makes for a block world. A
//   block plane with the caves, biomes and water off at depths of 0 and 200 m, whose bounds' minimum differs by the depth:
//   every chunk of the 4 by 4 columns from the layer of the highest ground to the layer of the depth-0 bound is, byte for
//   byte, the same; some of them the surface crosses. The generator alone runs: trees and scatter were compared in the
//   world, on the GPU generator (Documentation/TERRAIN_VARIETY_PLAN.md, section 9).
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

	/** voxel.Gen.CaveLayerSkip, set on demand while the holder lives and put back when it goes */
	struct FScopedCaveLayerSkip
	{
		IConsoleVariable* Var = nullptr;
		int32 Previous = 1;

		FScopedCaveLayerSkip()
		{
			Var = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Gen.CaveLayerSkip"));
			if (Var)
			{
				Previous = Var->GetInt();
			}
		}

		~FScopedCaveLayerSkip()
		{
			if (Var)
			{
				Var->Set(Previous, ECVF_SetByConsole);
			}
		}

		/**
		 * Sets the cvar.
		 * @param Value 1: the chunk skip on; 0: off
		 */
		void Set(int32 Value)
		{
			if (Var)
			{
				Var->Set(Value, ECVF_SetByConsole);
			}
		}
	};

	/**
	 * Whether a chunk holds cave air: an air voxel with the underground flag.
	 * @param Voxels The chunk
	 * @return Whether one voxel is such
	 */
	bool HoldsCaveAir(const TArray<FVoxelData>& Voxels)
	{
		for (const FVoxelData& Voxel : Voxels)
		{
			if (Voxel.IsAir() && Voxel.HasUndergroundFlag())
			{
				return true;
			}
		}
		return false;
	}

	/** A class of chunks of Caves.ChunkSkip: what its chunks held */
	struct FSkipClass
	{
		/** Chunks in the class */
		int32 Chunks = 0;
		/** Of them, chunks with cave air */
		int32 WithCaveAir = 0;
		/** Of them, chunks that skip at least one generated layer */
		int32 SomeSkipped = 0;
		/** Of them, chunks that skip every generated layer */
		int32 AllSkipped = 0;
	};

	/**
	 * The classes a chunk's bounds put it in for a cave configuration: "surface" where its depth range holds 0,
	 * "<Prefix>min fade L<k>" where it meets the k-th generated layer's fade at its lowest minimum depth (with a voxel and
	 * more of margin either side), "<Prefix>max fade L<k>" the same at its maximum depth, and "no maximum depth" where a
	 * layer with none reaches the whole chunk.
	 * @param Caves The configuration
	 * @param Skip The chunk's bounds
	 * @param Prefix The prefix of the fade classes' names
	 * @param OutClasses The classes, added to
	 * @return Whether the chunk is in a fade class or the surface class
	 */
	bool AddEdgeClasses(const UVoxelCaveConfiguration& Caves, const FVoxelCaveLayerSkip& Skip, const FString& Prefix, TArray<FString>& OutClasses)
	{
		bool bNearEdge = false;
		if (Skip.DepthMin <= 0.0f && Skip.DepthMax >= 0.0f)
		{
			OutClasses.AddUnique(TEXT("surface"));
			bNearEdge = true;
		}
		TArray<int32, TInlineAllocator<4>> Generated;
		Caves.GetGeneratedLayers(Generated);
		for (int32 K = 0; K < Generated.Num(); ++K)
		{
			const FCaveLayerConfig& Layer = Caves.CaveLayers[Generated[K]];
			const float Low = Caves.GetLowestMinDepth(Layer);
			const float Fade = Layer.DepthFadeWidth;
			if (Skip.DepthMin <= Low + 1.0f && Skip.DepthMax >= Low - Fade - 2.0f)
			{
				OutClasses.Add(FString::Printf(TEXT("%smin fade L%d"), *Prefix, K));
				bNearEdge = true;
			}
			if (Layer.MaxDepth > 0.0f && Skip.DepthMax >= Layer.MaxDepth - 1.0f && Skip.DepthMin <= Layer.MaxDepth + Fade + 2.0f)
			{
				OutClasses.Add(FString::Printf(TEXT("%smax fade L%d"), *Prefix, K));
				bNearEdge = true;
			}
			if (Layer.MaxDepth <= 0.0f && Skip.DepthMin > Low + Fade + 1.0f)
			{
				OutClasses.AddUnique(TEXT("no maximum depth"));
			}
		}
		return bNearEdge;
	}

	/**
	 * A world of VoxelDemo's terrain (MakeDemoTerrainWorld: voxel 75, chunk 64) with the caves on.
	 * @param Caves The caves, rooted (held by the result)
	 * @return The world and its objects, rooted
	 */
	FHeldWorld MakeDemoWorldWithCaves(UVoxelCaveConfiguration* Caves)
	{
		FHeldWorld Held;
		UVoxelBiomeConfiguration* Biomes = nullptr;
		Held.Config = MakeDemoTerrainWorld(Biomes);
		Held.Rooted.Add(Held.Config);
		Held.Rooted.Add(Biomes);
		Held.Rooted.Add(Caves);
		Held.Config->bEnableCaves = true;
		Held.Config->CaveConfiguration = Caves;
		return Held;
	}
}

namespace VoxelCaveRulesTests
{
	/** A chunk's voxel at an index, as world Z */
	double VoxelWorldZ(const FVoxelNoiseGenerationRequest& Request, int32 Index)
	{
		return Request.GetChunkWorldPosition().Z + (Index / (Request.ChunkSize * Request.ChunkSize)) * static_cast<double>(Request.VoxelSize);
	}

	/**
	 * Stores every cell of an entrance store in reach of a chunk, computed with the context.
	 * @param Store The store
	 * @param Context The context the cells are computed with
	 * @param Request The chunk's request
	 */
	void StoreCellsInReach(FVoxelCaveEntrances& Store, const FVoxelCaveEntranceContext& Context, const FVoxelNoiseGenerationRequest& Request)
	{
		const FVector Origin = Request.GetChunkWorldPosition();
		const double ChunkWorldSize = Request.ChunkSize * static_cast<double>(Request.VoxelSize);
		TArray<FIntPoint> Cells;
		Store.GetCellsInReach(FBox(Origin, Origin + FVector(ChunkWorldSize)), Cells);
		for (const FIntPoint& Cell : Cells)
		{
			if (!Store.FindCell(Cell).IsValid())
			{
				Store.StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Cell));
			}
		}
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
	// The settings warnings below are asserted for the layer limit alone: every layer is given a greatest depth so the
	// layer-with-no-greatest-depth sentence (a world with no underground depth) does not add warnings of its own here
	// (the generation checks above needed layers without one, and are done).
	for (FCaveLayerConfig& Layer : Caves->CaveLayers)
	{
		Layer.MaxDepth = 500.0f;
	}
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

	// The underground depth (D228): 0 adds nothing; over 0 adds ";UndergroundDepth=<metres>" (the factory's number format,
	// FString::SanitizeFloat of the clamped metres) after the entrance and deepen terms; a block world the same, a planet none
	World->CaveConfiguration = Caves;
	Caves->bOverridesOnlyDeepen = false;
	TestEqual(TEXT("Restored, the world's fingerprint is the bare one"), FVoxelWorldModeFactory::MakeFingerprint(*World).Shape, Bare.Shape);
	TestEqual(TEXT("The asset's depth is 0 by default"), World->UndergroundDepth, 0.0f);
	World->UndergroundDepth = 0.0f;
	TestEqual(TEXT("A depth of 0 is the fingerprint built without the property"), FVoxelWorldModeFactory::MakeFingerprint(*World).Shape, Bare.Shape);
	TestFalse(TEXT("A depth of 0: no depth term"), FVoxelWorldModeFactory::MakeFingerprint(*World).Shape.Contains(TEXT("UndergroundDepth")));

	World->UndergroundDepth = 200.0f;
	const FVoxelWorldFingerprint Deep = FVoxelWorldModeFactory::MakeFingerprint(*World);
	AddInfo(FString::Printf(TEXT("Fingerprint at a depth of 200 m: \"%s\""), *Deep.Shape));
	TestEqual(TEXT("A depth of 200 adds ;UndergroundDepth=200 in the factory's number format"), Deep.Shape,
		Bare.Shape + TEXT(";UndergroundDepth=") + FString::SanitizeFloat(200.0));
	TestEqual(TEXT("A depth keeps the generation version"), Deep.GenerationVersion, Bare.GenerationVersion);
	TestFalse(TEXT("A depth refuses a save made without it"), Deep.Matches(Bare));

	World->UndergroundDepth = 5000.0f;
	TestEqual(TEXT("A depth of 5000 is clamped to 1000 in the term"), FVoxelWorldModeFactory::MakeFingerprint(*World).Shape,
		Bare.Shape + TEXT(";UndergroundDepth=") + FString::SanitizeFloat(1000.0));

	// After the entrance term and the deepen term
	World->UndergroundDepth = 200.0f;
	Caves->bOverridesOnlyDeepen = true;
	Caves->Entrances.bEnableEntrances = true;
	const FVoxelWorldFingerprint All = FVoxelWorldModeFactory::MakeFingerprint(*World);
	AddInfo(FString::Printf(TEXT("Fingerprint with entrances, the flag and a depth of 200 m: \"%s\""), *All.Shape));
	const int32 EntrancesAt = All.Shape.Find(TEXT(";CaveEntrances="));
	TestTrue(TEXT("With entrances on the entrance term is there (non-vacuous)"), EntrancesAt != INDEX_NONE);
	TestTrue(TEXT("The deepen and depth terms close the fingerprint, in that order"),
		All.Shape.EndsWith(TEXT(";CaveOverridesDeepen=1;UndergroundDepth=") + FString::SanitizeFloat(200.0)));
	TestTrue(TEXT("The depth term comes after the entrance term"),
		EntrancesAt != INDEX_NONE && All.Shape.Find(TEXT(";UndergroundDepth=")) > EntrancesAt);
	Caves->Entrances.bEnableEntrances = false;
	Caves->bOverridesOnlyDeepen = false;

	// A planet ignores the depth: no term. A block world takes it: the term at 200, none at 0
	World->WorldMode = EWorldMode::SphericalPlanet;
	TestFalse(TEXT("A planet with a depth of 200 has no depth term"), FVoxelWorldModeFactory::MakeFingerprint(*World).Shape.Contains(TEXT("UndergroundDepth")));
	World->WorldMode = EWorldMode::InfinitePlane;
	World->MeshingMode = EMeshingMode::Cubic;
	const FString BlockDeep = FVoxelWorldModeFactory::MakeFingerprint(*World).Shape;
	World->UndergroundDepth = 0.0f;
	const FString BlockBare = FVoxelWorldModeFactory::MakeFingerprint(*World).Shape;
	TestFalse(TEXT("A block world with a depth of 0 has no depth term"), BlockBare.Contains(TEXT("UndergroundDepth")));
	TestEqual(TEXT("A block world with a depth of 200 adds ;UndergroundDepth=200 to its fingerprint at 0"), BlockDeep,
		BlockBare + TEXT(";UndergroundDepth=") + FString::SanitizeFloat(200.0));

	World->RemoveFromRoot();
	Caves->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesChunkSkipTest, "VoxelWorlds.Generation.Caves.ChunkSkip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesChunkSkipTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;

	FScopedCaveLayerSkip Skip;
	if (!Skip.Var)
	{
		AddError(TEXT("voxel.Gen.CaveLayerSkip is not registered"));
		return false;
	}
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	TMap<FString, FSkipClass> Classes;
	int32 Compared = 0;
	int32 ChunksDiffering = 0;
	int32 VoxelsDiffering = 0;
	int32 ChunksSomeSkipped = 0;
	int32 ChunksAllSkipped = 0;

	// One chunk: the mask through the test accessor, the chunk with the skip off and on compared byte for byte, and the
	// chunk counted in each of the classes the caller's classifier puts it in. Returns the per-layer skips for the variant.
	auto RunChunk = [&](const FString& Variant, const FVoxelNoiseGenerationRequest& Request, TFunctionRef<void(const FVoxelCaveLayerSkip&, TArray<FString>&)> Classify,
		int32 (&LayerSkips)[VOXELGEN_MAX_GPU_CAVE_LAYERS], int32& VariantAllSkipped)
	{
		const FVoxelCaveLayerSkip Bounds = FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(Request);
		TArray<FString> In;
		Classify(Bounds, In);
		TArray<FVoxelData> Off;
		TArray<FVoxelData> On;
		Skip.Set(0);
		const bool bOff = Generator.GenerateChunkCPU(Request, Off);
		Skip.Set(1);
		const bool bOn = Generator.GenerateChunkCPU(Request, On);
		if (!bOff || !bOn || Off.Num() != On.Num())
		{
			AddError(FString::Printf(TEXT("%s %s: the chunk was not generated alike with the skip off and on"), *Variant, *Request.ChunkCoord.ToString()));
			return;
		}
		++Compared;
		int32 Differing = 0;
		for (int32 Index = 0; Index < Off.Num(); ++Index)
		{
			Differing += FMemory::Memcmp(&Off[Index], &On[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
		}
		if (Differing > 0)
		{
			if (ChunksDiffering < 10)
			{
				AddError(FString::Printf(TEXT("%s %s LOD %d: %d voxels differ with the skip on (mask %d of %d layers, depth %.2f to %.2f)"),
					*Variant, *Request.ChunkCoord.ToString(), Request.LODLevel, Differing, Bounds.SkippedLayers, Bounds.GeneratedLayers, Bounds.DepthMin, Bounds.DepthMax));
			}
			++ChunksDiffering;
			VoxelsDiffering += Differing;
		}
		const bool bAir = HoldsCaveAir(On);
		const bool bSome = Bounds.SkippedLayers != 0;
		const bool bAll = Bounds.SkipsEveryLayer();
		ChunksSomeSkipped += bSome ? 1 : 0;
		ChunksAllSkipped += bAll ? 1 : 0;
		VariantAllSkipped += bAll ? 1 : 0;
		for (int32 K = 0; K < VOXELGEN_MAX_GPU_CAVE_LAYERS; ++K)
		{
			LayerSkips[K] += (Bounds.SkippedLayers >> K) & 1;
		}
		for (const FString& Name : In)
		{
			FSkipClass& Class = Classes.FindOrAdd(Name);
			++Class.Chunks;
			Class.WithCaveAir += bAir ? 1 : 0;
			Class.SomeSkipped += bSome ? 1 : 0;
			Class.AllSkipped += bAll ? 1 : 0;
		}
	};

	// A variant: a world (chunks of 16 voxels of 100, MakeLayerWorld's terrain within 40 voxels of the datum) over a block
	// of chunks at an LOD, each chunk classed by the edges of the world's own cave configuration
	auto RunVariant = [&](const FString& Variant, const UVoxelWorldConfiguration& World, int32 MaxX, int32 MinZ, int32 MaxZ, int32 LOD,
		TFunctionRef<void(bool bNearEdge, TArray<FString>&)> ExtraClasses)
	{
		int32 LayerSkips[VOXELGEN_MAX_GPU_CAVE_LAYERS] = {};
		int32 VariantAllSkipped = 0;
		int32 VariantChunks = 0;
		const UVoxelCaveConfiguration& Caves = *World.CaveConfiguration;
		for (int32 Z = MinZ; Z <= MaxZ; ++Z)
		{
			for (int32 Y = 0; Y < 2; ++Y)
			{
				for (int32 X = 0; X <= MaxX; ++X)
				{
					FVoxelNoiseGenerationRequest Request = MakeWorldRequest(World, FIntVector(X, Y, Z));
					Request.LODLevel = LOD;
					RunChunk(Variant, Request, [&](const FVoxelCaveLayerSkip& Bounds, TArray<FString>& Out)
					{
						const bool bNearEdge = AddEdgeClasses(Caves, Bounds, Variant + TEXT(": "), Out);
						ExtraClasses(bNearEdge, Out);
					}, LayerSkips, VariantAllSkipped);
					++VariantChunks;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d chunks; chunks skipping each generated layer L0..L3: %d, %d, %d, %d; skipping every layer: %d"),
			*Variant, VariantChunks, LayerSkips[0], LayerSkips[1], LayerSkips[2], LayerSkips[3], VariantAllSkipped));
	};
	auto NoExtra = [](bool, TArray<FString>&) {};

	// The deep draft's four layers: every fade, the surface, the last layer's missing maximum, the air over the ground
	UVoxelCaveConfiguration* DeepCaves = MakeCavesDeepDraftCaves();
	UVoxelWorldConfiguration* Deep = MakeLayerWorld(DeepCaves);
	RunVariant(TEXT("deep"), *Deep, 7, -22, 3, 0, NoExtra);
	// LOD 1 and 2: the chunks of the deep draft near an edge
	RunVariant(TEXT("deep LOD 1"), *Deep, 3, -22, 3, 1, [](bool bNearEdge, TArray<FString>& Out) { if (bNearEdge) { Out.Add(TEXT("LOD 1")); } });
	RunVariant(TEXT("deep LOD 2"), *Deep, 3, -22, 3, 2, [](bool bNearEdge, TArray<FString>& Out) { if (bNearEdge) { Out.Add(TEXT("LOD 2")); } });

	// MakeCavesParityCaves(): two layers from 4 voxels down with no maximum depth
	UVoxelCaveConfiguration* ParityCaves = MakeCavesParityCaves();
	UVoxelWorldConfiguration* Parity = MakeLayerWorld(ParityCaves);
	RunVariant(TEXT("parity"), *Parity, 7, -6, 3, 0, NoExtra);

	// MakeCavesParityCaves()'s layers from 40 voxels down: under a sea at the datum with an underwater minimum of 5, and
	// under a biome override of 3 for biome 0 (the biomes are off), the deepen-only flag off and on. The flag off opens
	// the layers 5 (3) voxels down where the override applies; a bound by the layers' own 40 would skip there.
	UVoxelCaveConfiguration* ShallowCaves = MakeCavesParityCaves();
	for (FCaveLayerConfig& Layer : ShallowCaves->CaveLayers)
	{
		Layer.MinDepth = 40.0f;
	}
	UVoxelWorldConfiguration* Shallow = MakeLayerWorld(ShallowCaves);
	Shallow->bEnableWaterLevel = true;
	Shallow->WaterLevel = 0.0f;
	ShallowCaves->UnderwaterMinDepth = 5.0f;
	for (const bool bFlag : { false, true })
	{
		ShallowCaves->bOverridesOnlyDeepen = bFlag;
		const FString Variant = FString::Printf(TEXT("sea, underwater minimum 5, layers 40, flag %s"), bFlag ? TEXT("on") : TEXT("off"));
		RunVariant(Variant, *Shallow, 7, -7, 3, 0, [&Variant](bool, TArray<FString>& Out)
		{
			if (Out.Contains(Variant + TEXT(": min fade L0")) || Out.Contains(Variant + TEXT(": min fade L1")))
			{
				Out.Add(Variant);
			}
		});
	}
	Shallow->bEnableWaterLevel = false;
	ShallowCaves->UnderwaterMinDepth = 0.0f;
	{
		FBiomeCaveOverride Biome;
		Biome.BiomeID = 0;
		Biome.CaveScale = 1.0f;
		Biome.MinDepthOverride = 3.0f;
		ShallowCaves->BiomeOverrides.Add(Biome);
	}
	for (const bool bFlag : { false, true })
	{
		ShallowCaves->bOverridesOnlyDeepen = bFlag;
		const FString Variant = FString::Printf(TEXT("biome override 3, layers 40, flag %s"), bFlag ? TEXT("on") : TEXT("off"));
		RunVariant(Variant, *Shallow, 7, -7, 3, 0, [&Variant](bool, TArray<FString>& Out)
		{
			if (Out.Contains(Variant + TEXT(": min fade L0")) || Out.Contains(Variant + TEXT(": min fade L1")))
			{
				Out.Add(Variant);
			}
		});
	}
	ShallowCaves->bOverridesOnlyDeepen = false;

	// The 3D relief (MakeReliefPlane()'s: amplitude 1800, 18 voxels here) on the deep draft: the caves read the depth under
	// the lowest ground the relief can make, less than the vertical depth
	UVoxelCaveConfiguration* ReliefCaves = MakeCavesDeepDraftCaves();
	UVoxelWorldConfiguration* Relief = MakeLayerWorld(ReliefCaves);
	UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>();
	Shape->AddToRoot();
	Shape->Settings.Relief3D.bEnabled = true;
	Shape->Settings.Relief3D.Amplitude = 1800.0f;
	Shape->Settings.Relief3D.Wavelength = 3300.0f;
	Shape->Settings.Relief3D.Octaves = 3;
	Shape->Settings.Relief3D.bRegionMask = false;
	Shape->Settings.Relief3D.bSlopeWeight = false;
	Shape->Settings.Relief3D.MinSlopeWeight = 0.25f;
	Relief->TerrainShapeConfiguration = Shape;
	{
		const FVoxelNoiseGenerationRequest Probe = MakeWorldRequest(*Relief, FIntVector::ZeroValue);
		TestTrue(TEXT("The relief world's requests carry the relief"), Probe.Relief3D.bEnabled && Probe.Relief3D.Amplitude > 0.0f);
	}
	RunVariant(TEXT("relief"), *Relief, 7, -10, 4, 0, [](bool bNearEdge, TArray<FString>& Out) { if (bNearEdge) { Out.Add(TEXT("relief")); } });

	// The entrances (ruling P1: only the cave call is skipped; the tube's carve runs as today): chunks a tunnel of the
	// entrance world (VoxelDemo's terrain, the deep draft, entrances on) crosses, with the world's store on the request
	{
		FHeldWorld World = MakeEntranceWorld();
		const UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(Config);
		TestTrue(TEXT("The entrance world makes a store"), Store.IsValid());
		if (Store.IsValid())
		{
			const FVoxelCaveEntranceContext Context = MakeEntranceContext(Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(Config));
			const double ChunkWorldSize = Config.ChunkSize * Config.VoxelSize;
			// The cells of 10 by 10 about the origin: tunnels deep enough that a chunk they cross skips every layer of the
			// shallow draft below
			TSet<FIntVector> Crossed;
			for (int32 Y = -5; Y <= 4; ++Y)
			{
				for (int32 X = -5; X <= 4; ++X)
				{
					const TSharedRef<const FVoxelCaveEntranceCell> Cell = Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(X, Y)));
					if (Cell->bHasSite)
					{
						for (const FVector& Point : Cell->Site.Points)
						{
							const FVector Chunk = (Point - Config.WorldOrigin) / ChunkWorldSize;
							Crossed.Add(FIntVector(FMath::FloorToInt32(Chunk.X), FMath::FloorToInt32(Chunk.Y), FMath::FloorToInt32(Chunk.Z)));
						}
					}
				}
			}
			TArray<FIntVector> Sorted = Crossed.Array();
			Sorted.Sort([](const FIntVector& A, const FIntVector& B)
			{
				return A.Y != B.Y ? A.Y < B.Y : (A.X != B.X ? A.X < B.X : A.Z < B.Z);
			});
			const int32 Stride = FMath::Max(1, Sorted.Num() / 12);
			int32 LayerSkips[VOXELGEN_MAX_GPU_CAVE_LAYERS] = {};
			int32 VariantAllSkipped = 0;
			int32 VariantChunks = 0;
			for (int32 Index = 0; Index < Sorted.Num() && VariantChunks < 12; Index += Stride)
			{
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, Sorted[Index]);
				StoreCellsInReach(*Store, Context, Request);
				Request.CaveEntrances = Store;
				FVoxelChunkEntranceSegments Segments;
				FVoxelChunkEntranceSegments::Build(Request, Segments);
				const bool bRows = Segments.Num() > 0;
				RunChunk(TEXT("entrances"), Request, [&Config, bRows](const FVoxelCaveLayerSkip& Bounds, TArray<FString>& Out)
				{
					AddEdgeClasses(*Config.CaveConfiguration, Bounds, TEXT("entrances: "), Out);
					if (bRows)
					{
						Out.Add(TEXT("entrances"));
					}
				}, LayerSkips, VariantAllSkipped);
				++VariantChunks;
			}
			AddInfo(FString::Printf(TEXT("entrances: %d chunks of %d a tunnel crosses; chunks skipping each generated layer L0..L3: %d, %d, %d, %d; skipping every layer: %d"),
				VariantChunks, Sorted.Num(), LayerSkips[0], LayerSkips[1], LayerSkips[2], LayerSkips[3], VariantAllSkipped));

			// The tunnels' chunks where every generated layer is skipped: no cave call, the tube's carve still run. The same
			// store (its tunnels walked to the deep draft's caves), the chunks generated with the draft's layers ending 4
			// voxels down (from 1 voxel, the fades kept), so a chunk a tunnel crosses well under the ground skips every layer
			// and keeps its rows
			UVoxelCaveConfiguration* ShallowEntranceCaves = MakeEntranceCaves();
			for (FCaveLayerConfig& Layer : ShallowEntranceCaves->CaveLayers)
			{
				Layer.MinDepth = 1.0f;
				Layer.MaxDepth = 4.0f;
			}
			int32 ShallowSkips[VOXELGEN_MAX_GPU_CAVE_LAYERS] = {};
			int32 ShallowAllSkipped = 0;
			int32 ShallowChunks = 0;
			for (int32 Index = 0; Index < Sorted.Num() && ShallowChunks < 8; ++Index)
			{
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, Sorted[Index]);
				Request.CaveConfiguration = ShallowEntranceCaves;
				StoreCellsInReach(*Store, Context, Request);
				Request.CaveEntrances = Store;
				FVoxelChunkEntranceSegments Segments;
				FVoxelChunkEntranceSegments::Build(Request, Segments);
				if (Segments.Num() == 0 || !FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(Request).SkipsEveryLayer())
				{
					continue;
				}
				RunChunk(TEXT("entrances, every layer skipped"), Request, [](const FVoxelCaveLayerSkip& Bounds, TArray<FString>& Out)
				{
					if (Bounds.SkipsEveryLayer())
					{
						Out.Add(TEXT("entrances, every layer skipped"));
					}
				}, ShallowSkips, ShallowAllSkipped);
				++ShallowChunks;
			}
			AddInfo(FString::Printf(TEXT("entrances, the layers ending 4 voxels down: %d chunks a tunnel crosses that skip every layer and hold tube rows"),
				ShallowChunks));
			ShallowEntranceCaves->RemoveFromRoot();
		}
	}
	{
		const FSkipClass* Class = Classes.Find(TEXT("entrances, every layer skipped"));
		const FSkipClass Counts = Class ? *Class : FSkipClass();
		AddInfo(FString::Printf(TEXT("Class \"entrances, every layer skipped\": %d chunks, %d with cave air (the tube's), %d skipping every layer"),
			Counts.Chunks, Counts.WithCaveAir, Counts.AllSkipped));
		TestTrue(TEXT("Class \"entrances, every layer skipped\" holds a chunk with tube rows that skips every layer"), Counts.Chunks >= 1 && Counts.AllSkipped == Counts.Chunks);
		TestTrue(TEXT("Class \"entrances, every layer skipped\" holds the tube's air in a chunk (the carve runs; non-vacuous)"), Counts.WithCaveAir > 0);
	}
	Generator.Shutdown();

	// The classes: each named one holds at least 8 chunks, one of them with cave air
	TArray<FString> Required = {
		TEXT("surface"),
		TEXT("deep: min fade L0"), TEXT("deep: min fade L1"), TEXT("deep: min fade L2"), TEXT("deep: min fade L3"),
		TEXT("deep: max fade L0"), TEXT("deep: max fade L1"), TEXT("deep: max fade L2"),
		TEXT("sea, underwater minimum 5, layers 40, flag off"), TEXT("sea, underwater minimum 5, layers 40, flag on"),
		TEXT("biome override 3, layers 40, flag off"), TEXT("biome override 3, layers 40, flag on"),
		TEXT("relief"), TEXT("no maximum depth"), TEXT("LOD 1"), TEXT("LOD 2"), TEXT("entrances") };
	for (const FString& Name : Required)
	{
		const FSkipClass* Class = Classes.Find(Name);
		const FSkipClass Counts = Class ? *Class : FSkipClass();
		AddInfo(FString::Printf(TEXT("Class \"%s\": %d chunks, %d with cave air, %d skipping a layer, %d skipping every layer"),
			*Name, Counts.Chunks, Counts.WithCaveAir, Counts.SomeSkipped, Counts.AllSkipped));
		TestTrue(FString::Printf(TEXT("Class \"%s\" holds at least 8 chunks"), *Name), Counts.Chunks >= 8);
		TestTrue(FString::Printf(TEXT("Class \"%s\" holds cave air in a chunk (non-vacuous)"), *Name), Counts.WithCaveAir > 0);
	}
	AddInfo(FString::Printf(TEXT("Chunk skip: %d chunks compared with voxel.Gen.CaveLayerSkip 0 and 1, %d differing (%d voxels); %d skipping a layer, %d skipping every layer"),
		Compared, ChunksDiffering, VoxelsDiffering, ChunksSomeSkipped, ChunksAllSkipped));
	TestEqual(TEXT("Every chunk is, byte for byte, the chunk with the skip off"), ChunksDiffering, 0);
	TestTrue(TEXT("Some chunk skips a layer (the skip is exercised)"), ChunksSomeSkipped > 0);
	TestTrue(TEXT("Some chunk skips every layer (no cave call)"), ChunksAllSkipped > 0);

	Deep->RemoveFromRoot();
	DeepCaves->RemoveFromRoot();
	Parity->RemoveFromRoot();
	ParityCaves->RemoveFromRoot();
	Shallow->RemoveFromRoot();
	ShallowCaves->RemoveFromRoot();
	Relief->RemoveFromRoot();
	ReliefCaves->RemoveFromRoot();
	Shape->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesSkipTimingTest, "VoxelWorlds.Generation.Caves.SkipTiming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesSkipTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;
	constexpr int32 Passes = 5;

	FScopedCaveLayerSkip Skip;
	if (!Skip.Var)
	{
		AddError(TEXT("voxel.Gen.CaveLayerSkip is not registered"));
		return false;
	}
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	/** The median of a list of values (the upper middle for an even count) */
	auto Median = [](TArray<double> Values)
	{
		Values.Sort();
		return Values.Num() > 0 ? Values[Values.Num() / 2] : 0.0;
	};
	auto JoinPasses = [](const TArray<double>& Values)
	{
		FString Out;
		for (const double Value : Values)
		{
			Out += FString::Printf(TEXT("%s%.3f"), Out.IsEmpty() ? TEXT("") : TEXT("/"), Value);
		}
		return Out;
	};

	// The chunks of a world at a depth under its ground: on a lattice of columns 7 chunks apart (Stride) over 113 chunks
	// either way, the chunk whose top voxel is Depth uu or more under the column's middle (0: the chunk holding the ground)
	auto ChunksAt = [](const UVoxelWorldConfiguration& World, double Depth, int32 Count, int32 Stride)
	{
		TArray<FIntVector> Coords;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(World);
		const double ChunkWorldSize = World.ChunkSize * World.VoxelSize;
		for (int32 Y = -56; Y <= 56 && Coords.Num() < Count; Y += Stride)
		{
			for (int32 X = -56; X <= 56 && Coords.Num() < Count; X += Stride)
			{
				const double MX = World.WorldOrigin.X + (X + 0.5) * ChunkWorldSize;
				const double MY = World.WorldOrigin.Y + (Y + 0.5) * ChunkWorldSize;
				const double Height = Mode->GetSurfacePoint(FVector(MX, MY, 0.0), World.NoiseParams).Position.Z;
				const int32 Under = Depth > 0.0 ? FMath::FloorToInt32((Height - Depth - World.WorldOrigin.Z) / ChunkWorldSize) - 1
					: FMath::FloorToInt32((Height - World.WorldOrigin.Z) / ChunkWorldSize);
				Coords.Add(FIntVector(X, Y, Under));
			}
		}
		return Coords;
	};

	// A class's chunks: generated once with the skip off and on (the warm pass, whose bytes are compared), then Passes
	// timed passes on this thread, each chunk with the skip off, on and with the caves off in turn (the first of the three
	// rotating by chunk and pass); a pass's milliseconds a chunk, the median pass logged with the passes
	auto TimeClass = [&](const TCHAR* Label, const UVoxelWorldConfiguration& World, const TArray<FIntVector>& Coords)
	{
		int32 Differ = 0;
		int32 SkippedEvery = 0;
		int32 SkippedSome = 0;
		bool bGenerated = true;
		for (const FIntVector& Coord : Coords)
		{
			const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(World, Coord);
			const FVoxelCaveLayerSkip Bounds = FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(Request);
			SkippedEvery += Bounds.SkipsEveryLayer() ? 1 : 0;
			SkippedSome += Bounds.SkippedLayers != 0 ? 1 : 0;
			TArray<FVoxelData> Off;
			TArray<FVoxelData> On;
			Skip.Set(0);
			bGenerated &= Generator.GenerateChunkCPU(Request, Off);
			Skip.Set(1);
			bGenerated &= Generator.GenerateChunkCPU(Request, On);
			Differ += (Off.Num() != On.Num() || FMemory::Memcmp(Off.GetData(), On.GetData(), Off.Num() * sizeof(FVoxelData)) != 0) ? 1 : 0;
		}
		TArray<double> PassOff;
		TArray<double> PassOn;
		TArray<double> PassNoCaves;
		for (int32 Pass = 0; Pass < Passes; ++Pass)
		{
			double Seconds[3] = { 0.0, 0.0, 0.0 };
			for (int32 Index = 0; Index < Coords.Num(); ++Index)
			{
				const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(World, Coords[Index]);
				FVoxelNoiseGenerationRequest NoCaves = Request;
				NoCaves.bEnableCaves = false;
				for (int32 Turn = 0; Turn < 3; ++Turn)
				{
					// 0: the skip off, 1: on, 2: the caves off
					const int32 Which = (Index + Pass + Turn) % 3;
					Skip.Set(Which == 1 ? 1 : 0);
					TArray<FVoxelData> Voxels;
					const double Start = FPlatformTime::Seconds();
					bGenerated &= Generator.GenerateChunkCPU(Which == 2 ? NoCaves : Request, Voxels);
					Seconds[Which] += FPlatformTime::Seconds() - Start;
				}
			}
			PassOff.Add(1000.0 * Seconds[0] / Coords.Num());
			PassOn.Add(1000.0 * Seconds[1] / Coords.Num());
			PassNoCaves.Add(1000.0 * Seconds[2] / Coords.Num());
		}
		Skip.Set(1);
		TestTrue(FString::Printf(TEXT("%s: every chunk generated"), Label), bGenerated);
		TestEqual(FString::Printf(TEXT("%s: every chunk is, byte for byte, the chunk with the skip off"), Label), Differ, 0);
		const double MedianOff = Median(PassOff);
		const double MedianOn = Median(PassOn);
		AddInfo(FString::Printf(TEXT("[CaveSkipTiming] %s chunks=%d differ=%d off_ms=%.3f on_ms=%.3f change=%+.2f%% nocaves_ms=%.3f skipped_some=%d skipped_every=%d passes_off=%s passes_on=%s passes_nocaves=%s"),
			Label, Coords.Num(), Differ, MedianOff, MedianOn, MedianOff > 0.0 ? 100.0 * (MedianOn / MedianOff - 1.0) : 0.0, Median(PassNoCaves),
			SkippedSome, SkippedEvery, *JoinPasses(PassOff), *JoinPasses(PassOn), *JoinPasses(PassNoCaves)));
	};

	// Today's caves at 200 m and more: no layer reaches (the 10 ms a chunk the cave survey measured, 91 against 82)
	{
		FHeldWorld World = MakeDemoWorldWithCaves(MakeDemoCaves());
		TimeClass(TEXT("demo_caves_200m"), *World.Config, ChunksAt(*World.Config, 20000.0, 64, 14));
	}
	// The deep draft by depth: the chunk holding the ground, and the chunks 50, 150 and 350 m and more under it
	{
		FHeldWorld World = MakeDemoWorldWithCaves(MakeCavesDeepDraftCaves());
		TimeClass(TEXT("deep_surface"), *World.Config, ChunksAt(*World.Config, 0.0, 16, 28));
		TimeClass(TEXT("deep_50m"), *World.Config, ChunksAt(*World.Config, 5000.0, 16, 28));
		TimeClass(TEXT("deep_150m"), *World.Config, ChunksAt(*World.Config, 15000.0, 16, 28));
		TimeClass(TEXT("deep_350m"), *World.Config, ChunksAt(*World.Config, 35000.0, 16, 28));
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesFloorTest, "VoxelWorlds.Generation.Caves.Floor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesFloorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	// The plane with the deep draft at 200 m, meshed smooth and as a block world
	for (const EMeshingMode Meshing : { EMeshingMode::DualContouring, EMeshingMode::Cubic })
	{
		const FString Name = Meshing == EMeshingMode::Cubic ? TEXT("Block world: ") : TEXT("Smooth world: ");
		FHeldWorld World = MakeFloorWorld(200.0f, nullptr, Meshing);
		UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(Config);
		const double FloorZ = static_cast<double>(Mode->GetWorldBounds().MinZ);
		const double ChunkWorldSize = Config.ChunkSize * static_cast<double>(Config.VoxelSize);
		const int32 Lowest = FMath::FloorToInt32((FloorZ - ChunkWorldSize - Config.WorldOrigin.Z) / ChunkWorldSize);
		AddInfo(Name + FString::Printf(TEXT("Floor: the floor at %.1f, the lowest chunk layer %d"), FloorZ, Lowest));
		TestTrue(Name + TEXT("The world's floor lies 200 m under its lowest ground"), FMath::IsNearlyEqual(FloorZ, -4000.0 - 20000.0, 1.0));

		int32 Chunks = 0;
		int32 Requests = 0;
		int32 UnderVoxels = 0;
		int32 UnderDiffering = 0;
		int32 UnderCarvedWithout = 0;
		int32 WhollyUnder = 0;
		int32 WhollyUnderSkipped = 0;
		int32 OverVoxels = 0;
		int32 OverDiffering = 0;
		int32 OverFieldDiffering = 0;
		int32 OverFlagsOnly = 0;
		int32 FadeVoxels = 0;
		int32 FadeChunksWithAir = 0;
		for (int32 Z = Lowest; Z <= Lowest + 2; ++Z)
		{
			for (int32 Y = 0; Y < 8; ++Y)
			{
				for (int32 X = 0; X < 8; ++X)
				{
					const FIntVector Coord(X, Y, Z);
					const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, Coord);
					Requests += (Request.bCaveFloor && Request.CaveFloorZ == FloorZ) ? 1 : 0;
					FVoxelNoiseGenerationRequest NoFloor = Request;
					NoFloor.bCaveFloor = false;
					Config.bEnableCaves = false;
					const FVoxelNoiseGenerationRequest NoCaves = MakeWorldRequest(Config, Coord);
					Config.bEnableCaves = true;
					TArray<FVoxelData> With;
					TArray<FVoxelData> Without;
					TArray<FVoxelData> Rock;
					Generator.GenerateChunkCPU(Request, With);
					Generator.GenerateChunkCPU(NoFloor, Without);
					Generator.GenerateChunkCPU(NoCaves, Rock);
					if (!TestTrue(Name + TEXT("The three chunks have the same size"), With.Num() == Without.Num() && With.Num() == Rock.Num() && With.Num() > 0))
					{
						continue;
					}
					++Chunks;
					const bool bWhollyUnder = VoxelWorldZ(Request, With.Num() - 1) <= FloorZ;
					if (bWhollyUnder)
					{
						++WhollyUnder;
						WhollyUnderSkipped += FVoxelCPUNoiseGenerator::ComputeCaveLayerSkip(Request).SkipsEveryLayer() ? 1 : 0;
					}
					int32 ChunkFade = 0;
					for (int32 Index = 0; Index < With.Num(); ++Index)
					{
						const double Above = (VoxelWorldZ(Request, Index) - FloorZ) / Config.VoxelSize;
						if (Above <= 0.0)
						{
							++UnderVoxels;
							UnderDiffering += (FMemory::Memcmp(&With[Index], &Rock[Index], sizeof(FVoxelData)) != 0 || !With[Index].IsSolid()) ? 1 : 0;
							UnderCarvedWithout += (Rock[Index].IsSolid() && !Without[Index].IsSolid()) ? 1 : 0;
						}
						else if (Above > VOXELGEN_CAVE_FLOOR_FADE_VOXELS)
						{
							// Over the fade the density, the material and the biome are the floor off's; so are the flags but within
							// the underground classification's reach (2 voxels: ApplyUndergroundClassificationPass flags a solid voxel
							// near cave air) of the fade, whose cave air the floor takes away
							const FVoxelData& A = With[Index];
							const FVoxelData& B = Without[Index];
							const bool bFields = A.Density != B.Density || A.MaterialID != B.MaterialID || A.BiomeID != B.BiomeID;
							const bool bBytes = FMemory::Memcmp(&A, &B, sizeof(FVoxelData)) != 0;
							if (Above > VOXELGEN_CAVE_FLOOR_FADE_VOXELS + 2)
							{
								++OverVoxels;
								OverDiffering += bBytes ? 1 : 0;
							}
							OverFieldDiffering += bFields ? 1 : 0;
							OverFlagsOnly += (bBytes && !bFields) ? 1 : 0;
						}
						else if (Without[Index].Density < With[Index].Density && With[Index].Density < Rock[Index].Density)
						{
							++ChunkFade;
						}
					}
					FadeVoxels += ChunkFade;
					FadeChunksWithAir += (ChunkFade > 0 && HoldsCaveAir(With)) ? 1 : 0;
				}
			}
		}
		AddInfo(Name + FString::Printf(TEXT("Floor: %d chunks; %d voxels at or under the floor (%d the caves carve without the floor), %d differing from the caves off or not solid; %d chunks wholly under it, %d skipping every layer; over the fade (%d voxels) %d voxels whose density, material or biome differ from the floor off and %d whose underground flag alone does; %d voxels more than %d voxels over the floor, %d differing in a byte; %d voxels in the fade (in %d chunks with cave air)"),
			Chunks, UnderVoxels, UnderCarvedWithout, UnderDiffering, WhollyUnder, WhollyUnderSkipped, VOXELGEN_CAVE_FLOOR_FADE_VOXELS, OverFieldDiffering, OverFlagsOnly,
			OverVoxels, VOXELGEN_CAVE_FLOOR_FADE_VOXELS + 2, OverDiffering, FadeVoxels, FadeChunksWithAir));
		TestEqual(Name + TEXT("192 chunks"), Chunks, 192);
		TestEqual(Name + TEXT("Every request carries the world's floor"), Requests, 192);
		TestTrue(Name + TEXT("Without the floor the caves carve at or under it (non-vacuous)"), UnderCarvedWithout > 0);
		TestEqual(Name + TEXT("At and under the floor every voxel is solid, the voxel of the caves off"), UnderDiffering, 0);
		TestTrue(Name + TEXT("Some chunk lies wholly under the floor"), WhollyUnder >= 64);
		TestEqual(Name + TEXT("Every chunk wholly under the floor skips every cave layer"), WhollyUnderSkipped, WhollyUnder);
		TestTrue(Name + TEXT("Voxels more than the fade and the classification's reach over the floor are compared"), OverVoxels > 0);
		TestEqual(Name + TEXT("Over the fade every voxel's density, material and biome are the floor off's"), OverFieldDiffering, 0);
		TestEqual(Name + TEXT("More than the fade and the classification's reach over the floor every voxel is, byte for byte, the floor off's"), OverDiffering, 0);
		TestTrue(Name + TEXT("The fade holds voxels between the caves' density and the rock's (non-vacuous)"), FadeVoxels > 0);
	}

	// The same window under a sea (the water level at 0, so the floor lies under the water wherever the ground is under the
	// sea) with an underwater minimum depth of 260 voxels: more than the fade and the classification's reach over the floor
	// every voxel is, byte for byte, the same world's with the floor off. CPU only.
	{
		FHeldWorld World = MakeFloorWorld(200.0f);
		UVoxelWorldConfiguration& Config = *World.Config;
		Config.bEnableWaterLevel = true;
		Config.WaterLevel = 0.0f;
		Config.CaveConfiguration->UnderwaterMinDepth = 260.0f;
		const double FloorZ = FVoxelWorldModeFactory::Create(Config)->GetFloorZ();
		const double ChunkWorldSize = Config.ChunkSize * static_cast<double>(Config.VoxelSize);
		const int32 Lowest = FMath::FloorToInt32((FloorZ - ChunkWorldSize - Config.WorldOrigin.Z) / ChunkWorldSize);
		int32 OverVoxels = 0;
		int32 OverDiffering = 0;
		int32 SeaChanged = 0;
		for (int32 Z = Lowest; Z <= Lowest + 2; ++Z)
		{
			for (int32 Y = 0; Y < 8; ++Y)
			{
				for (int32 X = 0; X < 8; ++X)
				{
					const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, FIntVector(X, Y, Z));
					FVoxelNoiseGenerationRequest NoFloor = Request;
					NoFloor.bCaveFloor = false;
					Config.bEnableWaterLevel = false;
					FVoxelNoiseGenerationRequest Dry = MakeWorldRequest(Config, FIntVector(X, Y, Z));
					Config.bEnableWaterLevel = true;
					Dry.bCaveFloor = false;
					TArray<FVoxelData> With;
					TArray<FVoxelData> Without;
					TArray<FVoxelData> DryWithout;
					Generator.GenerateChunkCPU(Request, With);
					Generator.GenerateChunkCPU(NoFloor, Without);
					Generator.GenerateChunkCPU(Dry, DryWithout);
					for (int32 Index = 0; Index < With.Num() && Index < Without.Num() && Index < DryWithout.Num(); ++Index)
					{
						const double Above = (VoxelWorldZ(Request, Index) - FloorZ) / Config.VoxelSize;
						if (Above > VOXELGEN_CAVE_FLOOR_FADE_VOXELS + 2)
						{
							++OverVoxels;
							OverDiffering += FMemory::Memcmp(&With[Index], &Without[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
							SeaChanged += FMemory::Memcmp(&Without[Index], &DryWithout[Index], sizeof(FVoxelData)) != 0 ? 1 : 0;
						}
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("Floor under a sea: %d voxels more than %d voxels over the floor, %d differing in a byte from the floor off; the sea changes %d of them"),
			OverVoxels, VOXELGEN_CAVE_FLOOR_FADE_VOXELS + 2, OverDiffering, SeaChanged));
		TestTrue(TEXT("Floor under a sea: voxels more than the fade and the classification's reach over the floor are compared"), OverVoxels > 0);
		TestTrue(TEXT("Floor under a sea: the sea changes voxels over the fade (non-vacuous)"), SeaChanged > 0);
		TestEqual(TEXT("Floor under a sea: more than the fade and the classification's reach over the floor every voxel is, byte for byte, the floor off's"),
			OverDiffering, 0);
	}

	// The same window with the entrances on, the world's own store: nothing at or under the floor is carved
	{
		FHeldWorld World = MakeFloorWorld(200.0f, MakeEntranceCaves());
		UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(Config);
		TestTrue(TEXT("The floor world with entrances makes a store"), Store.IsValid());
		if (Store.IsValid())
		{
			const FVoxelCaveEntranceContext Context = MakeEntranceContext(Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(Config));
			const double FloorZ = static_cast<double>(Context.FloorZ);
			const double ChunkWorldSize = Config.ChunkSize * static_cast<double>(Config.VoxelSize);
			const int32 Lowest = FMath::FloorToInt32((FloorZ - ChunkWorldSize - Config.WorldOrigin.Z) / ChunkWorldSize);
			int32 Carved = 0;
			int32 Under = 0;
			for (int32 Z = Lowest; Z <= Lowest + 2; ++Z)
			{
				for (int32 Y = 0; Y < 8; ++Y)
				{
					for (int32 X = 0; X < 8; ++X)
					{
						FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, FIntVector(X, Y, Z));
						Config.bEnableCaves = false;
						const FVoxelNoiseGenerationRequest NoCaves = MakeWorldRequest(Config, FIntVector(X, Y, Z));
						Config.bEnableCaves = true;
						StoreCellsInReach(*Store, Context, Request);
						Request.CaveEntrances = Store;
						TArray<FVoxelData> With;
						TArray<FVoxelData> Rock;
						Generator.GenerateChunkCPU(Request, With);
						Generator.GenerateChunkCPU(NoCaves, Rock);
						for (int32 Index = 0; Index < With.Num() && Index < Rock.Num(); ++Index)
						{
							const bool bCarved = FMemory::Memcmp(&With[Index], &Rock[Index], sizeof(FVoxelData)) != 0 || !With[Index].IsSolid();
							Carved += bCarved ? 1 : 0;
							Under += (bCarved && VoxelWorldZ(Request, Index) <= FloorZ) ? 1 : 0;
						}
					}
				}
			}
			AddInfo(FString::Printf(TEXT("Floor with the entrances on: %d voxels carved in the window, %d of them at or under the floor"), Carved, Under));
			TestTrue(TEXT("Floor with the entrances on: the window is carved over the floor"), Carved > 0);
			TestEqual(TEXT("Floor with the entrances on: nothing at or under the floor is carved"), Under, 0);
		}
	}

	// The tube's clip: the entrance world's store, a floor half the tube's radius under an arrival (the walk lets a tunnel
	// end there: it drops one only when a point of its axis is under the floor)
	{
		FHeldWorld World = MakeEntranceWorld();
		const UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(Config);
		TestTrue(TEXT("The entrance world makes a store"), Store.IsValid());
		if (Store.IsValid())
		{
			const FVoxelCaveEntranceContext Context = MakeEntranceContext(Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(Config));
			const double R = 0.5 * Context.Settings.Width;
			const double ChunkWorldSize = Config.ChunkSize * static_cast<double>(Config.VoxelSize);
			int32 Sites = 0;
			int32 Found = 0;
			int32 TubeUnderWithout = 0;
			int32 TubeUnderWith = 0;
			int32 TubeOverWith = 0;
			for (int32 Y = -3; Y <= 2 && Found < 3; ++Y)
			{
				for (int32 X = -3; X <= 2 && Found < 3; ++X)
				{
					const TSharedRef<const FVoxelCaveEntranceCell> Cell = Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(X, Y)));
					if (!Cell->bHasSite)
					{
						continue;
					}
					++Sites;
					const FVector Chunk = (Cell->Site.Arrival - Config.WorldOrigin) / ChunkWorldSize;
					FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config,
						FIntVector(FMath::FloorToInt32(Chunk.X), FMath::FloorToInt32(Chunk.Y), FMath::FloorToInt32(Chunk.Z)));
					StoreCellsInReach(*Store, Context, Request);
					Request.bCaveFloor = true;
					Request.CaveFloorZ = Cell->Site.Arrival.Z - 0.5 * R;
					FVoxelNoiseGenerationRequest NoStore = Request;
					Request.CaveEntrances = Store;
					FVoxelNoiseGenerationRequest Unclipped = Request;
					Unclipped.bCaveFloor = false;
					FVoxelNoiseGenerationRequest UnclippedNoStore = NoStore;
					UnclippedNoStore.bCaveFloor = false;
					TArray<FVoxelData> With;
					TArray<FVoxelData> Without;
					TArray<FVoxelData> UnclippedWith;
					TArray<FVoxelData> UnclippedWithout;
					Generator.GenerateChunkCPU(Request, With);
					Generator.GenerateChunkCPU(NoStore, Without);
					Generator.GenerateChunkCPU(Unclipped, UnclippedWith);
					Generator.GenerateChunkCPU(UnclippedNoStore, UnclippedWithout);
					int32 UnderWithout = 0;
					int32 UnderWith = 0;
					int32 OverWith = 0;
					for (int32 Index = 0; Index < With.Num() && Index < Without.Num() && Index < UnclippedWith.Num() && Index < UnclippedWithout.Num(); ++Index)
					{
						const bool bUnder = VoxelWorldZ(Request, Index) <= Request.CaveFloorZ;
						const bool bTube = Without[Index].IsSolid() && !With[Index].IsSolid();
						UnderWithout += (bUnder && UnclippedWithout[Index].IsSolid() && !UnclippedWith[Index].IsSolid()) ? 1 : 0;
						UnderWith += (bUnder && bTube) ? 1 : 0;
						OverWith += (!bUnder && bTube) ? 1 : 0;
					}
					if (UnderWithout > 0)
					{
						++Found;
						TubeUnderWithout += UnderWithout;
						TubeUnderWith += UnderWith;
						TubeOverWith += OverWith;
					}
				}
			}
			AddInfo(FString::Printf(TEXT("Floor under a tube: %d sites, %d arrivals where the tube without the clip carves under the floor (%d voxels); with the clip %d voxels under it and %d over it"),
				Sites, Found, TubeUnderWithout, TubeUnderWith, TubeOverWith));
			TestTrue(TEXT("Floor under a tube: an arrival where the tube without the clip carves under the floor (non-vacuous)"), Found > 0);
			TestEqual(TEXT("Floor under a tube: with the clip the tube carves nothing at or under the floor"), TubeUnderWith, 0);
			TestTrue(TEXT("Floor under a tube: with the clip the tube still carves over the floor"), TubeOverWith > 0);
		}
	}

	// An underground depth of 0: no floor on the requests, and the chunks at the world's lowest ground are those of the
	// 200 m world with the floor off
	{
		FHeldWorld Flat = MakeFloorWorld(0.0f);
		FHeldWorld Deep = MakeFloorWorld(200.0f);
		const double ChunkWorldSize = Flat.Config->ChunkSize * static_cast<double>(Flat.Config->VoxelSize);
		const int32 Layer = FMath::FloorToInt32((-4000.0 - Flat.Config->WorldOrigin.Z) / ChunkWorldSize);
		int32 NoFloor = 0;
		int32 Differing = 0;
		int32 WithAir = 0;
		for (int32 X = 0; X < 4; ++X)
		{
			const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(*Flat.Config, FIntVector(X, 0, Layer));
			NoFloor += (!Request.bCaveFloor && Request.CaveFloorZ == 0.0) ? 1 : 0;
			FVoxelNoiseGenerationRequest Base = MakeWorldRequest(*Deep.Config, FIntVector(X, 0, Layer));
			Base.bCaveFloor = false;
			Base.CaveFloorZ = 0.0;
			TArray<FVoxelData> A;
			TArray<FVoxelData> B;
			Generator.GenerateChunkCPU(Request, A);
			Generator.GenerateChunkCPU(Base, B);
			Differing += (A.Num() != B.Num() || (A.Num() > 0 && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) != 0)) ? 1 : 0;
			WithAir += HoldsCaveAir(A) ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("Floor at depth 0: 4 chunks at layer %d, %d without a floor, %d differing from the floor off, %d with cave air"), Layer, NoFloor, Differing, WithAir));
		TestEqual(TEXT("Depth 0: no request carries a floor"), NoFloor, 4);
		TestEqual(TEXT("Depth 0: every chunk is the chunk with the floor off"), Differing, 0);
		TestTrue(TEXT("Depth 0: the compared chunks hold cave air (non-vacuous)"), WithAir > 0);
	}

	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesFloorReaderTest, "VoxelWorlds.Generation.Caves.FloorReader",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesFloorReaderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;
	for (const EMeshingMode Meshing : { EMeshingMode::DualContouring, EMeshingMode::Cubic })
	{
		const FString Name = Meshing == EMeshingMode::Cubic ? TEXT("Block world: ") : TEXT("Smooth world: ");
		FHeldWorld World = MakeFloorWorld(200.0f, nullptr, Meshing);
		const UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(Config);
		const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(Config);
		const double FloorZ = static_cast<double>(Mode->GetWorldBounds().MinZ);
		const double ChunkWorldSize = Config.ChunkSize * static_cast<double>(Config.VoxelSize);
		const int32 Lowest = FMath::FloorToInt32((FloorZ - ChunkWorldSize - Config.WorldOrigin.Z) / ChunkWorldSize);
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();

		// The voxels from two under the floor to ten over it in the window's chunks: first those the floor changes, then the rest
		struct FPoint
		{
			FVector Position;
			FVoxelData Voxel;
			bool bChanged;
		};
		TArray<FPoint> Changed;
		TArray<FPoint> Unchanged;
		for (int32 Z = Lowest; Z <= Lowest + 2; ++Z)
		{
			for (int32 Y = 0; Y < 8; ++Y)
			{
				for (int32 X = 0; X < 8; ++X)
				{
					const FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Config, FIntVector(X, Y, Z));
					FVoxelNoiseGenerationRequest NoFloor = Request;
					NoFloor.bCaveFloor = false;
					TArray<FVoxelData> With;
					TArray<FVoxelData> Without;
					Generator.GenerateChunkCPU(Request, With);
					Generator.GenerateChunkCPU(NoFloor, Without);
					const FVector Origin = Request.GetChunkWorldPosition();
					const int32 N = Request.ChunkSize;
					for (int32 Index = 0; Index < With.Num() && Index < Without.Num(); ++Index)
					{
						const FVector Position = Origin + FVector(Index % N, (Index / N) % N, Index / (N * N)) * Request.VoxelSize;
						const double Above = (Position.Z - FloorZ) / Request.VoxelSize;
						if (Above < -2.0 || Above > 10.0)
						{
							continue;
						}
						const bool bChanged = With[Index].Density != Without[Index].Density;
						(bChanged ? Changed : Unchanged).Add({ Position, With[Index], bChanged });
					}
				}
			}
		}
		Generator.Shutdown();

		TArray<FPoint> Points;
		auto Take = [&Points](const TArray<FPoint>& From, int32 Count)
		{
			const double Stride = From.Num() > 0 ? static_cast<double>(From.Num()) / FMath::Max(Count, 1) : 0.0;
			for (int32 Probe = 0; Probe < Count && Probe < From.Num(); ++Probe)
			{
				Points.Add(From[FMath::Min(FMath::FloorToInt32(Probe * Stride), From.Num() - 1)]);
			}
		};
		Take(Changed, FMath::Min(400, Changed.Num()));
		Take(Unchanged, 500 - Points.Num());

		int32 Agree = 0;
		int32 Disagree = 0;
		int32 ChangedRead = 0;
		int32 DensityDiffering = 0;
		for (const FPoint& Point : Points)
		{
			const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(*Mode, Point.Position, Config.VoxelSize, Config.NoiseParams, nullptr,
				Config.CaveConfiguration.Get(), Water, false, 0);
			const bool bSame = Read.IsSolid() == Point.Voxel.IsSolid();
			Agree += bSame ? 1 : 0;
			ChangedRead += Point.bChanged ? 1 : 0;
			DensityDiffering += Read.Density != Point.Voxel.Density ? 1 : 0;
			if (!bSame && Disagree++ < 10)
			{
				AddError(Name + FString::Printf(TEXT("FloorReader: at %s (%.2f voxels over the floor) the reader reads density %d, the chunk %d"),
					*Point.Position.ToString(), (Point.Position.Z - FloorZ) / Config.VoxelSize, Read.Density, Point.Voxel.Density));
			}
		}
		AddInfo(Name + FString::Printf(TEXT("FloorReader: %d points (%d where the floor changes the chunk, of %d such voxels in the band); solid and air agree at %d; densities differ at %d"),
			Points.Num(), ChangedRead, Changed.Num(), Agree, DensityDiffering));
		TestEqual(Name + TEXT("500 points"), Points.Num(), 500);
		TestTrue(Name + TEXT("At least 100 points where the floor changes the chunk (non-vacuous)"), ChangedRead >= 100);
		TestEqual(Name + TEXT("The reader and the chunk agree on solid and air at every point"), Agree, Points.Num());
		TestEqual(Name + TEXT("The reader and the chunk agree on the density at every point"), DensityDiffering, 0);

		// The reader's cost a call on the floor world against the same world at a depth of 0, at the points 20 voxels over these
		// (more than the fade over the floor, so both worlds carve alike there and differ only in what the floor costs): five
		// passes, each point read on both worlds in turn (the first of the two alternating by point); the median pass logged,
		// with the world bounds' cost a call on the floor world's mode. No assertion on a time. The smooth plane alone.
		if (Meshing == EMeshingMode::DualContouring)
		{
			FHeldWorld Flat = MakeFloorWorld(0.0f);
			const TSharedRef<IVoxelWorldMode> FlatMode = FVoxelWorldModeFactory::Create(*Flat.Config);
			const FVoxelWaterLevels FlatWater = FVoxelWaterLevels::FromConfig(*Flat.Config);
			const FVector Lift(0.0, 0.0, 20.0 * Config.VoxelSize);
			TArray<double> PassFloor;
			TArray<double> PassFlat;
			TArray<double> PassBounds;
			int32 ReadsDiffering = 0;
			for (int32 Pass = 0; Pass < 5; ++Pass)
			{
				uint64 Cycles[2] = {};
				for (int32 Index = 0; Index < Points.Num(); ++Index)
				{
					uint8 Density[2] = {};
					for (int32 Turn = 0; Turn < 2; ++Turn)
					{
						const bool bFloor = ((Index + Pass) & 1) == Turn;
						const uint64 Start = FPlatformTime::Cycles64();
						const FVoxelData Read = bFloor
							? FVoxelSurfaceQuery::GenerateVoxelAt(*Mode, Points[Index].Position + Lift, Config.VoxelSize, Config.NoiseParams, nullptr,
								Config.CaveConfiguration.Get(), Water, false, 0)
							: FVoxelSurfaceQuery::GenerateVoxelAt(*FlatMode, Points[Index].Position + Lift, Flat.Config->VoxelSize, Flat.Config->NoiseParams,
								nullptr, Flat.Config->CaveConfiguration.Get(), FlatWater, false, 0);
						Cycles[bFloor ? 1 : 0] += FPlatformTime::Cycles64() - Start;
						Density[bFloor ? 1 : 0] = Read.Density;
					}
					ReadsDiffering += (Pass == 0 && Density[0] != Density[1]) ? 1 : 0;
				}
				PassFlat.Add(1.0e6 * FPlatformTime::ToSeconds64(Cycles[0]) / FMath::Max(Points.Num(), 1));
				PassFloor.Add(1.0e6 * FPlatformTime::ToSeconds64(Cycles[1]) / FMath::Max(Points.Num(), 1));
				const uint64 Start = FPlatformTime::Cycles64();
				double Sum = 0.0;
				for (int32 Call = 0; Call < 1000; ++Call)
				{
					Sum += static_cast<double>(Mode->GetWorldBounds().MinZ);
				}
				PassBounds.Add(1.0e6 * FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Start) / 1000.0 + 0.0 * Sum);
			}
			PassFlat.Sort();
			PassFloor.Sort();
			PassBounds.Sort();
			const double FlatUs = PassFlat[PassFlat.Num() / 2];
			const double FloorUs = PassFloor[PassFloor.Num() / 2];
			AddInfo(FString::Printf(TEXT("[FloorReaderTiming] points=%d reads_differing=%d depth0_us=%.3f depth200_us=%.3f change=%+.2f%% world_bounds_us=%.3f"),
				Points.Num(), ReadsDiffering, FlatUs, FloorUs, FlatUs > 0.0 ? 100.0 * (FloorUs / FlatUs - 1.0) : 0.0, PassBounds[PassBounds.Num() / 2]));
		}
	}

	// The same on VoxelDemo's terrain with its biomes (whose bounds scan the biomes' baked curves) and the deep draft's
	// caves, at depths of 0 and 200 m: 500 points 50 m under the ground over 1 km either way
	{
		FHeldWorld Demo = MakeDemoWorldWithCaves(MakeCavesDeepDraftCaves());
		UVoxelWorldConfiguration& DemoConfig = *Demo.Config;
		DemoConfig.UndergroundDepth = 0.0f;
		const TSharedRef<IVoxelWorldMode> DemoFlat = FVoxelWorldModeFactory::Create(DemoConfig);
		DemoConfig.UndergroundDepth = 200.0f;
		const TSharedRef<IVoxelWorldMode> DemoFloor = FVoxelWorldModeFactory::Create(DemoConfig);
		const FVoxelWaterLevels DemoWater = FVoxelWaterLevels::FromConfig(DemoConfig);
		FRandomStream Random(9133);
		TArray<FVector> DemoPoints;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			const FVector Column(DemoConfig.WorldOrigin.X + Random.FRandRange(-100000.0f, 100000.0f),
				DemoConfig.WorldOrigin.Y + Random.FRandRange(-100000.0f, 100000.0f), 0.0);
			const double Height = DemoFlat->GetSurfacePoint(Column, DemoConfig.NoiseParams).Position.Z;
			DemoPoints.Add(FVector(Column.X, Column.Y, Height - 5000.0));
		}
		TArray<double> PassFloor;
		TArray<double> PassFlat;
		TArray<double> PassBounds;
		for (int32 Pass = 0; Pass < 5; ++Pass)
		{
			uint64 Cycles[2] = {};
			for (int32 Index = 0; Index < DemoPoints.Num(); ++Index)
			{
				for (int32 Turn = 0; Turn < 2; ++Turn)
				{
					const bool bFloor = ((Index + Pass) & 1) == Turn;
					const uint64 Start = FPlatformTime::Cycles64();
					const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(bFloor ? *DemoFloor : *DemoFlat, DemoPoints[Index], DemoConfig.VoxelSize,
						DemoConfig.NoiseParams, nullptr, DemoConfig.CaveConfiguration.Get(), DemoWater, DemoConfig.bEnableBiomes, -1);
					Cycles[bFloor ? 1 : 0] += FPlatformTime::Cycles64() - Start;
					(void)Read;
				}
			}
			PassFlat.Add(1.0e6 * FPlatformTime::ToSeconds64(Cycles[0]) / DemoPoints.Num());
			PassFloor.Add(1.0e6 * FPlatformTime::ToSeconds64(Cycles[1]) / DemoPoints.Num());
			const uint64 Start = FPlatformTime::Cycles64();
			double Sum = 0.0;
			for (int32 Call = 0; Call < 1000; ++Call)
			{
				Sum += static_cast<double>(DemoFloor->GetWorldBounds().MinZ);
			}
			PassBounds.Add(1.0e6 * FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Start) / 1000.0 + 0.0 * Sum);
		}
		PassFlat.Sort();
		PassFloor.Sort();
		PassBounds.Sort();
		const double FlatUs = PassFlat[PassFlat.Num() / 2];
		const double FloorUs = PassFloor[PassFloor.Num() / 2];
		AddInfo(FString::Printf(TEXT("[FloorReaderTiming] demo points=%d depth0_us=%.3f depth200_us=%.3f change=%+.2f%% world_bounds_us=%.3f"),
			DemoPoints.Num(), FlatUs, FloorUs, FlatUs > 0.0 ? 100.0 * (FloorUs / FlatUs - 1.0) : 0.0, PassBounds[PassBounds.Num() / 2]));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesBlockDepthKeepsGroundTest, "VoxelWorlds.Generation.Caves.BlockDepthKeepsGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesBlockDepthKeepsGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveRulesTests;
	FHeldWorld Flat = MakeFloorWorld(0.0f, nullptr, EMeshingMode::Cubic);
	FHeldWorld Deep = MakeFloorWorld(200.0f, nullptr, EMeshingMode::Cubic);
	Flat.Config->bEnableCaves = false;
	Deep.Config->bEnableCaves = false;

	// The depth is taken (or the comparison is of a world with itself): the bound is lower by it, the ground's is not
	const TSharedRef<IVoxelWorldMode> FlatMode = FVoxelWorldModeFactory::Create(*Flat.Config);
	const TSharedRef<IVoxelWorldMode> DeepMode = FVoxelWorldModeFactory::Create(*Deep.Config);
	const FVoxelWorldBounds FlatBounds = FlatMode->GetWorldBounds();
	TestEqual(TEXT("The block world at 200 m has its bound 20,000 uu under the one at 0 (non-vacuous)"),
		static_cast<double>(FlatBounds.MinZ) - DeepMode->GetWorldBounds().MinZ, 20000.0, 0.05);
	TestEqual(TEXT("The lowest ground is the one at 0"), DeepMode->GetSurfaceMinZ(), FlatMode->GetSurfaceMinZ());

	// Every layer from the highest ground's to the one that holds the depth-0 bound
	const int32 Lowest = GetChunkLayerAt(*Flat.Config, FlatBounds.MinZ);
	const int32 Highest = GetChunkLayerAt(*Flat.Config, FlatBounds.MaxZ);
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int32 Chunks = 0;
	int32 Voxels = 0;
	int32 Floors = 0;
	int32 SurfaceChunks = 0;
	int32 Differing = 0;
	FString SurfaceCoords;
	for (int32 Z = Highest; Z >= Lowest; --Z)
	{
		for (int32 Y = 0; Y < 4; ++Y)
		{
			for (int32 X = 0; X < 4; ++X)
			{
				const FIntVector Coord(X, Y, Z);
				const FVoxelNoiseGenerationRequest FlatRequest = MakeWorldRequest(*Flat.Config, Coord);
				const FVoxelNoiseGenerationRequest DeepRequest = MakeWorldRequest(*Deep.Config, Coord);
				Floors += (DeepRequest.bCaveFloor && !FlatRequest.bCaveFloor) ? 1 : 0;
				TArray<FVoxelData> A;
				TArray<FVoxelData> B;
				Generator.GenerateChunkCPU(FlatRequest, A);
				Generator.GenerateChunkCPU(DeepRequest, B);
				if (!TestTrue(TEXT("The two chunks have the same size"), A.Num() == B.Num() && A.Num() > 0))
				{
					continue;
				}
				++Chunks;
				Voxels += A.Num();
				Differing += FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) != 0 ? 1 : 0;
				const int32 Solid = Algo::CountIf(A, [](const FVoxelData& Voxel) { return Voxel.IsSolid(); });
				if (Solid > 0 && Solid < A.Num())
				{
					++SurfaceChunks;
					SurfaceCoords += FString::Printf(TEXT(" (%d,%d,%d)"), X, Y, Z);
				}
			}
		}
	}
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("Block depth: chunks (0..3, 0..3, %d..%d), %d compared (%d voxels), %d differing; %d hold solid and air:%s"),
		Lowest, Highest, Chunks, Voxels, Differing, SurfaceChunks, *SurfaceCoords));
	TestEqual(TEXT("Every chunk of the columns is compared"), Chunks, 16 * (Highest - Lowest + 1));
	TestEqual(TEXT("Every request at 200 m carries a floor and none at 0"), Floors, Chunks);
	TestTrue(TEXT("The surface crosses at least as many chunks as there are columns (non-vacuous)"), SurfaceChunks >= 16);
	TestEqual(TEXT("Every chunk at 200 m is, byte for byte, the chunk at 0"), Differing, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
