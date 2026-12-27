// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/IConsoleManager.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelGenerationShared.ush"
#include "VoxelNoiseTypes.h"
#include "VoxelData.h"
#include "VoxelSeaSurface.h"
#include "VoxelWaterLevels.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelConditioningLine.h"
#include "VoxelValleyNetwork.h"
#include "VoxelChunkValleySegments.h"
#include "InfinitePlaneWorldMode.h"
#include "IVoxelWorldMode.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

/**
 * The generation requests that the GPU-vs-CPU parity tests (VoxelNoiseGeneratorTests.cpp) and the generation digest
 * (VoxelGenerationDigestTests.cpp, VoxelWorlds.Generation.Digest) share. Each builder makes the request a parity test
 * made inline before, statement for statement: the parity tests' recorded lines and the digest's CRCs both rest on
 * them, so a value changed here changes both. A configuration builder returns its object rooted (AddToRoot), as the
 * parity tests made it; the caller removes it from the root. FHeldRequest does that for the digest's cases.
 */
namespace VoxelGenerationTestRequests
{
	/**
	 * A request with the configuration objects it points at, each rooted while the holder lives and removed from the
	 * root when it goes. Move-only, so one holder removes each object once. A request whose shared data (water levels,
	 * a valley network) is held by its own shared pointers needs nothing more.
	 */
	struct FHeldRequest
	{
		/** The request, ready for GenerateChunkCPU. */
		FVoxelNoiseGenerationRequest Request;
		/** The rooted objects the request points at. */
		TArray<UObject*> Rooted;

		FHeldRequest() = default;
		FHeldRequest(const FHeldRequest&) = delete;
		FHeldRequest& operator=(const FHeldRequest&) = delete;
		FHeldRequest(FHeldRequest&& Other)
			: Request(MoveTemp(Other.Request)), Rooted(MoveTemp(Other.Rooted))
		{
			Other.Rooted.Reset();
		}
		FHeldRequest& operator=(FHeldRequest&&) = delete;
		~FHeldRequest()
		{
			for (UObject* Object : Rooted)
			{
				if (Object)
				{
					Object->RemoveFromRoot();
				}
			}
		}

		/**
		 * Takes over an object a builder rooted.
		 * @param Object A rooted object the request points at
		 * @return The same object
		 */
		template<typename T>
		T* Hold(T* Object)
		{
			Rooted.Add(Object);
			return Object;
		}
	};

	/**
	 * The default biomes the parity tests use (Plains, Forest, Mountain, Ocean), GPU data built.
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeDefaultParityBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		BiomeConfig->BuildGpuData();
		return BiomeConfig;
	}

	// ---- GPUvsCPUMaterialParity ----

	/**
	 * GPUvsCPUMaterialParity's biomes: the defaults, a height material rule and a global ore vein.
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeMaterialParityBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults(); // Plains / Forest / Mountain / Ocean

		// Height rule: exercise ApplyHeightMaterialRules (snow-like override above a height, on the surface).
		BiomeConfig->bEnableHeightMaterials = true;
		BiomeConfig->HeightMaterialRules.Empty();
		{
			FHeightMaterialRule Rule;
			Rule.MinHeight = 2500.0f; Rule.MaxHeight = MAX_FLT; Rule.MaterialID = 6;
			Rule.bSurfaceOnly = true; Rule.MaxDepthBelowSurface = 2.0f; Rule.Priority = 10;
			BiomeConfig->HeightMaterialRules.Add(Rule);
		}

		// Global ore vein (Rarity 1.0 so the precision-sensitive rarity hash is not exercised).
		BiomeConfig->bEnableOreVeins = true;
		BiomeConfig->GlobalOreVeins.Empty();
		{
			FOreVeinConfig Ore;
			Ore.Name = TEXT("Iron"); Ore.MaterialID = 8; Ore.MinDepth = 12.0f; Ore.MaxDepth = 0.0f;
			Ore.Shape = EOreVeinShape::Blob; Ore.Frequency = 0.02f; Ore.Threshold = 0.55f;
			Ore.SeedOffset = 111; Ore.Rarity = 1.0f; Ore.Priority = 0;
			BiomeConfig->GlobalOreVeins.Add(Ore);
		}
		BiomeConfig->BuildGpuData(); // bake GPU arrays (also triggers the sort/index cache rebuilds it needs)
		return BiomeConfig;
	}

	/**
	 * GPUvsCPUMaterialParity's request: an InfinitePlane chunk (3, 1, 0) of 16 voxels of 100, biomes on, and a
	 * conditioning zone overlapping the chunk.
	 * @param BiomeConfig The biomes (MakeMaterialParityBiomes)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeMaterialParityRequest(UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(3, 1, 0);
		Request.ChunkSize = 16;
		Request.VoxelSize = 100.0f;
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0025f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 4000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		// Conditioning zone overlapping the chunk (exercise the GPU height-flatten before the SDF).
		Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(4800.0, 1600.0), 800.0f, 1200.0f, 500.0f, 1.0f));
		return Request;
	}

	// ---- GPUvsCPUIslandBowlParity ----

	/**
	 * GPUvsCPUIslandBowlParity's biomes: the defaults with continentalness on and non-trivial curves.
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeIslandBowlParityBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();

		// Enable continentalness (internal oceans/mountains) so we exercise the continentalness->height +
		// island-falloff composition. Give it non-trivial curves so the modulation is meaningful.
		BiomeConfig->bEnableContinentalness = true;
		if (FRichCurve* HC = BiomeConfig->ContinentalnessHeightCurve.GetRichCurve())
		{
			HC->Reset(); HC->AddKey(-1.0f, -2000.0f); HC->AddKey(0.0f, 0.0f); HC->AddKey(1.0f, 1000.0f);
		}
		if (FRichCurve* SC = BiomeConfig->ContinentalnessHeightScaleCurve.GetRichCurve())
		{
			SC->Reset(); SC->AddKey(-1.0f, 0.3f); SC->AddKey(1.0f, 1.0f);
		}
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
		return BiomeConfig;
	}

	/**
	 * GPUvsCPUIslandBowlParity's first request: an IslandBowl chunk (2, 0, 0) on a circular island's smooth falloff edge.
	 * @param BiomeConfig The biomes (MakeIslandBowlParityBiomes)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeIslandBowlParityRequest(UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(2, 0, 0);
		Request.ChunkSize = 16;
		Request.VoxelSize = 100.0f;
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0025f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::IslandBowl;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 3000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		// Circular island whose falloff edge (radius 3500 + falloff 1500) crosses the test chunk (world ~3200-4800).
		Request.IslandParams.Shape = EIslandShape::Circular;
		Request.IslandParams.IslandRadius = 3500.0f;
		Request.IslandParams.SizeY = 3500.0f;
		Request.IslandParams.FalloffWidth = 1500.0f;
		Request.IslandParams.FalloffType = EIslandFalloffType::Smooth;
		Request.IslandParams.CenterX = 0.0f;
		Request.IslandParams.CenterY = 0.0f;
		Request.IslandParams.EdgeHeight = -1000.0f;
		return Request;
	}

	// ---- GPUvsCPUCavesParity ----

	/**
	 * GPUvsCPUCavesParity's caves: one cheese and one tunnel layer, the cave-wall override on, no biome overrides and no
	 * underwater minimum depth.
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeCavesParityCaves()
	{
		// Global cave config: one cheese + one tunnel (spaghetti) layer, cave-wall override on. First no biome
		// overrides and no underwater minimum depth: the core carving path.
		UVoxelCaveConfiguration* CaveConfig = NewObject<UVoxelCaveConfiguration>();
		CaveConfig->AddToRoot();
		CaveConfig->bEnableCaves = true;
		CaveConfig->BiomeOverrides.Empty();     // GetBiomeCaveScale() == 1.0, GetBiomeMinDepthOverride() == -1
		CaveConfig->UnderwaterMinDepth = 0.0f;
		CaveConfig->bOverrideCaveWallMaterial = true;
		CaveConfig->CaveWallMaterialID = 2;
		CaveConfig->CaveWallMaterialMinDepth = 8.0f;
		CaveConfig->CaveLayers.Empty();
		{
			FCaveLayerConfig Cheese;
			Cheese.bEnabled = true;
			Cheese.CaveType = ECaveType::Cheese;
			Cheese.SeedOffset = 1234;
			Cheese.Frequency = 0.010f; Cheese.Octaves = 3; Cheese.Persistence = 0.5f; Cheese.Lacunarity = 2.0f;
			Cheese.Threshold = 0.30f; Cheese.CarveStrength = 1.0f; Cheese.CarveFalloff = 0.25f;
			Cheese.MinDepth = 4.0f; Cheese.MaxDepth = 0.0f; Cheese.DepthFadeWidth = 4.0f; Cheese.VerticalScale = 0.6f;
			CaveConfig->CaveLayers.Add(Cheese);

			FCaveLayerConfig Tunnel;
			Tunnel.bEnabled = true;
			Tunnel.CaveType = ECaveType::Spaghetti;
			Tunnel.SeedOffset = 5678;
			Tunnel.Frequency = 0.012f; Tunnel.Octaves = 3; Tunnel.Persistence = 0.5f; Tunnel.Lacunarity = 2.0f;
			Tunnel.Threshold = 0.30f; Tunnel.CarveStrength = 1.0f; Tunnel.CarveFalloff = 0.20f;
			Tunnel.MinDepth = 4.0f; Tunnel.MaxDepth = 0.0f; Tunnel.DepthFadeWidth = 4.0f; Tunnel.VerticalScale = 0.7f;
			Tunnel.SecondNoiseSeedOffset = 7777; Tunnel.SecondNoiseFrequencyScale = 1.2f;
			CaveConfig->CaveLayers.Add(Tunnel);
		}
		return CaveConfig;
	}

	/** The index in MakeCavesFiveLayersCaves' CaveLayers of its fifth enabled layer, the one over the generated layers' limit */
	constexpr int32 FifthCaveLayer = 4;

	/**
	 * Five enabled cave layers, one over the generated layers' limit (VOXELGEN_MAX_GPU_CAVE_LAYERS, D243):
	 * MakeCavesParityCaves()'s cheese and tunnel layers, then a noodle layer 6 to 30 voxels down, a tunnel layer 10 to 60
	 * down, and last (FifthCaveLayer) a wide cheese layer from 4 voxels down whose threshold under 0 carves about half of the
	 * rock, so it carves where the first four do not. Both generators take the first four and leave the fifth out
	 * (GPUvsCPUCavesParity's "Caves five layers", Caves.LayerLimit).
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeCavesFiveLayersCaves()
	{
		UVoxelCaveConfiguration* CaveConfig = MakeCavesParityCaves();
		{
			FCaveLayerConfig Noodle;
			Noodle.bEnabled = true;
			Noodle.CaveType = ECaveType::Noodle;
			Noodle.SeedOffset = 6001;
			Noodle.Frequency = 0.015f; Noodle.Octaves = 2; Noodle.Persistence = 0.5f; Noodle.Lacunarity = 2.0f;
			Noodle.Threshold = 0.12f; Noodle.CarveStrength = 1.0f; Noodle.CarveFalloff = 0.06f;
			Noodle.MinDepth = 6.0f; Noodle.MaxDepth = 30.0f; Noodle.DepthFadeWidth = 3.0f; Noodle.VerticalScale = 0.45f;
			Noodle.SecondNoiseSeedOffset = 8888; Noodle.SecondNoiseFrequencyScale = 1.5f;
			CaveConfig->CaveLayers.Add(Noodle);

			FCaveLayerConfig Tunnel;
			Tunnel.bEnabled = true;
			Tunnel.CaveType = ECaveType::Spaghetti;
			Tunnel.SeedOffset = 6101;
			Tunnel.Frequency = 0.01f; Tunnel.Octaves = 3; Tunnel.Persistence = 0.5f; Tunnel.Lacunarity = 2.0f;
			Tunnel.Threshold = 0.15f; Tunnel.CarveStrength = 1.0f; Tunnel.CarveFalloff = 0.1f;
			Tunnel.MinDepth = 10.0f; Tunnel.MaxDepth = 60.0f; Tunnel.DepthFadeWidth = 4.0f; Tunnel.VerticalScale = 0.5f;
			Tunnel.SecondNoiseSeedOffset = 7777; Tunnel.SecondNoiseFrequencyScale = 1.2f;
			CaveConfig->CaveLayers.Add(Tunnel);

			FCaveLayerConfig Wide;
			Wide.bEnabled = true;
			Wide.CaveType = ECaveType::Cheese;
			Wide.SeedOffset = 9101;
			Wide.Frequency = 0.008f; Wide.Octaves = 3; Wide.Persistence = 0.5f; Wide.Lacunarity = 2.0f;
			Wide.Threshold = -0.1f; Wide.CarveStrength = 1.0f; Wide.CarveFalloff = 0.2f;
			Wide.MinDepth = 4.0f; Wide.MaxDepth = 0.0f; Wide.DepthFadeWidth = 4.0f; Wide.VerticalScale = 0.6f;
			CaveConfig->CaveLayers.Add(Wide);
		}
		check(CaveConfig->CaveLayers.Num() == FifthCaveLayer + 1);
		return CaveConfig;
	}

	/**
	 * One deep cave layer for the deepen-only flag (D244, Caves.OverridesDeepen): MakeCavesParityCaves()'s cheese layer alone,
	 * from 60 voxels down with a fade of 4 and no maximum depth, its threshold under 0 so it carves about half of the rock.
	 * No biome override, no underwater minimum depth and the flag off: the caller sets them.
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeCavesDeepLayerCaves()
	{
		UVoxelCaveConfiguration* CaveConfig = MakeCavesParityCaves();
		CaveConfig->CaveLayers.SetNum(1);
		FCaveLayerConfig& Cheese = CaveConfig->CaveLayers[0];
		Cheese.Threshold = -0.1f;
		Cheese.MinDepth = 60.0f;
		Cheese.MaxDepth = 0.0f;
		Cheese.DepthFadeWidth = 4.0f;
		return CaveConfig;
	}

	/**
	 * GPUvsCPUCavesParity's first request: the material test's chunk (3, 1, 0) with the caves on and the water off.
	 * @param BiomeConfig The biomes (MakeDefaultParityBiomes)
	 * @param CaveConfig The caves (MakeCavesParityCaves)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeCavesParityRequest(UVoxelBiomeConfiguration* BiomeConfig, UVoxelCaveConfiguration* CaveConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(3, 1, 0); // same chunk as the InfinitePlane material test (has real terrain)
		Request.ChunkSize = 16;
		Request.VoxelSize = 100.0f;
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0025f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 4000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		Request.bEnableCaves = true;
		Request.CaveConfiguration = CaveConfig;
		Request.bEnableWaterLevel = false; // terrain above water → bUnderwater=false (no underwater suppression)
		return Request;
	}

	// ---- GPUvsCPUWaterParity ----

	/**
	 * GPUvsCPUWaterParity's biomes: the defaults with distinct underwater materials (20, 21).
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeWaterParityBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		BiomeConfig->bEnableUnderwaterMaterials = true;
		// Distinct underwater materials so the underwater branch is observably different from the surface path
		// (which Phase B already covered). Any solid surface/subsurface voxel below water becomes 20/21.
		for (FBiomeDefinition& Biome : BiomeConfig->Biomes)
		{
			Biome.UnderwaterSurfaceMaterial = 20;
			Biome.UnderwaterSubsurfaceMaterial = 21;
		}
		BiomeConfig->BuildGpuData();
		return BiomeConfig;
	}

	/**
	 * GPUvsCPUWaterParity's first request: chunk (3, 1, 0) with the water level at 800, inside the chunk.
	 * @param BiomeConfig The biomes (MakeWaterParityBiomes)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeWaterParityRequest(UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(3, 1, 0);
		Request.ChunkSize = 16;
		Request.VoxelSize = 100.0f;
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0025f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 3000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		Request.bEnableWaterLevel = true;
		// Water level must sit inside this chunk's Z span [0,1600): ApplyWaterFillPass only column-scans the
		// chunk that CONTAINS the water level (bChunkContainsWaterLevel). Most columns' terrain surface is below
		// 800 (HeightScale 3000, mean ~0) → their in-chunk surface voxels are underwater.
		Request.WaterLevel = 800.0f;
		return Request;
	}

	// ---- GPUvsCPULineParity (the plane) ----

	/** GPUvsCPULineParity's plane: its voxels, chunks, line widths and grid origin. */
	namespace LineParity
	{
		constexpr float VoxelSize = 75.0f;
		constexpr int32 ChunkSize = 32;
		constexpr float HalfWidth = 3.0f * VoxelSize;
		constexpr float Falloff = 4.0f * VoxelSize;
		constexpr double Spacing = 2.0 * VoxelSize;

		/**
		 * The plane's grid origin, 1,000 km from the world's: a float world position is 0.06 uu coarse there, and the
		 * segment list is in the chunk's frame.
		 * @return The origin
		 */
		inline FVector PlaneOrigin()
		{
			return FVector(1.0e6 + 37.5, -2.0e6 + 112.5, 0.0);
		}
	}

	/**
	 * GPUvsCPULineParity's plane request at a chunk, biomes on, no line.
	 * @param ChunkCoord The chunk
	 * @param BiomeConfig The biomes (MakeDefaultParityBiomes)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeLineParityPlaneRequest(const FIntVector& ChunkCoord, UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = LineParity::ChunkSize;
		Request.VoxelSize = LineParity::VoxelSize;
		Request.WorldOrigin = LineParity::PlaneOrigin();
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0006f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 1400.0f;
		Request.BaseHeight = 1200.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		return Request;
	}

	/**
	 * GPUvsCPULineParity's straight plane line between two points given relative to the grid origin, a vertex every
	 * Spacing.
	 * @param A The first end, from the grid origin
	 * @param B The second end, from the grid origin
	 * @param TargetA The target height at A
	 * @param TargetB The target height at B
	 * @param Blend The line's blend
	 * @param Id The line's id
	 * @param Surface The surface under the line
	 * @param Strength The line's strength
	 * @return The line
	 */
	inline FVoxelConditioningLineRef MakeLineParityPlaneLine(const FVector2D& A, const FVector2D& B, float TargetA, float TargetB,
		EVoxelConditioningLineBlend Blend, int64 Id, const FVoxelConditioningLineSurface& Surface = FVoxelConditioningLineSurface(),
		float Strength = 1.0f)
	{
		const FVector PlaneOrigin = LineParity::PlaneOrigin();
		FVoxelConditioningLineParams Params;
		Params.FalloffWidth = LineParity::Falloff;
		Params.Blend = Blend;
		Params.Id = Id;
		Params.Surface = Surface;
		Params.Strength = Strength;
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32((B - A).Size() / LineParity::Spacing));
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const double T = static_cast<double>(Step) / Steps;
			const FVector2D P = FMath::Lerp(A, B, T);
			Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(PlaneOrigin.X + P.X, PlaneOrigin.Y + P.Y, 0.0), FMath::Lerp(TargetA, TargetB, static_cast<float>(T)), LineParity::HalfWidth));
		}
		return FVoxelConditioningLine::Make(Params);
	}

	/**
	 * GPUvsCPULineParity's first site: chunk (3, 1, 0) (X 7,200 to 9,600, Y 2,400 to 4,800, Z 0 to 2,400 from the grid
	 * origin) under a diagonal levelled line on a grade.
	 * @param BiomeConfig The biomes (MakeDefaultParityBiomes)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeLineParityDiagonalRequest(UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request = MakeLineParityPlaneRequest(FIntVector(3, 1, 0), BiomeConfig);
		Request.Conditioning.Lines.Add(MakeLineParityPlaneLine(FVector2D(6600.0, 1900.0), FVector2D(10200.0, 5300.0), 700.0f, 1700.0f, EVoxelConditioningLineBlend::Level, 1));
		return Request;
	}

	// ---- GPUvsCPUWaterBodiesParity (the plane) ----

	/**
	 * GPUvsCPUWaterBodiesParity's biomes: underwater materials no biome gives on dry land (20, 21), so a lake's bed shows
	 * in the material channel.
	 * @param bContinentalness Whether continentalness is on (the planet's biomes)
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeWaterBodiesParityBiomes(bool bContinentalness)
	{
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
		Biomes->AddToRoot();
		Biomes->InitializeDefaults();
		Biomes->bEnableUnderwaterMaterials = true;
		for (FBiomeDefinition& Biome : Biomes->Biomes)
		{
			Biome.UnderwaterSurfaceMaterial = 20;
			Biome.UnderwaterSubsurfaceMaterial = 21;
		}
		Biomes->bEnableContinentalness = bContinentalness;
		Biomes->RebuildCaches();
		Biomes->BuildGpuData();
		return Biomes;
	}

	/**
	 * Gives a request the water levels it carries: the sea and the bodies, over the chunk's box.
	 * @param Request The request
	 * @param Sea The sea
	 * @param Frame The water frame
	 * @param Bodies The bodies
	 */
	inline void CarryWaterLevels(FVoxelNoiseGenerationRequest& Request, const FVoxelSeaSurface& Sea, const FVoxelWaterFrame& Frame, TArray<FVoxelWaterBody> Bodies)
	{
		const FVector Min = Request.GetChunkWorldPosition();
		Request.WaterBodies = MakeShared<const FVoxelWaterLevels>(FVoxelWaterLevels::Make(Sea, Frame,
			FBox(Min, Min + FVector(Request.ChunkSize * Request.VoxelSize)), MoveTemp(Bodies)));
	}

	/** GPUvsCPUWaterBodiesParity's plane: its voxels, chunks, grid origin, sea and the lake's chunk and footprint. */
	namespace WaterBodiesParity
	{
		constexpr float VoxelSize = 75.0f;
		constexpr int32 ChunkSize = 32;
		constexpr double ChunkWorldSize = ChunkSize * VoxelSize;
		/** The sea's level on the plane, under its ground. */
		constexpr float PlaneSeaLevel = 300.0f;
		/** The lake footprint's corner from the grid origin: 10 x 10 cells of 150 uu, inside chunk (3, 1, 0) on every side. */
		constexpr double FootMinX = 7650.0;
		constexpr double FootMinY = 2850.0;
		constexpr double FootSize = 1500.0;

		/**
		 * The plane's grid origin, 1,000 km from the world's.
		 * @return The origin
		 */
		inline FVector PlaneOrigin()
		{
			return FVector(1.0e6 + 37.5, -2.0e6 + 112.5, 0.0);
		}

		/**
		 * The lake's chunk: X 7,200 to 9,600, Y 2,400 to 4,800, Z 0 to 2,400 from the grid origin.
		 * @return The chunk
		 */
		inline FIntVector LakeChunk()
		{
			return FIntVector(3, 1, 0);
		}
	}

	/**
	 * GPUvsCPUWaterBodiesParity's plane request at a chunk, a sea at 300 under its ground or none.
	 * @param ChunkCoord The chunk
	 * @param bSea Whether the sea is on
	 * @param BiomeConfig The biomes (MakeWaterBodiesParityBiomes(false))
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeWaterBodiesParityPlaneRequest(const FIntVector& ChunkCoord, bool bSea, UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = WaterBodiesParity::ChunkSize;
		Request.VoxelSize = WaterBodiesParity::VoxelSize;
		Request.WorldOrigin = WaterBodiesParity::PlaneOrigin();
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 4325;
		Request.NoiseParams.Frequency = 0.0006f;
		Request.NoiseParams.Octaves = 4;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 1400.0f;
		Request.BaseHeight = 1200.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		Request.bEnableWaterLevel = bSea;
		Request.WaterLevel = bSea ? WaterBodiesParity::PlaneSeaLevel : 0.0f;
		return Request;
	}

	/**
	 * The plane lake's footprint: 10 x 10 cells of 150 uu from the footprint's corner, every cell in.
	 * @return The footprint
	 */
	inline TSharedRef<const FVoxelWaterLake> MakeWaterBodiesParityFootprint()
	{
		const FVector PlaneOrigin = WaterBodiesParity::PlaneOrigin();
		return FVoxelWaterLake::Make(FVector2D(PlaneOrigin.X + WaterBodiesParity::FootMinX, PlaneOrigin.Y + WaterBodiesParity::FootMinY),
			150.0, FIntPoint(10, 10), TBitArray<>(true, 100));
	}

	/**
	 * The plane lake's level: over the median ground of the footprint's columns by a fraction of a voxel, so about half of
	 * them hold water and the shore lies inside the footprint. The ground is read from a CPU run without water.
	 * @param CPUGenerator An initialised CPU generator
	 * @param BiomeConfig The biomes (MakeWaterBodiesParityBiomes(false))
	 * @param OutTops The footprint's columns' top solid voxels, sorted
	 * @return The level
	 */
	inline double MakeWaterBodiesParityLakeLevel(FVoxelCPUNoiseGenerator& CPUGenerator, UVoxelBiomeConfiguration* BiomeConfig, TArray<int32>& OutTops)
	{
		using namespace WaterBodiesParity;
		const FIntVector Chunk = LakeChunk();
		const FVector2D FootMin(FootMinX, FootMinY);
		TArray<FVoxelData> Dry;
		CPUGenerator.GenerateChunkCPU(MakeWaterBodiesParityPlaneRequest(Chunk, false, BiomeConfig), Dry);
		TArray<int32>& Tops = OutTops;
		Tops.Reset();
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const FVector2D P(Chunk.X * ChunkWorldSize + X * VoxelSize, Chunk.Y * ChunkWorldSize + Y * VoxelSize);
				if (P.X < FootMin.X || P.X >= FootMin.X + FootSize || P.Y < FootMin.Y || P.Y >= FootMin.Y + FootSize)
				{
					continue;
				}
				int32 Top = 0;
				for (int32 Z = ChunkSize - 1; Z >= 0; --Z)
				{
					if (Dry[X + Y * ChunkSize + Z * ChunkSize * ChunkSize].IsSolid())
					{
						Top = Z;
						break;
					}
				}
				Tops.Add(Top);
			}
		}
		Tops.Sort();
		return Chunk.Z * ChunkWorldSize + (Tops[Tops.Num() / 2] + 1.4) * VoxelSize;
	}

	/**
	 * The plane lake as a body.
	 * @param LakeLevel The lake's level (MakeWaterBodiesParityLakeLevel)
	 * @param Footprint The lake's footprint (MakeWaterBodiesParityFootprint)
	 * @param MinCaveDepth The lake's minimum cave depth
	 * @return The body
	 */
	inline FVoxelWaterBody MakeWaterBodiesParityLake(double LakeLevel, const TSharedRef<const FVoxelWaterLake>& Footprint, float MinCaveDepth)
	{
		return FVoxelWaterBody::MakeLake(21, LakeLevel, Footprint, FVoxelWaterFrame(), 3000.0, MinCaveDepth);
	}

	/**
	 * GPUvsCPUWaterBodiesParity's first site: the lake's chunk with the sea on and the lake, its shore and its
	 * footprint's edge in the chunk.
	 * @param BiomeConfig The biomes (MakeWaterBodiesParityBiomes(false))
	 * @param LakeLevel The lake's level (MakeWaterBodiesParityLakeLevel)
	 * @param Footprint The lake's footprint (MakeWaterBodiesParityFootprint)
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeWaterBodiesParityLakeRequest(UVoxelBiomeConfiguration* BiomeConfig, double LakeLevel,
		const TSharedRef<const FVoxelWaterLake>& Footprint)
	{
		FVoxelNoiseGenerationRequest Request = MakeWaterBodiesParityPlaneRequest(WaterBodiesParity::LakeChunk(), true, BiomeConfig);
		CarryWaterLevels(Request, FVoxelSeaSurface::MakePlane(WaterBodiesParity::PlaneSeaLevel), FVoxelWaterFrame(),
			{ MakeWaterBodiesParityLake(LakeLevel, Footprint, 0.0f) });
		return Request;
	}

	// ---- GPUvsCPUValleyParity ----

	/**
	 * GPUvsCPUValleyParity's world: a plane 1,000 km from the world's origin with kilometre-wide hills, and a valley
	 * network of the default settings over its natural height.
	 */
	struct FValleyParityWorld
	{
		const float VoxelSize = 75.0f;
		const int32 ChunkSize = 32;
		const double ChunkWorldSize = ChunkSize * VoxelSize;
		/** The plane's grid origin: 1,000 km out unless the world is made on another */
		const FVector PlaneOrigin;
		/** The plane's noise. */
		FVoxelNoiseParams Noise;
		/** The plane's sea level, height scale and base height. */
		const FWorldModeTerrainParams Terrain = FWorldModeTerrainParams(0.0f, 8000.0f, 3000.0f);
		/** The natural height the network carves. */
		FVoxelValleyGround Ground;
		/** The network (held here and by every request). */
		TSharedPtr<FVoxelValleyNetwork> Network;
		/** The biomes, rooted by the caller. */
		UVoxelBiomeConfiguration* BiomeConfig = nullptr;

		/**
		 * Builds the world.
		 * @param InBiomeConfig The biomes (MakeDefaultParityBiomes)
		 */
		explicit FValleyParityWorld(UVoxelBiomeConfiguration* InBiomeConfig)
			: FValleyParityWorld(InBiomeConfig, FVector(1.0e6 + 37.5, -2.0e6 + 112.5, 0.0))
		{
		}

		/**
		 * Builds the world on another grid origin (the natural height and the network are the same: both are functions of
		 * the world position).
		 * @param InBiomeConfig The biomes (MakeDefaultParityBiomes)
		 * @param InPlaneOrigin The plane's grid origin
		 */
		FValleyParityWorld(UVoxelBiomeConfiguration* InBiomeConfig, const FVector& InPlaneOrigin)
			: PlaneOrigin(InPlaneOrigin)
			, BiomeConfig(InBiomeConfig)
		{
			Noise.NoiseType = EVoxelNoiseType::Simplex;
			Noise.Seed = 248675;
			Noise.Frequency = 6e-6f;
			Noise.Octaves = 5;
			Noise.Lacunarity = 2.0f;
			Noise.Persistence = 0.5f;
			Ground.Height = [GroundNoise = Noise, GroundTerrain = Terrain](double X, double Y)
			{
				return static_cast<double>(FInfinitePlaneWorldMode::SampleTerrainHeight(static_cast<float>(X), static_cast<float>(Y), GroundTerrain, GroundNoise, nullptr));
			};
			Ground.Seed = Noise.Seed;
			Network = MakeShared<FVoxelValleyNetwork>(FVoxelValleySettings(), Ground);
		}

		/**
		 * The request for the chunk that holds a point.
		 * @param At The point, in world space
		 * @return The request
		 */
		FVoxelNoiseGenerationRequest MakeRequest(const FVector& At) const
		{
			FVoxelNoiseGenerationRequest Request;
			const FVector Local = (At - PlaneOrigin) / ChunkWorldSize;
			Request.ChunkCoord = FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
			Request.ChunkSize = ChunkSize;
			Request.VoxelSize = VoxelSize;
			Request.WorldOrigin = PlaneOrigin;
			Request.NoiseParams = Noise;
			Request.WorldMode = EWorldMode::InfinitePlane;
			Request.SeaLevel = Terrain.SeaLevel;
			Request.HeightScale = Terrain.HeightScale;
			Request.BaseHeight = Terrain.BaseHeight;
			Request.bEnableBiomes = true;
			Request.BiomeConfiguration = BiomeConfig;
			Request.Valleys = Network;
			return Request;
		}
	};

	/**
	 * GPUvsCPUValleyParity's "Valley floor 1" site: the first segment of the plane origin's tile (the test's walk, tile
	 * (0, 0) first) cut 6 m or more under the natural height at its middle, at full taper, the chunk at its floor.
	 * @param World The world
	 * @param OutRequest The request
	 * @return Whether such a segment was found
	 */
	inline bool MakeValleyParityFloorRequest(const FValleyParityWorld& World, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
		for (int32 TY = 0; TY < 2; ++TY)
		{
			for (int32 TX = 0; TX < 2; ++TX)
			{
				const TSharedRef<const FVoxelValleyTile> Tile = World.Network->GetTile(OriginTile + FIntPoint(TX, TY));
				for (const FVoxelValleySegment& Segment : Tile->Segments)
				{
					const FVector2D Middle = FVector2D(0.5 * (Segment.A + Segment.B));
					const double Natural = World.Ground.Height(Middle.X, Middle.Y);
					const double Floor = 0.5 * (Segment.FloorA + Segment.FloorB);
					if (Natural - Floor < 600.0 || Segment.TaperA < 1.0f)
					{
						continue;
					}
					OutRequest = World.MakeRequest(FVector(Middle, Floor));
					return true;
				}
			}
		}
		return false;
	}

	/**
	 * GPUvsCPUSlopeDensityParity's valley side: MakeValleyParityFloorRequest's segment (the same walk and test), the chunk
	 * at the carved height halfway between the floor's edge and the valley's, across the segment's middle.
	 * @param World The world
	 * @param OutRequest The request
	 * @return Whether such a segment was found
	 */
	inline bool MakeValleyParitySideRequest(const FValleyParityWorld& World, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
		for (int32 TY = 0; TY < 2; ++TY)
		{
			for (int32 TX = 0; TX < 2; ++TX)
			{
				const TSharedRef<const FVoxelValleyTile> Tile = World.Network->GetTile(OriginTile + FIntPoint(TX, TY));
				for (const FVoxelValleySegment& Segment : Tile->Segments)
				{
					const FVector2D Middle = FVector2D(0.5 * (Segment.A + Segment.B));
					const double Natural = World.Ground.Height(Middle.X, Middle.Y);
					const double Floor = 0.5 * (Segment.FloorA + Segment.FloorB);
					if (Natural - Floor < 600.0 || Segment.TaperA < 1.0f)
					{
						continue;
					}
					const FVector2D Across = FVector2D(Segment.B - Segment.A).GetSafeNormal().GetRotated(90.0);
					const FVector2D P = Middle + Across * (0.5 * (Segment.FloorHalfWidth + Segment.ValleyHalfWidth));
					const double Carved = World.Network->ApplyToHeight(P.X, P.Y, World.Ground.Height(P.X, P.Y));
					OutRequest = World.MakeRequest(FVector(P, Carved));
					return true;
				}
			}
		}
		return false;
	}

	// ---- Ravines (the terrain variety plan's T4b) ----

	/**
	 * The ravine tests' settings on a noise world: the valleys' defaults with ravines on at D237's set B (spelt out, so
	 * a change of the defaults does not move these worlds) and a density of 0.5.
	 * @return The settings
	 */
	inline FVoxelValleySettings MakeRavineParitySettings()
	{
		FVoxelValleySettings Settings;
		Settings.bEnableRavines = true;
		Settings.RavineDensity = 0.5f;
		Settings.RavineDepthMin = 2000.0f;
		Settings.RavineDepthMax = 4000.0f;
		Settings.RavineFloorHalfWidthMin = 400.0f;
		Settings.RavineFloorHalfWidthMax = 800.0f;
		Settings.RavineWallWidth = 500.0f;
		Settings.RavineMaxLinks = 4;
		Settings.RavineRunMin = 0.5f;
		Settings.RavineRunMax = 1.5f;
		Settings.RavineMinCut = 300.0f;
		Settings.RavineWander = 2000.0f;
		Settings.RavineWanderLength = 15000.0f;
		return Settings;
	}

	/**
	 * Gives GPUvsCPUValleyParity's world ravines: a network over the same natural height with the same valleys and
	 * MakeRavineParitySettings' ravines, in place of its own.
	 * @param World The world
	 */
	inline void AddRavines(FValleyParityWorld& World)
	{
		World.Network = MakeShared<FVoxelValleyNetwork>(MakeRavineParitySettings(), World.Ground);
	}

	/**
	 * The ravine readers' check (voxel.World.Valleys.RavineReaderCheck, G380) set for the networks made while it lives
	 * (read when a network is made), then put back.
	 */
	struct FScopedRavineReaderCheck
	{
		IConsoleVariable* Var = nullptr;
		int32 Previous = 1;

		/** @param Value The cvar's value while the scope lives */
		explicit FScopedRavineReaderCheck(int32 Value)
		{
			Var = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.World.Valleys.RavineReaderCheck"));
			if (Var)
			{
				Previous = Var->GetInt();
				Var->Set(Value, ECVF_SetByConsole);
			}
		}

		~FScopedRavineReaderCheck()
		{
			if (Var)
			{
				Var->Set(Previous, ECVF_SetByConsole);
			}
		}

		FScopedRavineReaderCheck(const FScopedRavineReaderCheck&) = delete;
		FScopedRavineReaderCheck& operator=(const FScopedRavineReaderCheck&) = delete;
	};

	/**
	 * The ravine world's floor site: the first ravine piece of the ravine tiles at and after the plane origin's (two by
	 * two, as MakeValleyParityFloorRequest walks the valley tiles) at full taper whose middle's valley-carved ground
	 * stands 6 m or more over its floor, the chunk at its floor.
	 * @param World The world, with ravines (AddRavines)
	 * @param OutRequest The request
	 * @return Whether such a piece was found
	 */
	inline bool MakeRavineParityFloorRequest(const FValleyParityWorld& World, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
		for (int32 TY = 0; TY < 2; ++TY)
		{
			for (int32 TX = 0; TX < 2; ++TX)
			{
				const TSharedRef<const FVoxelRavineTile> Tile = World.Network->GetRavineTile(OriginTile + FIntPoint(TX, TY));
				for (const FVoxelValleySegment& Segment : Tile->Segments)
				{
					if (Segment.TaperA < 1.0f || Segment.TaperB < 1.0f)
					{
						continue;
					}
					const FVector2D Middle = FVector2D(0.5 * (Segment.A + Segment.B));
					const double Carved = World.Network->ApplyValleysToHeight(Middle.X, Middle.Y, World.Ground.Height(Middle.X, Middle.Y));
					const double Floor = 0.5 * (Segment.FloorA + Segment.FloorB);
					if (Carved - Floor < 600.0)
					{
						continue;
					}
					OutRequest = World.MakeRequest(FVector(Middle, Floor));
					return true;
				}
			}
		}
		return false;
	}

	// ---- A ravine's wall material (D240): the generation tests' and the readers' (the far field, the trees) ----

	/** The wall material tests' biome: grass to SurfaceDepth (1 voxel), dirt to SubsurfaceDepth (4), stone under */
	constexpr float WallSurfaceDepth = 1.0f;
	constexpr float WallSubsurfaceDepth = 4.0f;

	/**
	 * One biome over every climate whose three layers are three materials (grass, dirt, stone: the deep layer starts at
	 * 4 voxels under the surface), with no height rule, ore vein, continentalness or erosion, so a voxel's material is its
	 * layer's alone.
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeLayeredBiomes()
	{
		UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>();
		Config->AddToRoot();
		Config->InitializeDefaults();
		FBiomeDefinition Only = Config->Biomes[0];
		Only.TemperatureRange = FVector2D(-1.0, 1.0);
		Only.MoistureRange = FVector2D(-1.0, 1.0);
		Only.ContinentalnessRange = FVector2D(-1.0, 1.0);
		Only.SurfaceMaterial = EVoxelMaterial::Grass;
		Only.SubsurfaceMaterial = EVoxelMaterial::Dirt;
		Only.DeepMaterial = EVoxelMaterial::Stone;
		Only.SurfaceDepth = WallSurfaceDepth;
		Only.SubsurfaceDepth = WallSubsurfaceDepth;
		Only.UnderwaterSurfaceMaterial = EVoxelMaterial::Sand;
		Only.UnderwaterSubsurfaceMaterial = EVoxelMaterial::Sand;
		Config->Biomes = { Only };
		Config->bEnableHeightMaterials = false;
		Config->HeightMaterialRules.Empty();
		Config->bEnableOreVeins = false;
		Config->GlobalOreVeins.Empty();
		Config->bEnableContinentalness = false;
		Config->bEnableErosion = false;
		Config->RebuildCaches();
		Config->BuildGpuData();
		return Config;
	}

	/**
	 * The noise plane's deep ravine piece: the first piece of the ravine tiles at and after the plane origin's (two by
	 * two) at full taper whose middle's valley-carved ground stands more than a depth over its floor.
	 * @param World The world, with ravines (AddRavines)
	 * @param MinCut The depth
	 * @param OutPiece The piece
	 * @return Whether one was found
	 */
	inline bool FindDeepRavinePiece(const FValleyParityWorld& World, double MinCut, FVoxelValleySegment& OutPiece)
	{
		const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
		for (int32 TY = 0; TY < 2; ++TY)
		{
			for (int32 TX = 0; TX < 2; ++TX)
			{
				for (const FVoxelValleySegment& Piece : World.Network->GetRavineTile(OriginTile + FIntPoint(TX, TY))->Segments)
				{
					if (Piece.TaperA < 1.0f || Piece.TaperB < 1.0f)
					{
						continue;
					}
					const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
					const double Carved = World.Network->ApplyValleysToHeight(Middle.X, Middle.Y, World.Ground.Height(Middle.X, Middle.Y));
					if (Carved - 0.5 * (Piece.FloorA + Piece.FloorB) > MinCut)
					{
						OutPiece = Piece;
						return true;
					}
				}
			}
		}
		return false;
	}

	/** A column of chunks of one XY chunk, generated by the CPU generator from under its lowest height to over its highest */
	struct FChunkStack
	{
		/** The request of the stack's lowest chunk */
		FVoxelNoiseGenerationRequest Request;
		/** The chunks' columns (FVoxelColumnHeights::Build, the request's) */
		FVoxelColumnHeights Columns;
		/** The chunks' valley and ravine entries per column */
		FVoxelChunkValleyColumns Valleys;
		/** The voxels, X + Y x N + Z x N x N, Z over every chunk of the stack from the lowest */
		TArray<FVoxelData> Voxels;
		/** How many voxels tall the stack is */
		int32 Height = 0;

		/** @return The voxel at a column and a height in the stack */
		const FVoxelData& At(int32 X, int32 Y, int32 Z) const
		{
			const int32 N = Request.ChunkSize;
			return Voxels[X + Y * N + Z * N * N];
		}

		/** @return Whether a voxel of the stack is air; out of the stack, false */
		bool IsAirAt(int32 X, int32 Y, int32 Z) const
		{
			const int32 N = Request.ChunkSize;
			return X >= 0 && X < N && Y >= 0 && Y < N && Z >= 0 && Z < Height && At(X, Y, Z).IsAir();
		}

		/** @return A voxel's world position */
		FVector PositionOf(int32 X, int32 Y, int32 Z) const
		{
			return Request.GetChunkWorldPosition() + FVector(X, Y, Z) * static_cast<double>(Request.VoxelSize);
		}

		/** @return A column's greatest ravine weight */
		float RavineWeight(int32 Column) const
		{
			float Best = 0.0f;
			if (Valleys.RavineFirst.Num() > 0)
			{
				for (int32 Index = Valleys.RavineFirst[Column]; Index < Valleys.RavineFirst[Column + 1]; ++Index)
				{
					Best = FMath::Max(Best, Valleys.RavineEntries[Index].X);
				}
			}
			return Best;
		}

		/** @return The height in the stack of a column's top solid voxel (air over it), or -1 */
		int32 TopOf(int32 X, int32 Y) const
		{
			for (int32 Z = Height - 2; Z >= 0; --Z)
			{
				if (At(X, Y, Z).IsSolid() && At(X, Y, Z + 1).IsAir())
				{
					return Z;
				}
			}
			return -1;
		}
	};

	/**
	 * Generates a stack of chunks: the XY chunk's columns, then its chunks from the one under its lowest height less two
	 * voxels to the one over its highest plus two.
	 * @param Generator An initialised CPU generator
	 * @param Base The request (its chunk's X and Y are replaced)
	 * @param Mode The request's world mode
	 * @param Chunk The XY chunk
	 * @param Out The stack
	 * @return Whether every chunk generated
	 */
	inline bool GenerateStack(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base, const IVoxelWorldMode& Mode, const FIntPoint& Chunk,
		FChunkStack& Out)
	{
		const int32 N = Base.ChunkSize;
		const double Size = N * static_cast<double>(Base.VoxelSize);
		FVoxelNoiseGenerationRequest Request = Base;
		Request.ChunkCoord = FIntVector(Chunk.X, Chunk.Y, 0);
		FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Out.Columns);
		FVoxelChunkValleySegments Segments;
		FVoxelChunkValleySegments::Build(Request, Segments);
		Segments.EvaluateColumns(N, Request.VoxelSize, Out.Valleys);
		if (Out.Columns.Heights.Num() != N * N)
		{
			return false;
		}
		float Low = MAX_flt, High = -MAX_flt;
		for (const float H : Out.Columns.Heights)
		{
			Low = FMath::Min(Low, H);
			High = FMath::Max(High, H);
		}
		const int32 FirstZ = FMath::FloorToInt32((Low - 2.0 * Request.VoxelSize - Request.WorldOrigin.Z) / Size);
		const int32 LastZ = FMath::FloorToInt32((High + 2.0 * Request.VoxelSize - Request.WorldOrigin.Z) / Size);
		Request.ChunkCoord.Z = FirstZ;
		Out.Request = Request;
		Out.Voxels.Reset();
		Out.Height = 0;
		for (int32 CZ = FirstZ; CZ <= LastZ; ++CZ)
		{
			FVoxelNoiseGenerationRequest Layer = Request;
			Layer.ChunkCoord.Z = CZ;
			TArray<FVoxelData> Data;
			if (!Generator.GenerateChunkCPU(Layer, Data) || Data.Num() != N * N * N)
			{
				return false;
			}
			Out.Voxels.Append(Data);
			Out.Height += N;
		}
		return true;
	}

	/** @return The XY chunk of the noise plane that holds a point */
	inline FIntPoint ChunkOf(const FValleyParityWorld& World, const FVector2D& P)
	{
		return FIntPoint(FMath::FloorToInt32((P.X - World.PlaneOrigin.X) / World.ChunkWorldSize), FMath::FloorToInt32((P.Y - World.PlaneOrigin.Y) / World.ChunkWorldSize));
	}

	// ---- The steep plane (the terrain variety plan) ----

	/**
	 * A plane with steep hills for the steep-face density: InfinitePlane, chunk (0, 0, 0) of 32 voxels of 75, Simplex
	 * seed 203652 at frequency 0.0004, 3 octaves, height scale 3000, biomes and caves off.
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeSteepPlane()
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(0, 0, 0);
		Request.ChunkSize = 32;
		Request.VoxelSize = 75.0f;
		Request.WorldOrigin = FVector::ZeroVector;
		Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Request.NoiseParams.Seed = 203652;
		Request.NoiseParams.Frequency = 0.0004f;
		Request.NoiseParams.Octaves = 3;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 3000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = false;
		Request.bEnableCaves = false;
		return Request;
	}

	/**
	 * The relief plane: MakeSteepPlane() at height scale 600 with the 3D relief on (amplitude 1800, wavelength 3300, 3
	 * octaves, the region mask off, the slope weight off with its floor at 0.25, the other settings' defaults), resolved
	 * as a world resolves them
	 * (FVoxelRelief3D::MakeParams), and the steep-face density's flag set, as the world factory sets it with the relief.
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeReliefPlane()
	{
		FVoxelNoiseGenerationRequest Request = MakeSteepPlane();
		Request.HeightScale = 600.0f;
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Asset->Settings.Relief3D.bEnabled = true;
		Asset->Settings.Relief3D.Amplitude = 1800.0f;
		Asset->Settings.Relief3D.Wavelength = 3300.0f;
		Asset->Settings.Relief3D.Octaves = 3;
		Asset->Settings.Relief3D.bRegionMask = false;
		// The slope weight as the plane was recorded with (its digests and parity lines): off, its floor at 0.25 for the
		// cases that turn it on
		Asset->Settings.Relief3D.bSlopeWeight = false;
		Asset->Settings.Relief3D.MinSlopeWeight = 0.25f;
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->TerrainShapeConfiguration = Asset;
		Config->NoiseParams = Request.NoiseParams;
		Config->SeaLevel = Request.SeaLevel;
		Config->HeightScale = Request.HeightScale;
		Config->BaseHeight = Request.BaseHeight;
		Config->ChunkSize = Request.ChunkSize;
		Config->VoxelSize = Request.VoxelSize;
		Request.Relief3D = FVoxelRelief3D::MakeParams(*Config);
		Request.bSlopeCorrectedDensity = true;
		return Request;
	}

	/**
	 * The block relief plane: MakeReliefPlane() as a block world's request has it, the 3D relief on and the steep-face
	 * density off (a request carries no meshing mode; a block world does not take the steep-face density, D263 (4)).
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeReliefBlockPlane()
	{
		FVoxelNoiseGenerationRequest Request = MakeReliefPlane();
		Request.bSlopeCorrectedDensity = false;
		return Request;
	}

	/** What a chunk of the steep plane with caves and water holds where the steep-face density reaches. */
	struct FSlopeCavesWaterCounts
	{
		/** Voxels solid without the caves and air with them, under their column's height by less than the reach */
		int32 CarvedInReach = 0;
		/** Voxels the water fill flagged */
		int32 Water = 0;
		/** Voxels whose density the steep-face density's flag changes */
		int32 FlagChanged = 0;
		/** Voxels in the chunk */
		int32 Total = 0;
	};

	/**
	 * Counts, on the CPU generator, what a request with the steep-face density, the caves and a water level holds: the
	 * voxels a cave carved within VOXELGEN_DENSITY_REACH_VOXELS under the column's height (the request against itself
	 * with the caves off), the water voxels, and the voxels the flag changes (against itself with the flag off).
	 * @param CPUGenerator An initialized CPU generator
	 * @param Request A heightmap request on the plane
	 * @return The counts (all 0 when a chunk could not be generated)
	 */
	inline FSlopeCavesWaterCounts CountSlopeCavesWater(FVoxelCPUNoiseGenerator& CPUGenerator, const FVoxelNoiseGenerationRequest& Request)
	{
		FSlopeCavesWaterCounts Counts;
		FVoxelNoiseGenerationRequest NoCaves = Request;
		NoCaves.bEnableCaves = false;
		NoCaves.CaveConfiguration = nullptr;
		FVoxelNoiseGenerationRequest NoFlag = Request;
		NoFlag.bSlopeCorrectedDensity = false;
		TArray<FVoxelData> With, Without, Plain;
		if (!CPUGenerator.GenerateChunkCPU(Request, With) || !CPUGenerator.GenerateChunkCPU(NoCaves, Without)
			|| !CPUGenerator.GenerateChunkCPU(NoFlag, Plain) || Without.Num() != With.Num() || Plain.Num() != With.Num())
		{
			return Counts;
		}
		const int32 ChunkSize = Request.ChunkSize;
		const float VoxelSize = Request.VoxelSize;
		const FInfinitePlaneWorldMode Mode(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		FVoxelColumnHeights Columns;
		FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
		if (Columns.Heights.Num() != ChunkSize * ChunkSize || With.Num() != ChunkSize * ChunkSize * ChunkSize)
		{
			return Counts;
		}
		Counts.Total = With.Num();
		const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
		for (int32 Z = 0; Z < ChunkSize; ++Z)
		{
			// The voxel's Z as the generator forms it
			const double WorldZ = (ChunkWorldPos + FVector(0.0f, 0.0f, Z * VoxelSize)).Z;
			for (int32 Column = 0; Column < ChunkSize * ChunkSize; ++Column)
			{
				const int32 Index = Column + Z * ChunkSize * ChunkSize;
				const double Depth = (static_cast<double>(Columns.Heights[Column]) - WorldZ) / VoxelSize;
				Counts.CarvedInReach += (Depth > 0.0 && Depth < VOXELGEN_DENSITY_REACH_VOXELS && Without[Index].IsSolid() && !With[Index].IsSolid()) ? 1 : 0;
				Counts.Water += With[Index].HasWaterFlag() ? 1 : 0;
				Counts.FlagChanged += With[Index].Density != Plain[Index].Density ? 1 : 0;
			}
		}
		return Counts;
	}

	/**
	 * GPUvsCPUSlopeDensityParity's case with the caves and the water: the steep plane at a voxel size of 100 and a chunk
	 * of 16 (the grid origin about 10 km and 20 km out, as the steep cases), the steep-face density on, the water parity
	 * test's biomes (distinct underwater materials), the caves parity test's caves and a water level through the middle
	 * of the chunk. The first chunk, X and Y 0 to 3 and Z -2 to 1, in which a cave carved a voxel within the reach of the
	 * surface, the water fill flagged a voxel and the flag changes at least 1 % of the densities.
	 * @param BiomeConfig The biomes (MakeWaterParityBiomes)
	 * @param CaveConfig The caves (MakeCavesParityCaves)
	 * @param CPUGenerator An initialized CPU generator, for the search
	 * @param OutRequest The request found
	 * @param OutCounts Its counts (CountSlopeCavesWater)
	 * @return Whether a chunk was found
	 */
	inline bool MakeSlopeCavesWaterRequest(UVoxelBiomeConfiguration* BiomeConfig, UVoxelCaveConfiguration* CaveConfig,
		FVoxelCPUNoiseGenerator& CPUGenerator, FVoxelNoiseGenerationRequest& OutRequest, FSlopeCavesWaterCounts& OutCounts)
	{
		FVoxelNoiseGenerationRequest Base = MakeSteepPlane();
		Base.WorldOrigin = FVector(1000037.5, -1999887.5, 0.0);
		Base.VoxelSize = 100.0f;
		Base.ChunkSize = 16;
		Base.bSlopeCorrectedDensity = true;
		Base.bEnableBiomes = true;
		Base.BiomeConfiguration = BiomeConfig;
		Base.bEnableCaves = true;
		Base.CaveConfiguration = CaveConfig;
		Base.bEnableWaterLevel = true;
		for (int32 Z = -2; Z <= 1; ++Z)
		{
			for (int32 Y = 0; Y <= 3; ++Y)
			{
				for (int32 X = 0; X <= 3; ++X)
				{
					FVoxelNoiseGenerationRequest Request = Base;
					Request.ChunkCoord = FIntVector(X, Y, Z);
					// The water fill scans the chunk the level passes through from the level down
					Request.WaterLevel = static_cast<float>(Request.GetChunkWorldPosition().Z) + 0.5f * Request.ChunkSize * Request.VoxelSize;
					const FSlopeCavesWaterCounts Counts = CountSlopeCavesWater(CPUGenerator, Request);
					if (Counts.CarvedInReach > 0 && Counts.Water > 0 && Counts.FlagChanged * 100 >= Counts.Total && Counts.Total > 0)
					{
						OutRequest = Request;
						OutCounts = Counts;
						return true;
					}
				}
			}
		}
		return false;
	}

	// ---- The fine bake of the continentalness curves (GPUvsCPUTerrainRegionsParity, Biome.CurveBake) ----

	/**
	 * Sets a configuration's continentalness height curve to a step, four linear keys (-1, Low), (From, Low), (To, High),
	 * (1, High), then bakes its curves and its GPU data. The height scale curve is left as it is.
	 * @param BiomeConfig The configuration
	 * @param From Where the step starts
	 * @param To Where the step ends
	 * @param Low The height offset below the step
	 * @param High The height offset above the step
	 */
	inline void SetContinentalnessStep(UVoxelBiomeConfiguration* BiomeConfig, float From, float To, float Low, float High)
	{
		if (FRichCurve* Curve = BiomeConfig->ContinentalnessHeightCurve.GetRichCurve())
		{
			Curve->Reset();
			Curve->AddKey(-1.0f, Low);
			Curve->AddKey(From, Low);
			Curve->AddKey(To, High);
			Curve->AddKey(1.0f, High);
			for (auto It = Curve->GetKeyHandleIterator(); It; ++It)
			{
				Curve->SetKeyInterpMode(*It, RCIM_Linear);
			}
		}
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
	}

	/**
	 * The fine plane's biomes: the defaults with continentalness on at frequency 0.0008, equalised, and a height curve
	 * that steps from 0 to 8,000 between 0.30 and 0.31; the fine bake off (the caller turns it on).
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeFinePlaneBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		BiomeConfig->bEnableContinentalness = true;
		BiomeConfig->ContinentalnessNoiseFrequency = 0.0008f;
		BiomeConfig->bEqualizeContinentalness = true;
		SetContinentalnessStep(BiomeConfig, 0.30f, 0.31f, 0.0f, 8000.0f);
		return BiomeConfig;
	}

	/**
	 * The fine plane: MakeSteepPlane()'s terrain with a biome configuration (its continentalness reshapes the height; the
	 * biome blend stays off, as on the steep plane).
	 * @param BiomeConfig The biomes (MakeFinePlaneBiomes)
	 * @return The request, at chunk (0, 0, 0)
	 */
	inline FVoxelNoiseGenerationRequest MakeFinePlaneRequest(UVoxelBiomeConfiguration* BiomeConfig)
	{
		FVoxelNoiseGenerationRequest Request = MakeSteepPlane();
		Request.BiomeConfiguration = BiomeConfig;
		return Request;
	}

	// ---- The erosion field (Generation.TerrainRegions) ----

	/**
	 * The regions plane: MakeSteepPlane()'s terrain with a biome configuration whose erosion field is on at frequency
	 * 0.0008, seed offset 3456, equalised, with the default erosion curves (continentalness off), its curves and GPU data
	 * baked. The biome blend stays off, as on the steep plane.
	 * @return The request, at chunk (0, 0, 0); its BiomeConfiguration is rooted and the caller removes it from the root
	 */
	inline FVoxelNoiseGenerationRequest MakeRegionsPlane()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		BiomeConfig->bEnableErosion = true;
		BiomeConfig->ErosionNoiseFrequency = 0.0008f;
		BiomeConfig->ErosionSeedOffset = 3456;
		BiomeConfig->bEqualizeErosion = true;
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
		FVoxelNoiseGenerationRequest Request = MakeSteepPlane();
		Request.BiomeConfiguration = BiomeConfig;
		return Request;
	}

	// ---- Relief per region on the GPU (GPUvsCPUTerrainRegionsParity, DigestExtra's "regions") ----

	/**
	 * Sets a curve to linear keys.
	 * @param Curve The curve
	 * @param Keys The keys (time, value), in time order
	 */
	inline void SetLinearCurveKeys(FRuntimeFloatCurve& Curve, std::initializer_list<FVector2f> Keys)
	{
		FRichCurve* Rich = Curve.GetRichCurve();
		Rich->Reset();
		for (const FVector2f& Key : Keys)
		{
			Rich->AddKey(Key.X, Key.Y);
		}
		for (auto It = Rich->GetKeyHandleIterator(); It; ++It)
		{
			Rich->SetKeyInterpMode(*It, RCIM_Linear);
		}
	}

	/**
	 * Sets the noise shape curve to four terraces: -1 up to -0.52, -0.33 from -0.48 to -0.02, 0.33 from 0.02 to 0.48, 1
	 * from 0.52 (Generation.TerrainRegions.Terraces' curve).
	 * @param Curve The noise shape curve
	 */
	inline void SetTerraceShape(FRuntimeFloatCurve& Curve)
	{
		SetLinearCurveKeys(Curve, { { -1.0f, -1.0f }, { -0.52f, -1.0f }, { -0.48f, -0.33f }, { -0.02f, -0.33f },
			{ 0.02f, 0.33f }, { 0.48f, 0.33f }, { 0.52f, 1.0f }, { 1.0f, 1.0f } });
	}

	/**
	 * Gives a configuration the relief-per-region settings the GPU parity cases share, without turning any of them on:
	 * the erosion field at frequency 0.0008 (about 1,250 uu a wave, so a chunk crosses gentle and rugged regions), seed
	 * offset 3456, equalised, with its default height scale and ridge curves; the banded shape weight (0 up to erosion
	 * 0.2, 1 from 0.3); the noise shape's four terraces. Bakes its curves and its GPU data.
	 * @param BiomeConfig The configuration
	 */
	inline void ApplyRegionsSettings(UVoxelBiomeConfiguration* BiomeConfig)
	{
		BiomeConfig->ErosionNoiseFrequency = 0.0008f;
		BiomeConfig->ErosionSeedOffset = 3456;
		BiomeConfig->bEqualizeErosion = true;
		SetLinearCurveKeys(BiomeConfig->ErosionShapeWeightCurve, { { -1.0f, 0.0f }, { 0.2f, 0.0f }, { 0.3f, 1.0f }, { 1.0f, 1.0f } });
		SetTerraceShape(BiomeConfig->NoiseShapeCurve);
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
	}

	/**
	 * The regions biomes: the defaults (continentalness off) with ApplyRegionsSettings' settings, erosion and the noise
	 * shape still off (each case turns on what it tests).
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeRegionsBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		ApplyRegionsSettings(BiomeConfig);
		return BiomeConfig;
	}

	/**
	 * The "all" biomes: MakeRegionsBiomes() with every setting of the terrain regions on: continentalness at frequency
	 * 0.0008, equalised, its default curves baked fine; the erosion field; the noise shape.
	 * @return The configuration, rooted, baked
	 */
	inline UVoxelBiomeConfiguration* MakeAllRegionsBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = MakeRegionsBiomes();
		BiomeConfig->bEnableContinentalness = true;
		BiomeConfig->ContinentalnessNoiseFrequency = 0.0008f;
		BiomeConfig->bEqualizeContinentalness = true;
		BiomeConfig->bFineContinentalnessCurves = true;
		BiomeConfig->bEnableErosion = true;
		BiomeConfig->bEnableNoiseShape = true;
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
		return BiomeConfig;
	}

	/**
	 * A plane chunk where a setting of the terrain regions moves the height: the first chunk, in rings of X and Y out to 8
	 * from the request's, with at least 64 columns whose heights with and without the setting differ by more than a voxel,
	 * at the Z of the chunk that holds the median of those columns' heights with the setting.
	 * @param Base A heightmap request on a plane (its terrain and noise; its WorldOrigin and ChunkCoord's X and Y)
	 * @param On The snapshot with the setting
	 * @param Off The snapshot without it
	 * @param OutRequest Base at the chunk found
	 * @return Whether a chunk was found
	 */
	inline bool FindRegionsChunk(const FVoxelNoiseGenerationRequest& Base, const FVoxelBiomeSnapshot& On, const FVoxelBiomeSnapshot& Off,
		FVoxelNoiseGenerationRequest& OutRequest)
	{
		const FWorldModeTerrainParams Terrain(Base.SeaLevel, Base.HeightScale, Base.BaseHeight);
		const double ChunkWorldSize = Base.ChunkSize * Base.VoxelSize;
		for (int32 Ring = 0; Ring <= 8; ++Ring)
		{
			for (int32 DY = -Ring; DY <= Ring; ++DY)
			{
				for (int32 DX = -Ring; DX <= Ring; ++DX)
				{
					if (FMath::Max(FMath::Abs(DX), FMath::Abs(DY)) != Ring)
					{
						continue;
					}
					const int32 CX = Base.ChunkCoord.X + DX;
					const int32 CY = Base.ChunkCoord.Y + DY;
					TArray<float> Heights;
					for (int32 VY = 0; VY < Base.ChunkSize; ++VY)
					{
						for (int32 VX = 0; VX < Base.ChunkSize; ++VX)
						{
							const float X = static_cast<float>(Base.WorldOrigin.X + (CX * Base.ChunkSize + VX) * Base.VoxelSize);
							const float Y = static_cast<float>(Base.WorldOrigin.Y + (CY * Base.ChunkSize + VY) * Base.VoxelSize);
							const float HeightOn = FInfinitePlaneWorldMode::SampleTerrainColumn(X, Y, Terrain, Base.NoiseParams, &On).Height;
							const float HeightOff = FInfinitePlaneWorldMode::SampleTerrainColumn(X, Y, Terrain, Base.NoiseParams, &Off).Height;
							if (FMath::Abs(HeightOn - HeightOff) > Base.VoxelSize)
							{
								Heights.Add(HeightOn);
							}
						}
					}
					if (Heights.Num() < 64)
					{
						continue;
					}
					Heights.Sort();
					OutRequest = Base;
					OutRequest.ChunkCoord = FIntVector(CX, CY,
						FMath::FloorToInt32((Heights[Heights.Num() / 2] - Base.WorldOrigin.Z) / ChunkWorldSize));
					return true;
				}
			}
		}
		return false;
	}

	/**
	 * The "all" request: MakeSteepPlane()'s terrain on a grid origin with the "all" biomes and the biome blend on, at the
	 * chunk FindRegionsChunk finds for every setting against none. The blend is on because the legacy depth material
	 * (biomes off) puts its bands at 100 and 400 uu on the CPU and at one and four voxels on the GPU, which differ at the
	 * steep plane's 75 uu voxels: a material comparison of the settings needs the biome pipeline, which both share.
	 * @param BiomeConfig The biomes (MakeAllRegionsBiomes)
	 * @param WorldOrigin The plane's grid origin
	 * @param bOutFound Whether a chunk was found
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeAllRegionsRequest(UVoxelBiomeConfiguration* BiomeConfig, const FVector& WorldOrigin, bool& bOutFound)
	{
		FVoxelNoiseGenerationRequest Base = MakeSteepPlane();
		Base.WorldOrigin = WorldOrigin;
		Base.bEnableBiomes = true;
		Base.BiomeConfiguration = BiomeConfig;
		const FVoxelBiomeSnapshot On = FVoxelBiomeSnapshot::FromConfig(BiomeConfig);
		FVoxelBiomeSnapshot Off = On;
		Off.bEnableErosion = false;
		Off.bEnableNoiseShape = false;
		Off.bEnableContinentalness = false;
		Off.RefreshTerrainNoiseGain();
		FVoxelNoiseGenerationRequest Request = Base;
		bOutFound = FindRegionsChunk(Base, On, Off, Request);
		return Request;
	}

	// ---- A biome's range of the erosion field (Biome.ErosionRange, GPUvsCPUTerrainRegionsParity's "biome_range") ----

	/**
	 * The erosion range biomes: three biomes over the whole temperature, moisture and continentalness ranges, one to a
	 * part of the erosion field, each with a surface material of its own: 0 "Gentle" on (-1, -0.2), grass; 1 "Rolling" on
	 * (-0.2, 0.4), sandstone; 2 "Rugged" on (0.4, 1), stone. Dirt under each surface, stone deep down.
	 * @param bWithRanges Whether the biomes name their erosion ranges (false: each keeps the default (-1, 1))
	 * @return The biomes, in ID order
	 */
	inline TArray<FBiomeDefinition> MakeErosionRangeBiomeList(bool bWithRanges)
	{
		const FVector2D Full(-1.0, 1.0);
		TArray<FBiomeDefinition> List;
		List.Add(FBiomeDefinition(0, TEXT("Gentle"), Full, Full, EVoxelMaterial::Grass, EVoxelMaterial::Dirt, EVoxelMaterial::Stone));
		List.Add(FBiomeDefinition(1, TEXT("Rolling"), Full, Full, EVoxelMaterial::Sandstone, EVoxelMaterial::Dirt, EVoxelMaterial::Stone));
		List.Add(FBiomeDefinition(2, TEXT("Rugged"), Full, Full, EVoxelMaterial::Stone, EVoxelMaterial::Dirt, EVoxelMaterial::Stone));
		if (bWithRanges)
		{
			List[0].ErosionRange = FVector2D(-1.0, -0.2);
			List[1].ErosionRange = FVector2D(-0.2, 0.4);
			List[2].ErosionRange = FVector2D(0.4, 1.0);
		}
		return List;
	}

	/**
	 * Gives a configuration the erosion range biomes (MakeErosionRangeBiomeList) in place of its own and rebuilds its
	 * caches, its baked curves and its GPU data. Its settings (the erosion field's flag among them) are left as they are.
	 * @param BiomeConfig The configuration
	 * @param bWithRanges Whether the biomes name their erosion ranges
	 */
	inline void SetErosionRangeBiomes(UVoxelBiomeConfiguration* BiomeConfig, bool bWithRanges = true)
	{
		BiomeConfig->Biomes = MakeErosionRangeBiomeList(bWithRanges);
		BiomeConfig->RebuildCaches();
		BiomeConfig->RebuildBakedCurves();
		BiomeConfig->BuildGpuData();
	}

	/**
	 * GPUvsCPUSphericalParity's biomes: the defaults with continentalness (the default curves), distinct underwater
	 * materials, a surface height rule above 2,500 uu of altitude, an iron and a gold ore; caches and GPU data built.
	 * @return The configuration, rooted
	 */
	inline UVoxelBiomeConfiguration* MakeSphericalParityBiomes()
	{
		UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
		BiomeConfig->AddToRoot();
		BiomeConfig->InitializeDefaults();
		BiomeConfig->bEnableContinentalness = true;
		BiomeConfig->bEnableUnderwaterMaterials = true;
		for (FBiomeDefinition& Biome : BiomeConfig->Biomes)
		{
			Biome.UnderwaterSurfaceMaterial = 20;
			Biome.UnderwaterSubsurfaceMaterial = 21;
		}
		BiomeConfig->bEnableHeightMaterials = true;
		BiomeConfig->HeightMaterialRules.Empty();
		{
			FHeightMaterialRule Rule;
			Rule.MinHeight = 2500.0f; Rule.MaxHeight = MAX_FLT; Rule.MaterialID = 6;
			Rule.bSurfaceOnly = true; Rule.MaxDepthBelowSurface = 2.0f; Rule.Priority = 10;
			BiomeConfig->HeightMaterialRules.Add(Rule);
		}
		BiomeConfig->bEnableOreVeins = true;
		BiomeConfig->GlobalOreVeins.Empty();
		{
			FOreVeinConfig Ore;
			Ore.Name = TEXT("Iron"); Ore.MaterialID = 8; Ore.MinDepth = 12.0f; Ore.MaxDepth = 0.0f;
			Ore.Shape = EOreVeinShape::Blob; Ore.Frequency = 0.004f; Ore.Threshold = 0.6f;
			Ore.SeedOffset = 111; Ore.Rarity = 1.0f; Ore.Priority = 0;
			BiomeConfig->GlobalOreVeins.Add(Ore);
			FOreVeinConfig Gold;
			Gold.Name = TEXT("Gold"); Gold.MaterialID = 9; Gold.MinDepth = 12.0f; Gold.MaxDepth = 0.0f;
			Gold.Shape = EOreVeinShape::Blob; Gold.Frequency = 0.004f; Gold.Threshold = 0.55f;
			Gold.SeedOffset = 222; Gold.Rarity = 0.5f; Gold.Priority = 1;
			BiomeConfig->GlobalOreVeins.Add(Gold);
		}
		BiomeConfig->RebuildCaches();
		return BiomeConfig;
	}

	/**
	 * GPUvsCPUSphericalParity's planet without its caves: radius 250,000 off the world origin, height scale 6,000, voxels
	 * of 75 in chunks of 32, its noise, the sea 500 under the datum.
	 * @param BiomeConfig The biomes (MakeSphericalParityBiomes)
	 * @return The world configuration, rooted
	 */
	inline UVoxelWorldConfiguration* MakeSphericalParityWorld(UVoxelBiomeConfiguration* BiomeConfig)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::SphericalPlanet;
		Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
		Config->WorldRadius = 250000.0f;
		Config->PlanetHeightScale = 6000.0f;
		Config->BaseHeight = 0.0f;
		Config->PlanetMaxTerrainHeight = 6500.0f;
		Config->PlanetMaxTerrainDepth = 6500.0f;
		Config->VoxelSize = 75.0f;
		Config->ChunkSize = 32;
		Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Config->NoiseParams.Seed = 248675;
		Config->NoiseParams.Octaves = 3;
		Config->NoiseParams.Frequency = 0.000025f;
		Config->NoiseParams.Lacunarity = 1.681f;
		Config->NoiseParams.Persistence = 0.5f;
		Config->BiomeConfiguration = BiomeConfig;
		Config->bEnableBiomes = true;
		Config->bEnableCaves = false;
		Config->bEnableWaterLevel = true;
		Config->WaterRadius = 250000.0f - 500.0f;
		return Config;
	}

	/**
	 * A request for a chunk of a world as UVoxelChunkManager builds it: the world-mode fields from the factory, the rest
	 * from the configuration.
	 * @param Config The world
	 * @param ChunkCoord The chunk
	 * @return The request
	 */
	inline FVoxelNoiseGenerationRequest MakeWorldRequest(const UVoxelWorldConfiguration& Config, const FIntVector& ChunkCoord)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = Config.ChunkSize;
		Request.VoxelSize = Config.VoxelSize;
		Request.NoiseParams = Config.NoiseParams;
		FVoxelWorldModeFactory::FillGenerationRequest(Config, Request);
		Request.bEnableBiomes = Config.bEnableBiomes;
		Request.BiomeConfiguration = Config.BiomeConfiguration;
		Request.bEnableCaves = Config.bEnableCaves;
		Request.CaveConfiguration = Config.CaveConfiguration;
		Request.bEnableWaterLevel = Config.bEnableWaterLevel;
		Request.WaterLevel = Config.WaterLevel;
		Request.WaterRadius = Config.WaterRadius;
		return Request;
	}

	/**
	 * VoxelDemo's terrain without its assets (the values `Scripts/setup_demo_world.py` writes): InfinitePlane with dual
	 * contouring, chunks of 64 voxels of 75, the grid origin (12345, 54321, 0), sea level -1000, height scale 8000,
	 * Simplex seed 248675 at frequency 0.000006, 5 octaves, continentalness on at 0.0000033 (seed offset 9012, equalised)
	 * with the demo's two curves (32-sample bake), the default biomes, the water level at -1500, caves off; the erosion
	 * field, the shape curve and the fine bake off. Its heights are the ones a rounding change in the GPU's height step
	 * shows in (the terrain variety plan's T3: the off path's height step). The values are a copy frozen at 2026-12-12:
	 * when the script's values move, this stays as it is and is no longer VoxelDemo's terrain, only a fixed world whose
	 * lines are recorded.
	 * @param OutBiomes The biome configuration made (rooted; the caller removes it from the root)
	 * @return The world (rooted; the caller removes it from the root)
	 */
	inline UVoxelWorldConfiguration* MakeDemoTerrainWorld(UVoxelBiomeConfiguration*& OutBiomes)
	{
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
		Biomes->AddToRoot();
		Biomes->InitializeDefaults();
		Biomes->bEnableContinentalness = true;
		Biomes->ContinentalnessNoiseFrequency = 0.0000033f;
		Biomes->ContinentalnessSeedOffset = 9012;
		Biomes->bEqualizeContinentalness = true;
		SetLinearCurveKeys(Biomes->ContinentalnessHeightCurve,
			{ { -1.0f, -3000.0f }, { -0.45f, -800.0f }, { -0.25f, 150.0f }, { 0.3f, 1200.0f }, { 0.75f, 3500.0f }, { 1.0f, 6000.0f } });
		SetLinearCurveKeys(Biomes->ContinentalnessHeightScaleCurve,
			{ { -1.0f, 0.15f }, { -0.3f, 0.2f }, { 0.2f, 0.5f }, { 0.7f, 1.1f }, { 1.0f, 1.5f } });
		Biomes->RebuildBakedCurves();
		Biomes->BuildGpuData();

		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
		Config->ChunkSize = 64;
		Config->VoxelSize = 75.0f;
		Config->SeaLevel = -1000.0f;
		Config->BaseHeight = 0.0f;
		Config->HeightScale = 8000.0f;
		Config->WorldSeed = 203652;
		Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		Config->NoiseParams.Seed = 248675;
		Config->NoiseParams.Frequency = 0.000006f;
		Config->NoiseParams.Octaves = 5;
		Config->NoiseParams.Lacunarity = 2.0f;
		Config->NoiseParams.Persistence = 0.5f;
		Config->bEnableBiomes = true;
		Config->BiomeConfiguration = Biomes;
		Config->bEnableCaves = false;
		Config->bEnableWaterLevel = true;
		Config->WaterLevel = -1500.0f;
		OutBiomes = Biomes;
		return Config;
	}

	// ---- The digest's cases ----

	/**
	 * "plane": GPUvsCPUMaterialParity's request with the biomes off (no configuration).
	 * @return The request
	 */
	inline FHeldRequest MakePlane()
	{
		FHeldRequest Held;
		UVoxelBiomeConfiguration* Biomes = Held.Hold(MakeMaterialParityBiomes());
		Held.Request = MakeMaterialParityRequest(Biomes);
		Held.Request.bEnableBiomes = false;
		Held.Request.BiomeConfiguration = nullptr;
		return Held;
	}

	/**
	 * "plane_biomes": GPUvsCPUMaterialParity's request as the test makes it.
	 * @return The request and its biomes, rooted
	 */
	inline FHeldRequest MakePlaneBiomes()
	{
		FHeldRequest Held;
		Held.Request = MakeMaterialParityRequest(Held.Hold(MakeMaterialParityBiomes()));
		return Held;
	}

	/**
	 * "plane_caves": GPUvsCPUCavesParity's first request.
	 * @return The request and its biomes and caves, rooted
	 */
	inline FHeldRequest MakePlaneCaves()
	{
		FHeldRequest Held;
		UVoxelBiomeConfiguration* Biomes = Held.Hold(MakeDefaultParityBiomes());
		UVoxelCaveConfiguration* Caves = Held.Hold(MakeCavesParityCaves());
		Held.Request = MakeCavesParityRequest(Biomes, Caves);
		return Held;
	}

	/**
	 * "plane_water": GPUvsCPUWaterParity's first request.
	 * @return The request and its biomes, rooted
	 */
	inline FHeldRequest MakePlaneWater()
	{
		FHeldRequest Held;
		Held.Request = MakeWaterParityRequest(Held.Hold(MakeWaterParityBiomes()));
		return Held;
	}

	/**
	 * "island": GPUvsCPUIslandBowlParity's first request.
	 * @return The request and its biomes, rooted
	 */
	inline FHeldRequest MakeIsland()
	{
		FHeldRequest Held;
		Held.Request = MakeIslandBowlParityRequest(Held.Hold(MakeIslandBowlParityBiomes()));
		return Held;
	}

	/**
	 * "valleys": GPUvsCPUValleyParity's "Valley floor 1" site.
	 * @param bOutFound Whether the site was found
	 * @return The request and its biomes, rooted; the network is held by the request
	 */
	inline FHeldRequest MakeValleys(bool& bOutFound)
	{
		FHeldRequest Held;
		const FValleyParityWorld World(Held.Hold(MakeDefaultParityBiomes()));
		bOutFound = MakeValleyParityFloorRequest(World, Held.Request);
		return Held;
	}

	/**
	 * "ravines": GPUvsCPUValleyParity's world with ravines (AddRavines), the chunk at a ravine floor's middle
	 * (MakeRavineParityFloorRequest).
	 * @param bOutFound Whether the site was found
	 * @return The request and its biomes, rooted; the network is held by the request
	 */
	inline FHeldRequest MakeRavines(bool& bOutFound)
	{
		FHeldRequest Held;
		FValleyParityWorld World(Held.Hold(MakeDefaultParityBiomes()));
		AddRavines(World);
		bOutFound = MakeRavineParityFloorRequest(World, Held.Request);
		return Held;
	}

	/**
	 * "lines": GPUvsCPULineParity's first site, the diagonal line on a grade.
	 * @return The request and its biomes, rooted
	 */
	inline FHeldRequest MakeLines()
	{
		FHeldRequest Held;
		Held.Request = MakeLineParityDiagonalRequest(Held.Hold(MakeDefaultParityBiomes()));
		return Held;
	}

	/**
	 * "waterbodies": GPUvsCPUWaterBodiesParity's first site, the plane lake with the sea on.
	 * @param CPUGenerator An initialised CPU generator (the lake's level is read from a dry run)
	 * @return The request and its biomes, rooted; the water levels are held by the request
	 */
	inline FHeldRequest MakeWaterBodies(FVoxelCPUNoiseGenerator& CPUGenerator)
	{
		FHeldRequest Held;
		UVoxelBiomeConfiguration* Biomes = Held.Hold(MakeWaterBodiesParityBiomes(false));
		const TSharedRef<const FVoxelWaterLake> Footprint = MakeWaterBodiesParityFootprint();
		TArray<int32> Tops;
		const double LakeLevel = MakeWaterBodiesParityLakeLevel(CPUGenerator, Biomes, Tops);
		Held.Request = MakeWaterBodiesParityLakeRequest(Biomes, LakeLevel, Footprint);
		return Held;
	}

	/**
	 * "zones": the "plane" request with one flatten zone (as VoxelConditioningTests.cpp makes them: inner radius 300,
	 * falloff 100, strength 1) centred on chunk (3, 1, 0)'s +X face, X 6,400, Y 2,400, so it spans that chunk and the one
	 * at +1 X; its target 800 is the chunk's middle height.
	 * @return The request
	 */
	inline FHeldRequest MakeZones()
	{
		FHeldRequest Held = MakePlane();
		Held.Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(6400.0, 2400.0), 300.0f, 100.0f, 800.0f, 1.0f));
		return Held;
	}

	// ---- The supplementary digest's cases (VoxelWorlds.Generation.DigestExtra) ----

	/**
	 * Adds to a request on LineParity's grid origin (the line plane's and the valley world's) a levelled diagonal line
	 * across its chunk, with a band of material 30 four voxels deep and a minimum cave depth, and a flatten zone in the
	 * chunk clear of the line, so the column pass's line and zone branches both run in the chunk.
	 * @param Request The request; its WorldOrigin is LineParity::PlaneOrigin()
	 * @param Target The line's middle target height and the zone's target (a world Z)
	 * @param MinCaveDepth The line's minimum cave depth, in voxels
	 */
	inline void AddDigestExtraLineAndZone(FVoxelNoiseGenerationRequest& Request, float Target, float MinCaveDepth)
	{
		const double Size = Request.ChunkSize * Request.VoxelSize;
		const FVector2D Corner(Request.ChunkCoord.X * Size, Request.ChunkCoord.Y * Size);
		FVoxelConditioningLineSurface Surface;
		Surface.BandMaterialID = 30;
		Surface.BandDepth = 4.0f;
		Surface.MinCaveDepth = MinCaveDepth;
		Request.Conditioning.Lines.Add(MakeLineParityPlaneLine(Corner + FVector2D(-0.25 * Size, -0.2 * Size), Corner + FVector2D(1.25 * Size, 1.2 * Size),
			Target - 300.0f, Target + 300.0f, EVoxelConditioningLineBlend::Level, 7, Surface));
		const FVector PlaneOrigin = LineParity::PlaneOrigin();
		Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(PlaneOrigin.X + Corner.X + 0.75 * Size, PlaneOrigin.Y + Corner.Y + 0.25 * Size),
			300.0f, 300.0f, Target, 1.0f));
	}

	/**
	 * "registry": the line plane's chunk (3, 1, 0) with the biomes on and no biome configuration, so the generator takes
	 * the static registry's fallback for the climate and the blend; a line with a band and a zone in the chunk (the
	 * fallback writes the band).
	 * @return The request
	 */
	inline FHeldRequest MakeRegistry()
	{
		FHeldRequest Held;
		Held.Request = MakeLineParityPlaneRequest(FIntVector(3, 1, 0), nullptr);
		AddDigestExtraLineAndZone(Held.Request, 1200.0f, 0.0f);
		return Held;
	}

	/**
	 * "registry_caves_water": "registry" with GPUvsCPUCavesParity's caves (an underwater minimum depth of 6 voxels), the
	 * line's minimum cave depth 6 and the water at 1,000, inside the chunk, so the fallback's caves run with columns over
	 * and under the water.
	 * @return The request and its caves, rooted
	 */
	inline FHeldRequest MakeRegistryCavesWater()
	{
		FHeldRequest Held;
		UVoxelCaveConfiguration* Caves = Held.Hold(MakeCavesParityCaves());
		Caves->UnderwaterMinDepth = 6.0f;
		Held.Request = MakeLineParityPlaneRequest(FIntVector(3, 1, 0), nullptr);
		Held.Request.bEnableCaves = true;
		Held.Request.CaveConfiguration = Caves;
		Held.Request.bEnableWaterLevel = true;
		Held.Request.WaterLevel = 1000.0f;
		AddDigestExtraLineAndZone(Held.Request, 1200.0f, 6.0f);
		return Held;
	}

	/**
	 * "island_all": GPUvsCPUValleyParity's "Valley floor 1" chunk made an island (IslandBowl) whose falloff crosses the
	 * chunk, with GPUvsCPUIslandBowlParity's biomes (continentalness on), the valley network, a line and a zone: every
	 * branch of the island's column pass in the same chunks.
	 * @param bOutFound Whether the valley site was found
	 * @return The request and its biomes, rooted; the network is held by the request
	 */
	inline FHeldRequest MakeIslandAll(bool& bOutFound)
	{
		FHeldRequest Held;
		const FValleyParityWorld World(Held.Hold(MakeIslandBowlParityBiomes()));
		bOutFound = MakeValleyParityFloorRequest(World, Held.Request);
		if (!bOutFound)
		{
			return Held;
		}
		FVoxelNoiseGenerationRequest& Request = Held.Request;
		const double Size = Request.ChunkSize * Request.VoxelSize;
		const FVector Chunk = Request.GetChunkWorldPosition();
		Request.WorldMode = EWorldMode::IslandBowl;
		// A circular island centred half a chunk off the chunk's -X face: its falloff (2,000 to 4,000 from the centre)
		// crosses the chunk, down to an edge height a quarter of the way up the chunk.
		Request.IslandParams.Shape = EIslandShape::Circular;
		Request.IslandParams.IslandRadius = 2000.0f;
		Request.IslandParams.SizeY = 2000.0f;
		Request.IslandParams.FalloffWidth = 2000.0f;
		Request.IslandParams.FalloffType = EIslandFalloffType::Smooth;
		Request.IslandParams.CenterX = static_cast<float>(Chunk.X - 0.5 * Size);
		Request.IslandParams.CenterY = static_cast<float>(Chunk.Y + 0.5 * Size);
		Request.IslandParams.EdgeHeight = static_cast<float>(Chunk.Z + 0.25 * Size);
		AddDigestExtraLineAndZone(Request, static_cast<float>(Chunk.Z + 0.5 * Size), 4.0f);
		return Held;
	}

	/**
	 * "plane_all": GPUvsCPUValleyParity's "Valley floor 1" chunk with GPUvsCPUWaterBodiesParity's biomes (underwater
	 * materials), GPUvsCPUCavesParity's caves (an underwater minimum depth of 6 voxels), the valley network, a line, a
	 * zone, a sea a chunk under the chunk and a lake over part of it at the chunk's middle height.
	 * @param bOutFound Whether the valley site was found
	 * @return The request and its biomes and caves, rooted; the network and the water levels are held by the request
	 */
	inline FHeldRequest MakePlaneAll(bool& bOutFound)
	{
		FHeldRequest Held;
		UVoxelBiomeConfiguration* Biomes = Held.Hold(MakeWaterBodiesParityBiomes(false));
		UVoxelCaveConfiguration* Caves = Held.Hold(MakeCavesParityCaves());
		Caves->UnderwaterMinDepth = 6.0f;
		const FValleyParityWorld World(Biomes);
		bOutFound = MakeValleyParityFloorRequest(World, Held.Request);
		if (!bOutFound)
		{
			return Held;
		}
		FVoxelNoiseGenerationRequest& Request = Held.Request;
		const double Size = Request.ChunkSize * Request.VoxelSize;
		const FVector Chunk = Request.GetChunkWorldPosition();
		const double Middle = Chunk.Z + 0.5 * Size;
		Request.bEnableCaves = true;
		Request.CaveConfiguration = Caves;
		AddDigestExtraLineAndZone(Request, static_cast<float>(Middle), 4.0f);
		const float SeaLevel = static_cast<float>(Chunk.Z - Size);
		Request.bEnableWaterLevel = true;
		Request.WaterLevel = SeaLevel;
		// A 1,500 uu square lake of 150 uu cells from a tenth of the chunk in X and 0.4 of it in Y.
		const TSharedRef<const FVoxelWaterLake> Footprint = FVoxelWaterLake::Make(FVector2D(Chunk.X + 0.1 * Size, Chunk.Y + 0.4 * Size),
			150.0, FIntPoint(10, 10), TBitArray<>(true, 100));
		CarryWaterLevels(Request, FVoxelSeaSurface::MakePlane(SeaLevel), FVoxelWaterFrame(), { MakeWaterBodiesParityLake(Middle, Footprint, 4.0f) });
		return Held;
	}

	/**
	 * "regions": GPUvsCPUTerrainRegionsParity's "all" request (MakeAllRegionsRequest on the world's origin): the fine
	 * continentalness bake, the erosion field and the noise shape together.
	 * @param bOutFound Whether the chunk was found
	 * @return The request and its biomes, rooted
	 */
	inline FHeldRequest MakeRegions(bool& bOutFound)
	{
		FHeldRequest Held;
		Held.Request = MakeAllRegionsRequest(Held.Hold(MakeAllRegionsBiomes()), FVector::ZeroVector, bOutFound);
		return Held;
	}

	// ---- Cave entrances (VoxelCaveEntranceTests.cpp, VoxelCaveEntranceRuleTests.cpp) ----

	/**
	 * A world configuration with the objects it points at, each rooted while the holder lives and removed from the root
	 * when it goes. Move-only, as FHeldRequest.
	 */
	struct FHeldWorld
	{
		/** The world */
		UVoxelWorldConfiguration* Config = nullptr;
		/** The rooted objects: the world and the configurations it names */
		TArray<UObject*> Rooted;

		FHeldWorld() = default;
		FHeldWorld(const FHeldWorld&) = delete;
		FHeldWorld& operator=(const FHeldWorld&) = delete;
		FHeldWorld(FHeldWorld&& Other)
			: Config(Other.Config), Rooted(MoveTemp(Other.Rooted))
		{
			Other.Config = nullptr;
			Other.Rooted.Reset();
		}
		FHeldWorld& operator=(FHeldWorld&&) = delete;
		~FHeldWorld()
		{
			for (UObject* Object : Rooted)
			{
				if (Object)
				{
					Object->RemoveFromRoot();
				}
			}
		}
	};

	/**
	 * The deep draft: the four layers of the cave configuration asset T5_Deep_CaveConfig (written out from its
	 * `caves_spec_final.json`: a noodle layer 4 to 33 voxels down, a spaghetti layer 20 to 120, a cheese layer 80 to 293
	 * and a wide cheese layer from 240 down), no biome override, no underwater minimum depth, no wall material, the
	 * deepen-only flag off and the entrances off.
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeCavesDeepDraftCaves()
	{
		UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
		Caves->AddToRoot();
		Caves->bEnableCaves = true;
		Caves->BiomeOverrides.Empty();
		Caves->UnderwaterMinDepth = 0.0f;
		Caves->bOverrideCaveWallMaterial = false;
		Caves->CaveLayers.Empty();
		auto AddLayer = [Caves](ECaveType Type, int32 Seed, float Frequency, int32 Octaves, float Threshold, float Falloff, float MinDepth,
			float MaxDepth, float Fade, float VerticalScale, int32 Seed2, float Frequency2)
		{
			FCaveLayerConfig Layer;
			Layer.bEnabled = true;
			Layer.CaveType = Type;
			Layer.SeedOffset = Seed;
			Layer.Frequency = Frequency;
			Layer.Octaves = Octaves;
			Layer.Persistence = 0.5f;
			Layer.Lacunarity = 2.0f;
			Layer.Threshold = Threshold;
			Layer.CarveStrength = 1.0f;
			Layer.CarveFalloff = Falloff;
			Layer.MinDepth = MinDepth;
			Layer.MaxDepth = MaxDepth;
			Layer.DepthFadeWidth = Fade;
			Layer.VerticalScale = VerticalScale;
			Layer.SecondNoiseSeedOffset = Seed2;
			Layer.SecondNoiseFrequencyScale = Frequency2;
			Caves->CaveLayers.Add(Layer);
		};
		AddLayer(ECaveType::Noodle, 6001, 0.0003f, 2, 0.12f, 0.06f, 4.0f, 33.0f, 3.0f, 0.45f, 8888, 1.5f);
		AddLayer(ECaveType::Spaghetti, 6101, 0.0002f, 3, 0.15f, 0.1f, 20.0f, 120.0f, 4.0f, 0.5f, 7777, 1.2f);
		AddLayer(ECaveType::Cheese, 6201, 0.00025f, 3, 0.33f, 0.2f, 80.0f, 293.0f, 6.0f, 0.6f, 7777, 1.2f);
		AddLayer(ECaveType::Cheese, 6301, 0.00008f, 3, 0.3f, 0.2f, 240.0f, 0.0f, 8.0f, 0.8f, 7777, 1.2f);
		Caves->Entrances = FVoxelCaveEntranceSettings();
		return Caves;
	}

	/**
	 * The cave configuration of the entrance tests: the deep draft (MakeCavesDeepDraftCaves) with the entrances on at the
	 * settings' defaults.
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeEntranceCaves()
	{
		UVoxelCaveConfiguration* Caves = MakeCavesDeepDraftCaves();
		Caves->Entrances.bEnableEntrances = true;
		return Caves;
	}

	/**
	 * Today's caves of VoxelDemo, as `CAVE_SYSTEM.md` ("The demo configuration") gives DemoCaveConfig: the default
	 * layers (UVoxelCaveConfiguration::InitializeDefaults) with the cheese layer 27 to 60 voxels down (fade 6), the
	 * spaghetti layer 20 to 45 (threshold 0.15, fade 4, vertical scale 0.5), the noodle layer disabled, an underwater
	 * minimum depth of 25 and biome 3's cave scale 0. Nothing carves under 66 voxels (49.5 m at a voxel of 75).
	 * @return The configuration, rooted
	 */
	inline UVoxelCaveConfiguration* MakeDemoCaves()
	{
		UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
		Caves->AddToRoot();
		Caves->InitializeDefaults();
		check(Caves->CaveLayers.Num() == 3);
		Caves->bEnableCaves = true;
		FCaveLayerConfig& Cheese = Caves->CaveLayers[0];
		Cheese.MinDepth = 27.0f;
		Cheese.MaxDepth = 60.0f;
		Cheese.DepthFadeWidth = 6.0f;
		FCaveLayerConfig& Spaghetti = Caves->CaveLayers[1];
		Spaghetti.Threshold = 0.15f;
		Spaghetti.MinDepth = 20.0f;
		Spaghetti.MaxDepth = 45.0f;
		Spaghetti.DepthFadeWidth = 4.0f;
		Spaghetti.VerticalScale = 0.5f;
		Caves->CaveLayers[2].bEnabled = false;
		Caves->UnderwaterMinDepth = 25.0f;
		Caves->BiomeOverrides.Empty();
		FBiomeCaveOverride Biome3;
		Biome3.BiomeID = 3;
		Biome3.CaveScale = 0.0f;
		Biome3.MinDepthOverride = -1.0f;
		Caves->BiomeOverrides.Add(Biome3);
		return Caves;
	}

	/**
	 * The entrance tests' world: MakeDemoTerrainWorld()'s plane (voxel 75, chunk 64, its sea at -1500) with the caves on
	 * (MakeEntranceCaves).
	 * @return The world and its biomes and caves, rooted
	 */
	inline FHeldWorld MakeEntranceWorld()
	{
		FHeldWorld Held;
		UVoxelBiomeConfiguration* Biomes = nullptr;
		Held.Config = MakeDemoTerrainWorld(Biomes);
		Held.Rooted.Add(Held.Config);
		Held.Rooted.Add(Biomes);
		UVoxelCaveConfiguration* Caves = MakeEntranceCaves();
		Held.Rooted.Add(Caves);
		Held.Config->bEnableCaves = true;
		Held.Config->CaveConfiguration = Caves;
		return Held;
	}

	/**
	 * MakeEntranceWorld() with MakeReliefPlane()'s 3D relief (amplitude 1800, wavelength 3300, 3 octaves, the region mask
	 * off, the slope weight off with its floor at 0.25).
	 * @return The world and its biomes, caves and terrain shape, rooted
	 */
	inline FHeldWorld MakeEntranceReliefWorld()
	{
		FHeldWorld Held = MakeEntranceWorld();
		UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>();
		Shape->AddToRoot();
		Held.Rooted.Add(Shape);
		Shape->Settings.Relief3D.bEnabled = true;
		Shape->Settings.Relief3D.Amplitude = 1800.0f;
		Shape->Settings.Relief3D.Wavelength = 3300.0f;
		Shape->Settings.Relief3D.Octaves = 3;
		Shape->Settings.Relief3D.bRegionMask = false;
		Shape->Settings.Relief3D.bSlopeWeight = false;
		Shape->Settings.Relief3D.MinSlopeWeight = 0.25f;
		Held.Config->TerrainShapeConfiguration = Shape;
		return Held;
	}

	/**
	 * A context for FVoxelCaveEntrances::ComputeCell from a world, as the chunk manager fills one: the world mode from the
	 * factory, the world's noise, voxel size, biomes and caves, its sanitised entrance settings, its grid's origin and
	 * its floor, with the conditioning and the water given.
	 * @param World The world
	 * @param Conditioning The conditioning the cells read
	 * @param Water The water levels the cells read (FVoxelWaterLevels::FromConfig for the world's sea alone)
	 * @return The context
	 */
	inline FVoxelCaveEntranceContext MakeEntranceContext(const UVoxelWorldConfiguration& World, FVoxelConditioning Conditioning, FVoxelWaterLevels Water)
	{
		FVoxelCaveEntranceContext Context;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(World);
		Context.WorldMode = Mode;
		Context.Noise = World.GetNoiseParams();
		Context.VoxelSize = World.VoxelSize;
		Context.bEnableBiomes = World.bEnableBiomes;
		Context.Caves = World.bEnableCaves ? World.CaveConfiguration.Get() : nullptr;
		Context.Settings = World.CaveConfiguration ? World.CaveConfiguration->Entrances.Sanitized(World.VoxelSize) : FVoxelCaveEntranceSettings();
		Context.Conditioning = MoveTemp(Conditioning);
		Context.Water = MoveTemp(Water);
		Context.GridOrigin = World.WorldOrigin;
		Context.FloorZ = Mode->GetWorldBounds().MinZ;
		return Context;
	}

	/**
	 * "entrances" (VoxelWorlds.Generation.DigestExtra): MakeEntranceWorld()'s chunk at the middle point of the first tunnel
	 * of at least 6 points among the cells (-3, -3) to (2, 2) in Y then X order, with the world's store
	 * (FVoxelCaveEntrances::Create) on the request holding every cell in the reach of the digest's four chunks (the
	 * request's, +1 X, +1 Z and -1 Z), each computed with the world's sea and no conditioning. "Entrances blocks"
	 * (GPUvsCPUCaveEntranceParity) is the same of the block world.
	 * @param bOutFound Whether such a tunnel was found
	 * @param Meshing The world's meshing mode; EMeshingMode::Cubic makes the same world a block world
	 * @return The request and the world's objects, rooted; the store is held by the request
	 */
	inline FHeldRequest MakeEntrances(bool& bOutFound, EMeshingMode Meshing = EMeshingMode::DualContouring)
	{
		FHeldRequest Held;
		FHeldWorld World = MakeEntranceWorld();
		Held.Rooted = MoveTemp(World.Rooted);
		World.Rooted.Reset();
		World.Config->MeshingMode = Meshing;
		bOutFound = false;
		const UVoxelWorldConfiguration& Config = *World.Config;
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(Config);
		if (!Store.IsValid())
		{
			return Held;
		}
		const FVoxelCaveEntranceContext Context = MakeEntranceContext(Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(Config));
		FVector Middle = FVector::ZeroVector;
		for (int32 Y = -3; Y <= 2 && !bOutFound; ++Y)
		{
			for (int32 X = -3; X <= 2 && !bOutFound; ++X)
			{
				const TSharedRef<const FVoxelCaveEntranceCell> Cell = Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(X, Y)));
				if (Cell->bHasSite && Cell->Site.Points.Num() >= 6)
				{
					Middle = Cell->Site.Points[Cell->Site.Points.Num() / 2];
					bOutFound = true;
				}
			}
		}
		if (!bOutFound)
		{
			return Held;
		}
		const float ChunkWorldSize = Config.ChunkSize * Config.VoxelSize;
		const FVector Chunk = (Middle - Config.WorldOrigin) / ChunkWorldSize;
		Held.Request = MakeWorldRequest(Config, FIntVector(FMath::FloorToInt32(Chunk.X), FMath::FloorToInt32(Chunk.Y), FMath::FloorToInt32(Chunk.Z)));
		Held.Request.CaveEntrances = Store;
		const FVector Origin = Held.Request.GetChunkWorldPosition();
		const FBox Box(Origin - FVector(0.0, 0.0, ChunkWorldSize), Origin + FVector(2.0 * ChunkWorldSize, ChunkWorldSize, 2.0 * ChunkWorldSize));
		TArray<FIntPoint> Cells;
		Store->GetCellsInReach(Box, Cells);
		for (const FIntPoint& Cell : Cells)
		{
			if (!Store->FindCell(Cell).IsValid())
			{
				Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Cell));
			}
		}
		return Held;
	}

	// ---- The world's floor (D228) ----

	/**
	 * A world with a floor: GPUvsCPUCavesParity's terrain (an infinite plane meshed by dual contouring unless asked, chunks of
	 * 16 voxels of 100, Simplex seed 4325 at 0.0025, 4 octaves, height scale 4000, sea level and base height 0;
	 * its lowest ground at -4000) with the biomes and the water off, the caves on and the given underground depth. Its
	 * floor is at -4000 less the depth in uu.
	 * @param DepthMetres The world's UndergroundDepth, metres
	 * @param Caves The caves, rooted (held by the result); the deep draft (MakeCavesDeepDraftCaves, its fourth layer with no
	 *        maximum depth) when null
	 * @param Meshing The meshing mode; EMeshingMode::Cubic makes the same world a block world
	 * @return The world and its caves, rooted
	 */
	inline FHeldWorld MakeFloorWorld(float DepthMetres, UVoxelCaveConfiguration* Caves = nullptr,
		EMeshingMode Meshing = EMeshingMode::DualContouring)
	{
		FHeldWorld Held;
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Held.Config = Config;
		Held.Rooted.Add(Config);
		if (!Caves)
		{
			Caves = MakeCavesDeepDraftCaves();
		}
		Held.Rooted.Add(Caves);
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = Meshing;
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
		Config->UndergroundDepth = DepthMetres;
		return Held;
	}

	/**
	 * The chunk layer holding a world Z, as the request's GetChunkWorldPosition places chunks.
	 * @param World The world
	 * @param Z World Z
	 * @return The layer's chunk Z
	 */
	inline int32 GetChunkLayerAt(const UVoxelWorldConfiguration& World, double Z)
	{
		const double ChunkWorldSize = static_cast<double>(World.ChunkSize) * World.VoxelSize;
		return FMath::FloorToInt32((Z - World.WorldOrigin.Z) / ChunkWorldSize);
	}

	/**
	 * Whether the floor's fade shows in a chunk: some voxel's density with the floor lies strictly between its density
	 * without the floor (bCaveFloor false) and solid (255), so the fade is neither 0 nor 1 there.
	 * @param Generator The CPU generator
	 * @param Request The chunk's request, with the floor
	 * @return How many voxels show it
	 */
	inline int32 CountFloorFadeVoxels(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Request)
	{
		FVoxelNoiseGenerationRequest Without = Request;
		Without.bCaveFloor = false;
		TArray<FVoxelData> With;
		TArray<FVoxelData> Plain;
		Generator.GenerateChunkCPU(Request, With);
		Generator.GenerateChunkCPU(Without, Plain);
		int32 Count = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Plain.Num(); ++Index)
		{
			Count += (Plain[Index].Density < With[Index].Density && With[Index].Density < 255) ? 1 : 0;
		}
		return Count;
	}

	/**
	 * "floor" (VoxelWorlds.Generation.DigestExtra) and "Caves floor" (GPUvsCPUCavesParity): MakeFloorWorld(196.5)'s floor at
	 * -23650, three and a half voxels over the bottom of the chunk layer -15, so the chunk holds voxels under the floor,
	 * the floor's fade off the voxel grid and voxels over the fade. The chunk: the first of that layer over the columns
	 * (0, 0) to (7, 7), in Y then X order, where the fade shows in at least 20 voxels (CountFloorFadeVoxels). "Caves floor
	 * blocks" (GPUvsCPUCavesParity) is the same of the block world.
	 * @param bOutFound Whether such a chunk was found
	 * @param Meshing The world's meshing mode
	 * @return The request and the world's objects, rooted
	 */
	inline FHeldRequest MakeCavesFloor(bool& bOutFound, EMeshingMode Meshing = EMeshingMode::DualContouring)
	{
		FHeldRequest Held;
		FHeldWorld World = MakeFloorWorld(196.5f, nullptr, Meshing);
		Held.Rooted = MoveTemp(World.Rooted);
		World.Rooted.Reset();
		bOutFound = false;
		const UVoxelWorldConfiguration& Config = *World.Config;
		const double FloorZ = static_cast<double>(FVoxelWorldModeFactory::Create(Config)->GetWorldBounds().MinZ);
		const int32 Layer = GetChunkLayerAt(Config, FloorZ);
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		for (int32 Y = 0; Y < 8 && !bOutFound; ++Y)
		{
			for (int32 X = 0; X < 8 && !bOutFound; ++X)
			{
				Held.Request = MakeWorldRequest(Config, FIntVector(X, Y, Layer));
				bOutFound = CountFloorFadeVoxels(Generator, Held.Request) >= 20;
			}
		}
		Generator.Shutdown();
		return Held;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
