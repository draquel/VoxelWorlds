// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelGPUNoiseGenerator.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelData.h"
#include "VoxelSeaSurface.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "IVoxelWorldMode.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelChunkLineSegments.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelValleyNetwork.h"
#include "VoxelValleyConfiguration.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelChunkWaterColumns.h"
#include "VoxelConditioningLine.h"
#include "VoxelWaterLevels.h"
#include "VoxelChunkReliefColumns.h"
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelHydrology.h"
#include "VoxelRelief3D.h"
#include "VoxelCurveBake.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelCaveEntrances.h"
#include "VoxelSurfaceQuery.h"
#include "Async/ParallelFor.h"
#include "RenderingThread.h"
#include "RHI.h"             // GUsingNullRHI: GPU tests skip under -nullrhi

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCPUNoiseGeneratorTest, "VoxelWorlds.Generation.CPUNoiseGenerator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCPUNoiseGeneratorTest::RunTest(const FString& Parameters)
{
	// Create CPU generator
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	TestTrue(TEXT("Generator should be initialized"), Generator.IsInitialized());

	// Create generation request
	// Use a frequency that doesn't produce integer coordinates when scaled
	// With VoxelSize=100 and Frequency=0.1, positions become multiples of 10 (integers)
	// Perlin noise returns 0 on integer grid corners, so use 0.013 instead
	FVoxelNoiseGenerationRequest Request;
	Request.ChunkCoord = FIntVector(0, 0, 0);
	Request.ChunkSize = 16; // Use smaller chunk for faster test
	Request.VoxelSize = 100.0f;
	Request.LODLevel = 0;
	Request.NoiseParams.NoiseType = EVoxelNoiseType::Perlin;
	Request.NoiseParams.Seed = 12345;
	Request.NoiseParams.Frequency = 0.013f; // Avoids integer grid positions
	Request.NoiseParams.Octaves = 4;
	Request.NoiseParams.Lacunarity = 2.0f;
	Request.NoiseParams.Persistence = 0.5f;

	// Generate chunk data
	TArray<FVoxelData> VoxelData;
	bool bSuccess = Generator.GenerateChunkCPU(Request, VoxelData);

	TestTrue(TEXT("CPU generation should succeed"), bSuccess);

	// Verify output size
	int32 ExpectedSize = Request.ChunkSize * Request.ChunkSize * Request.ChunkSize;
	TestEqual(TEXT("Output should have correct number of voxels"), VoxelData.Num(), ExpectedSize);

	// Verify data has variation (noise should produce different density values)
	int32 NonZeroDensityCount = 0;
	int32 SolidVoxelCount = 0;
	int32 AirVoxelCount = 0;
	TSet<uint8> UniqueDensities;

	for (const FVoxelData& Voxel : VoxelData)
	{
		UniqueDensities.Add(Voxel.Density);
		if (Voxel.Density > 0)
		{
			NonZeroDensityCount++;
		}
		if (Voxel.Density >= 127)
		{
			SolidVoxelCount++;
		}
		else
		{
			AirVoxelCount++;
		}
	}

	TestTrue(TEXT("Should have some non-zero density voxels"), NonZeroDensityCount > 0);
	// With higher frequency, we should get good variation. Check for multiple unique density values.
	TestTrue(TEXT("Should have density variation (multiple unique values)"), UniqueDensities.Num() > 10);

	AddInfo(FString::Printf(TEXT("Density stats: %d solid, %d air, %d unique densities"),
		SolidVoxelCount, AirVoxelCount, UniqueDensities.Num()));

	// Test single point sampling
	// Use positions that won't land on integer grid corners after frequency scaling
	FVector TestPosition(537.0f, 523.0f, 117.0f);
	float NoiseValue = Generator.SampleNoiseAt(TestPosition, Request.NoiseParams);
	TestTrue(TEXT("Noise value should be in valid range"), NoiseValue >= -1.0f && NoiseValue <= 1.0f);

	// Test determinism - same seed should produce same results
	TArray<FVoxelData> VoxelData2;
	bool bSuccess2 = Generator.GenerateChunkCPU(Request, VoxelData2);
	TestTrue(TEXT("Second generation should succeed"), bSuccess2);
	TestEqual(TEXT("Same request should produce same results"), VoxelData[0].Density, VoxelData2[0].Density);

	// Test different seeds produce different noise values
	// Compare raw noise samples rather than density (which may round to same value)
	// Use positions that won't land on integer grid corners after frequency scaling
	FVector TestPos1(137.5f, 243.7f, 318.2f);
	FVector TestPos2(512.3f, 627.8f, 741.1f);

	float Noise1Seed1 = Generator.SampleNoiseAt(TestPos1, Request.NoiseParams);
	float Noise2Seed1 = Generator.SampleNoiseAt(TestPos2, Request.NoiseParams);

	FVoxelNoiseParams DifferentSeedParams = Request.NoiseParams;
	DifferentSeedParams.Seed = 54321;

	float Noise1Seed2 = Generator.SampleNoiseAt(TestPos1, DifferentSeedParams);
	float Noise2Seed2 = Generator.SampleNoiseAt(TestPos2, DifferentSeedParams);

	// Different seeds should produce different raw noise values
	bool bDifferentNoise = !FMath::IsNearlyEqual(Noise1Seed1, Noise1Seed2, 0.001f) ||
	                       !FMath::IsNearlyEqual(Noise2Seed1, Noise2Seed2, 0.001f);

	AddInfo(FString::Printf(TEXT("Noise seed test: Seed1=[%.4f, %.4f] Seed2=[%.4f, %.4f]"),
		Noise1Seed1, Noise2Seed1, Noise1Seed2, Noise2Seed2));

	TestTrue(TEXT("Different seeds should produce different noise values"), bDifferentNoise);

	Generator.Shutdown();
	TestFalse(TEXT("Generator should not be initialized after shutdown"), Generator.IsInitialized());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUNoiseGeneratorAsyncTest, "VoxelWorlds.Generation.GPUNoiseGeneratorAsync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUNoiseGeneratorAsyncTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	// Create GPU generator
	FVoxelGPUNoiseGenerator Generator;
	Generator.Initialize();

	TestTrue(TEXT("GPU Generator should be initialized"), Generator.IsInitialized());

	// Create generation request with frequency that avoids integer grid positions
	FVoxelNoiseGenerationRequest Request;
	Request.ChunkCoord = FIntVector(0, 0, 0);
	Request.ChunkSize = 16; // Use smaller chunk for faster test
	Request.VoxelSize = 100.0f;
	Request.LODLevel = 0;
	Request.NoiseParams.NoiseType = EVoxelNoiseType::Perlin;
	Request.NoiseParams.Seed = 12345;
	Request.NoiseParams.Frequency = 0.013f; // Avoids integer grid positions
	Request.NoiseParams.Octaves = 4;
	Request.NoiseParams.Lacunarity = 2.0f;
	Request.NoiseParams.Persistence = 0.5f;

	// Track completion
	volatile bool bCompleted = false;
	volatile bool bSucceeded = false;
	FVoxelGenerationHandle ResultHandle;

	// Generate chunk asynchronously
	FVoxelGenerationHandle Handle = Generator.GenerateChunkAsync(Request,
		FOnVoxelGenerationComplete::CreateLambda([&bCompleted, &bSucceeded, &ResultHandle](FVoxelGenerationHandle InHandle, bool bSuccess)
		{
			ResultHandle = InHandle;
			bSucceeded = bSuccess;
			bCompleted = true;
		}));

	TestTrue(TEXT("Handle should be valid"), Handle.IsValid());

	// Wait for completion (with timeout)
	double StartTime = FPlatformTime::Seconds();
	double TimeoutSeconds = 5.0;

	while (!bCompleted && (FPlatformTime::Seconds() - StartTime) < TimeoutSeconds)
	{
		FPlatformProcess::Sleep(0.01f);
		// Tick the render thread to process commands
		FlushRenderingCommands();
	}

	TestTrue(TEXT("Generation should complete within timeout"), bCompleted);
	TestTrue(TEXT("Generation should succeed"), bSucceeded);

	if (bCompleted && bSucceeded)
	{
		// Test readback
		TArray<FVoxelData> VoxelData;
		bool bReadbackSuccess = Generator.ReadbackToCPU(Handle, VoxelData);

		TestTrue(TEXT("Readback should succeed"), bReadbackSuccess);

		// Verify output size
		int32 ExpectedSize = Request.ChunkSize * Request.ChunkSize * Request.ChunkSize;
		TestEqual(TEXT("Output should have correct number of voxels"), VoxelData.Num(), ExpectedSize);

		// Verify data has variation (noise should produce variation)
		int32 NonZeroDensityCount = 0;
		for (const FVoxelData& Voxel : VoxelData)
		{
			if (Voxel.Density > 0)
			{
				NonZeroDensityCount++;
			}
		}
		TestTrue(TEXT("Should have some non-zero density voxels from GPU"), NonZeroDensityCount > 0);
	}

	// Release handle
	Generator.ReleaseHandle(Handle);

	Generator.Shutdown();

	return true;
}

// ==================== Shared GPU==CPU parity harness (Phase D) ====================
//
// The strict parity tests (InfinitePlane, IslandBowl, caves, noise types, water, ore) all follow the same
// shape: for each LOD, generate the same request on CPU and GPU, then compare the full FVoxelData.
// The GPU path runs the water/underground post-passes as compute shaders inside the generation graph
// (AddVoxelPostPassDispatches), the CPU path runs them inside GenerateChunkCPU — so this comparison
// validates the shader ports bit-for-bit. Each scenario is just "build a Request + call RunGpuCpuParity".
namespace VoxelParityHarness
{
	/** Per-channel pass thresholds (percent). Defaults match the Phase B/C parity acceptance. */
	struct FParityThresholds
	{
		float DensityClose = 99.0f;    // |ΔDensity| <= 2 (FP-boundary tolerant)
		float Mat = 95.0f;             // material exact (boundary voxels may frac-dither)
		float Biome = 98.0f;           // biome exact
		float Meta = 98.0f;            // metadata exact (cave/underground/water flags)
		float MatWhenDensEq = 99.0f;   // material exact among density-identical voxels (isolates logic from FP)
		bool bCheckMeta = true;        // some scenarios opt out of the metadata gate
		int32 WatchMaterialID = -1;    // >= 0: also require agreement on the voxels where either side has this material
		float WatchMaterialMatch = 0.0f; // ... at least this share of them (percent)
	};

	// Runs GPU-vs-CPU parity for a configured request across the given LODs. Emits per-LOD stats via AddInfo
	// and per-channel failures via AddError. Returns true iff every channel passed at every LOD.
	// Request is taken by value: the helper owns LODLevel across the sweep. OutMatWhenDensEqPct, when given, receives
	// each LOD's material(density==) percentage in LODs' order. OutDensityDiffer, when given, receives per LOD the voxels
	// whose density differs at all (X) and the largest difference in density steps (Y); the lines it logs are the same.
	// OnCompared, when bound, is called at each LOD after the line is logged with the LOD, the CPU's voxels and the
	// GPU's, and a false return fails the LOD; the lines it logs are the same.
	static bool RunGpuCpuParity(
		FAutomationTestBase& Test,
		FVoxelGPUNoiseGenerator& Generator,
		FVoxelNoiseGenerationRequest Request,
		const TCHAR* Label,
		const FParityThresholds& Thr = FParityThresholds(),
		const TArray<int32>& LODs = { 0, 1, 2 },
		TArray<float>* OutMatWhenDensEqPct = nullptr,
		TArray<FIntPoint>* OutDensityDiffer = nullptr,
		const TFunction<bool(int32, const TArray<FVoxelData>&, const TArray<FVoxelData>&)>& OnCompared = nullptr)
	{
		bool bAllPass = true;
		for (int32 LOD : LODs)
		{
			Request.LODLevel = LOD;

			TArray<FVoxelData> CPUData;
			Generator.GenerateChunkCPU(Request, CPUData); // CPU fallback: includes water + underground passes

			volatile bool bCompleted = false;
			FVoxelGenerationHandle Handle = Generator.GenerateChunkAsync(Request,
				FOnVoxelGenerationComplete::CreateLambda([&bCompleted](FVoxelGenerationHandle, bool) { bCompleted = true; }));
			const double StartTime = FPlatformTime::Seconds();
			while (!bCompleted && (FPlatformTime::Seconds() - StartTime) < 10.0)
			{
				FPlatformProcess::Sleep(0.01f);
				FlushRenderingCommands();
			}
			TArray<FVoxelData> GPUData;
			Generator.ReadbackToCPU(Handle, GPUData);
			Generator.ReleaseHandle(Handle);

			// No CPU post-passes here: the GPU graph already ran them (AddVoxelPostPassDispatches),
			// so GPUData arrives finished and the comparison validates the shader ports.

			if (CPUData.Num() != GPUData.Num() || CPUData.Num() == 0)
			{
				Test.AddError(FString::Printf(TEXT("%s LOD%d: size mismatch/empty CPU=%d GPU=%d"), Label, LOD, CPUData.Num(), GPUData.Num()));
				bAllPass = false;
				continue;
			}

			const int32 Total = CPUData.Num();
			int32 DensityClose = 0, MatMatch = 0, BiomeMatch = 0, MetaMatch = 0;
			int32 DensityEqualCount = 0, MatMatchWhenDensEqual = 0;
			int32 LargestDensityDiff = 0;
			int32 WatchedEither = 0, WatchedBoth = 0;
			int32 Reported = 0;
			for (int32 i = 0; i < Total; ++i)
			{
				const FVoxelData& C = CPUData[i];
				const FVoxelData& G = GPUData[i];
				if (FMath::Abs((int32)C.Density - (int32)G.Density) <= 2) { DensityClose++; }
				LargestDensityDiff = FMath::Max(LargestDensityDiff, FMath::Abs((int32)C.Density - (int32)G.Density));
				if (C.MaterialID == G.MaterialID) { MatMatch++; }
				if (C.BiomeID == G.BiomeID) { BiomeMatch++; }
				if (C.Metadata == G.Metadata) { MetaMatch++; }
				if (Thr.WatchMaterialID >= 0 && (C.MaterialID == Thr.WatchMaterialID || G.MaterialID == Thr.WatchMaterialID))
				{
					WatchedEither++;
					WatchedBoth += (C.MaterialID == G.MaterialID) ? 1 : 0;
				}
				if (C.Density == G.Density)
				{
					DensityEqualCount++;
					if (C.MaterialID == G.MaterialID) { MatMatchWhenDensEqual++; }
				}
				if ((C.MaterialID != G.MaterialID || C.BiomeID != G.BiomeID || C.Metadata != G.Metadata) && Reported < 8)
				{
					Test.AddInfo(FString::Printf(TEXT("%s LOD%d mismatch @%d: dens C=%d G=%d, mat C=%d G=%d, biome C=%d G=%d, meta C=%d G=%d"),
						Label, LOD, i, C.Density, G.Density, C.MaterialID, G.MaterialID, C.BiomeID, G.BiomeID, C.Metadata, G.Metadata));
					Reported++;
				}
			}

			const float DensityClosePct = 100.0f * DensityClose / Total;
			const float MatPct = 100.0f * MatMatch / Total;
			const float BiomePct = 100.0f * BiomeMatch / Total;
			const float MetaPct = 100.0f * MetaMatch / Total;
			const float MatWhenDensEqPct = DensityEqualCount > 0 ? 100.0f * MatMatchWhenDensEqual / DensityEqualCount : 100.0f;
			if (OutMatWhenDensEqPct)
			{
				OutMatWhenDensEqPct->Add(MatWhenDensEqPct);
			}
			if (OutDensityDiffer)
			{
				OutDensityDiffer->Add(FIntPoint(Total - DensityEqualCount, LargestDensityDiff));
			}

			// A CRC of the GPU output, so a change to the shader that must not move a heightmap's voxels can be checked
			// bit for bit against the previous build's log (spherical Phase 2 refactored the heightmap branch's helpers).
			const uint32 GPUCrc = FCrc::MemCrc32(GPUData.GetData(), GPUData.Num() * sizeof(FVoxelData));
			Test.AddInfo(FString::Printf(TEXT("%s LOD%d [%d voxels]: density~%.1f%%, material %.1f%%, biome %.1f%%, meta %.1f%%, material(density==) %.2f%% (density %d (%d by more than 2), material %d, biome %d, meta %d differ; GPU crc %08x)"),
				Label, LOD, Total, DensityClosePct, MatPct, BiomePct, MetaPct, MatWhenDensEqPct,
				Total - DensityEqualCount, Total - DensityClose, Total - MatMatch, Total - BiomeMatch, Total - MetaMatch, GPUCrc));
			if (OnCompared && !OnCompared(LOD, CPUData, GPUData))
			{
				bAllPass = false;
			}

			if (DensityClosePct < Thr.DensityClose) { Test.AddError(FString::Printf(TEXT("%s LOD%d density parity %.1f%% < %.1f%%"), Label, LOD, DensityClosePct, Thr.DensityClose)); bAllPass = false; }
			if (MatPct < Thr.Mat) { Test.AddError(FString::Printf(TEXT("%s LOD%d material parity %.1f%% < %.1f%%"), Label, LOD, MatPct, Thr.Mat)); bAllPass = false; }
			if (BiomePct < Thr.Biome) { Test.AddError(FString::Printf(TEXT("%s LOD%d biome parity %.1f%% < %.1f%%"), Label, LOD, BiomePct, Thr.Biome)); bAllPass = false; }
			if (Thr.bCheckMeta && MetaPct < Thr.Meta) { Test.AddError(FString::Printf(TEXT("%s LOD%d metadata parity %.1f%% < %.1f%%"), Label, LOD, MetaPct, Thr.Meta)); bAllPass = false; }
			if (MatWhenDensEqPct < Thr.MatWhenDensEq) { Test.AddError(FString::Printf(TEXT("%s LOD%d material(density==) %.2f%% < %.2f%%"), Label, LOD, MatWhenDensEqPct, Thr.MatWhenDensEq)); bAllPass = false; }
			if (Thr.WatchMaterialID >= 0)
			{
				const float WatchedPct = WatchedEither > 0 ? 100.0f * WatchedBoth / WatchedEither : 100.0f;
				Test.AddInfo(FString::Printf(TEXT("%s LOD%d material %d: %d voxels on either side, %.2f%% on both"), Label, LOD, Thr.WatchMaterialID, WatchedEither, WatchedPct));
				if (WatchedPct < Thr.WatchMaterialMatch) { Test.AddError(FString::Printf(TEXT("%s LOD%d material %d agreement %.2f%% < %.2f%%"), Label, LOD, Thr.WatchMaterialID, WatchedPct, Thr.WatchMaterialMatch)); bAllPass = false; }
			}
		}
		return bAllPass;
	}
} // namespace VoxelParityHarness

// Phase B: strict GPU==CPU parity for the FULL FVoxelData (density + material + biome + metadata) with a
// biome configuration (biomes + height rule + ore vein) + a conditioning zone, at LOD 0/1/2. Runs the CPU
// post-passes on the GPU readback (as the streaming path does) so water/underground metadata is comparable.
// The LOD>0 cases guard the Phase A LOD-stride regression (generation must be LOD-independent).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUMaterialParityTest, "VoxelWorlds.Generation.GPUvsCPUMaterialParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUMaterialParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	// The biomes (a height rule and an ore vein) and the request: VoxelGenerationTestRequests.h, shared with the digest
	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeMaterialParityBiomes();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeMaterialParityRequest(BiomeConfig);

	// Density near-identical (Phase A). Material/biome/meta exact except at density boundaries; when the
	// density is identical, material must match almost exactly (isolates logic errors from FP boundaries).
	const bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("InfinitePlane"));

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU material/biome/metadata parity across LOD 0/1/2"), bAllPass);
	return true;
}

// G39 (WORLD_MODES_REVIEW_PLAN.md §14.1): the blend zones' dither on the GPU (GpuBiomeBlendDither, GpuBlendedMaterial in
// BiomeMaterial.ush) equals the CPU's (FVoxelBiomeBlendDither, FVoxelBiomeSnapshot::PickBlendIndex). The default biomes
// with a wide blend (BiomeBlendWidth 0.5), so much of the chunk is a blend zone, on a grid whose origin is off the voxel
// grid, at LOD 0/1/2.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUBlendDitherParityTest, "VoxelWorlds.Generation.GPUvsCPUBlendDitherParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUBlendDitherParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
	BiomeConfig->AddToRoot();
	BiomeConfig->InitializeDefaults(); // Plains / Forest / Mountain / Ocean
	BiomeConfig->BiomeBlendWidth = 0.5f;
	BiomeConfig->BuildGpuData();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	FVoxelNoiseGenerationRequest Request;
	Request.ChunkCoord = FIntVector(-2, 5, 0);
	Request.ChunkSize = 32;
	Request.VoxelSize = 75.0f;
	Request.WorldOrigin = FVector(12345.0, 54321.0, -2187.5);
	Request.NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	Request.NoiseParams.Seed = 9177;
	Request.NoiseParams.Frequency = 0.0004f;
	Request.NoiseParams.Octaves = 3;
	Request.NoiseParams.Lacunarity = 2.0f;
	Request.NoiseParams.Persistence = 0.5f;
	Request.WorldMode = EWorldMode::InfinitePlane;
	Request.SeaLevel = 0.0f;
	Request.HeightScale = 800.0f;
	Request.BaseHeight = 0.0f;
	Request.bEnableBiomes = true;
	Request.BiomeConfiguration = BiomeConfig;
	// The chunk layer holding the surface (terrain within +-800 of Z 0)
	Request.ChunkCoord.Z = FMath::FloorToInt32((0.0 - Request.WorldOrigin.Z) / (Request.ChunkSize * Request.VoxelSize));

	// The chunk lies in a blend zone: two or more biomes' materials among its solid voxels (non-vacuous).
	TArray<FVoxelData> Cpu;
	GPUGenerator.GenerateChunkCPU(Request, Cpu);
	TSet<uint8> Materials;
	int32 Solid = 0;
	for (const FVoxelData& Voxel : Cpu)
	{
		if (Voxel.IsSolid())
		{
			++Solid;
			Materials.Add(Voxel.MaterialID);
		}
	}
	AddInfo(FString::Printf(TEXT("CPU, %d voxels (%d solid), %d materials"), Cpu.Num(), Solid, Materials.Num()));
	TestTrue(TEXT("The chunk holds several materials (non-vacuous)"), Materials.Num() >= 2);

	const bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("BlendDither"));

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU material parity in a blend zone, LOD 0/1/2"), bAllPass);
	return true;
}

// Phase C: GPU==CPU parity for IslandBowl mode (continentalness-modulated height + edge falloff), with
// biomes, at LOD 0/1/2. Verifies the shared heightmap path + the island falloff on the GPU match CPU.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUIslandBowlParityTest, "VoxelWorlds.Generation.GPUvsCPUIslandBowlParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUIslandBowlParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	// The biomes (continentalness with non-trivial curves) and the first request, a circular island's smooth falloff
	// edge: VoxelGenerationTestRequests.h, shared with the digest
	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeIslandBowlParityBiomes();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeIslandBowlParityRequest(BiomeConfig);

	const bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("IslandBowl"));

	// The Exponential curve (rescaled to reach 0 at the edge, KI4) has its own branch in IslandFalloff.ush.
	Request.IslandParams.FalloffType = EIslandFalloffType::Exponential;
	const bool bExponentialPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("IslandBowl Exponential"));

	// The seabed beyond the edge (WM-E1, IslandSeabedHeight in IslandFalloff.ush): a chunk past R + F (x 4,800-6,400,
	// 0-1,400 uu past the edge for y 0-1,600) at z -1,600 to 0, where the seabed slopes from EdgeHeight -1,000 toward
	// -2,200, with the slope ending inside the chunk. Then the rectangle's larger-axis distance.
	Request.IslandParams.FalloffType = EIslandFalloffType::Smooth;
	Request.IslandParams.SeabedDepth = 1200.0f;
	Request.IslandParams.SeabedSlopeWidth = 1000.0f;
	Request.ChunkCoord = FIntVector(3, 0, -1);
	const bool bSeabedPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("IslandBowl seabed"));
	Request.IslandParams.Shape = EIslandShape::Rectangle;
	Request.IslandParams.SizeY = 2000.0f;
	Request.ChunkCoord = FIntVector(3, 1, -1);
	const bool bSeabedRectPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("IslandBowl seabed rectangle"));

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU IslandBowl parity (continentalness + falloff) across LOD 0/1/2"), bAllPass);
	TestTrue(TEXT("GPU==CPU IslandBowl parity with Exponential falloff across LOD 0/1/2"), bExponentialPass);
	TestTrue(TEXT("GPU==CPU IslandBowl parity on the seabed beyond the edge across LOD 0/1/2"), bSeabedPass);
	TestTrue(TEXT("GPU==CPU IslandBowl parity on a rectangle's seabed across LOD 0/1/2"), bSeabedRectPass);
	return true;
}

// Phase D + G18: GPU==CPU parity for cave carving (cheese + tunnel layers + cave-wall material override), at
// LOD 0/1/2: the core carving (no biome overrides, no water), the cave configuration's biome overrides (a cave
// scale above 1 with a minimum-depth override, a scale of 0, a scale of 0.5), a chunk under the sea with the
// underwater minimum depth, five enabled layers of which both take the first four (D243), overrides that only deepen
// a layer's minimum depth under a biome override and under the sea (D244), and a chunk a world's floor crosses (D228). Verifies the GPU cave block (GpuCaveCarve in GenerateVoxelDensity.usf + CaveGeneration.ush)
// matches the CPU's CalculateCaveDensity/SampleCaveLayer path in the heightmap branch, overrides and underwater
// suppression included (G18, WORLD_MODES_REVIEW_PLAN.md §14.1).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUCavesParityTest, "VoxelWorlds.Generation.GPUvsCPUCavesParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUCavesParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	// The default biomes, the caves (one cheese + one tunnel layer, cave-wall override on, no biome overrides and no
	// underwater minimum depth: the core carving path) and the first request, the material test's chunk with the water
	// off: VoxelGenerationTestRequests.h, shared with the digest
	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeDefaultParityBiomes();
	UVoxelCaveConfiguration* CaveConfig = VoxelGenerationTestRequests::MakeCavesParityCaves();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeCavesParityRequest(BiomeConfig, CaveConfig);

	// Guard against a vacuous pass: confirm caves actually carved voxels. The CAVE flag is temporary
	// (cleared by the water-fill pass), so count the persistent UNDERGROUND flag on air voxels — in a
	// terrain chunk, underground air comes from cave carving.
	auto GenerateProbe = [&GPUGenerator](const FVoxelNoiseGenerationRequest& InRequest)
	{
		FVoxelNoiseGenerationRequest Probe = InRequest; Probe.LODLevel = 0;
		TArray<FVoxelData> ProbeData;
		GPUGenerator.GenerateChunkCPU(Probe, ProbeData);
		return ProbeData;
	};
	auto CountCaveAir = [&GenerateProbe](const FVoxelNoiseGenerationRequest& InRequest)
	{
		int32 UndergroundAir = 0;
		for (const FVoxelData& V : GenerateProbe(InRequest))
		{
			if (V.IsAir() && V.HasUndergroundFlag()) { UndergroundAir++; }
		}
		return UndergroundAir;
	};
	const int32 CoreCaveAir = CountCaveAir(Request);
	AddInfo(FString::Printf(TEXT("Caves probe: %d underground-air (cave) voxels of %d"), CoreCaveAir, Request.ChunkSize * Request.ChunkSize * Request.ChunkSize));
	TestTrue(TEXT("Cave config should carve some voxels (non-vacuous test)"), CoreCaveAir > 0);

	const bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves"));

	// The biome overrides. The chunk's biome: with continentalness off every column samples continentalness 0, where
	// Ocean (range ending at -0.05, inside the blend width, and priority 10) wins the blend, so the chunk is Ocean. Each
	// override set gives the chunk's biome its values, every other default biome different ones, and then a second entry
	// for the chunk's biome that the lookup must skip (the first match wins), so a GPU that read the wrong entry would
	// carve differently.
	uint8 ChunkBiome = 0;
	{
		TMap<uint8, int32> BiomeVotes;
		for (const FVoxelData& V : GenerateProbe(Request))
		{
			++BiomeVotes.FindOrAdd(V.BiomeID);
		}
		for (const TPair<uint8, int32>& Vote : BiomeVotes)
		{
			if (Vote.Value > BiomeVotes.FindRef(ChunkBiome)) { ChunkBiome = Vote.Key; }
		}
	}
	auto SetOverrides = [CaveConfig, ChunkBiome](float CaveScale, float MinDepthOverride)
	{
		auto AddOverride = [CaveConfig](uint8 BiomeID, float Scale, float MinDepth)
		{
			FBiomeCaveOverride Override;
			Override.BiomeID = BiomeID; Override.CaveScale = Scale; Override.MinDepthOverride = MinDepth;
			CaveConfig->BiomeOverrides.Add(Override);
		};
		const float OtherScale = (CaveScale > 0.0f) ? 0.0f : 1.5f;
		CaveConfig->BiomeOverrides.Empty();
		for (uint8 BiomeID = 0; BiomeID < 4; ++BiomeID) // Plains, Forest, Mountain, Ocean
		{
			AddOverride(BiomeID, (BiomeID == ChunkBiome) ? CaveScale : OtherScale, (BiomeID == ChunkBiome) ? MinDepthOverride : -1.0f);
		}
		AddOverride(ChunkBiome, OtherScale, -1.0f); // never read
	};

	// More caves from a different depth: a scale above 1 and a minimum-depth override.
	SetOverrides(1.25f, 8.0f);
	const int32 OverrideCaveAir = CountCaveAir(Request);
	AddInfo(FString::Printf(TEXT("Biome overrides probe: chunk biome %d, %d underground-air voxels with scale 1.25 and minimum depth 8, %d without"), ChunkBiome, OverrideCaveAir, CoreCaveAir));
	TestTrue(TEXT("The biome overrides change the carving in the chunk (non-vacuous)"), OverrideCaveAir > 0 && OverrideCaveAir != CoreCaveAir);
	const bool bOverridesPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves biome overrides"));

	// No caves in the biome (the demo's Ocean, CaveScale 0).
	SetOverrides(0.0f, -1.0f);
	const int32 NoCaveAir = CountCaveAir(Request);
	AddInfo(FString::Printf(TEXT("Biome scale 0 probe: %d underground-air voxels"), NoCaveAir));
	TestTrue(TEXT("A biome cave scale of 0 carves nothing where the core config carves (non-vacuous)"), NoCaveAir == 0 && CoreCaveAir > 0);
	const bool bZeroScalePass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves biome scale 0"));

	// A scale below 1 caps the carve (half of a full carve leaves a fully solid voxel at 127, still solid), so it mostly
	// softens the density and widens the cave-wall band: the scale and its clamp must match.
	SetOverrides(0.5f, -1.0f);
	{
		FVoxelNoiseGenerationRequest NoCaves = Request;
		NoCaves.bEnableCaves = false;
		const TArray<FVoxelData> Uncarved = GenerateProbe(NoCaves);
		const TArray<FVoxelData> Softened = GenerateProbe(Request);
		int32 SoftenedCount = 0;
		for (int32 i = 0; i < Uncarved.Num() && i < Softened.Num(); ++i)
		{
			SoftenedCount += (Uncarved[i].Density != Softened[i].Density) ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("Biome scale 0.5 probe: %d voxels softened by the caves, %d underground-air"), SoftenedCount, CountCaveAir(Request)));
		TestTrue(TEXT("The scale-0.5 caves soften some voxels (non-vacuous)"), SoftenedCount > 0);
	}
	const bool bHalfScalePass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves biome scale 0.5"));

	// Under the sea: a chunk whose columns' terrain is under the water level, where caves carve without the underwater
	// minimum depth and most are suppressed with it, so the GPU's suppression is exercised (a GPU without it would carve
	// here). The overrides that carve are back on: their minimum depth (8) gives way to the larger underwater one.
	// Searched like the planet's "Under the seabed" site, with the water level of the water test.
	SetOverrides(1.25f, 8.0f);
	constexpr float UnderwaterMinDepth = 25.0f;
	Request.bEnableWaterLevel = true;
	Request.WaterLevel = 800.0f;
	bool bFoundUnderSea = false;
	for (int32 Z = 0; Z >= -2 && !bFoundUnderSea; --Z)
	{
		for (int32 Y = 0; Y < 4 && !bFoundUnderSea; ++Y)
		{
			for (int32 X = 0; X < 8 && !bFoundUnderSea; ++X)
			{
				Request.ChunkCoord = FIntVector(X, Y, Z);
				CaveConfig->UnderwaterMinDepth = 0.0f;
				const int32 Unsuppressed = CountCaveAir(Request);
				CaveConfig->UnderwaterMinDepth = UnderwaterMinDepth;
				const int32 Suppressed = CountCaveAir(Request);
				// The caves deeper than the underwater minimum depth stay, so at most half survive rather than none.
				if (Unsuppressed > 200 && Suppressed * 2 < Unsuppressed)
				{
					AddInfo(FString::Printf(TEXT("Under the sea: chunk (%d, %d, %d), water level %.0f, underground air %d without the underwater minimum depth, %d with it"),
						X, Y, Z, Request.WaterLevel, Unsuppressed, Suppressed));
					bFoundUnderSea = true;
				}
			}
		}
	}
	TestTrue(TEXT("A chunk under the sea where the underwater minimum depth suppresses caves (non-vacuous)"), bFoundUnderSea);
	const bool bUnderSeaPass = bFoundUnderSea
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves under the sea"));

	// Five enabled layers, one over the generated layers' limit (D243): both generators take the first four and leave the
	// fifth out. The chunk is searched, from the first request's, for one where the fifth layer alone opens cave air in rock
	// the first four leave solid, so a CPU that took the fifth layer would differ from the GPU here.
	UVoxelCaveConfiguration* FiveCaves = VoxelGenerationTestRequests::MakeCavesFiveLayersCaves();
	FVoxelNoiseGenerationRequest FiveRequest = VoxelGenerationTestRequests::MakeCavesParityRequest(BiomeConfig, FiveCaves);
	bool bFoundFifth = false;
	{
		const auto SetOnly = [FiveCaves](int32 OnlyLayer, int32 OffLayer)
		{
			for (int32 Index = 0; Index < FiveCaves->CaveLayers.Num(); ++Index)
			{
				FiveCaves->CaveLayers[Index].bEnabled = (OnlyLayer < 0 || Index == OnlyLayer) && Index != OffLayer;
			}
		};
		const FIntVector First = FiveRequest.ChunkCoord;
		for (int32 Z = 0; Z >= -2 && !bFoundFifth; --Z)
		{
			for (int32 Y = 0; Y < 4 && !bFoundFifth; ++Y)
			{
				for (int32 X = 0; X < 8 && !bFoundFifth; ++X)
				{
					FiveRequest.ChunkCoord = (X == 0 && Y == 0 && Z == 0) ? First : FIntVector(X, Y, Z);
					SetOnly(-1, VoxelGenerationTestRequests::FifthCaveLayer);
					const TArray<FVoxelData> FirstFour = GenerateProbe(FiveRequest);
					SetOnly(VoxelGenerationTestRequests::FifthCaveLayer, -1);
					const TArray<FVoxelData> FifthAlone = GenerateProbe(FiveRequest);
					SetOnly(-1, -1);
					int32 FifthOnly = 0;
					for (int32 i = 0; i < FirstFour.Num() && i < FifthAlone.Num(); ++i)
					{
						FifthOnly += (FifthAlone[i].IsAir() && FifthAlone[i].HasUndergroundFlag() && FirstFour[i].IsSolid()) ? 1 : 0;
					}
					const int32 FiveCaveAir = CountCaveAir(FiveRequest);
					if (FifthOnly > 50 && FiveCaveAir > 0)
					{
						AddInfo(FString::Printf(TEXT("Caves five layers: chunk %s, %d voxels of cave air the fifth layer alone opens in rock the first four leave solid, %d underground-air voxels with the five"),
							*FiveRequest.ChunkCoord.ToString(), FifthOnly, FiveCaveAir));
						bFoundFifth = true;
					}
				}
			}
		}
		SetOnly(-1, -1);
	}
	TestTrue(TEXT("A chunk where the fifth layer alone carves rock the first four leave solid (non-vacuous)"), bFoundFifth);
	const bool bFiveLayersPass = bFoundFifth
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, FiveRequest, TEXT("Caves five layers"));

	// Overrides that only deepen (D244): the cheese layer from 30 voxels down, deeper than the chunk biome's override of 8,
	// with bOverridesOnlyDeepen on, so the cheese opens from 30 down where the flag off opens it from 8. Each case is probed
	// to hold cave air with the flag on and to differ from its flag-off twin, so a GPU that ignored the flag would differ
	// from the CPU here.
	CaveConfig->CaveLayers[0].MinDepth = 30.0f;
	SetOverrides(1.25f, 8.0f);
	auto ProbeDeepen = [&GenerateProbe, CaveConfig](const FVoxelNoiseGenerationRequest& InRequest, int32& OutCaveAir, int32& OutDiffering)
	{
		CaveConfig->bOverridesOnlyDeepen = false;
		const TArray<FVoxelData> Off = GenerateProbe(InRequest);
		CaveConfig->bOverridesOnlyDeepen = true;
		const TArray<FVoxelData> On = GenerateProbe(InRequest);
		OutCaveAir = 0;
		OutDiffering = 0;
		for (int32 i = 0; i < Off.Num() && i < On.Num(); ++i)
		{
			OutCaveAir += (On[i].IsAir() && On[i].HasUndergroundFlag()) ? 1 : 0;
			OutDiffering += FMemory::Memcmp(&Off[i], &On[i], sizeof(FVoxelData)) != 0 ? 1 : 0;
		}
	};

	// Under the biome override, the water off: the chunk searched from the first request's
	bool bFoundDeepen = false;
	FVoxelNoiseGenerationRequest DeepenRequest = VoxelGenerationTestRequests::MakeCavesParityRequest(BiomeConfig, CaveConfig);
	{
		CaveConfig->UnderwaterMinDepth = 0.0f;
		const FIntVector First = DeepenRequest.ChunkCoord;
		for (int32 Z = 0; Z >= -2 && !bFoundDeepen; --Z)
		{
			for (int32 Y = 0; Y < 4 && !bFoundDeepen; ++Y)
			{
				for (int32 X = 0; X < 8 && !bFoundDeepen; ++X)
				{
					DeepenRequest.ChunkCoord = (X == 0 && Y == 0 && Z == 0) ? First : FIntVector(X, Y, Z);
					int32 CaveAir = 0;
					int32 Differing = 0;
					ProbeDeepen(DeepenRequest, CaveAir, Differing);
					if (CaveAir > 0 && Differing > 50)
					{
						AddInfo(FString::Printf(TEXT("Caves overrides deepen: chunk %s, %d underground-air voxels with the flag on, %d voxels differ from the flag off"),
							*DeepenRequest.ChunkCoord.ToString(), CaveAir, Differing));
						bFoundDeepen = true;
					}
				}
			}
		}
	}
	TestTrue(TEXT("A chunk where the flag on holds cave air and differs from the flag off under the biome override (non-vacuous)"), bFoundDeepen);
	CaveConfig->bOverridesOnlyDeepen = true;
	const bool bDeepenPass = bFoundDeepen
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, DeepenRequest, TEXT("Caves overrides deepen"));

	// Under the sea: the sea case's chunk, the underwater minimum depth 25 with the override 8 (so 25 replaces the cheese's
	// 30 with the flag off, and the flag on keeps 30)
	bool bFoundDeepenUnderSea = false;
	if (bFoundUnderSea)
	{
		CaveConfig->UnderwaterMinDepth = UnderwaterMinDepth;
		int32 CaveAir = 0;
		int32 Differing = 0;
		ProbeDeepen(Request, CaveAir, Differing);
		AddInfo(FString::Printf(TEXT("Caves deepen under the sea: chunk %s, %d underground-air voxels with the flag on, %d voxels differ from the flag off"),
			*Request.ChunkCoord.ToString(), CaveAir, Differing));
		bFoundDeepenUnderSea = CaveAir > 0 && Differing > 0;
	}
	TestTrue(TEXT("Under the sea the flag on holds cave air and differs from the flag off (non-vacuous)"), bFoundDeepenUnderSea);
	CaveConfig->bOverridesOnlyDeepen = true;
	const bool bDeepenUnderSeaPass = bFoundDeepenUnderSea
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Caves deepen under the sea"));
	CaveConfig->bOverridesOnlyDeepen = false;
	CaveConfig->CaveLayers[0].MinDepth = 4.0f;

	// The world's floor (D228): VoxelGenerationTestRequests::MakeCavesFloor's chunk, the floor three and a half voxels over
	// its bottom, so the chunk holds voxels under the floor, the fade off the voxel grid and voxels over it. Probed to hold
	// voxels whose density lies between the chunk's without the floor and solid, so a GPU without the fade, or with
	// another offset of the floor, would differ from the CPU here.
	bool bFoundFloor = false;
	const VoxelGenerationTestRequests::FHeldRequest Floor = VoxelGenerationTestRequests::MakeCavesFloor(bFoundFloor);
	if (bFoundFloor)
	{
		FVoxelCPUNoiseGenerator FloorProbe;
		FloorProbe.Initialize();
		AddInfo(FString::Printf(TEXT("Caves floor: chunk %s, the floor at %.1f (%.1f over the chunk's origin), %d voxels in the floor's fade"),
			*Floor.Request.ChunkCoord.ToString(), Floor.Request.CaveFloorZ, Floor.Request.CaveFloorZ - Floor.Request.GetChunkWorldPosition().Z,
			VoxelGenerationTestRequests::CountFloorFadeVoxels(FloorProbe, Floor.Request)));
		FloorProbe.Shutdown();
	}
	TestTrue(TEXT("A chunk the floor crosses where the caves' fade shows (non-vacuous)"), bFoundFloor);
	const bool bFloorPass = bFoundFloor
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Floor.Request, TEXT("Caves floor"));

	// The same floor on a block world (cubic meshing), which takes an underground depth as a smooth world does (D435): a
	// voxel on the other side of the surface threshold there is a whole block, so the server on the CPU and a client on the
	// GPU have to agree in the fade. In this fixture the block request generates the smooth case's voxels (the same GPU
	// crc): generation has no path of its own for blocks at the floor, and the case guards that a block world's request
	// carries the floor
	bool bFoundFloorBlocks = false;
	const VoxelGenerationTestRequests::FHeldRequest FloorBlocks = VoxelGenerationTestRequests::MakeCavesFloor(bFoundFloorBlocks, EMeshingMode::Cubic);
	if (bFoundFloorBlocks)
	{
		FVoxelCPUNoiseGenerator FloorProbe;
		FloorProbe.Initialize();
		AddInfo(FString::Printf(TEXT("Caves floor blocks: chunk %s, the floor at %.1f (%.1f over the chunk's origin), %d voxels in the floor's fade"),
			*FloorBlocks.Request.ChunkCoord.ToString(), FloorBlocks.Request.CaveFloorZ,
			FloorBlocks.Request.CaveFloorZ - FloorBlocks.Request.GetChunkWorldPosition().Z,
			VoxelGenerationTestRequests::CountFloorFadeVoxels(FloorProbe, FloorBlocks.Request)));
		FloorProbe.Shutdown();
	}
	TestTrue(TEXT("Block world: a chunk the floor crosses where the caves' fade shows (non-vacuous)"), bFoundFloorBlocks);
	const bool bFloorBlocksPass = bFoundFloorBlocks
		&& VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, FloorBlocks.Request, TEXT("Caves floor blocks"));

	GPUGenerator.Shutdown();
	FiveCaves->RemoveFromRoot();
	CaveConfig->RemoveFromRoot();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU caves parity (cheese + tunnel + cave-wall) across LOD 0/1/2"), bAllPass);
	TestTrue(TEXT("GPU==CPU caves parity with the biome overrides across LOD 0/1/2"), bOverridesPass);
	TestTrue(TEXT("GPU==CPU caves parity with a biome cave scale of 0 across LOD 0/1/2"), bZeroScalePass);
	TestTrue(TEXT("GPU==CPU caves parity with a biome cave scale of 0.5 across LOD 0/1/2"), bHalfScalePass);
	TestTrue(TEXT("GPU==CPU caves parity under the sea with the underwater minimum depth across LOD 0/1/2"), bUnderSeaPass);
	TestTrue(TEXT("GPU==CPU caves parity with five enabled layers (the first four generated) across LOD 0/1/2"), bFiveLayersPass);
	TestTrue(TEXT("GPU==CPU caves parity at a world's floor (the caves' fade over it) across LOD 0/1/2"), bFloorPass);
	TestTrue(TEXT("GPU==CPU caves parity at a block world's floor (the caves' fade over it) across LOD 0/1/2"), bFloorBlocksPass);
	TestTrue(TEXT("GPU==CPU caves parity with overrides that only deepen under a biome override across LOD 0/1/2"), bDeepenPass);
	TestTrue(TEXT("GPU==CPU caves parity with overrides that only deepen under the sea across LOD 0/1/2"), bDeepenUnderSeaPass);
	return true;
}

namespace VoxelCaveEntranceParity
{
	using namespace VoxelGenerationTestRequests;
	using FCellRef = TSharedPtr<const FVoxelCaveEntranceCell>;
	using FSiteList = TArray<const FVoxelCaveEntranceSite*>;

	/** The wall material the wall case's cave configuration gives the tube's wall */
	constexpr uint8 WallMaterialID = 201;
	/** The least voxels the tube must carve (solid without the store, air with it) in a case's chunk */
	constexpr int32 MinCarved = 50;
	/** The most voxels the tube changes on the CPU that may differ on the GPU in any byte, at each LOD */
	constexpr int32 MaxTubeDiffer = 32;

	/** A world, its store of cells and the context they are computed from */
	struct FEntranceWorld
	{
		FHeldWorld World;
		FVoxelCaveEntranceContext Context;
		TSharedPtr<FVoxelCaveEntrances> Store;

		/**
		 * @param InWorld The world
		 * @param Water The water levels its cells read; the world's own sea when null
		 */
		explicit FEntranceWorld(FHeldWorld&& InWorld, const FVoxelWaterLevels* Water = nullptr)
			: World(MoveTemp(InWorld))
		{
			Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), Water ? *Water : FVoxelWaterLevels::FromConfig(*World.Config));
			Store = FVoxelCaveEntrances::Create(*World.Config);
		}

		/** The chunk holding a world position, as the request's GetChunkWorldPosition places chunks */
		FIntVector ChunkOf(const FVector& P) const
		{
			const float Size = World.Config->ChunkSize * World.Config->VoxelSize;
			const FVector C = (P - World.Config->WorldOrigin) / Size;
			return FIntVector(FMath::FloorToInt32(C.X), FMath::FloorToInt32(C.Y), FMath::FloorToInt32(C.Z));
		}

		/** A chunk's request with the store and the world mode's valley network, every cell in the chunk's reach stored first */
		FVoxelNoiseGenerationRequest MakeRequest(const FIntVector& Coord) const
		{
			FVoxelNoiseGenerationRequest Request = MakeWorldRequest(*World.Config, Coord);
			Request.Valleys = Context.WorldMode->GetValleyNetwork();
			Request.CaveEntrances = Store;
			const FVector Origin = Request.GetChunkWorldPosition();
			const double Size = static_cast<double>(Request.ChunkSize) * Request.VoxelSize;
			TArray<FIntPoint> Cells;
			Store->GetCellsInReach(FBox(Origin, Origin + FVector(Size)), Cells);
			TArray<FIntPoint> Missing;
			for (const FIntPoint& Cell : Cells)
			{
				if (!Store->FindCell(Cell).IsValid())
				{
					Missing.Add(Cell);
				}
			}
			ParallelFor(Missing.Num(), [this, &Missing](int32 Index)
			{
				Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Missing[Index]));
			}, EParallelForFlags::Unbalanced);
			return Request;
		}

		/** Computes and stores a window of cells, NxN from Min, in parallel; returns them in Y then X order */
		TArray<FCellRef> ComputeWindow(const FIntPoint& Min, int32 N) const
		{
			TArray<FCellRef> Cells;
			Cells.SetNum(N * N);
			ParallelFor(N * N, [this, &Cells, &Min, N](int32 Index)
			{
				Cells[Index] = Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(Min.X + Index % N, Min.Y + Index / N)));
			}, EParallelForFlags::Unbalanced);
			return Cells;
		}
	};

	/** The sites of a window with at least MinPoints points on their axis, in the window's order */
	FSiteList SitesOf(const TArray<FCellRef>& Cells, int32 MinPoints)
	{
		FSiteList Out;
		for (const FCellRef& Cell : Cells)
		{
			if (Cell->bHasSite && Cell->Site.Points.Num() >= MinPoints)
			{
				Out.Add(&Cell->Site);
			}
		}
		return Out;
	}

	bool SameVoxel(const FVoxelData& A, const FVoxelData& B)
	{
		return A.MaterialID == B.MaterialID && A.Density == B.Density && A.BiomeID == B.BiomeID && A.Metadata == B.Metadata;
	}

	/** A chunk made on the CPU with the store and without it, and what the tube did to it */
	struct FProbe
	{
		TArray<FVoxelData> With;
		TArray<FVoxelData> Without;
		/** Voxels solid without the store and air with it */
		int32 Carved = 0;
		/** ... of them under a level */
		int32 CarvedUnder = 0;
		/** Voxels of the wall material with the store and not without it */
		int32 Wall = 0;
		/** Voxels holding water without the store */
		int32 Water = 0;
	};

	FProbe Probe(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Request, double Level = -UE_BIG_NUMBER)
	{
		FProbe Out;
		FVoxelNoiseGenerationRequest Without = Request;
		Without.CaveEntrances = nullptr;
		Generator.GenerateChunkCPU(Request, Out.With);
		Generator.GenerateChunkCPU(Without, Out.Without);
		const int32 N = Request.ChunkSize;
		const FVector Origin = Request.GetChunkWorldPosition();
		for (int32 Index = 0; Index < Out.With.Num() && Index < Out.Without.Num(); ++Index)
		{
			const FVoxelData& A = Out.With[Index];
			const FVoxelData& B = Out.Without[Index];
			if (B.IsSolid() && !A.IsSolid())
			{
				++Out.Carved;
				Out.CarvedUnder += Origin.Z + (Index / (N * N)) * Request.VoxelSize < Level ? 1 : 0;
			}
			Out.Wall += (A.MaterialID == WallMaterialID && B.MaterialID != WallMaterialID) ? 1 : 0;
			Out.Water += B.HasWaterFlag() ? 1 : 0;
		}
		return Out;
	}

	/** A case: its label, its request (with the store) and its chunk made on the CPU without the store */
	struct FCase
	{
		FString Name;
		FVoxelNoiseGenerationRequest Request;
		TArray<FVoxelData> Without;
		/** A level under which the voxels the tube carves must hold no water on the GPU (none when -UE_BIG_NUMBER) */
		double DryLevel = -UE_BIG_NUMBER;
		/** A block world's case: no voxel may be solid on one generator and air on the other, a whole block there */
		bool bBlocks = false;
	};

	/**
	 * The voxels the tube carves under a level that hold water: solid without the store, air with it, under the level,
	 * with the water flag.
	 * @param Request The chunk's request
	 * @param With The chunk with the store
	 * @param Without The chunk without the store
	 * @param Level The level, world Z
	 * @param OutTube The voxels the tube carves under the level
	 * @return The voxels of those that hold water
	 */
	int32 WaterInTube(const FVoxelNoiseGenerationRequest& Request, const TArray<FVoxelData>& With, const TArray<FVoxelData>& Without, double Level,
		int32& OutTube)
	{
		const int32 N = Request.ChunkSize;
		const double OriginZ = Request.GetChunkWorldPosition().Z;
		OutTube = 0;
		int32 Water = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Without.Num(); ++Index)
		{
			if (Without[Index].IsSolid() && !With[Index].IsSolid() && OriginZ + (Index / (N * N)) * Request.VoxelSize < Level)
			{
				++OutTube;
				Water += With[Index].HasWaterFlag() ? 1 : 0;
			}
		}
		return Water;
	}

	/**
	 * A voxel's metadata byte as text: the flag bits set by name (the unnamed one as F8), then the ambient occlusion.
	 * @param Metadata The metadata byte
	 * @return The flags joined by '|', ending in the occlusion as AO<n>
	 */
	FString DescribeMeta(uint8 Metadata)
	{
		const FVoxelData Voxel(0, 0, 0, Metadata);
		FString Out;
		const auto Add = [&Out](const TCHAR* Name) { Out += Out.IsEmpty() ? FString(Name) : FString(TEXT("|")) + Name; };
		if (Voxel.HasCaveFlag()) { Add(TEXT("CAVE")); }
		if (Voxel.HasUndergroundFlag()) { Add(TEXT("UNDERGROUND")); }
		if (Voxel.HasWaterFlag()) { Add(TEXT("WATER")); }
		if (Voxel.GetFlags() & 0x08) { Add(TEXT("F8")); }
		Add(*FString::Printf(TEXT("AO%d"), Voxel.GetAO()));
		return Out;
	}
}

// The cave entrances on the GPU (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6; D241): a chunk's tube rows
// (FVoxelChunkEntranceSegments), built from the store its request carries, are uploaded as CaveEntranceData and carved by
// GpuCaveEntranceDistance (CaveEntrances.ush) after the caves and the material, in the density shader's variant with
// cave entrances (VOXELGEN_CAVE_ENTRANCES, chosen per world: the request has a store); the GPU gives what the CPU
// generator gives from the same rows, at LOD 0/1/2. Cases on MakeEntranceWorld()'s plane, its store holding
// Entrances.Dry's window of cells and every cell in a case's reach: mouth (the chunk holding a site's mouth), joint (a
// chunk holding at least two joints of a tunnel's axis), arrival (the chunk holding a site's arrival), floor (another
// arrival's chunk with a world's floor half the tube's radius under the arrival: the tube's fade over the floor, D228;
// the tube carves nothing at or under the floor on the CPU, where without the clip it carves there), border_a and
// border_b (the two chunks either side of a face a segment crosses), under_level (Entrances.Dry's world, the sea at the
// level Dry chooses, a chunk wholly under the level whose top layer the tube carves: the tube's voxels under the level
// hold no water on the CPU and the GPU, and a CPU control with the cave flags gone floods them), wall (the cave wall
// material on), relief (MakeEntranceReliefWorld(), a mouth on a column the relief reaches), ravines
// (GPUvsCPURavineParity's valley and ravine settings added: both variants' bits, on a chunk a ravine cuts) and far (the
// plane's grid origin at (1,000,037.5, -1,999,887.5)) and blocks (the plane's block world twin, meshed cubic, at the
// chunk of VoxelGenerationTestRequests::MakeEntrances; no voxel is solid on one generator and air on the other). Each is
// non-vacuous: the tube carves at least 50 of its chunk's voxels on the CPU (under the level for under_level), the wall
// case gives at least 20 voxels the wall material, and the ravines change at least 50 of the ravines case's voxels. Held
// tighter than the thresholds: at each LOD no voxel's density differs by more than 2 steps, and of the voxels the tube
// changes on the CPU (any byte, against the chunk made without the store) none differs on the GPU in density by more
// than 2 and at most 32 in any byte. off_demo_a to _f: GPUvsCPURavineParity's six chunks of VoxelDemo's terrain
// (VoxelGenerationTestRequests::MakeDemoTerrainWorld, no store): the variant without entrances, whose lines are that
// test's recorded lines for the same chunks.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUCaveEntranceParityTest, "VoxelWorlds.Generation.GPUvsCPUCaveEntranceParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUCaveEntranceParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	using namespace VoxelCaveEntranceParity;

	FVoxelCPUNoiseGenerator CPU;
	CPU.Initialize();
	TArray<FCase> Cases;
	auto AddCase = [&Cases, this](const TCHAR* Name, const FVoxelNoiseGenerationRequest& Request, FProbe& Probed)
	{
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::Build(Request, Rows);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d tube segments, %d voxels carved by the tube, %d of the wall material, %d with water without the store"),
			Name, Request.ChunkCoord.X, Request.ChunkCoord.Y, Request.ChunkCoord.Z, Rows.Num(), Probed.Carved, Probed.Wall, Probed.Water));
		Cases.Add({ Name, Request, MoveTemp(Probed.Without) });
	};

	// The plane and Entrances.Dry's window of cells at the world's sea
	FEntranceWorld Main(Requests::MakeEntranceWorld());
	if (!Main.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		CPU.Shutdown();
		return false;
	}
	const double R = 0.5 * Main.Context.Settings.Width;
	const TArray<FCellRef> Natural = Main.ComputeWindow(FIntPoint(-10, -10), 20);
	const FSiteList Sites = SitesOf(Natural, 6);
	AddInfo(FString::Printf(TEXT("The plane's window: %d sites of 6 points or more in 400 cells"), Sites.Num()));
	TestTrue(TEXT("The plane's window holds 20 sites or more"), Sites.Num() >= 20);
	constexpr int32 MaxTries = 12;
	// The plane's chunks a case holds: each case of the plane takes a chunk no other has
	TSet<FIntVector> Used;

	// mouth: the chunk holding a site's mouth
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const FVoxelNoiseGenerationRequest Request = Main.MakeRequest(Main.ChunkOf(Sites[Index]->Mouth));
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved)
			{
				Used.Add(Request.ChunkCoord);
				AddCase(TEXT("Entrances mouth"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("mouth: a chunk holding a mouth the tube carves"), bFound);
	}

	// joint: a chunk holding two joints of an axis or more (the points between its segments)
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const TArray<FVector>& Points = Sites[Index]->Points;
			const FIntVector Coord = Main.ChunkOf(Points[Points.Num() / 2]);
			int32 Joints = 0;
			for (int32 Point = 1; Point + 1 < Points.Num(); ++Point)
			{
				Joints += Main.ChunkOf(Points[Point]) == Coord ? 1 : 0;
			}
			if (Joints < 2 || Used.Contains(Coord))
			{
				continue;
			}
			const FVoxelNoiseGenerationRequest Request = Main.MakeRequest(Coord);
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved)
			{
				AddInfo(FString::Printf(TEXT("joint: %d joints of the axis of cell (%d, %d) in the chunk"), Joints, Sites[Index]->Cell.X, Sites[Index]->Cell.Y));
				Used.Add(Coord);
				AddCase(TEXT("Entrances joint"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("joint: a chunk holding two joints or more the tube carves"), bFound);
	}

	// arrival: the chunk holding a site's arrival
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const FIntVector Coord = Main.ChunkOf(Sites[Index]->Arrival);
			if (Used.Contains(Coord))
			{
				continue;
			}
			const FVoxelNoiseGenerationRequest Request = Main.MakeRequest(Coord);
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved)
			{
				Used.Add(Coord);
				AddCase(TEXT("Entrances arrival"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("arrival: a chunk holding an arrival the tube carves"), bFound);
	}

	// floor: a chunk holding a site's arrival with a world's floor half the tube's radius under the arrival (D228), as the
	// walk allows (it drops a tunnel only when a point of its axis is under the floor). Without the floor's clip the tube
	// carves under the floor; with it the tube carves nothing at or under the floor (no voxel there is air with the store
	// and solid without it; the caves carve nothing there either), and it still carves over it.
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const FIntVector Coord = Main.ChunkOf(Sites[Index]->Arrival);
			if (Used.Contains(Coord))
			{
				continue;
			}
			FVoxelNoiseGenerationRequest Request = Main.MakeRequest(Coord);
			Request.bCaveFloor = true;
			Request.CaveFloorZ = Sites[Index]->Arrival.Z - 0.5 * R;
			FVoxelNoiseGenerationRequest Unclipped = Request;
			Unclipped.bCaveFloor = false;
			FProbe Probed = Probe(CPU, Request);
			const FProbe UnclippedProbe = Probe(CPU, Unclipped);
			const int32 N = Request.ChunkSize;
			const double OriginZ = Request.GetChunkWorldPosition().Z;
			int32 TubeUnder = 0;
			int32 ClippedUnder = 0;
			for (int32 Voxel = 0; Voxel < Probed.With.Num() && Voxel < UnclippedProbe.With.Num(); ++Voxel)
			{
				if (OriginZ + (Voxel / (N * N)) * Request.VoxelSize <= Request.CaveFloorZ)
				{
					TubeUnder += (UnclippedProbe.Without[Voxel].IsSolid() && !UnclippedProbe.With[Voxel].IsSolid()) ? 1 : 0;
					ClippedUnder += (Probed.Without[Voxel].IsSolid() && !Probed.With[Voxel].IsSolid()) ? 1 : 0;
				}
			}
			if (TubeUnder > 0 && Probed.Carved >= MinCarved)
			{
				AddInfo(FString::Printf(TEXT("floor: the arrival of cell (%d, %d), the floor at %.0f; without the clip the tube carves %d voxels at or under it, with it %d, and %d over it"),
					Sites[Index]->Cell.X, Sites[Index]->Cell.Y, Request.CaveFloorZ, TubeUnder, ClippedUnder, Probed.Carved));
				TestEqual(TEXT("floor: the tube carves no voxel at or under the floor on the CPU"), ClippedUnder, 0);
				Used.Add(Coord);
				AddCase(TEXT("Entrances floor"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("floor: a chunk holding an arrival where the tube would carve under the floor and carves over it"), bFound);
	}

	// border_a and border_b: the two chunks either side of a face a segment crosses, each carved
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const TArray<FVector>& Points = Sites[Index]->Points;
			for (int32 Point = 0; Point + 1 < Points.Num() && !bFound; ++Point)
			{
				const FIntVector A = Main.ChunkOf(Points[Point]);
				const FIntVector B = Main.ChunkOf(Points[Point + 1]);
				const FIntVector Step = B - A;
				if (FMath::Abs(Step.X) + FMath::Abs(Step.Y) + FMath::Abs(Step.Z) != 1 || Used.Contains(A) || Used.Contains(B))
				{
					continue;
				}
				const FVoxelNoiseGenerationRequest RequestA = Main.MakeRequest(A);
				const FVoxelNoiseGenerationRequest RequestB = Main.MakeRequest(B);
				FProbe ProbedA = Probe(CPU, RequestA);
				FProbe ProbedB = Probe(CPU, RequestB);
				if (ProbedA.Carved >= MinCarved && ProbedB.Carved >= MinCarved)
				{
					AddInfo(FString::Printf(TEXT("border: segment %d of cell (%d, %d) crosses the face %s of chunk %s"), Point, Sites[Index]->Cell.X,
						Sites[Index]->Cell.Y, *Step.ToString(), *A.ToString()));
					Used.Add(A);
					Used.Add(B);
					AddCase(TEXT("Entrances border_a"), RequestA, ProbedA);
					AddCase(TEXT("Entrances border_b"), RequestB, ProbedB);
					bFound = true;
				}
			}
		}
		TestTrue(TEXT("border: two chunks either side of a face a segment crosses, both carved"), bFound);
	}

	// wall: the cave wall material on (MakeEntranceCaves' layers), a chunk at the middle of a tunnel
	UVoxelCaveConfiguration* WallCaves = Requests::MakeEntranceCaves();
	WallCaves->bOverrideCaveWallMaterial = true;
	WallCaves->CaveWallMaterialID = WallMaterialID;
	{
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const TArray<FVector>& Points = Sites[Index]->Points;
			const FIntVector Coord = Main.ChunkOf(Points[Points.Num() / 2]);
			if (Used.Contains(Coord))
			{
				continue;
			}
			FVoxelNoiseGenerationRequest Request = Main.MakeRequest(Coord);
			Request.CaveConfiguration = WallCaves;
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved && Probed.Wall >= 20)
			{
				Used.Add(Coord);
				const TArray<FVoxelData> WithOres = Probed.With;
				AddCase(TEXT("Entrances wall"), Request, Probed);
				bFound = true;
				// The ores in the tube's wall band, a line after the case's (on the CPU; the GPU's are held by the material
				// comparison): with the world's ores off, the voxels the tube's wall gives the wall material (with the store
				// and not without it); of them, those with another material with the ores on keep their ore (an ore is never
				// replaced by a cave wall material)
				UVoxelBiomeConfiguration* OreBiomes = Main.World.Config->BiomeConfiguration;
				if (OreBiomes)
				{
					const bool bOres = OreBiomes->bEnableOreVeins;
					OreBiomes->bEnableOreVeins = false;
					const FProbe NoOres = Probe(CPU, Request);
					OreBiomes->bEnableOreVeins = bOres;
					int32 TubeWall = 0;
					int32 WallOres = 0;
					for (int32 Voxel = 0; Voxel < NoOres.With.Num() && Voxel < WithOres.Num(); ++Voxel)
					{
						if (NoOres.With[Voxel].IsSolid() && NoOres.With[Voxel].MaterialID == WallMaterialID && NoOres.Without[Voxel].MaterialID != WallMaterialID)
						{
							++TubeWall;
							WallOres += WithOres[Voxel].MaterialID != WallMaterialID ? 1 : 0;
						}
					}
					AddInfo(FString::Printf(TEXT("Entrances wall: with the ores off %d solid voxels of the tube's wall band take the wall material; with them on %d of them keep an ore"),
						TubeWall, WallOres));
				}
			}
		}
		TestTrue(TEXT("wall: a chunk where the tube carves and gives 20 voxels or more the wall material"), bFound);
	}

	// under_level: Entrances.Dry's world, the sea at the level that puts the most tunnels of the window partly under it
	// with their mouths 400 or more over it; a fitting site's cell computed again under that sea. The chunk: one wholly
	// under the level (the fill seeds every column of its top layer that is open air without a cave flag) whose top layer
	// the tube carves, so the fill would reach the tube but for the tube's cave flags. Asserted: the tube's voxels under
	// the level hold no water on the CPU and on the GPU, and a control (the CPU's chunk with its water cleared, the fill
	// run again on it after the generation has cleared the cave flags) floods them.
	TUniquePtr<FEntranceWorld> Under;
	{
		TArray<TPair<double, int32>> Events;
		for (const FCellRef& Cell : Natural)
		{
			if (Cell->bHasSite && Cell->Site.Arrival.Z + 2.0 * R < Cell->Site.Mouth.Z - 400.0)
			{
				Events.Add({ Cell->Site.Arrival.Z + 2.0 * R, 1 });
				Events.Add({ Cell->Site.Mouth.Z - 400.0, -1 });
			}
		}
		Events.Sort([](const TPair<double, int32>& A, const TPair<double, int32>& B) { return A.Key < B.Key || (A.Key == B.Key && A.Value > B.Value); });
		double Level = 0.0;
		int32 Best = 0;
		int32 Running = 0;
		for (const TPair<double, int32>& Event : Events)
		{
			Running += Event.Value;
			if (Running > Best)
			{
				Best = Running;
				Level = Event.Key;
			}
		}
		const FVoxelWaterLevels Water(FVoxelSeaSurface::MakePlane(Level));
		Under = MakeUnique<FEntranceWorld>(Requests::MakeEntranceWorld(), &Water);
		const double ChunkWorldSize = static_cast<double>(Under->World.Config->ChunkSize) * Under->World.Config->VoxelSize;
		const int32 N = Under->World.Config->ChunkSize;
		bool bFound = false;
		int32 Fitting = 0;
		double DeepestArrival = UE_BIG_NUMBER;
		TSet<FIntVector> Tried;
		for (const FCellRef& Cell : Natural)
		{
			if (bFound || Tried.Num() >= 40)
			{
				break;
			}
			if (!Cell->bHasSite || !(Cell->Site.Arrival.Z + 2.0 * R < Level && Level < Cell->Site.Mouth.Z - 400.0))
			{
				continue;
			}
			const TSharedRef<const FVoxelCaveEntranceCell> Chosen = Under->Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Under->Context, Cell->Cell));
			if (!Chosen->bHasSite)
			{
				continue;
			}
			++Fitting;
			DeepestArrival = FMath::Min(DeepestArrival, Chosen->Site.Arrival.Z);
			for (const FVector& Point : Chosen->Site.Points)
			{
				const FIntVector Coord = Under->ChunkOf(Point);
				const FVector ChunkOrigin = Under->World.Config->WorldOrigin + FVector(Coord) * ChunkWorldSize;
				if (bFound || ChunkOrigin.Z + ChunkWorldSize > Level || Used.Contains(Coord) || Tried.Contains(Coord))
				{
					continue;
				}
				Tried.Add(Coord);
				FVoxelNoiseGenerationRequest Request = Under->MakeRequest(Coord);
				Request.bEnableWaterLevel = true;
				Request.WaterLevel = static_cast<float>(Level);
				FProbe Probed = Probe(CPU, Request, Level);
				int32 TopCarved = 0;
				for (int32 Index = (N - 1) * N * N; Index < Probed.With.Num() && Index < Probed.Without.Num(); ++Index)
				{
					TopCarved += Probed.Without[Index].IsSolid() && !Probed.With[Index].IsSolid() ? 1 : 0;
				}
				if (Probed.CarvedUnder < MinCarved || TopCarved == 0)
				{
					continue;
				}
				// The control: the generated chunk (its cave flags already cleared by the fill) with its water cleared,
				// the post passes run again
				TArray<FVoxelData> Control = Probed.With;
				for (FVoxelData& Voxel : Control)
				{
					Voxel.SetWaterFlag(false);
				}
				FVoxelCPUNoiseGenerator::ApplyPostReadbackPasses(Request, Control);
				int32 Tube = 0;
				const int32 Wet = WaterInTube(Request, Probed.With, Probed.Without, Level, Tube);
				int32 ControlTube = 0;
				const int32 Flooded = WaterInTube(Request, Control, Probed.Without, Level, ControlTube);
				AddInfo(FString::Printf(TEXT("under_level: the sea at %.0f (%d sites of the window fit it); cell (%d, %d), chunk (%d, %d, %d) wholly under the level, %d voxels of its top layer carved by the tube; %d tube voxels under the level, %d with water as generated, %d flooded in the control"),
					Level, Best, Cell->Cell.X, Cell->Cell.Y, Coord.X, Coord.Y, Coord.Z, TopCarved, Tube, Wet, Flooded));
				TestEqual(TEXT("under_level: the tube's voxels under the level hold no water on the CPU"), Wet, 0);
				TestTrue(TEXT("under_level: the control (the cave flags cleared) floods the tube"), Flooded > 0);
				Used.Add(Coord);
				AddCase(TEXT("Entrances under_level"), Request, Probed);
				Cases.Last().DryLevel = Level;
				bFound = true;
			}
		}
		if (!bFound)
		{
			AddInfo(FString::Printf(TEXT("under_level: the sea at %.0f; %d fitting sites, the deepest arrival at %.0f, %d chunks wholly under the level tried"),
				Level, Fitting, DeepestArrival, Tried.Num()));
		}
		TestTrue(TEXT("under_level: a chunk wholly under the chosen sea whose top layer the tube carves, with 50 voxels or more carved under the level"), bFound);
	}

	// relief: MakeEntranceReliefWorld(), the chunk holding a mouth on a column the relief reaches
	FEntranceWorld Relief(Requests::MakeEntranceReliefWorld());
	{
		const FSiteList ReliefSites = Relief.Store.IsValid() ? SitesOf(Relief.ComputeWindow(FIntPoint(-3, -3), 6), 2) : FSiteList();
		bool bFound = false;
		for (int32 Index = 0; Index < ReliefSites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const FVector& Mouth = ReliefSites[Index]->Mouth;
			float Height = 0.0f;
			const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Relief.Context.WorldMode, Mouth.X, Mouth.Y, Relief.Context.VoxelSize,
				Relief.Context.Noise, nullptr, Relief.Context.Water, &Height);
			if (!(Amplitude > 0.0f))
			{
				continue;
			}
			const FVoxelNoiseGenerationRequest Request = Relief.MakeRequest(Relief.ChunkOf(Mouth));
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved)
			{
				AddInfo(FString::Printf(TEXT("relief: %d sites in the window; the mouth of cell (%d, %d) on a column of amplitude %.0f, its ground %.0f against the generated height %.0f"),
					ReliefSites.Num(), ReliefSites[Index]->Cell.X, ReliefSites[Index]->Cell.Y, Amplitude, Mouth.Z, Height));
				AddCase(TEXT("Entrances relief"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("relief: a chunk holding a mouth on a relief column the tube carves"), bFound);
	}

	// ravines: the plane with GPUvsCPURavineParity's valley and ravine settings (Requests::MakeRavineParitySettings): both
	// variants' bits. The chunk: one on a tunnel's axis that a ravine cuts and the tube carves, so the variant with both
	// is held to the CPU where the two meet. Asserted: the chunk's list holds ravine pieces, the ravines change at least
	// 50 of its voxels on the CPU (against the same valleys without ravines, the store attached to both) and the tube
	// carves at least 50.
	auto MakeRavineWorld = [](bool bRavines)
	{
		FHeldWorld Held = Requests::MakeEntranceWorld();
		UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
		Valleys->AddToRoot();
		Held.Rooted.Add(Valleys);
		Valleys->Settings = Requests::MakeRavineParitySettings();
		Valleys->Settings.bEnableRavines = bRavines;
		Held.Config->ValleyConfiguration = Valleys;
		return Held;
	};
	FEntranceWorld Ravines(MakeRavineWorld(true));
	FEntranceWorld ValleysOnly(MakeRavineWorld(false));
	{
		const TSharedPtr<const FVoxelValleyNetwork> Network = Ravines.Context.WorldMode->GetValleyNetwork();
		const TSharedPtr<const FVoxelValleyNetwork> PlainNetwork = ValleysOnly.Context.WorldMode->GetValleyNetwork();
		TestTrue(TEXT("ravines: the world's valley network has ravines"), Network.IsValid() && Network->HasRavines());
		TestTrue(TEXT("ravines: the control's valley network has none"), PlainNetwork.IsValid() && !PlainNetwork->HasRavines());
		const FSiteList RavineSites = Ravines.Store.IsValid() ? SitesOf(Ravines.ComputeWindow(FIntPoint(-10, -10), 20), 2) : FSiteList();
		bool bFound = false;
		int32 AxisChunks = 0;
		int32 RavineChunks = 0;
		TSet<FIntVector> Seen;
		for (int32 Index = 0; Index < RavineSites.Num() && !bFound; ++Index)
		{
			for (const FVector& Point : RavineSites[Index]->Points)
			{
				const FIntVector Coord = Ravines.ChunkOf(Point);
				if (bFound || Seen.Contains(Coord))
				{
					continue;
				}
				Seen.Add(Coord);
				++AxisChunks;
				FVoxelNoiseGenerationRequest Light = Requests::MakeWorldRequest(*Ravines.World.Config, Coord);
				Light.Valleys = Network;
				FVoxelChunkValleySegments Segments;
				FVoxelChunkValleySegments::Build(Light, Segments);
				if (Segments.NumRavines() == 0)
				{
					continue;
				}
				++RavineChunks;
				const FVoxelNoiseGenerationRequest Request = Ravines.MakeRequest(Coord);
				FProbe Probed = Probe(CPU, Request);
				if (Probed.Carved < MinCarved)
				{
					continue;
				}
				FVoxelNoiseGenerationRequest Plain = Request;
				Plain.Valleys = PlainNetwork;
				TArray<FVoxelData> PlainVoxels;
				CPU.GenerateChunkCPU(Plain, PlainVoxels);
				int32 RavineDiffer = 0;
				for (int32 Voxel = 0; Voxel < Probed.With.Num() && Voxel < PlainVoxels.Num(); ++Voxel)
				{
					RavineDiffer += Probed.With[Voxel].Density != PlainVoxels[Voxel].Density ? 1 : 0;
				}
				if (RavineDiffer < 50)
				{
					continue;
				}
				AddInfo(FString::Printf(TEXT("ravines: %d sites in the window; chunk (%d, %d, %d) of cell (%d, %d)'s axis: %d valley segments, %d ravine pieces, %d voxels changed by the ravines, %d carved by the tube"),
					RavineSites.Num(), Coord.X, Coord.Y, Coord.Z, RavineSites[Index]->Cell.X, RavineSites[Index]->Cell.Y, Segments.Num(), Segments.NumRavines(),
					RavineDiffer, Probed.Carved));
				AddCase(TEXT("Entrances ravines"), Request, Probed);
				bFound = true;
			}
		}
		if (!bFound)
		{
			AddInfo(FString::Printf(TEXT("ravines: %d sites in the window, %d chunks on their axes, %d of them with ravine pieces; none cut by a ravine and carved by the tube"),
				RavineSites.Num(), AxisChunks, RavineChunks));
		}
		TestTrue(TEXT("ravines: a chunk a ravine cuts (50 voxels or more) and the tube carves (50 or more)"), bFound);
	}

	// far: the plane's grid origin at (1,000,037.5, -1,999,887.5), a chunk at the middle of a tunnel of the cells about it
	FHeldWorld FarHeld = Requests::MakeEntranceWorld();
	FarHeld.Config->WorldOrigin = FVector(1.0e6 + 37.5, -2.0e6 + 112.5, 0.0);
	FEntranceWorld Far(MoveTemp(FarHeld));
	{
		const FIntPoint OriginCell = FVoxelCaveEntrances::CellAt(Far.Context.Settings, Far.World.Config->WorldOrigin.X, Far.World.Config->WorldOrigin.Y);
		const FSiteList FarSites = Far.Store.IsValid() ? SitesOf(Far.ComputeWindow(OriginCell - FIntPoint(3, 3), 6), 6) : FSiteList();
		bool bFound = false;
		for (int32 Index = 0; Index < FarSites.Num() && Index < MaxTries && !bFound; ++Index)
		{
			const TArray<FVector>& Points = FarSites[Index]->Points;
			const FVoxelNoiseGenerationRequest Request = Far.MakeRequest(Far.ChunkOf(Points[Points.Num() / 2]));
			FProbe Probed = Probe(CPU, Request);
			if (Probed.Carved >= MinCarved)
			{
				AddInfo(FString::Printf(TEXT("far: %d sites in the window about cell (%d, %d); the chunk's origin %s"), FarSites.Num(), OriginCell.X, OriginCell.Y,
					*Request.GetChunkWorldPosition().ToString()));
				AddCase(TEXT("Entrances far"), Request, Probed);
				bFound = true;
			}
		}
		TestTrue(TEXT("far: a chunk far from the origin the tube carves"), bFound);
	}

	// blocks: the same world meshed cubic (D435). On a block world a voxel on the other side of the surface threshold is a
	// whole block one machine has and the other has not, so a server on the CPU and a client on the GPU must agree on every
	// voxel of a tunnel
	bool bFoundBlocks = false;
	const Requests::FHeldRequest Blocks = Requests::MakeEntrances(bFoundBlocks, EMeshingMode::Cubic);
	if (bFoundBlocks)
	{
		FProbe Probed = Probe(CPU, Blocks.Request);
		TestTrue(TEXT("blocks: the tube carves the block world's chunk"), Probed.Carved >= MinCarved);
		AddCase(TEXT("Entrances blocks"), Blocks.Request, Probed);
		Cases.Last().bBlocks = true;
	}
	TestTrue(TEXT("blocks: a chunk of the block world along a tunnel"), bFoundBlocks);
	CPU.Shutdown();

	// The GPU against the CPU, held tighter than the thresholds, and on the voxels the tube changes on the CPU
	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FCase& Case : Cases)
	{
		const auto TubeCheck = [this, &Case](int32 LOD, const TArray<FVoxelData>& CPUData, const TArray<FVoxelData>& GPUData)
		{
			int32 Tube = 0, Differ = 0, DensityOver2 = 0, Material = 0, Meta = 0;
			for (int32 Index = 0; Index < CPUData.Num() && Index < GPUData.Num() && Index < Case.Without.Num(); ++Index)
			{
				const FVoxelData& C = CPUData[Index];
				const FVoxelData& G = GPUData[Index];
				if (SameVoxel(C, Case.Without[Index]))
				{
					continue;
				}
				++Tube;
				Differ += SameVoxel(C, G) ? 0 : 1;
				DensityOver2 += FMath::Abs(static_cast<int32>(C.Density) - static_cast<int32>(G.Density)) > 2 ? 1 : 0;
				Material += C.MaterialID != G.MaterialID ? 1 : 0;
				Meta += C.Metadata != G.Metadata ? 1 : 0;
			}
			// The voxels the metadata byte differs on, named (G432): up to 8 lines, none carrying the parity record's text
			{
				const int32 N = Case.Request.ChunkSize;
				const FVector Origin = Case.Request.GetChunkWorldPosition();
				const double Step = Case.Request.GetEffectiveVoxelSize();
				int32 Named = 0;
				for (int32 Index = 0; Index < CPUData.Num() && Index < GPUData.Num() && Index < Case.Without.Num() && Named < 8; ++Index)
				{
					const FVoxelData& C = CPUData[Index];
					const FVoxelData& G = GPUData[Index];
					if (C.Metadata == G.Metadata)
					{
						continue;
					}
					++Named;
					const int32 X = Index % N, Y = (Index / N) % N, Z = Index / (N * N);
					AddInfo(FString::Printf(TEXT("[EntranceMeta] case=%s lod=%d local=(%d,%d,%d) world=(%.1f,%.1f,%.1f) cpu=(%d,meta:%s) gpu=(%d,meta:%s) nostore_meta=%s in_tube=%d"),
						*Case.Name, LOD, X, Y, Z, Origin.X + X * Step, Origin.Y + Y * Step, Origin.Z + Z * Step,
						C.Density, *DescribeMeta(C.Metadata), G.Density, *DescribeMeta(G.Metadata), *DescribeMeta(Case.Without[Index].Metadata),
						SameVoxel(C, Case.Without[Index]) ? 0 : 1));
				}
			}
			AddInfo(FString::Printf(TEXT("%s LOD%d: %d voxels the tube changes on the CPU; on the GPU %d of them differ (%d in density by more than 2, %d in material, %d in metadata)"),
				*Case.Name, LOD, Tube, Differ, DensityOver2, Material, Meta));
			if (Case.DryLevel > -UE_BIG_NUMBER)
			{
				int32 TubeUnder = 0;
				const int32 Wet = WaterInTube(Case.Request, GPUData, Case.Without, Case.DryLevel, TubeUnder);
				AddInfo(FString::Printf(TEXT("%s LOD%d: on the GPU %d of the %d tube voxels under the level hold water"), *Case.Name, LOD, Wet, TubeUnder));
				if (Wet > 0)
				{
					AddError(FString::Printf(TEXT("%s LOD%d: %d tube voxels under the level hold water on the GPU"), *Case.Name, LOD, Wet));
					return false;
				}
			}
			if (Case.bBlocks)
			{
				int32 Solidity = 0;
				for (int32 Index = 0; Index < CPUData.Num() && Index < GPUData.Num(); ++Index)
				{
					Solidity += CPUData[Index].IsSolid() != GPUData[Index].IsSolid() ? 1 : 0;
				}
				AddInfo(FString::Printf(TEXT("%s LOD%d: %d voxels solid on one generator and air on the other"), *Case.Name, LOD, Solidity));
				if (Solidity > 0)
				{
					AddError(FString::Printf(TEXT("%s LOD%d: %d voxels are solid on one generator and air on the other (0 allowed)"), *Case.Name, LOD, Solidity));
					return false;
				}
			}
			if (DensityOver2 > 0 || Differ > MaxTubeDiffer)
			{
				AddError(FString::Printf(TEXT("%s LOD%d: of %d voxels the tube changes on the CPU, %d differ on the GPU (%d allowed), %d in density by more than 2 (0 allowed)"),
					*Case.Name, LOD, Tube, Differ, MaxTubeDiffer, DensityOver2));
				return false;
			}
			return true;
		};
		TArray<FIntPoint> Differ;
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Case.Request, *Case.Name, Thresholds, { 0, 1, 2 }, nullptr, &Differ, TubeCheck);
		for (int32 LOD = 0; LOD < Differ.Num(); ++LOD)
		{
			if (Differ[LOD].Y > 2)
			{
				AddError(FString::Printf(TEXT("%s LOD%d: a voxel's density differs by %d steps (2 allowed)"), *Case.Name, LOD, Differ[LOD].Y));
				bAllPass = false;
			}
		}
		TestEqual(*FString::Printf(TEXT("%s: a bound per LOD"), *Case.Name), Differ.Num(), 3);
	}

	// off_demo_a to _f: GPUvsCPURavineParity's six chunks of VoxelDemo's terrain with no store, at the default thresholds:
	// the density shader's variant without entrances, whose lines must be that test's recorded ones
	UVoxelBiomeConfiguration* DemoBiomes = nullptr;
	UVoxelWorldConfiguration* DemoWorld = Requests::MakeDemoTerrainWorld(DemoBiomes);
	{
		const TCHAR* Labels[] = { TEXT("Entrances off_demo_a"), TEXT("Entrances off_demo_b"), TEXT("Entrances off_demo_c"), TEXT("Entrances off_demo_d"),
			TEXT("Entrances off_demo_e"), TEXT("Entrances off_demo_f") };
		const FIntVector Chunks[] = { FIntVector(-5, -11, -1), FIntVector(-4, -10, -1), FIntVector(-5, -10, -1),
			FIntVector(-5, -14, 0), FIntVector(-3, -14, 0), FIntVector(-3, -11, -1) };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Chunks); ++Index)
		{
			bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Requests::MakeWorldRequest(*DemoWorld, Chunks[Index]), Labels[Index]);
		}
	}
	GPUGenerator.Shutdown();
	DemoBiomes->RemoveFromRoot();
	DemoWorld->RemoveFromRoot();
	WallCaves->RemoveFromRoot();
	TestEqual(TEXT("The entrance cases (mouth, joint, arrival, floor, border_a, border_b, wall, under_level, relief, ravines, far, blocks)"), Cases.Num(), 12);
	TestTrue(TEXT("GPU==CPU parity with the cave entrances' tubes and on VoxelDemo's terrain without them, across LOD 0/1/2"), bAllPass);
	return true;
}

// Phase D: GPU==CPU parity across all four noise types (Perlin, Simplex, Cellular, Voronoi) driving the
// terrain height field, with biomes on, at LOD 0/1/2. Perlin+Simplex were already covered; Cellular+Voronoi
// are the new coverage. CPU and GPU share the same Perlin permutation table + Hash3D, the 3x3x3 cell search,
// and the F1 / (F2-F1) mappings — this locks them in lockstep. The density~% channel is the primary
// noise-type signal (the terrain surface derives directly from the chosen noise type).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUNoiseTypeParityTest, "VoxelWorlds.Generation.GPUvsCPUNoiseTypeParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUNoiseTypeParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
	BiomeConfig->AddToRoot();
	BiomeConfig->InitializeDefaults();
	BiomeConfig->BuildGpuData();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	const EVoxelNoiseType Types[4] = { EVoxelNoiseType::Perlin, EVoxelNoiseType::Simplex, EVoxelNoiseType::Cellular, EVoxelNoiseType::Voronoi };
	const TCHAR* Names[4] = { TEXT("Perlin"), TEXT("Simplex"), TEXT("Cellular"), TEXT("Voronoi") };

	bool bAllPass = true;
	for (int32 ti = 0; ti < 4; ++ti)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = FIntVector(3, 1, 0);
		Request.ChunkSize = 16;
		Request.VoxelSize = 100.0f;
		Request.NoiseParams.NoiseType = Types[ti];
		Request.NoiseParams.Seed = 1337;
		Request.NoiseParams.Frequency = 0.0025f;
		Request.NoiseParams.Octaves = 3;
		Request.NoiseParams.Lacunarity = 2.0f;
		Request.NoiseParams.Persistence = 0.5f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 3000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;

		const FString Label = FString::Printf(TEXT("Noise-%s"), Names[ti]);
		if (!VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, *Label))
		{
			bAllPass = false;
		}
	}

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU parity across Perlin/Simplex/Cellular/Voronoi at LOD 0/1/2"), bAllPass);
	return true;
}

// Phase D: GPU==CPU parity with water ON — underwater material selection + the water-fill post-pass, at
// LOD 0/1/2. Phase B/C only ran with water off; this covers the underwater branch (GpuMaterialAtDepth's
// UwSurf/UwSub bands, gated by WaterLevelEnabled && EnableUnderwaterMaterials && TerrainHeight < WaterLevel)
// and the shared ApplyWaterFillPass (WATER flag). WaterLevel is set above the terrain so surface voxels are
// underwater; distinct underwater materials make the branch observable (vs the surface materials Phase B
// already covered).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUWaterParityTest, "VoxelWorlds.Generation.GPUvsCPUWaterParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUWaterParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	// The biomes with distinct underwater materials (20/21) and the first request, the water level at 800 inside the
	// chunk: VoxelGenerationTestRequests.h, shared with the digest
	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeWaterParityBiomes();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeWaterParityRequest(BiomeConfig);

	// Guard against a vacuous pass: confirm water actually filled voxels AND underwater materials appeared.
	{
		FVoxelNoiseGenerationRequest Probe = Request; Probe.LODLevel = 0;
		TArray<FVoxelData> ProbeData;
		GPUGenerator.GenerateChunkCPU(Probe, ProbeData);
		int32 WaterCount = 0, UwMatCount = 0;
		for (const FVoxelData& V : ProbeData)
		{
			if (V.HasWaterFlag()) { WaterCount++; }
			if (V.MaterialID == 20 || V.MaterialID == 21) { UwMatCount++; }
		}
		AddInfo(FString::Printf(TEXT("Water probe: %d water-flagged, %d underwater-material of %d"), WaterCount, UwMatCount, ProbeData.Num()));
		TestTrue(TEXT("Water config should fill some water voxels (non-vacuous)"), WaterCount > 0);
		TestTrue(TEXT("Underwater materials should appear (non-vacuous)"), UwMatCount > 0);
	}

	bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Water"));

	// G129: the chunk below, wholly under the water level: both paths seed its open sea from its top layer
	FVoxelNoiseGenerationRequest Submerged = Request;
	Submerged.ChunkCoord = FIntVector(3, 1, -1);
	{
		TArray<FVoxelData> ProbeData;
		GPUGenerator.GenerateChunkCPU(Submerged, ProbeData);
		int32 WaterCount = 0;
		for (const FVoxelData& V : ProbeData)
		{
			WaterCount += V.HasWaterFlag() ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("Submerged probe: %d water-flagged of %d"), WaterCount, ProbeData.Num()));
		TestTrue(TEXT("The submerged chunk holds water of its own (non-vacuous)"), WaterCount > 0);
	}
	bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Submerged, TEXT("WaterSubmerged"));

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU water parity (underwater materials + water fill, a chunk holding the level and one under it) across LOD 0/1/2"), bAllPass);
	return true;
}

// Phase D: GPU==CPU parity for ore vein variants — a STREAK-shape global ore (exercises the streak-stretch
// branch of SampleGpuOreVeinNoise) and a distinct PER-BIOME ore range (exercises the per-biome
// OreStart/OreCount path, where different biomes bake different ore lists). The chunk is pushed fully
// underground (raised BaseHeight) so every voxel is deep solid → the material(density==) channel compares
// ore selection on the whole chunk. Rarity stays 1 (rarity<1 is a documented double-vs-float precision gap).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUOreVariantParityTest, "VoxelWorlds.Generation.GPUvsCPUOreVariantParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUOreVariantParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
	BiomeConfig->AddToRoot();
	BiomeConfig->InitializeDefaults();
	BiomeConfig->bEnableOreVeins = true;

	// Use PER-BIOME ores (Biome.BiomeOreVeins is read fresh by GetOreVeinsForBiome — no dependency on the
	// lazily-rebuilt global-ore cache, which a direct GlobalOreVeins edit wouldn't mark dirty). Every biome
	// gets a STREAK ore (exercises SampleGpuOreVeinNoise's streak-stretch branch); biome 0 additionally gets
	// a blob "gem" so it bakes a distinct 2-ore range vs the others. bAddToGlobalOres=false → the biome ores
	// replace globals, so GetOreVeinsForBiome returns exactly this list (CPU per-voxel + GPU bake agree).
	for (int32 bi = 0; bi < BiomeConfig->Biomes.Num(); ++bi)
	{
		FBiomeDefinition& Biome = BiomeConfig->Biomes[bi];
		Biome.bAddToGlobalOres = false;
		Biome.BiomeOreVeins.Empty();

		FOreVeinConfig Streak;
		Streak.Name = TEXT("StreakOre"); Streak.MaterialID = 9; Streak.MinDepth = 12.0f; Streak.MaxDepth = 0.0f;
		Streak.Shape = EOreVeinShape::Streak; Streak.StreakStretch = 3.0f;
		Streak.Frequency = 0.03f; Streak.Threshold = 0.50f; Streak.SeedOffset = 222; Streak.Rarity = 1.0f; Streak.Priority = 0;
		Biome.BiomeOreVeins.Add(Streak);

		if (bi == 0)
		{
			FOreVeinConfig Gem;
			Gem.Name = TEXT("BiomeGem"); Gem.MaterialID = 12; Gem.MinDepth = 12.0f; Gem.MaxDepth = 0.0f;
			Gem.Shape = EOreVeinShape::Blob; Gem.Frequency = 0.025f; Gem.Threshold = 0.50f; Gem.SeedOffset = 333; Gem.Rarity = 1.0f; Gem.Priority = 5;
			Biome.BiomeOreVeins.Add(Gem);
		}
	}

	BiomeConfig->BuildGpuData();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();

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
	Request.HeightScale = 2000.0f;
	Request.BaseHeight = 5000.0f; // raise the surface above the chunk → the whole chunk is deep solid
	Request.bEnableBiomes = true;
	Request.BiomeConfiguration = BiomeConfig;

	// Guard against a vacuous pass: confirm some ore voxels (streak mat 9 or gem mat 12) actually placed.
	{
		FVoxelNoiseGenerationRequest Probe = Request; Probe.LODLevel = 0;
		TArray<FVoxelData> ProbeData;
		GPUGenerator.GenerateChunkCPU(Probe, ProbeData);
		int32 OreCount = 0;
		for (const FVoxelData& V : ProbeData)
		{
			if (V.MaterialID == 9 || V.MaterialID == 12) { OreCount++; }
		}
		AddInfo(FString::Printf(TEXT("Ore probe: %d ore-material voxels of %d"), OreCount, ProbeData.Num()));
		TestTrue(TEXT("Ore config should place some ore voxels (non-vacuous)"), OreCount > 0);
	}

	const bool bAllPass = VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("OreVariant"));

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU ore-variant parity (streak + per-biome) across LOD 0/1/2"), bAllPass);
	return true;
}

// G407: the deep rock on the GPU (GpuDeepRockApplies at the material site and the tube's wall, GenerateVoxelDensity.usf)
// equals the CPU's (VoxelDeepRock::Applies), on with material 15, depth 20 and a band of 4, on one chunk, "DeepRock
// entrances": the entrance digest's chunk (VoxelGenerationTestRequests::MakeEntrances: a tunnel's middle, the store on the
// request; 64 voxels a side from the surface down into the caves) with the cave wall material 9 on and the default ores
// given materials 10 to 12, so the material site, the cave walls, the ores and the tube's wall all meet the rule. At each
// LOD the material is the same on every voxel whose density is the same on both sides, and on every voxel either side
// gives the deep rock; the chunk holds the deep rock and another material (non-vacuous). GPUvsCPUMaterialParity's
// 16-voxel chunk lies above depth 20 and holds no deep rock, so it is not a case. A second case, "DeepRock relief", takes
// the same settings on the 3D relief's world (MakeEntranceReliefWorld), where the rule's depth is the depth under the
// relief's surface (FVoxelRelief3D::MaterialDepthVoxels) and not the vertical one; its lines come after the first case's.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUDeepRockParityTest, "VoxelWorlds.Generation.GPUvsCPUDeepRockParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUDeepRockParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	constexpr uint8 DeepID = 15;
	auto SetDeepRock = [](UVoxelBiomeConfiguration* Biomes)
	{
		Biomes->bEnableDeepRock = true;
		Biomes->DeepRockMaterialID = DeepID;
		Biomes->DeepRockMinDepth = 20.0f;
		Biomes->DeepRockBlendDepth = 4.0f;
	};
	VoxelParityHarness::FParityThresholds Thr;
	Thr.MatWhenDensEq = 100.0f;
	Thr.WatchMaterialID = DeepID;
	Thr.WatchMaterialMatch = 100.0f;

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	bool bAllPass = true;
	auto Run = [&](const FVoxelNoiseGenerationRequest& Request, const TCHAR* Label)
	{
		// Non-vacuous: the deep rock and another material
		TArray<FVoxelData> Probe;
		GPUGenerator.GenerateChunkCPU(Request, Probe);
		int32 Deep = 0;
		for (const FVoxelData& Voxel : Probe)
		{
			Deep += Voxel.MaterialID == DeepID ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("%s: %d voxels of the deep rock of %d on the CPU"), Label, Deep, Probe.Num()));
		TestTrue(*FString::Printf(TEXT("%s: the deep rock shows (non-vacuous)"), Label), Deep > 0);
		TestTrue(*FString::Printf(TEXT("%s: not every voxel is the deep rock (non-vacuous)"), Label), Deep < Probe.Num());
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, Label, Thr);
	};

	{
		bool bFound = false;
		Requests::FHeldRequest Held = Requests::MakeEntrances(bFound);
		TestTrue(TEXT("the entrance digest's tunnel is found"), bFound);
		if (bFound && Held.Request.BiomeConfiguration && Held.Request.CaveConfiguration && Held.Request.BiomeConfiguration->GlobalOreVeins.Num() == 3)
		{
			UVoxelBiomeConfiguration* Biomes = Held.Request.BiomeConfiguration;
			for (int32 Ore = 0; Ore < 3; ++Ore)
			{
				Biomes->GlobalOreVeins[Ore].MaterialID = static_cast<uint8>(10 + Ore);
			}
			SetDeepRock(Biomes);
			Biomes->RebuildCaches();
			Held.Request.CaveConfiguration->bOverrideCaveWallMaterial = true;
			Held.Request.CaveConfiguration->CaveWallMaterialID = 9;
			Run(Held.Request, TEXT("DeepRock entrances"));
		}
		else
		{
			AddError(TEXT("the entrance digest's request holds no biomes, caves or three ores"));
			bAllPass = false;
		}
	}

	// "DeepRock relief", after the entrances' case so its lines keep their place: the entrance world with the 3D relief
	// (MakeEntranceReliefWorld, no store: the variant with the relief and without the entrances), the same deep rock, ores and
	// wall material. The chunk: of the chunk columns (0..1, 0..1) and the layers from the lowest height less the relief's reach
	// and 22 voxels to the highest plus the reach, the one with the most solid voxels that are not ores where the rule's depth
	// (the material depth, under the relief's surface) and the vertical depth disagree on the CPU: the deep rock above the
	// band of the vertical depth (an underside's or carved ground's) or another material under it (ground the relief raised).
	// At least 50 such voxels, so the case holds the GPU's material depth in the relief's band to the CPU's.
	{
		Requests::FHeldWorld World = Requests::MakeEntranceReliefWorld();
		UVoxelBiomeConfiguration* Biomes = World.Config->BiomeConfiguration;
		UVoxelCaveConfiguration* Caves = World.Config->CaveConfiguration;
		if (Biomes && Caves && Biomes->GlobalOreVeins.Num() == 3)
		{
			for (int32 Ore = 0; Ore < 3; ++Ore)
			{
				Biomes->GlobalOreVeins[Ore].MaterialID = static_cast<uint8>(10 + Ore);
			}
			SetDeepRock(Biomes);
			Biomes->RebuildCaches();
			Caves->bOverrideCaveWallMaterial = true;
			Caves->CaveWallMaterialID = 9;
			const float V = World.Config->VoxelSize;
			const double ChunkWorldSize = World.Config->ChunkSize * V;
			FVoxelNoiseGenerationRequest Best;
			int32 BestCount = -1;
			int32 BestAbove = 0;
			int32 BestBelow = 0;
			for (int32 CY = 0; CY <= 1; ++CY)
			{
				for (int32 CX = 0; CX <= 1; ++CX)
				{
					FVoxelNoiseGenerationRequest Request = Requests::MakeWorldRequest(*World.Config, FIntVector(CX, CY, 0));
					const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
					const FInfinitePlaneWorldMode Mode(TerrainParams);
					FVoxelColumnHeights Columns;
					FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
					const int32 N = Request.ChunkSize;
					if (Columns.Heights.Num() != N * N || !Request.Relief3D.bEnabled)
					{
						continue;
					}
					float Low = TNumericLimits<float>::Max();
					float High = TNumericLimits<float>::Lowest();
					for (const float Height : Columns.Heights)
					{
						Low = FMath::Min(Low, Height);
						High = FMath::Max(High, Height);
					}
					const int32 MinZ = FMath::FloorToInt32((Low - Request.Relief3D.ReachBelow() - 22.0 * V - World.Config->WorldOrigin.Z) / ChunkWorldSize);
					const int32 MaxZ = FMath::FloorToInt32((High + Request.Relief3D.ReachAbove() - World.Config->WorldOrigin.Z) / ChunkWorldSize);
					for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
					{
						Request.ChunkCoord.Z = CZ;
						TArray<FVoxelData> Voxels;
						GPUGenerator.GenerateChunkCPU(Request, Voxels);
						if (Voxels.Num() != N * N * N)
						{
							continue;
						}
						const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
						int32 Above = 0;
						int32 Below = 0;
						for (int32 Index = 0; Index < Voxels.Num(); ++Index)
						{
							const FVoxelData& Voxel = Voxels[Index];
							if (!Voxel.IsSolid() || (Voxel.MaterialID >= 10 && Voxel.MaterialID <= 12))
							{
								continue;
							}
							const int32 X = Index % N;
							const int32 Y = (Index / N) % N;
							const int32 Z = Index / (N * N);
							const FVector WorldPos = ChunkWorldPos + FVector(X * V, Y * V, Z * V);
							const float Vertical = (Columns.Heights[X + Y * N] - WorldPos.Z) / V;
							Above += (Vertical < 18.0f && Voxel.MaterialID == DeepID) ? 1 : 0;
							Below += (Vertical > 22.0f && Voxel.MaterialID != DeepID) ? 1 : 0;
						}
						if (Above + Below > BestCount)
						{
							Best = Request;
							BestCount = Above + Below;
							BestAbove = Above;
							BestBelow = Below;
						}
					}
				}
			}
			AddInfo(FString::Printf(TEXT("DeepRock relief: chunk (%d, %d, %d), %d solid voxels not ores of the deep rock above the vertical band, %d of another material under it"),
				Best.ChunkCoord.X, Best.ChunkCoord.Y, Best.ChunkCoord.Z, BestAbove, BestBelow));
			TestTrue(TEXT("DeepRock relief: the rule's depth and the vertical depth disagree at 50 voxels or more (non-vacuous)"), BestCount >= 50);
			if (BestCount >= 0)
			{
				Run(Best, TEXT("DeepRock relief"));
			}
			else
			{
				AddError(TEXT("DeepRock relief: no chunk generated"));
				bAllPass = false;
			}
		}
		else
		{
			AddError(TEXT("the relief world holds no biomes, caves or three ores"));
			bAllPass = false;
		}
	}

	GPUGenerator.Shutdown();
	TestTrue(TEXT("GPU==CPU deep rock parity across LOD 0/1/2"), bAllPass);
	return true;
}

// Spherical Phase 2 (SP-B4, SP-I3; WORLD_MODES_REVIEW_PLAN.md §16): GPU==CPU parity for a planet, the full FVoxelData
// at LOD 0/1/2, on a planet like Review_Planet (R 250,000, the demo's noise, continentalness, biomes with underwater
// materials, a height rule by altitude, an ore, caves with biome overrides and the underwater minimum depth, water at
// WaterRadius 500 under the datum), off the world origin like the demo. The params come from FVoxelWorldModeFactory, as
// the chunk manager's requests do. Sites: both poles, the equator, 45 degrees, a cube-face edge, a cube corner (each the
// chunk the surface passes through), a coast (the sea surface and the seabed in one chunk), a cave (carved air under the
// ground) and caves under the seabed that the underwater minimum depth suppresses. The planet's post-passes (the radial
// water fill, the underground scan along local down) run on the GPU in the same graph, so the metadata channel compares
// them with the CPU's. Spherical Phase 6 (WM-BP6) adds Review_Planet_L's scale: R 1e8 with L's terrain, sites at both
// poles' north, 45 degrees, the equator, a cube corner, a conditioned pad and a coast ("Planet L ..."), where a float SDF
// or a float noise position would differ by 13 density steps.
namespace VoxelSphericalParity
{
	constexpr float Radius = 250000.0f;
	constexpr float WaterRadius = Radius - 500.0f;

	/** Unit directions spread over the sphere (a Fibonacci lattice), for searching sites. */
	static FVector FibonacciDirection(int32 Index, int32 Count)
	{
		const double Golden = UE_DOUBLE_PI * (3.0 - FMath::Sqrt(5.0));
		const double Z = 1.0 - (2.0 * Index + 1.0) / Count;
		const double R = FMath::Sqrt(FMath::Max(0.0, 1.0 - Z * Z));
		return FVector(FMath::Cos(Golden * Index) * R, FMath::Sin(Golden * Index) * R, Z);
	}

	/**
	 * Away from the poles and the cube's face centres: no component of the direction above 0.8, so a chunk's lines along
	 * local down shear by at least half a voxel per step on one axis (FVoxelDownLines), and the GPU line passes are tested
	 * on sheared lines, not on columns.
	 */
	static bool IsSheared(const FVector& Direction)
	{
		return Direction.GetAbs().GetMax() <= 0.8;
	}

	static double LatitudeDeg(const FVector& Direction)
	{
		return FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(Direction.Z, -1.0, 1.0)));
	}

	static double LongitudeDeg(const FVector& Direction)
	{
		return FMath::RadiansToDegrees(FMath::Atan2(Direction.Y, Direction.X));
	}

	static FVector LatLonDirection(double LatDeg, double LonDeg)
	{
		const double Lat = FMath::DegreesToRadians(LatDeg);
		const double Lon = FMath::DegreesToRadians(LonDeg);
		return FVector(FMath::Cos(Lat) * FMath::Cos(Lon), FMath::Cos(Lat) * FMath::Sin(Lon), FMath::Sin(Lat));
	}

	struct FCounts
	{
		int32 Solid = 0;
		int32 Air = 0;
		int32 Water = 0;
		int32 UnderwaterMaterial = 0;
		int32 UndergroundAir = 0;
	};

	static FCounts Count(const TArray<FVoxelData>& Data)
	{
		FCounts C;
		for (const FVoxelData& V : Data)
		{
			V.IsSolid() ? ++C.Solid : ++C.Air;
			C.Water += V.HasWaterFlag() ? 1 : 0;
			C.UnderwaterMaterial += (V.IsSolid() && (V.MaterialID == 20 || V.MaterialID == 21)) ? 1 : 0;
			C.UndergroundAir += (V.IsAir() && V.HasUndergroundFlag()) ? 1 : 0;
		}
		return C;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUSphericalParityTest, "VoxelWorlds.Generation.GPUvsCPUSphericalParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUSphericalParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }
	using namespace VoxelSphericalParity;

	// Biomes: the defaults with continentalness (the default curves), distinct underwater materials so the underwater
	// branch is observable, a surface height rule above 2,500 uu of altitude, two global ores: iron (Rarity 1) and gold
	// at Rarity 0.5, whose Rarity hash is exact on both sides since spherical Phase 4 (SP-H3; the old frac(sin) hash put
	// about half the gold voxels on one side only).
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
	// The derived caches (sorted ores, height rules): without this the test generated InitializeDefaults' ores.
	BiomeConfig->RebuildCaches();

	// Caves: a cheese and a tunnel layer flattened along local up, the cave-wall override, biome overrides (Plains more
	// and shallower, Ocean none) and the underwater minimum depth, which the planet branch applies as the CPU does.
	UVoxelCaveConfiguration* CaveConfig = NewObject<UVoxelCaveConfiguration>();
	CaveConfig->AddToRoot();
	CaveConfig->bEnableCaves = true;
	CaveConfig->UnderwaterMinDepth = 60.0f;
	CaveConfig->bOverrideCaveWallMaterial = true;
	CaveConfig->CaveWallMaterialID = 2;
	CaveConfig->CaveWallMaterialMinDepth = 8.0f;
	CaveConfig->BiomeOverrides.Empty();
	{
		FBiomeCaveOverride Plains;
		Plains.BiomeID = 0; Plains.CaveScale = 1.5f; Plains.MinDepthOverride = 6.0f;
		CaveConfig->BiomeOverrides.Add(Plains);
		FBiomeCaveOverride Ocean;
		Ocean.BiomeID = 3; Ocean.CaveScale = 0.0f;
		CaveConfig->BiomeOverrides.Add(Ocean);
	}
	CaveConfig->CaveLayers.Empty();
	{
		FCaveLayerConfig Cheese;
		Cheese.bEnabled = true;
		Cheese.CaveType = ECaveType::Cheese;
		Cheese.SeedOffset = 1234;
		Cheese.Frequency = 0.0025f; Cheese.Octaves = 3; Cheese.Persistence = 0.5f; Cheese.Lacunarity = 2.0f;
		Cheese.Threshold = 0.25f; Cheese.CarveStrength = 1.0f; Cheese.CarveFalloff = 0.25f;
		Cheese.MinDepth = 4.0f; Cheese.MaxDepth = 0.0f; Cheese.DepthFadeWidth = 4.0f; Cheese.VerticalScale = 0.6f;
		CaveConfig->CaveLayers.Add(Cheese);

		FCaveLayerConfig Tunnel;
		Tunnel.bEnabled = true;
		Tunnel.CaveType = ECaveType::Spaghetti;
		Tunnel.SeedOffset = 5678;
		Tunnel.Frequency = 0.003f; Tunnel.Octaves = 2; Tunnel.Persistence = 0.5f; Tunnel.Lacunarity = 2.0f;
		Tunnel.Threshold = 0.15f; Tunnel.CarveStrength = 1.0f; Tunnel.CarveFalloff = 0.20f;
		Tunnel.MinDepth = 4.0f; Tunnel.MaxDepth = 0.0f; Tunnel.DepthFadeWidth = 4.0f; Tunnel.VerticalScale = 0.7f;
		Tunnel.SecondNoiseSeedOffset = 7777; Tunnel.SecondNoiseFrequencyScale = 1.2f;
		CaveConfig->CaveLayers.Add(Tunnel);
	}

	// The planet, like Review_Planet, off the world origin like the demo.
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->AddToRoot();
	Config->WorldMode = EWorldMode::SphericalPlanet;
	Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
	Config->WorldRadius = Radius;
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
	Config->CaveConfiguration = CaveConfig;
	Config->bEnableCaves = true;
	Config->bEnableWaterLevel = true;
	Config->WaterRadius = WaterRadius;

	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
	const FVector Origin = Config->WorldOrigin;
	const double ChunkWorldSize = Config->ChunkSize * Config->VoxelSize;

	// A request as UVoxelChunkManager builds it: the world-mode fields from the factory, the rest from the config.
	auto MakeRequest = [&](const FIntVector& ChunkCoord)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = Config->ChunkSize;
		Request.VoxelSize = Config->VoxelSize;
		Request.NoiseParams = Config->NoiseParams;
		FVoxelWorldModeFactory::FillGenerationRequest(*Config, Request);
		Request.bEnableBiomes = Config->bEnableBiomes;
		Request.BiomeConfiguration = Config->BiomeConfiguration;
		Request.bEnableCaves = Config->bEnableCaves;
		Request.CaveConfiguration = Config->CaveConfiguration;
		Request.bEnableWaterLevel = Config->bEnableWaterLevel;
		Request.WaterLevel = Config->WaterLevel;
		Request.WaterRadius = Config->WaterRadius;
		return Request;
	};
	auto ChunkAt = [&](const FVector& WorldPos)
	{
		const FVector Local = (WorldPos - Origin) / ChunkWorldSize;
		return FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
	};
	auto SurfaceRadius = [&](const FVector& Direction)
	{
		return (Mode->GetSurfacePoint(Origin + Direction * Radius, Config->NoiseParams).Position - Origin).Size();
	};
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	auto GenerateCPU = [&](const FIntVector& ChunkCoord)
	{
		TArray<FVoxelData> Data;
		CPUGenerator.GenerateChunkCPU(MakeRequest(ChunkCoord), Data);
		return Data;
	};

	struct FSite
	{
		FString Name;
		FIntVector Chunk;
		/** Planet conditioning zones on the request (spherical Phase 5, SP-B10); none for the earlier sites. */
		FVoxelConditioning Zones;
	};
	TArray<FSite> Sites;

	// The surface sites: the chunk the surface passes through along each direction.
	const TPair<const TCHAR*, FVector> SurfaceSites[] = {
		{ TEXT("North pole"), FVector(0, 0, 1) },
		{ TEXT("South pole"), FVector(0, 0, -1) },
		{ TEXT("Equator"), FVector(1, 0, 0) },
		{ TEXT("Latitude 45"), LatLonDirection(45.0, 3.0) },
		{ TEXT("Cube-face edge"), LatLonDirection(0.0, 45.0) },
		{ TEXT("Cube corner"), FVector(1, 1, 1).GetSafeNormal() },
	};
	for (const TPair<const TCHAR*, FVector>& Site : SurfaceSites)
	{
		const FVector Surface = Origin + Site.Value * SurfaceRadius(Site.Value);
		Sites.Add({ Site.Key, ChunkAt(Surface) });
		const FCounts C = Count(GenerateCPU(Sites.Last().Chunk));
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), surface radius %.0f, solid %d, air %d, water %d"), Site.Key,
			Sites.Last().Chunk.X, Sites.Last().Chunk.Y, Sites.Last().Chunk.Z, (Surface - Origin).Size(), C.Solid, C.Air, C.Water));
		TestTrue(FString::Printf(TEXT("%s: the chunk crosses the surface (non-vacuous)"), Site.Key), C.Solid > 0 && C.Air > 0);
	}

	// The coast: a seabed just under the sea, so one chunk holds the sea surface, water and underwater materials.
	constexpr int32 SearchCount = 2000;
	{
		bool bFound = false;
		for (int32 i = 0; i < SearchCount && !bFound; ++i)
		{
			const FVector Dir = FibonacciDirection(i, SearchCount);
			if (!IsSheared(Dir))
			{
				continue;
			}
			const double SurfaceR = SurfaceRadius(Dir);
			if (SurfaceR > WaterRadius - 600.0 && SurfaceR < WaterRadius - 150.0)
			{
				const FIntVector Chunk = ChunkAt(Origin + Dir * (WaterRadius - 100.0));
				const FCounts C = Count(GenerateCPU(Chunk));
				if (C.Water > 0 && C.UnderwaterMaterial > 0 && C.Solid > 0)
				{
					Sites.Add({ TEXT("Coast"), Chunk });
					AddInfo(FString::Printf(TEXT("Coast: chunk (%d, %d, %d) at latitude %.1f, longitude %.1f, seabed radius %.0f, water %d, underwater material %d"),
						Chunk.X, Chunk.Y, Chunk.Z, LatitudeDeg(Dir), LongitudeDeg(Dir), SurfaceR, C.Water, C.UnderwaterMaterial));
					bFound = true;
				}
			}
		}
		TestTrue(TEXT("A coast chunk with water flags and underwater materials (non-vacuous)"), bFound);
	}

	// A cave: carved underground air 1,200 uu under dry land.
	{
		bool bFound = false;
		for (int32 i = 0; i < SearchCount && !bFound; i += 7)
		{
			const FVector Dir = FibonacciDirection(i, SearchCount);
			if (!IsSheared(Dir))
			{
				continue;
			}
			const double SurfaceR = SurfaceRadius(Dir);
			if (SurfaceR < WaterRadius + 300.0)
			{
				continue;
			}
			const FIntVector Chunk = ChunkAt(Origin + Dir * (SurfaceR - 1200.0));
			const FCounts C = Count(GenerateCPU(Chunk));
			if (C.UndergroundAir > 200)
			{
				Sites.Add({ TEXT("Cave"), Chunk });
				AddInfo(FString::Printf(TEXT("Cave: chunk (%d, %d, %d) at latitude %.1f, longitude %.1f, surface radius %.0f, underground air %d"),
					Chunk.X, Chunk.Y, Chunk.Z, LatitudeDeg(Dir), LongitudeDeg(Dir), SurfaceR, C.UndergroundAir));
				bFound = true;
			}
		}
		TestTrue(TEXT("A cave chunk with carved underground air (non-vacuous)"), bFound);
	}

	// Under the seabed: a chunk where caves carve without the underwater minimum depth and are suppressed with it, so
	// the GPU's suppression is exercised (a GPU without it would carve here).
	{
		bool bFound = false;
		for (int32 i = 0; i < SearchCount && !bFound; i += 3)
		{
			const FVector Dir = FibonacciDirection(i, SearchCount);
			if (!IsSheared(Dir))
			{
				continue;
			}
			const double SurfaceR = SurfaceRadius(Dir);
			if (SurfaceR > WaterRadius - 400.0)
			{
				continue;
			}
			const FIntVector Chunk = ChunkAt(Origin + Dir * (SurfaceR - 900.0));
			CaveConfig->UnderwaterMinDepth = 0.0f;
			const FCounts Unsuppressed = Count(GenerateCPU(Chunk));
			CaveConfig->UnderwaterMinDepth = 60.0f;
			const FCounts Suppressed = Count(GenerateCPU(Chunk));
			if (Unsuppressed.UndergroundAir > 200 && Suppressed.UndergroundAir < Unsuppressed.UndergroundAir / 4)
			{
				Sites.Add({ TEXT("Under the seabed"), Chunk });
				AddInfo(FString::Printf(TEXT("Under the seabed: chunk (%d, %d, %d) at latitude %.1f, longitude %.1f, seabed radius %.0f, underground air %d without the underwater minimum depth, %d with it"),
					Chunk.X, Chunk.Y, Chunk.Z, LatitudeDeg(Dir), LongitudeDeg(Dir), SurfaceR, Unsuppressed.UndergroundAir, Suppressed.UndergroundAir));
				bFound = true;
			}
		}
		TestTrue(TEXT("A chunk under the seabed where the underwater minimum depth suppresses caves (non-vacuous)"), bFound);
	}

	// The open sea (G132): a chunk wholly under the sea, which its lines seed from where they enter it (before G132 such a
	// chunk had no water of its own until its neighbours flooded it at load). One holding the seabed under its water if the
	// sea is deep enough somewhere, else one of open water.
	{
		const FVoxelSeaSurface Sea = FVoxelSeaSurface::MakeSphere(Origin, WaterRadius);
		FIntVector WaterOnly(0, 0, 0);
		bool bWaterOnly = false;
		bool bFound = false;
		int32 Generated = 0; // chunks generated by the search: at most 200
		for (int32 i = 0; i < SearchCount && !bFound && Generated < 200; ++i)
		{
			const FVector Dir = FibonacciDirection(i, SearchCount);
			const double SurfaceR = SurfaceRadius(Dir);
			for (double Up = 0.1 * ChunkWorldSize; !bFound && SurfaceR + Up < WaterRadius; Up += 0.25 * ChunkWorldSize)
			{
				const FIntVector Chunk = ChunkAt(Origin + Dir * (SurfaceR + Up));
				const FVector Min = Origin + FVector(Chunk) * ChunkWorldSize;
				const FBox Box(Min, Min + FVector(ChunkWorldSize));
				if (Sea.IsAbove(Box) || Sea.Crosses(Box) || Generated >= 200)
				{
					continue;
				}
				++Generated;
				const FCounts C = Count(GenerateCPU(Chunk));
				if (C.Water > 1000 && C.Solid > 0)
				{
					Sites.Add({ TEXT("Open sea"), Chunk });
					AddInfo(FString::Printf(TEXT("Open sea: chunk (%d, %d, %d) at latitude %.1f, longitude %.1f, seabed radius %.0f, water %d, solid %d"),
						Chunk.X, Chunk.Y, Chunk.Z, LatitudeDeg(Dir), LongitudeDeg(Dir), SurfaceR, C.Water, C.Solid));
					bFound = true;
				}
				else if (!bWaterOnly && C.Water > 1000)
				{
					WaterOnly = Chunk;
					bWaterOnly = true;
				}
			}
		}
		if (!bFound && bWaterOnly)
		{
			Sites.Add({ TEXT("Open sea"), WaterOnly });
			AddInfo(FString::Printf(TEXT("Open sea: chunk (%d, %d, %d), open water only (the sea is nowhere a chunk deeper than its seabed)"),
				WaterOnly.X, WaterOnly.Y, WaterOnly.Z));
		}
		TestTrue(TEXT("A chunk wholly under the sea with water of its own (non-vacuous)"), bFound || bWaterOnly);
	}

	// Conditioned pads (spherical Phase 5, WM-PL3): planet zones raise the ground at 45 degrees and lower it across a
	// cube-face edge; the sites are the chunk the pad's surface passes through and one on the falloff ring's middle.
	{
		const float Inner = 1500.0f;
		const float Falloff = 1000.0f;
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*Mode);
		auto AlongSurface = [](const FVector& From, const FVector& Toward, double Distance)
		{
			const FVector Tangent = (Toward - From * FVector::DotProduct(Toward, From)).GetSafeNormal();
			return (From * FMath::Cos(Distance / Radius) + Tangent * FMath::Sin(Distance / Radius)).GetSafeNormal();
		};
		struct FPad
		{
			const TCHAR* Key;
			FVector Direction;
			float Shift;
		};
		const FPad Pads[] = {
			{ TEXT("Pad raised at latitude 45"), LatLonDirection(45.0, 3.0), 300.0f },
			{ TEXT("Pad lowered across a cube-face edge"), LatLonDirection(0.0, 45.0), -300.0f },
		};
		for (const FPad& Pad : Pads)
		{
			const FVector Dir = Pad.Direction;
			const float Target = Planet.GetTerrainAltitude(Dir, Config->NoiseParams) + Pad.Shift;
			const FVoxelConditioning Zones = FVoxelConditioning::OfZones({ FVoxelConditioningZone::MakeRadial(Dir, Inner, Falloff, Target) });
			Sites.Add({ Pad.Key, ChunkAt(Origin + Dir * (Radius + Target)), Zones });
			const FVector RingDir = AlongSurface(Dir, FVector::CrossProduct(FVector(0, 0, 1), Dir).IsNearlyZero() ? FVector(1, 0, 0) : FVector::CrossProduct(FVector(0, 0, 1), Dir), Inner + 0.5 * Falloff);
			const float RingAltitude = FMath::Lerp(Planet.GetTerrainAltitude(RingDir, Config->NoiseParams), Target, 0.5f);
			Sites.Add({ FString::Printf(TEXT("%s, ring"), Pad.Key), ChunkAt(Origin + RingDir * (Radius + RingAltitude)), Zones });
			AddInfo(FString::Printf(TEXT("%s: pad altitude %.0f, chunk (%d, %d, %d)"), Pad.Key, Target,
				Sites[Sites.Num() - 2].Chunk.X, Sites[Sites.Num() - 2].Chunk.Y, Sites[Sites.Num() - 2].Chunk.Z));
		}
	}
	CPUGenerator.Shutdown();

	// Thresholds, tighter than the plane's (its chunks are 16^3, where one voxel is 0.024%). Measured on the first run
	// (WORLD_MODES_REVIEW_PLAN.md §16.2), every site at every LOD: density within 2 on >= 99.9%, material >= 99.98%, biome
	// 100%, metadata >= 99.997% (one voxel in 32,768), material where the density matches >= 99.98%. What differs is float
	// against double at FP boundaries: a density of 126 against 127 at the surface gates the cave carve (the voxels off by
	// more than 2) and decides solid or air for the water and underground flags beside it; depth-band edges flip a
	// material. A flood that failed to converge, a line walked in the wrong order or a missing branch moves hundreds of
	// voxels and fails these.
	VoxelParityHarness::FParityThresholds PlanetThresholds;
	PlanetThresholds.DensityClose = 99.5f;
	PlanetThresholds.Mat = 99.0f;
	PlanetThresholds.Biome = 99.9f;
	PlanetThresholds.Meta = 99.9f;
	PlanetThresholds.MatWhenDensEq = 99.5f;
	PlanetThresholds.WatchMaterialID = 9; // gold, Rarity 0.5 (SP-H3)
	PlanetThresholds.WatchMaterialMatch = 99.0f;

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		const FString Label = FString::Printf(TEXT("Planet %s"), *Site.Name);
		FVoxelNoiseGenerationRequest Request = MakeRequest(Site.Chunk);
		Request.Conditioning = Site.Zones;
		if (!VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, *Label, PlanetThresholds))
		{
			bAllPass = false;
		}
	}

	// Overrides that only deepen on a planet (D244): the cheese layer from 12 voxels down, deeper than Plains' override of
	// 6, with bOverridesOnlyDeepen on. The site is the first, the cave site tried first, where the flag on holds cave air
	// and differs from the flag off on the CPU, so a GPU that ignored the flag in the planet branch would differ here.
	{
		CaveConfig->CaveLayers[0].MinDepth = 12.0f;
		FVoxelCPUNoiseGenerator DeepenCPU;
		DeepenCPU.Initialize();
		TArray<const FSite*> Tried;
		for (const FSite& Site : Sites)
		{
			if (Site.Name == TEXT("Cave"))
			{
				Tried.Insert(&Site, 0);
			}
			else
			{
				Tried.Add(&Site);
			}
		}
		const FSite* Found = nullptr;
		for (const FSite* Site : Tried)
		{
			FVoxelNoiseGenerationRequest Request = MakeRequest(Site->Chunk);
			Request.Conditioning = Site->Zones;
			TArray<FVoxelData> Off;
			TArray<FVoxelData> On;
			CaveConfig->bOverridesOnlyDeepen = false;
			DeepenCPU.GenerateChunkCPU(Request, Off);
			CaveConfig->bOverridesOnlyDeepen = true;
			DeepenCPU.GenerateChunkCPU(Request, On);
			CaveConfig->bOverridesOnlyDeepen = false;
			int32 CaveAir = 0;
			int32 Differing = 0;
			for (int32 i = 0; i < Off.Num() && i < On.Num(); ++i)
			{
				CaveAir += (On[i].IsAir() && On[i].HasUndergroundFlag()) ? 1 : 0;
				Differing += FMemory::Memcmp(&Off[i], &On[i], sizeof(FVoxelData)) != 0 ? 1 : 0;
			}
			if (CaveAir > 0 && Differing > 50)
			{
				AddInfo(FString::Printf(TEXT("Planet overrides deepen: the site %s, chunk (%d, %d, %d), %d underground-air voxels with the flag on, %d voxels differ from the flag off"),
					*Site->Name, Site->Chunk.X, Site->Chunk.Y, Site->Chunk.Z, CaveAir, Differing));
				Found = Site;
				break;
			}
		}
		DeepenCPU.Shutdown();
		TestTrue(TEXT("A planet site where the flag on holds cave air and differs from the flag off (non-vacuous)"), Found != nullptr);
		if (Found)
		{
			FVoxelNoiseGenerationRequest Request = MakeRequest(Found->Chunk);
			Request.Conditioning = Found->Zones;
			CaveConfig->bOverridesOnlyDeepen = true;
			TestTrue(TEXT("GPU==CPU planet parity with overrides that only deepen across LOD 0/1/2"),
				VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Planet overrides deepen"), PlanetThresholds));
		}
		CaveConfig->bOverridesOnlyDeepen = false;
		CaveConfig->CaveLayers[0].MinDepth = 4.0f;
	}
	GPUGenerator.Shutdown();

	// Review_Planet_L's scale (spherical Phase 6, WM-BP6): R 1e8 (1,000 km), L's terrain (the demo's base wavelength and
	// height scale 64 times larger, 6 more octaves), the sea 83,333 under the datum, the same biomes, ore and caves, off the
	// world origin. The GPU computes its altitudes, conditioning chords, sea test and noise offsets in the chunk's frame
	// (PlanetFrame.ush, VoxelNoise.ush) and must match the CPU's double math.
	{
		constexpr double RL = 1.0e8;
		UVoxelWorldConfiguration* LConfig = NewObject<UVoxelWorldConfiguration>();
		LConfig->AddToRoot();
		LConfig->WorldMode = EWorldMode::SphericalPlanet;
		LConfig->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
		LConfig->WorldRadius = static_cast<float>(RL);
		LConfig->PlanetHeightScale = 384000.0f;
		LConfig->BaseHeight = 0.0f;
		LConfig->PlanetMaxTerrainHeight = 762000.0f;
		LConfig->PlanetMaxTerrainDepth = 762000.0f;
		LConfig->VoxelSize = 75.0f;
		LConfig->ChunkSize = 32;
		LConfig->NoiseParams = Config->NoiseParams;
		LConfig->NoiseParams.Frequency = 2.5e-5f / 64.0f;
		LConfig->NoiseParams.Octaves = 9;
		LConfig->NoiseParams.Lacunarity = 2.0f;
		LConfig->BiomeConfiguration = BiomeConfig;
		LConfig->bEnableBiomes = true;
		LConfig->CaveConfiguration = CaveConfig;
		LConfig->bEnableCaves = true;
		LConfig->bEnableWaterLevel = true;
		LConfig->WaterRadius = static_cast<float>(RL - 83333.0);

		const TSharedRef<IVoxelWorldMode> LMode = FVoxelWorldModeFactory::Create(*LConfig);
		const FSphericalPlanetWorldMode& LPlanet = static_cast<const FSphericalPlanetWorldMode&>(*LMode);
		const FVector LOrigin = LConfig->WorldOrigin;
		const double LChunkWorldSize = LConfig->ChunkSize * LConfig->VoxelSize;
		const double LWaterRadius = LConfig->WaterRadius;
		auto MakeLRequest = [&](const FIntVector& ChunkCoord)
		{
			FVoxelNoiseGenerationRequest Request;
			Request.ChunkCoord = ChunkCoord;
			Request.ChunkSize = LConfig->ChunkSize;
			Request.VoxelSize = LConfig->VoxelSize;
			Request.NoiseParams = LConfig->NoiseParams;
			FVoxelWorldModeFactory::FillGenerationRequest(*LConfig, Request);
			Request.bEnableBiomes = true;
			Request.BiomeConfiguration = BiomeConfig;
			Request.bEnableCaves = true;
			Request.CaveConfiguration = CaveConfig;
			Request.bEnableWaterLevel = true;
			Request.WaterLevel = LConfig->WaterLevel;
			Request.WaterRadius = LConfig->WaterRadius;
			return Request;
		};
		auto LChunkAt = [&](const FVector& WorldPos)
		{
			const FVector Local = (WorldPos - LOrigin) / LChunkWorldSize;
			return FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
		};
		auto LSurfaceRadius = [&](const FVector& Direction)
		{
			return RL + LPlanet.GetTerrainAltitude(Direction, LConfig->NoiseParams);
		};
		FVoxelCPUNoiseGenerator LCPU;
		LCPU.Initialize();
		auto LCount = [&](const FIntVector& Chunk, const FVoxelConditioning& Zones = FVoxelConditioning())
		{
			FVoxelNoiseGenerationRequest Request = MakeLRequest(Chunk);
			Request.Conditioning = Zones;
			TArray<FVoxelData> Data;
			LCPU.GenerateChunkCPU(Request, Data);
			return Count(Data);
		};

		TArray<FSite> LSites;
		const TPair<const TCHAR*, FVector> LSurfaceSites[] = {
			{ TEXT("L North pole"), FVector(0, 0, 1) },
			{ TEXT("L Latitude 45"), LatLonDirection(45.0, 3.0) },
			{ TEXT("L Equator"), FVector(1, 0, 0) },
			{ TEXT("L Cube corner"), FVector(1, 1, 1).GetSafeNormal() },
		};
		for (const TPair<const TCHAR*, FVector>& Site : LSurfaceSites)
		{
			const FVector Surface = LOrigin + Site.Value * LSurfaceRadius(Site.Value);
			LSites.Add({ Site.Key, LChunkAt(Surface) });
			const FCounts C = LCount(LSites.Last().Chunk);
			AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), surface altitude %.0f, solid %d, air %d, water %d"), Site.Key,
				LSites.Last().Chunk.X, LSites.Last().Chunk.Y, LSites.Last().Chunk.Z, LSurfaceRadius(Site.Value) - RL, C.Solid, C.Air, C.Water));
			TestTrue(FString::Printf(TEXT("%s: the chunk crosses the surface (non-vacuous)"), Site.Key), C.Solid > 0 && C.Air > 0);
		}

		// A conditioned pad at 45 degrees: the ground raised 300 uu over 1,500 uu with a 1,000 uu falloff (POI-sized), the
		// pad's chunk and one on its ring.
		{
			const FVector Dir = LatLonDirection(45.0, 3.0);
			const float Target = LPlanet.GetTerrainAltitude(Dir, LConfig->NoiseParams) + 300.0f;
			const FVoxelConditioning Zones = FVoxelConditioning::OfZones({ FVoxelConditioningZone::MakeRadial(Dir, 1500.0f, 1000.0f, Target) });
			LSites.Add({ TEXT("L Pad raised at latitude 45"), LChunkAt(LOrigin + Dir * (RL + Target)), Zones });
			const FVector Tangent = FVector::CrossProduct(FVector(0, 0, 1), Dir).GetSafeNormal();
			const FVector RingDir = (Dir * FMath::Cos(2000.0 / RL) + Tangent * FMath::Sin(2000.0 / RL)).GetSafeNormal();
			const float RingAltitude = FMath::Lerp(LPlanet.GetTerrainAltitude(RingDir, LConfig->NoiseParams), Target, 0.5f);
			LSites.Add({ TEXT("L Pad raised at latitude 45, ring"), LChunkAt(LOrigin + RingDir * (RL + RingAltitude)), Zones });
			AddInfo(FString::Printf(TEXT("L Pad raised at latitude 45: pad altitude %.0f, chunk (%d, %d, %d)"), Target,
				LSites[LSites.Num() - 2].Chunk.X, LSites[LSites.Num() - 2].Chunk.Y, LSites[LSites.Num() - 2].Chunk.Z));
		}

		// A coast: along a great circle from 45 degrees, bisect the first crossing of the sea for a seabed 300 uu under it,
		// the chunk 100 uu under the sea holding the surface, water and the seabed.
		{
			bool bFound = false;
			const FVector Start = LatLonDirection(45.0, 3.0);
			const FVector Axis = FVector::CrossProduct(Start, FVector(0, 0, 1)).GetSafeNormal();
			const double Step = 0.002; // 200 km of arc
			auto SeabedMinusTarget = [&](double Angle)
			{
				return LSurfaceRadius(Start.RotateAngleAxisRad(Angle, Axis)) - (LWaterRadius - 300.0);
			};
			for (int32 i = 0; i < 3000 && !bFound; ++i)
			{
				const double A0 = i * Step;
				const double A1 = A0 + Step;
				if ((SeabedMinusTarget(A0) > 0.0) != (SeabedMinusTarget(A1) > 0.0))
				{
					double Lo = A0, Hi = A1;
					for (int32 b = 0; b < 60; ++b)
					{
						const double Mid = 0.5 * (Lo + Hi);
						((SeabedMinusTarget(Mid) > 0.0) == (SeabedMinusTarget(Lo) > 0.0) ? Lo : Hi) = Mid;
					}
					const FVector Dir = Start.RotateAngleAxisRad(0.5 * (Lo + Hi), Axis);
					const FIntVector Chunk = LChunkAt(LOrigin + Dir * (LWaterRadius - 100.0));
					const FCounts C = LCount(Chunk);
					if (C.Water > 0 && C.UnderwaterMaterial > 0 && C.Solid > 0)
					{
						LSites.Add({ TEXT("L Coast"), Chunk });
						AddInfo(FString::Printf(TEXT("L Coast: chunk (%d, %d, %d) at latitude %.2f, longitude %.2f, water %d, underwater material %d"),
							Chunk.X, Chunk.Y, Chunk.Z, LatitudeDeg(Dir), LongitudeDeg(Dir), C.Water, C.UnderwaterMaterial));
						bFound = true;
					}
				}
			}
			TestTrue(TEXT("L: a coast chunk with water flags and underwater materials (non-vacuous)"), bFound);
		}
		LCPU.Shutdown();

		FVoxelGPUNoiseGenerator LGPU;
		LGPU.Initialize();
		for (const FSite& Site : LSites)
		{
			const FString Label = FString::Printf(TEXT("Planet %s"), *Site.Name);
			FVoxelNoiseGenerationRequest Request = MakeLRequest(Site.Chunk);
			Request.Conditioning = Site.Zones;
			if (!VoxelParityHarness::RunGpuCpuParity(*this, LGPU, Request, *Label, PlanetThresholds))
			{
				bAllPass = false;
			}
		}
		LGPU.Shutdown();
		LConfig->RemoveFromRoot();
	}

	Config->RemoveFromRoot();
	CaveConfig->RemoveFromRoot();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU planet parity (radial height, materials, caves, water, underground) at every site across LOD 0/1/2, R 2.5e5 and 1e8"), bAllPass);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelNoiseGeneratorPerformanceTest, "VoxelWorlds.Generation.Performance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::MediumPriority)

bool FVoxelNoiseGeneratorPerformanceTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	FVoxelGPUNoiseGenerator Generator;
	Generator.Initialize();

	// Create generation request for 32^3 chunk (standard size)
	FVoxelNoiseGenerationRequest Request;
	Request.ChunkCoord = FIntVector(0, 0, 0);
	Request.ChunkSize = 32;
	Request.VoxelSize = 100.0f;
	Request.LODLevel = 0;
	Request.NoiseParams.NoiseType = EVoxelNoiseType::Perlin;
	Request.NoiseParams.Seed = 12345;
	Request.NoiseParams.Frequency = 0.013f; // Avoids integer grid positions
	Request.NoiseParams.Octaves = 4;
	Request.NoiseParams.Lacunarity = 2.0f;
	Request.NoiseParams.Persistence = 0.5f;

	const int32 NumIterations = 10;

	// Benchmark CPU generation
	double CPUTotalTime = 0.0;
	for (int32 i = 0; i < NumIterations; ++i)
	{
		Request.ChunkCoord = FIntVector(i, 0, 0);
		TArray<FVoxelData> VoxelData;

		double StartTime = FPlatformTime::Seconds();
		Generator.GenerateChunkCPU(Request, VoxelData);
		CPUTotalTime += FPlatformTime::Seconds() - StartTime;
	}
	double CPUAvgMs = (CPUTotalTime / NumIterations) * 1000.0;

	// Benchmark GPU generation (including readback for fair comparison)
	double GPUTotalTime = 0.0;
	for (int32 i = 0; i < NumIterations; ++i)
	{
		Request.ChunkCoord = FIntVector(i + 100, 0, 0);

		volatile bool bCompleted = false;
		FVoxelGenerationHandle Handle;

		double StartTime = FPlatformTime::Seconds();

		Handle = Generator.GenerateChunkAsync(Request,
			FOnVoxelGenerationComplete::CreateLambda([&bCompleted](FVoxelGenerationHandle, bool)
			{
				bCompleted = true;
			}));

		while (!bCompleted)
		{
			FPlatformProcess::Sleep(0.001f);
			FlushRenderingCommands();
		}

		TArray<FVoxelData> VoxelData;
		Generator.ReadbackToCPU(Handle, VoxelData);

		GPUTotalTime += FPlatformTime::Seconds() - StartTime;
		Generator.ReleaseHandle(Handle);
	}
	double GPUAvgMs = (GPUTotalTime / NumIterations) * 1000.0;

	AddInfo(FString::Printf(TEXT("32^3 chunk generation performance:")));
	AddInfo(FString::Printf(TEXT("  CPU average: %.2f ms"), CPUAvgMs));
	AddInfo(FString::Printf(TEXT("  GPU average (with readback): %.2f ms"), GPUAvgMs));

	// Performance targets from GPU_PIPELINE.md: 0.3-0.5ms for generation
	// With readback overhead, we expect more, but should still be reasonable
	TestTrue(TEXT("CPU generation should complete in reasonable time (< 50ms)"), CPUAvgMs < 50.0);
	TestTrue(TEXT("GPU generation should complete in reasonable time (< 20ms with readback)"), GPUAvgMs < 20.0);

	Generator.Shutdown();

	return true;
}

// The climate options and the ridged terrain fBm (ClimateShaping.ush, NoiseFBM3DRidged against FVoxelBiomeSnapshot's
// Shape* functions and FVoxelNoise's ridged loop), every one on at once: on the plane equalised temperature, moisture
// and continentalness, the lapse and the ridged terrain; on a planet also the latitude blend, at the poles, the equator
// and 45 degrees. Climate fields a few hundred uu across, so a chunk crosses several biome borders, and a CPU run with
// the options off shows they move biomes in these chunks (non-vacuous).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUClimateShapingParityTest, "VoxelWorlds.Generation.GPUvsCPUClimateShapingParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUClimateShapingParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }
	using namespace VoxelSphericalParity;

	UVoxelBiomeConfiguration* BiomeConfig = NewObject<UVoxelBiomeConfiguration>();
	BiomeConfig->AddToRoot();
	BiomeConfig->InitializeDefaults();
	BiomeConfig->bEnableContinentalness = true;
	BiomeConfig->TemperatureNoiseFrequency = 0.0012f;
	BiomeConfig->MoistureNoiseFrequency = 0.0015f;
	BiomeConfig->ContinentalnessNoiseFrequency = 0.0008f;
	BiomeConfig->RebuildCaches();
	BiomeConfig->BuildGpuData();

	auto SetOptions = [BiomeConfig](bool bOn, float LatitudeWeight)
	{
		BiomeConfig->bEqualizeClimate = bOn;
		BiomeConfig->bEqualizeContinentalness = bOn;
		BiomeConfig->TemperatureLatitudeWeight = bOn ? LatitudeWeight : 0.0f;
		BiomeConfig->TemperatureLapseRate = bOn ? 1.5f : 0.0f;
	};
	// How many voxels change biome when the options go off: the options must act in the chunks compared.
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	auto BiomesMoved = [&](const FVoxelNoiseGenerationRequest& Request, float LatitudeWeight)
	{
		TArray<FVoxelData> On, Off;
		SetOptions(true, LatitudeWeight);
		CPUGenerator.GenerateChunkCPU(Request, On);
		SetOptions(false, LatitudeWeight);
		FVoxelNoiseGenerationRequest Plain = Request;
		Plain.NoiseParams.bRidged = false;
		CPUGenerator.GenerateChunkCPU(Plain, Off);
		SetOptions(true, LatitudeWeight);
		int32 Moved = 0;
		for (int32 i = 0; i < FMath::Min(On.Num(), Off.Num()); ++i)
		{
			Moved += On[i].BiomeID != Off[i].BiomeID;
		}
		return Moved;
	};

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	bool bAllPass = true;

	// The plane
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
		Request.NoiseParams.bRidged = true;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.SeaLevel = 0.0f;
		Request.HeightScale = 4000.0f;
		Request.BaseHeight = 0.0f;
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = BiomeConfig;
		const int32 Moved = BiomesMoved(Request, 0.0f);
		AddInfo(FString::Printf(TEXT("Plane: %d voxels change biome with the options off"), Moved));
		TestTrue(TEXT("Plane: the options move biomes in the chunk (non-vacuous)"), Moved > 0);
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request, TEXT("Climate shaping, plane"));
	}

	// A planet: Review_Planet's size, the latitude blend on
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = EWorldMode::SphericalPlanet;
		Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
		Config->WorldRadius = Radius;
		Config->PlanetHeightScale = 6000.0f;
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
		Config->NoiseParams.bRidged = true;
		Config->BiomeConfiguration = BiomeConfig;
		Config->bEnableBiomes = true;
		SetOptions(true, 0.6f);

		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
		const FVector Origin = Config->WorldOrigin;
		const double ChunkWorldSize = Config->ChunkSize * Config->VoxelSize;
		VoxelParityHarness::FParityThresholds PlanetThresholds;
		PlanetThresholds.DensityClose = 99.5f;
		PlanetThresholds.Mat = 99.0f;
		PlanetThresholds.Biome = 99.9f;
		PlanetThresholds.Meta = 99.9f;
		PlanetThresholds.MatWhenDensEq = 99.5f;

		const TPair<const TCHAR*, FVector> SurfaceSites[] = {
			{ TEXT("north pole"), FVector(0, 0, 1) },
			{ TEXT("south pole"), FVector(0, 0, -1) },
			{ TEXT("equator"), LatLonDirection(0.0, 20.0) },
			{ TEXT("latitude 45"), LatLonDirection(45.0, 3.0) },
		};
		int32 MovedTotal = 0;
		for (const TPair<const TCHAR*, FVector>& Site : SurfaceSites)
		{
			const FVector Surface = Mode->GetSurfacePoint(Origin + Site.Value * Radius, Config->NoiseParams).Position;
			const FVector Local = (Surface - Origin) / ChunkWorldSize;
			FVoxelNoiseGenerationRequest Request;
			Request.ChunkCoord = FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
			Request.ChunkSize = Config->ChunkSize;
			Request.VoxelSize = Config->VoxelSize;
			Request.NoiseParams = Config->NoiseParams;
			FVoxelWorldModeFactory::FillGenerationRequest(*Config, Request);
			Request.bEnableBiomes = true;
			Request.BiomeConfiguration = BiomeConfig;
			MovedTotal += BiomesMoved(Request, 0.6f);
			bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Request,
				*FString::Printf(TEXT("Climate shaping, planet %s"), Site.Key), PlanetThresholds);
		}
		AddInfo(FString::Printf(TEXT("Planet: %d voxels change biome with the options off"), MovedTotal));
		TestTrue(TEXT("Planet: the options move biomes in the chunks (non-vacuous)"), MovedTotal > 0);
		Config->RemoveFromRoot();
	}

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU parity with the climate options and the ridged terrain on, plane and planet, LOD 0/1/2"), bAllPass);
	return true;
}

// G129: the heightmap water fill in a chunk wholly under the water level. Until G129 only the chunk holding the level
// was seeded, so a chunk under it had no water of its own and the chunk manager flooded it on the game thread when its
// mesh landed (PropagateWaterFromNeighbors, a flood over the whole chunk). Now its columns are scanned from its top layer:
// the open sea over the ground takes the flag, the ground and a cave in it stay dry, the cave flags clear; a chunk whose
// top meets the water level is under it too, and a chunk above the level takes none.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterFillSubmergedChunkTest, "VoxelWorlds.Generation.WaterFill.SubmergedChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterFillSubmergedChunkTest::RunTest(const FString& Parameters)
{
	constexpr int32 N = 16;
	auto Index = [](int32 X, int32 Y, int32 Z) { return X + Y * N + Z * N * N; };
	// Ground below Z 4 + (X + Y) % 5 in voxels, a cave (cave-flagged, as carving leaves it) in it
	auto Build = [&](TArray<FVoxelData>& Data)
	{
		Data.SetNum(N * N * N);
		for (int32 Z = 0; Z < N; ++Z)
		for (int32 Y = 0; Y < N; ++Y)
		for (int32 X = 0; X < N; ++X)
		{
			const bool bGround = Z < 4 + (X + Y) % 5;
			FVoxelData Voxel = bGround ? FVoxelData::Solid(1, 0) : FVoxelData::Air();
			if (bGround && FVector::Dist(FVector(X, Y, Z), FVector(8.0, 8.0, 1.5)) < 1.6)
			{
				Voxel = FVoxelData::Air();
				Voxel.SetCaveFlag(true);
			}
			Data[Index(X, Y, Z)] = Voxel;
		}
	};
	auto Count = [&](const TArray<FVoxelData>& Data, int32& OutSeaAir, int32& OutSeaWet, int32& OutCaveAir, int32& OutCaveWet,
		int32& OutSolidWet, int32& OutCaveFlags)
	{
		OutSeaAir = OutSeaWet = OutCaveAir = OutCaveWet = OutSolidWet = OutCaveFlags = 0;
		for (int32 Z = 0; Z < N; ++Z)
		for (int32 Y = 0; Y < N; ++Y)
		for (int32 X = 0; X < N; ++X)
		{
			const FVoxelData& Voxel = Data[Index(X, Y, Z)];
			OutCaveFlags += Voxel.HasCaveFlag() ? 1 : 0;
			if (Voxel.IsSolid())
			{
				OutSolidWet += Voxel.HasWaterFlag() ? 1 : 0;
			}
			else if (Z < 4 + (X + Y) % 5)
			{
				++OutCaveAir;
				OutCaveWet += Voxel.HasWaterFlag() ? 1 : 0;
			}
			else
			{
				++OutSeaAir;
				OutSeaWet += Voxel.HasWaterFlag() ? 1 : 0;
			}
		}
	};

	FVoxelNoiseGenerationRequest Request;
	Request.ChunkSize = N;
	Request.VoxelSize = 100.0f;
	Request.WorldMode = EWorldMode::InfinitePlane;
	Request.bEnableWaterLevel = true;
	Request.ChunkCoord = FIntVector(2, -1, -2); // the chunk spans Z -3,200 to -1,600, its voxels -3,200 to -1,700

	// Wholly under the level (the level 2,000 above the chunk's top), and with the level at the chunk's top
	for (const float WaterLevel : { 400.0f, -1600.0f })
	{
		Request.WaterLevel = WaterLevel;
		TArray<FVoxelData> Data;
		Build(Data);
		FVoxelCPUNoiseGenerator::ApplyPostReadbackPasses(Request, Data);
		int32 SeaAir, SeaWet, CaveAir, CaveWet, SolidWet, CaveFlags;
		Count(Data, SeaAir, SeaWet, CaveAir, CaveWet, SolidWet, CaveFlags);
		AddInfo(FString::Printf(TEXT("Water level %.0f: sea %d of %d air voxels wet, cave %d of %d, solid %d wet"),
			WaterLevel, SeaWet, SeaAir, CaveWet, CaveAir, SolidWet));
		TestTrue(TEXT("The chunk has open sea and a cave"), SeaAir > 1000 && CaveAir > 5);
		TestEqual(TEXT("All open sea over the ground is wet"), SeaWet, SeaAir);
		TestEqual(TEXT("The cave stays dry"), CaveWet, 0);
		TestEqual(TEXT("No solid voxel is wet"), SolidWet, 0);
		TestEqual(TEXT("Cave flags are cleared after the fill"), CaveFlags, 0);
	}

	// Above the level: nothing to seed
	Request.WaterLevel = -3300.0f;
	TArray<FVoxelData> Dry;
	Build(Dry);
	FVoxelCPUNoiseGenerator::ApplyPostReadbackPasses(Request, Dry);
	int32 SeaAir, SeaWet, CaveAir, CaveWet, SolidWet, CaveFlags;
	Count(Dry, SeaAir, SeaWet, CaveAir, CaveWet, SolidWet, CaveFlags);
	TestEqual(TEXT("A chunk above the water level takes no water"), SeaWet + CaveWet + SolidWet, 0);
	return true;
}

// Conditioning lines on the GPU (Documentation/TERRAIN_LINES_PLAN.md, L2): the chunk's segment list
// (FVoxelChunkLineSegments) is uploaded as ConditioningLineData and walked by GpuApplyConditioningLines
// (ConditioningLines.ush) before the zones, in the heightmap branch and in the planet branch, and gives what the CPU
// generator gives from the same list, at LOD 0/1/2. On a plane far from the world's origin: a diagonal line on a grade,
// a line through a chunk corner (the four chunks around it), and a lower-only and a raise-only line that cross under a
// zone. On a planet: a diagonal line at latitude 45, a line across a cube-face edge, and a line through a chunk corner
// (those of the eight chunks around it that the surface passes through). A CPU run without the lines shows they move
// the voxels of each chunk (non-vacuous).
// The surface under a line (the plan's L3), on the same lists: a line that only paints its band, a levelled road with a
// narrower band crossing a painted line (the later line's band where both lie), and a road over a cave layer that opens
// at the surface, with the cave-wall override on (the band is written before it, and no cave opens above the line's
// minimum depth); on the planet a painted band and a road over the caves.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPULineParityTest, "VoxelWorlds.Generation.GPUvsCPULineParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPULineParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }
	using namespace VoxelSphericalParity;
	using EBlend = EVoxelConditioningLineBlend;

	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeDefaultParityBiomes();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();

	struct FSite
	{
		FString Name;
		FVoxelNoiseGenerationRequest Request;
	};
	TArray<FSite> Sites;
	// The plane's sizes and widths: VoxelGenerationTestRequests.h (LineParity), shared with the digest
	const float VoxelSize = VoxelGenerationTestRequests::LineParity::VoxelSize;
	const int32 ChunkSize = VoxelGenerationTestRequests::LineParity::ChunkSize;
	const double ChunkWorldSize = ChunkSize * VoxelSize;
	const float HalfWidth = VoxelGenerationTestRequests::LineParity::HalfWidth;
	const float Falloff = VoxelGenerationTestRequests::LineParity::Falloff;
	const double Spacing = VoxelGenerationTestRequests::LineParity::Spacing;

	// ---- The plane, its grid origin 1,000 km from the world's: a float world position is 0.06 uu coarse there, and
	// the segment list is in the chunk's frame. Its request at a chunk: VoxelGenerationTestRequests.h.
	const FVector PlaneOrigin = VoxelGenerationTestRequests::LineParity::PlaneOrigin();
	auto MakePlaneRequest = [&](const FIntVector& ChunkCoord)
	{
		return VoxelGenerationTestRequests::MakeLineParityPlaneRequest(ChunkCoord, BiomeConfig);
	};
	// A cave layer that opens at the surface and carves about half the ground, with the cave-wall override: what a
	// line's minimum cave depth holds back.
	UVoxelCaveConfiguration* LineCaves = NewObject<UVoxelCaveConfiguration>();
	LineCaves->AddToRoot();
	LineCaves->bEnableCaves = true;
	LineCaves->UnderwaterMinDepth = 0.0f;
	LineCaves->bOverrideCaveWallMaterial = true;
	LineCaves->CaveWallMaterialID = 2;
	LineCaves->CaveWallMaterialMinDepth = 2.0f;
	LineCaves->BiomeOverrides.Empty();
	LineCaves->CaveLayers.Empty();
	{
		FCaveLayerConfig Cheese;
		Cheese.bEnabled = true;
		Cheese.CaveType = ECaveType::Cheese;
		Cheese.SeedOffset = 977;
		Cheese.Frequency = 0.0022f; Cheese.Octaves = 2; Cheese.Persistence = 0.5f; Cheese.Lacunarity = 2.0f;
		Cheese.Threshold = -0.05f; Cheese.CarveStrength = 1.0f; Cheese.CarveFalloff = 0.2f;
		Cheese.MinDepth = 2.0f; Cheese.MaxDepth = 0.0f; Cheese.DepthFadeWidth = 2.0f; Cheese.VerticalScale = 1.0f;
		LineCaves->CaveLayers.Add(Cheese);
	}
	// A band of a material no biome gives, as wide as the core (or HalfWidth wide), four voxels deep; caves under a depth.
	auto SurfaceOf = [](int32 Material, float BandHalfWidth, float CaveDepth)
	{
		FVoxelConditioningLineSurface Surface;
		Surface.BandMaterialID = Material;
		Surface.BandHalfWidth = BandHalfWidth;
		Surface.BandDepth = 4.0f;
		Surface.MinCaveDepth = CaveDepth;
		return Surface;
	};

	// A straight line between two points given relative to the grid origin: VoxelGenerationTestRequests.h.
	auto PlaneLine = [](const FVector2D& A, const FVector2D& B, float TargetA, float TargetB, EBlend Blend, int64 Id,
		const FVoxelConditioningLineSurface& Surface = FVoxelConditioningLineSurface(), float Strength = 1.0f)
	{
		return VoxelGenerationTestRequests::MakeLineParityPlaneLine(A, B, TargetA, TargetB, Blend, Id, Surface, Strength);
	};
	{
		// Chunk (3, 1, 0): X 7,200 to 9,600, Y 2,400 to 4,800, Z 0 to 2,400 from the grid origin, a diagonal levelled
		// line: VoxelGenerationTestRequests.h, shared with the digest.
		FSite& Diagonal = Sites.AddDefaulted_GetRef();
		Diagonal.Name = TEXT("Line plane diagonal on a grade");
		Diagonal.Request = VoxelGenerationTestRequests::MakeLineParityDiagonalRequest(BiomeConfig);

		// A line through the corner (7,200, 2,400) the four chunks (2..3, 0..1, 0) share.
		const FVoxelConditioningLineRef Corner = PlaneLine(FVector2D(5700.0, 3650.0), FVector2D(8700.0, 1150.0), 1250.0f, 1250.0f, EBlend::Level, 1);
		for (const FIntVector& Chunk : { FIntVector(3, 1, 0), FIntVector(2, 0, 0), FIntVector(2, 1, 0), FIntVector(3, 0, 0) })
		{
			FSite& Site = Sites.AddDefaulted_GetRef();
			Site.Name = FString::Printf(TEXT("Line plane through a chunk corner, chunk (%d, %d)"), Chunk.X, Chunk.Y);
			Site.Request = MakePlaneRequest(Chunk);
			Site.Request.Conditioning.Lines.Add(Corner);
		}

		// A lower-only and a raise-only line that cross, and a zone on top: lines in id order, then the zone.
		FSite& Blends = Sites.AddDefaulted_GetRef();
		Blends.Name = TEXT("Line plane lower-only and raise-only under a zone");
		Blends.Request = MakePlaneRequest(FIntVector(3, 1, 0));
		Blends.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(6900.0, 3000.0), FVector2D(9900.0, 4300.0), 900.0f, 900.0f, EBlend::LowerOnly, 1));
		Blends.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(7500.0, 5100.0), FVector2D(9300.0, 2100.0), 1500.0f, 1500.0f, EBlend::RaiseOnly, 2));
		Blends.Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(PlaneOrigin.X + 8400.0, PlaneOrigin.Y + 3600.0), 300.0f, 500.0f, 1200.0f, 1.0f));

		// The surface under a line. A line that only paints: the band alone, no height.
		FSite& Painted = Sites.AddDefaulted_GetRef();
		Painted.Name = TEXT("Line plane painted band");
		Painted.Request = MakePlaneRequest(FIntVector(3, 1, 0));
		Painted.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(6600.0, 1900.0), FVector2D(10200.0, 5300.0), 0.0f, 0.0f, EBlend::Level, 1, SurfaceOf(30, 0.0f, 0.0f), 0.0f));

		// A levelled road with a band narrower than its core, over a painted line it crosses: the later line's band wins.
		FSite& Road = Sites.AddDefaulted_GetRef();
		Road.Name = TEXT("Line plane road with a narrower band over a painted line");
		Road.Request = MakePlaneRequest(FIntVector(3, 1, 0));
		Road.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(7500.0, 5100.0), FVector2D(9300.0, 2100.0), 0.0f, 0.0f, EBlend::Level, 1, SurfaceOf(30, 0.0f, 0.0f), 0.0f));
		Road.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(6600.0, 1900.0), FVector2D(10200.0, 5300.0), 700.0f, 1700.0f, EBlend::Level, 2, SurfaceOf(31, 2.0f * VoxelSize, 0.0f)));

		// A road over a cave layer that opens at the surface: no cave above the line's minimum depth, the band under the
		// cave walls.
		FSite& Cave = Sites.AddDefaulted_GetRef();
		Cave.Name = TEXT("Line plane road over caves");
		Cave.Request = MakePlaneRequest(FIntVector(3, 1, 0));
		Cave.Request.bEnableCaves = true;
		Cave.Request.CaveConfiguration = LineCaves;
		Cave.Request.Conditioning.Lines.Add(PlaneLine(FVector2D(6600.0, 1900.0), FVector2D(10200.0, 5300.0), 700.0f, 1700.0f, EBlend::Level, 1, SurfaceOf(30, 0.0f, 12.0f)));
	}

	// ---- The planet: Review_Planet's size and terrain, off the world origin, biomes and a sea.
	UVoxelBiomeConfiguration* PlanetBiomes = NewObject<UVoxelBiomeConfiguration>();
	PlanetBiomes->AddToRoot();
	PlanetBiomes->InitializeDefaults();
	PlanetBiomes->bEnableContinentalness = true;
	PlanetBiomes->RebuildCaches();
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->AddToRoot();
	Config->WorldMode = EWorldMode::SphericalPlanet;
	Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
	Config->WorldRadius = Radius;
	Config->PlanetHeightScale = 6000.0f;
	Config->BaseHeight = 0.0f;
	Config->PlanetMaxTerrainHeight = 6500.0f;
	Config->PlanetMaxTerrainDepth = 6500.0f;
	Config->VoxelSize = VoxelSize;
	Config->ChunkSize = ChunkSize;
	Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	Config->NoiseParams.Seed = 248675;
	Config->NoiseParams.Octaves = 3;
	Config->NoiseParams.Frequency = 0.000025f;
	Config->NoiseParams.Lacunarity = 1.681f;
	Config->NoiseParams.Persistence = 0.5f;
	Config->BiomeConfiguration = PlanetBiomes;
	Config->bEnableBiomes = true;
	Config->bEnableCaves = false;
	Config->bEnableWaterLevel = true;
	Config->WaterRadius = WaterRadius;
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*Mode);
	const FVector Origin = Config->WorldOrigin;
	auto MakePlanetRequest = [&](const FIntVector& ChunkCoord)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = Config->ChunkSize;
		Request.VoxelSize = Config->VoxelSize;
		Request.NoiseParams = Config->NoiseParams;
		FVoxelWorldModeFactory::FillGenerationRequest(*Config, Request);
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = Config->BiomeConfiguration;
		Request.bEnableWaterLevel = true;
		Request.WaterRadius = Config->WaterRadius;
		return Request;
	};
	auto ChunkAt = [&](const FVector& WorldPos)
	{
		const FVector Local = (WorldPos - Origin) / ChunkWorldSize;
		return FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
	};
	// An arc through a direction, 2,400 uu each way along a heading given as a second direction, its target an offset
	// from the natural altitude along it at each end.
	auto PlanetLine = [&](const FVector& Through, const FVector& Toward, float OffsetA, float OffsetB, EBlend Blend,
		const FVoxelConditioningLineSurface& Surface = FVoxelConditioningLineSurface(), float Strength = 1.0f)
	{
		const FVector Tangent = (Toward - Through * FVector::DotProduct(Toward, Through)).GetSafeNormal();
		const float Natural = Planet.GetTerrainAltitude(Through, Config->NoiseParams);
		FVoxelConditioningLineParams Params;
		Params.bRadial = true;
		Params.FalloffWidth = Falloff;
		Params.Blend = Blend;
		Params.Surface = Surface;
		Params.Strength = Strength;
		const int32 HalfSteps = 16;
		for (int32 Step = -HalfSteps; Step <= HalfSteps; ++Step)
		{
			const double Angle = Step * Spacing / Radius;
			const FVector Direction = (Through * FMath::Cos(Angle) + Tangent * FMath::Sin(Angle)).GetSafeNormal();
			Params.Vertices.Add(FVoxelConditioningLineVertex(Direction, Natural + FMath::Lerp(OffsetA, OffsetB, 0.5f + 0.5f * Step / HalfSteps), HalfWidth));
		}
		return FVoxelConditioningLine::Make(Params);
	};
	{
		// Latitude 45: a line diagonal to the chunk grid, climbing.
		const FVector Dir45 = LatLonDirection(45.0, 3.0);
		FSite& Diagonal = Sites.AddDefaulted_GetRef();
		Diagonal.Name = TEXT("Line planet diagonal at latitude 45");
		const FVoxelConditioningLineRef DiagonalLine = PlanetLine(Dir45, FVector(0.3, 1.0, 0.6).GetSafeNormal(), 0.0f, 500.0f, EBlend::Level);
		Diagonal.Request = MakePlanetRequest(ChunkAt(Origin + Dir45 * (Radius + Planet.GetTerrainAltitude(Dir45, Config->NoiseParams) + 250.0f)));
		Diagonal.Request.Conditioning.Lines.Add(DiagonalLine);

		// The surface under a line: a line that only paints, at the same place.
		FSite& Painted = Sites.AddDefaulted_GetRef();
		Painted.Name = TEXT("Line planet painted band at latitude 45");
		Painted.Request = MakePlanetRequest(ChunkAt(Origin + Dir45 * (Radius + Planet.GetTerrainAltitude(Dir45, Config->NoiseParams))));
		Painted.Request.Conditioning.Lines.Add(PlanetLine(Dir45, FVector(0.3, 1.0, 0.6).GetSafeNormal(), 0.0f, 0.0f, EBlend::Level, SurfaceOf(30, 0.0f, 0.0f), 0.0f));

		// A road over the cave layer that opens at the surface, climbing: the band and the minimum cave depth.
		FSite& Cave = Sites.AddDefaulted_GetRef();
		Cave.Name = TEXT("Line planet road over caves");
		Cave.Request = MakePlanetRequest(ChunkAt(Origin + Dir45 * (Radius + Planet.GetTerrainAltitude(Dir45, Config->NoiseParams) + 250.0f)));
		Cave.Request.bEnableCaves = true;
		Cave.Request.CaveConfiguration = LineCaves;
		Cave.Request.Conditioning.Lines.Add(PlanetLine(Dir45, FVector(0.3, 1.0, 0.6).GetSafeNormal(), 0.0f, 500.0f, EBlend::Level, SurfaceOf(30, 0.0f, 12.0f)));

		// Across a cube-face edge, lowered.
		const FVector DirEdge = LatLonDirection(0.0, 45.0);
		FSite& Edge = Sites.AddDefaulted_GetRef();
		Edge.Name = TEXT("Line planet lower-only across a cube-face edge");
		Edge.Request = MakePlanetRequest(ChunkAt(Origin + DirEdge * (Radius + Planet.GetTerrainAltitude(DirEdge, Config->NoiseParams) - 300.0f)));
		Edge.Request.Conditioning.Lines.Add(PlanetLine(DirEdge, FVector(1.0, -1.0, 0.7).GetSafeNormal(), -300.0f, -300.0f, EBlend::LowerOnly));

		// Through a chunk corner: the corner of the chunk under the surface at a site, its direction the line's middle.
		const FVector DirSite = LatLonDirection(20.0, 100.0);
		const FIntVector SiteChunk = ChunkAt(Origin + DirSite * (Radius + Planet.GetTerrainAltitude(DirSite, Config->NoiseParams)));
		const FVector Corner = Origin + FVector(SiteChunk) * ChunkWorldSize;
		const FVector DirCorner = (Corner - Origin).GetSafeNormal();
		const float CornerAltitude = static_cast<float>((Corner - Origin).Size() - Radius);
		// Level with the corner itself, so the surface passes through it in each chunk around it.
		const FVoxelConditioningLineRef CornerLine = PlanetLine(DirCorner, FVector(-1.0, 0.2, 1.0).GetSafeNormal(),
			CornerAltitude - Planet.GetTerrainAltitude(DirCorner, Config->NoiseParams), CornerAltitude - Planet.GetTerrainAltitude(DirCorner, Config->NoiseParams), EBlend::Level);
		// Of the eight chunks that share the corner, those the surface passes through: where the line moves 50 voxels
		// or more (the others hold the corner in the air or under the ground).
		int32 CornerChunks = 0;
		for (int32 Index = 0; Index < 8; ++Index)
		{
			const FIntVector Offset(-(Index & 1), -((Index >> 1) & 1), -((Index >> 2) & 1));
			FVoxelNoiseGenerationRequest Request = MakePlanetRequest(SiteChunk + Offset);
			TArray<FVoxelData> With, Without;
			CPUGenerator.GenerateChunkCPU(Request, Without);
			Request.Conditioning.Lines.Add(CornerLine);
			CPUGenerator.GenerateChunkCPU(Request, With);
			int32 Differ = 0;
			for (int32 Voxel = 0; Voxel < With.Num() && Voxel < Without.Num(); ++Voxel)
			{
				Differ += With[Voxel].Density != Without[Voxel].Density ? 1 : 0;
			}
			if (Differ < 50)
			{
				continue;
			}
			++CornerChunks;
			FSite& Site = Sites.AddDefaulted_GetRef();
			Site.Name = FString::Printf(TEXT("Line planet through a chunk corner, chunk offset (%d, %d, %d)"), Offset.X, Offset.Y, Offset.Z);
			Site.Request = Request;
		}
		TestTrue(TEXT("The surface passes through three or more of the chunks around the planet's corner"), CornerChunks >= 3);
	}

	// Non-vacuous: the lines change each chunk's voxels on the CPU (their density, or their material where a line only
	// paints), a line with a band paints some, a line over caves closes some, and each chunk's segment list is not empty.
	bool bAllMoved = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Natural = Site.Request;
		Natural.Conditioning.Reset();
		TArray<FVoxelData> With, Without;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Natural, Without);
		int32 Differ = 0;
		int32 Painted = 0;
		int32 CarvedWith = 0;
		int32 CarvedWithout = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Without.Num(); ++Index)
		{
			Differ += (With[Index].Density != Without[Index].Density || With[Index].MaterialID != Without[Index].MaterialID) ? 1 : 0;
			Painted += (With[Index].MaterialID == 30 || With[Index].MaterialID == 31) ? 1 : 0;
			CarvedWith += With[Index].HasUndergroundFlag() ? 1 : 0;
			CarvedWithout += Without[Index].HasUndergroundFlag() ? 1 : 0;
		}
		FVoxelChunkLineSegments Segments;
		FVoxelChunkLineSegments::Build(Site.Request, Segments);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d segments in its list, %d voxels changed by the conditioning, %d painted by a band, %d underground air against %d without the lines"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, Segments.Num(), Differ, Painted, CarvedWith, CarvedWithout));
		bool bHasBand = false;
		for (const FVoxelConditioningLineRef& Line : Site.Request.Conditioning.Lines)
		{
			bHasBand |= Line->GetSurface().HasBand();
		}
		if (Segments.Num() == 0 || Differ < 50 || (bHasBand && Painted < 200) || (Site.Request.bEnableCaves && CarvedWith >= CarvedWithout))
		{
			AddError(FString::Printf(TEXT("%s: the line does not change the chunk as meant (%d segments, %d voxels changed, %d painted, %d underground air against %d)"),
				*Site.Name, Segments.Num(), Differ, Painted, CarvedWith, CarvedWithout));
			bAllMoved = false;
		}
	}
	CPUGenerator.Shutdown();

	// The planet's thresholds are the spherical parity test's; the plane's 32^3 chunks take them too (a voxel is 0.003 %).
	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		if (!VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, Thresholds))
		{
			bAllPass = false;
		}
	}

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	PlanetBiomes->RemoveFromRoot();
	Config->RemoveFromRoot();
	LineCaves->RemoveFromRoot();
	TestTrue(TEXT("The lines move every test chunk"), bAllMoved);
	TestTrue(TEXT("GPU==CPU parity with conditioning lines, plane and planet, across LOD 0/1/2"), bAllPass);
	return true;
}

// Lakes and river reaches on the GPU (Documentation/HYDROLOGY_PLAN.md, H2): a chunk's water columns
// (FVoxelChunkWaterColumns), built from the bodies its request carries, are uploaded as WaterColumnData (the density
// pass: the underwater materials and the caves' minimum depth per column) and WaterColumns (the post-passes: the seed
// and the flood per column, or per down-line on a planet), and give what the CPU generator gives from the same list,
// at LOD 0/1/2. On a plane far from the world's origin: a lake whose footprint ends inside the chunk and whose shore
// lies inside its footprint, over a sea under the ground; the same lake in a world with the sea off; a lake with a
// minimum cave depth over a cave layer that opens at the surface; the chunk under a lake; and a river reach on its bed
// (a lower-only conditioning line from the same vertices), sloping across the chunk. On a planet: a lake and a river
// reach on its bed at latitude 45, where the down-lines shear, and a lake over the caves. A CPU run without the bodies
// shows they change the voxels of each chunk (non-vacuous).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUWaterBodiesParityTest, "VoxelWorlds.Generation.GPUvsCPUWaterBodiesParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUWaterBodiesParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }
	using namespace VoxelSphericalParity;
	using EBlend = EVoxelConditioningLineBlend;

	// Underwater materials no biome gives on dry land, so a lake's bed shows in the material channel:
	// VoxelGenerationTestRequests.h, shared with the digest.
	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeWaterBodiesParityBiomes(false);
	UVoxelBiomeConfiguration* PlanetBiomes = VoxelGenerationTestRequests::MakeWaterBodiesParityBiomes(true);

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();

	struct FSite
	{
		FString Name;
		FVoxelNoiseGenerationRequest Request;
		/** How many voxels the bodies must change on the CPU (0: a chunk under a body, which may hold none of its water) */
		int32 MinChanged = 50;
		/** How many voxels must hold the water flag with the bodies */
		int32 MinWater = 200;
	};
	TArray<FSite> Sites;
	// The sizes, the plane's origin, sea and lake: VoxelGenerationTestRequests.h (WaterBodiesParity), shared with the digest
	const float VoxelSize = VoxelGenerationTestRequests::WaterBodiesParity::VoxelSize;
	const int32 ChunkSize = VoxelGenerationTestRequests::WaterBodiesParity::ChunkSize;
	const double ChunkWorldSize = ChunkSize * VoxelSize;
	const float BedHalfWidth = 3.0f * VoxelSize;
	const float BedFalloff = 4.0f * VoxelSize;
	const double Spacing = 2.0 * VoxelSize;

	// A cave layer that opens at the surface and carves about half the ground: what a lake's minimum cave depth holds back.
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Caves->AddToRoot();
	Caves->bEnableCaves = true;
	Caves->UnderwaterMinDepth = 0.0f;
	Caves->BiomeOverrides.Empty();
	Caves->CaveLayers.Empty();
	{
		FCaveLayerConfig Cheese;
		Cheese.bEnabled = true;
		Cheese.CaveType = ECaveType::Cheese;
		Cheese.SeedOffset = 977;
		Cheese.Frequency = 0.0022f; Cheese.Octaves = 2; Cheese.Persistence = 0.5f; Cheese.Lacunarity = 2.0f;
		Cheese.Threshold = -0.05f; Cheese.CarveStrength = 1.0f; Cheese.CarveFalloff = 0.2f;
		Cheese.MinDepth = 2.0f; Cheese.MaxDepth = 0.0f; Cheese.DepthFadeWidth = 2.0f; Cheese.VerticalScale = 1.0f;
		Caves->CaveLayers.Add(Cheese);
	}

	// The water levels a chunk's request carries: the sea and the bodies, over the chunk's box.
	auto Carry = [](FVoxelNoiseGenerationRequest& Request, const FVoxelSeaSurface& Sea, const FVoxelWaterFrame& Frame, TArray<FVoxelWaterBody> Bodies)
	{
		VoxelGenerationTestRequests::CarryWaterLevels(Request, Sea, Frame, MoveTemp(Bodies));
	};

	// ---- The plane, its grid origin 1,000 km from the world's, a sea at 300 under its ground.
	const FVector PlaneOrigin = VoxelGenerationTestRequests::WaterBodiesParity::PlaneOrigin();
	const float PlaneSeaLevel = VoxelGenerationTestRequests::WaterBodiesParity::PlaneSeaLevel;
	auto MakePlaneRequest = [&](const FIntVector& ChunkCoord, bool bSea)
	{
		return VoxelGenerationTestRequests::MakeWaterBodiesParityPlaneRequest(ChunkCoord, bSea, BiomeConfig);
	};
	const FVoxelWaterFrame PlaneFrame;
	const FVoxelSeaSurface PlaneSea = FVoxelSeaSurface::MakePlane(PlaneSeaLevel);
	{
		// Chunk (3, 1, 0): X 7,200 to 9,600, Y 2,400 to 4,800, Z 0 to 2,400 from the grid origin. The lake's footprint:
		// 10 x 10 cells of 150 uu from (7,650, 2,850), so it ends inside the chunk on every side.
		const FIntVector Chunk = VoxelGenerationTestRequests::WaterBodiesParity::LakeChunk();
		const TSharedRef<const FVoxelWaterLake> Footprint = VoxelGenerationTestRequests::MakeWaterBodiesParityFootprint();

		// The lake's level: over the median ground of the footprint's columns by a fraction of a voxel, so about half of
		// them hold water and the shore lies inside the footprint. The ground is read from a CPU run without water.
		TArray<int32> Tops;
		const double LakeLevel = VoxelGenerationTestRequests::MakeWaterBodiesParityLakeLevel(CPUGenerator, BiomeConfig, Tops);
		AddInfo(FString::Printf(TEXT("Plane lake: %d columns in the footprint, ground tops %d to %d voxels (median %d), level %.1f"),
			Tops.Num(), Tops[0], Tops.Last(), Tops[Tops.Num() / 2], LakeLevel));
		auto Lake = [&](float MinCaveDepth) { return VoxelGenerationTestRequests::MakeWaterBodiesParityLake(LakeLevel, Footprint, MinCaveDepth); };

		FSite& Plain = Sites.AddDefaulted_GetRef();
		Plain.Name = TEXT("Water plane lake, its shore and its footprint's edge in the chunk");
		Plain.Request = VoxelGenerationTestRequests::MakeWaterBodiesParityLakeRequest(BiomeConfig, LakeLevel, Footprint);

		FSite& NoSea = Sites.AddDefaulted_GetRef();
		NoSea.Name = TEXT("Water plane lake in a world with the sea off");
		NoSea.Request = MakePlaneRequest(Chunk, false);
		Carry(NoSea.Request, FVoxelSeaSurface(), PlaneFrame, { Lake(0.0f) });

		FSite& Cave = Sites.AddDefaulted_GetRef();
		Cave.Name = TEXT("Water plane lake with a minimum cave depth over caves");
		Cave.Request = MakePlaneRequest(Chunk, true);
		Cave.Request.bEnableCaves = true;
		Cave.Request.CaveConfiguration = Caves;
		Carry(Cave.Request, PlaneSea, PlaneFrame, { Lake(12.0f) });

		FSite& Under = Sites.AddDefaulted_GetRef();
		Under.Name = TEXT("Water plane chunk under the lake, over caves");
		Under.Request = MakePlaneRequest(Chunk + FIntVector(0, 0, -1), true);
		Under.Request.bEnableCaves = true;
		Under.Request.CaveConfiguration = Caves;
		Carry(Under.Request, PlaneSea, PlaneFrame, { Lake(12.0f) });
		Under.MinChanged = 0;
		Under.MinWater = 0;

		// A river reach across the chunk on its bed: the bed a lower-only line 2.5 voxels under the surface, the reach's
		// footprint the bed's half width and its falloff, the surface falling 400 uu along it.
		FVoxelConditioningLineParams BedParams;
		BedParams.FalloffWidth = BedFalloff;
		BedParams.Blend = EBlend::LowerOnly;
		BedParams.Id = 1;
		TArray<FVoxelWaterReachVertex> ReachVertices;
		const FVector2D A(6600.0, 1900.0), B(10200.0, 5300.0);
		const int32 Steps = FMath::CeilToInt32((B - A).Size() / Spacing);
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const double T = static_cast<double>(Step) / Steps;
			const FVector2D P = FMath::Lerp(A, B, T);
			const double Surface = FMath::Lerp(1500.0, 1100.0, T);
			const FVector Position(PlaneOrigin.X + P.X, PlaneOrigin.Y + P.Y, 0.0);
			BedParams.Vertices.Add(FVoxelConditioningLineVertex(Position, static_cast<float>(Surface - 2.5 * VoxelSize), BedHalfWidth));
			ReachVertices.Add(FVoxelWaterReachVertex(Position, Surface - 2.5 * VoxelSize, Surface, BedHalfWidth + BedFalloff));
		}
		FSite& River = Sites.AddDefaulted_GetRef();
		River.Name = TEXT("Water plane river reach on its bed");
		River.Request = MakePlaneRequest(Chunk, true);
		River.Request.Conditioning.Lines.Add(FVoxelConditioningLine::Make(BedParams));
		Carry(River.Request, PlaneSea, PlaneFrame, { FVoxelWaterBody::MakeReach(22, FVoxelWaterReach::Make(ReachVertices, false, 150.0f), PlaneFrame) });
	}

	// ---- The planet: Review_Planet's size and terrain, off the world origin, biomes and a sea 500 under the datum.
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->AddToRoot();
	Config->WorldMode = EWorldMode::SphericalPlanet;
	Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
	Config->WorldRadius = Radius;
	Config->PlanetHeightScale = 6000.0f;
	Config->BaseHeight = 0.0f;
	Config->PlanetMaxTerrainHeight = 6500.0f;
	Config->PlanetMaxTerrainDepth = 6500.0f;
	Config->VoxelSize = VoxelSize;
	Config->ChunkSize = ChunkSize;
	Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	Config->NoiseParams.Seed = 248675;
	Config->NoiseParams.Octaves = 3;
	Config->NoiseParams.Frequency = 0.000025f;
	Config->NoiseParams.Lacunarity = 1.681f;
	Config->NoiseParams.Persistence = 0.5f;
	Config->BiomeConfiguration = PlanetBiomes;
	Config->bEnableBiomes = true;
	Config->bEnableCaves = false;
	Config->bEnableWaterLevel = true;
	Config->WaterRadius = WaterRadius;
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*Mode);
	const FVector Origin = Config->WorldOrigin;
	const FVoxelWaterLevels PlanetSeaLevels = FVoxelWaterLevels::FromConfig(*Config);
	const FVoxelWaterFrame PlanetFrame = PlanetSeaLevels.GetFrame();
	auto MakePlanetRequest = [&](const FIntVector& ChunkCoord)
	{
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.ChunkSize = Config->ChunkSize;
		Request.VoxelSize = Config->VoxelSize;
		Request.NoiseParams = Config->NoiseParams;
		FVoxelWorldModeFactory::FillGenerationRequest(*Config, Request);
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = Config->BiomeConfiguration;
		Request.bEnableWaterLevel = true;
		Request.WaterRadius = Config->WaterRadius;
		return Request;
	};
	auto ChunkAt = [&](const FVector& WorldPos)
	{
		const FVector Local = (WorldPos - Origin) / ChunkWorldSize;
		return FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
	};
	{
		// Latitude 45, where a chunk's down-lines shear: a lake 12 x 12 cells of 150 uu around the site, its level a
		// little over the site's ground, in the chunk that holds the level there.
		const FVector Dir45 = LatLonDirection(45.0, 3.0);
		const double Natural = Planet.GetTerrainAltitude(Dir45, Config->NoiseParams);
		const double LakeLevel = Radius + Natural + 130.4;
		const TSharedRef<const FVoxelWaterLake> Footprint = FVoxelWaterLake::MakeOnSphere(Dir45, Radius, 150.0, FIntPoint(12, 12), TBitArray<>(true, 144));
		const FIntVector LakeChunk = ChunkAt(Origin + Dir45 * LakeLevel);
		auto Lake = [&](float MinCaveDepth) { return FVoxelWaterBody::MakeLake(31, LakeLevel, Footprint, PlanetFrame, 3000.0, MinCaveDepth); };
		AddInfo(FString::Printf(TEXT("Planet lake: ground %.1f over the datum at the site, level %.1f over it, chunk (%d, %d, %d)"),
			Natural, LakeLevel - Radius, LakeChunk.X, LakeChunk.Y, LakeChunk.Z));

		FSite& Plain = Sites.AddDefaulted_GetRef();
		Plain.Name = TEXT("Water planet lake at latitude 45");
		Plain.Request = MakePlanetRequest(LakeChunk);
		Carry(Plain.Request, PlanetSeaLevels.GetSea(), PlanetFrame, { Lake(0.0f) });

		FSite& Cave = Sites.AddDefaulted_GetRef();
		Cave.Name = TEXT("Water planet lake with a minimum cave depth over caves");
		Cave.Request = MakePlanetRequest(LakeChunk);
		Cave.Request.bEnableCaves = true;
		Cave.Request.CaveConfiguration = Caves;
		Carry(Cave.Request, PlanetSeaLevels.GetSea(), PlanetFrame, { Lake(12.0f) });

		// A river reach through the site on its bed, falling 300 uu over 4,800 along an arc diagonal to the chunk grid.
		const FVector Toward = FVector(0.3, 1.0, 0.6).GetSafeNormal();
		const FVector Tangent = (Toward - Dir45 * FVector::DotProduct(Toward, Dir45)).GetSafeNormal();
		FVoxelConditioningLineParams BedParams;
		BedParams.bRadial = true;
		BedParams.FalloffWidth = BedFalloff;
		BedParams.Blend = EBlend::LowerOnly;
		TArray<FVoxelWaterReachVertex> ReachVertices;
		const int32 HalfSteps = 16;
		for (int32 Step = -HalfSteps; Step <= HalfSteps; ++Step)
		{
			const double Angle = Step * Spacing / Radius;
			const FVector Direction = (Dir45 * FMath::Cos(Angle) + Tangent * FMath::Sin(Angle)).GetSafeNormal();
			const double SurfaceAltitude = Natural + FMath::Lerp(150.0, -150.0, 0.5 + 0.5 * Step / HalfSteps);
			BedParams.Vertices.Add(FVoxelConditioningLineVertex(Direction, static_cast<float>(SurfaceAltitude - 2.5 * VoxelSize), BedHalfWidth));
			ReachVertices.Add(FVoxelWaterReachVertex(Direction, Radius + SurfaceAltitude - 2.5 * VoxelSize, Radius + SurfaceAltitude, BedHalfWidth + BedFalloff));
		}
		FSite& River = Sites.AddDefaulted_GetRef();
		River.Name = TEXT("Water planet river reach on its bed");
		River.Request = MakePlanetRequest(ChunkAt(Origin + Dir45 * (Radius + Natural)));
		River.Request.Conditioning.Lines.Add(FVoxelConditioningLine::Make(BedParams));
		Carry(River.Request, PlanetSeaLevels.GetSea(), PlanetFrame, { FVoxelWaterBody::MakeReach(32, FVoxelWaterReach::Make(ReachVertices, true, 150.0f), PlanetFrame) });
	}

	// Non-vacuous: the bodies change each chunk's voxels on the CPU (flags, or materials under the water), put water in
	// it, and each chunk builds a list of water columns.
	bool bAllChanged = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Without = Site.Request;
		Without.WaterBodies.Reset();
		TArray<FVoxelData> With, Bare;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Bare);
		int32 Differ = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Bare.Num(); ++Index)
		{
			Differ += (With[Index].Density != Bare[Index].Density || With[Index].MaterialID != Bare[Index].MaterialID
				|| With[Index].Metadata != Bare[Index].Metadata) ? 1 : 0;
		}
		const FCounts WithCounts = Count(With);
		const FCounts BareCounts = Count(Bare);
		FVoxelChunkWaterColumns Columns;
		FVoxelChunkWaterColumns::Build(Site.Request, Columns);
		int32 Covered = 0;
		for (int32 Column = 0; Column < Columns.NumColumns(); ++Column)
		{
			Covered += Columns.GetRow(Column).Y != FVoxelChunkWaterColumns::NoWater ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d water columns (%d with a level), %d voxels changed by the bodies, water %d against %d without, underwater materials %d against %d, underground air %d against %d"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, Columns.NumColumns(), Covered, Differ,
			WithCounts.Water, BareCounts.Water, WithCounts.UnderwaterMaterial, BareCounts.UnderwaterMaterial, WithCounts.UndergroundAir, BareCounts.UndergroundAir));
		if (Columns.IsEmpty() || Covered == 0 || Differ < Site.MinChanged || WithCounts.Water < Site.MinWater)
		{
			AddError(FString::Printf(TEXT("%s: the bodies do not change the chunk as meant (%d columns, %d with a level, %d voxels changed, %d water)"),
				*Site.Name, Columns.NumColumns(), Covered, Differ, WithCounts.Water));
			bAllChanged = false;
		}
	}
	CPUGenerator.Shutdown();

	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		if (!VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, Thresholds))
		{
			bAllPass = false;
		}
	}

	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	PlanetBiomes->RemoveFromRoot();
	Config->RemoveFromRoot();
	Caves->RemoveFromRoot();
	TestTrue(TEXT("The bodies change every test chunk"), bAllChanged);
	TestTrue(TEXT("GPU==CPU parity with a lake and a river reach, plane and planet, across LOD 0/1/2"), bAllPass);
	return true;
}


// The valleys on the GPU (Documentation/VALLEYS_PLAN.md, V2): a chunk's valley segments (FVoxelChunkValleySegments),
// built from the network its request carries, are uploaded as ValleyData and walked by GpuApplyValleys (Valleys.ush)
// after the island's falloff; the GPU gives what the CPU generator gives from the same list, at LOD 0/1/2. On a plane
// 1,000 km from the world's origin with kilometre-wide hills and valleys of the default settings: chunks at the floor's
// height on valley floors (the surface the valley makes runs through them), on a side, at a head, and one with a
// conditioning line over a valley (the valleys come before the lines). A CPU run without the network shows the valleys
// change the voxels of each chunk (non-vacuous).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUValleyParityTest, "VoxelWorlds.Generation.GPUvsCPUValleyParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUValleyParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	UVoxelBiomeConfiguration* BiomeConfig = VoxelGenerationTestRequests::MakeDefaultParityBiomes();
	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();

	// The plane, its natural height and the network, and the request at a point: VoxelGenerationTestRequests.h, shared
	// with the digest
	const VoxelGenerationTestRequests::FValleyParityWorld World(BiomeConfig);
	const float VoxelSize = World.VoxelSize;
	const double ChunkWorldSize = World.ChunkWorldSize;
	const FVector PlaneOrigin = World.PlaneOrigin;
	const FVoxelValleyGround& Ground = World.Ground;
	const TSharedRef<FVoxelValleyNetwork> Network = World.Network.ToSharedRef();

	auto MakeRequest = [&](const FVector& At)
	{
		return World.MakeRequest(At);
	};

	// The sites: segments near the plane's origin, the chunk at the floor's (or the carved side's) height
	struct FSite { FString Name; FVoxelNoiseGenerationRequest Request; };
	TArray<FSite> Sites;
	const FIntPoint OriginTile = Network->TileOf(Network->CellOf(FVector2D(PlaneOrigin)));
	bool bHead = false, bSide = false;
	int32 Floors = 0;
	for (int32 TY = 0; TY < 2; ++TY)
	{
		for (int32 TX = 0; TX < 2; ++TX)
		{
			const TSharedRef<const FVoxelValleyTile> Tile = Network->GetTile(OriginTile + FIntPoint(TX, TY));
			for (const FVoxelValleySegment& Segment : Tile->Segments)
			{
				const FVector2D Middle = FVector2D(0.5 * (Segment.A + Segment.B));
				const double Natural = Ground.Height(Middle.X, Middle.Y);
				const double Floor = 0.5 * (Segment.FloorA + Segment.FloorB);
				if (Natural - Floor < 600.0)
				{
					continue; // a cut of 6 m or more: the chunk at the floor holds the valley's surface, not the natural one
				}
				if (!bHead && Segment.TaperA < 0.5f)
				{
					bHead = true;
					const double Carved = Network->ApplyToHeight(Middle.X, Middle.Y, Natural);
					Sites.Add({ TEXT("Valley head"), MakeRequest(FVector(Middle, Carved)) });
				}
				else if (Floors < 3 && Segment.TaperA >= 1.0f)
				{
					++Floors;
					Sites.Add({ FString::Printf(TEXT("Valley floor %d"), Floors), MakeRequest(FVector(Middle, Floor)) });
				}
				else if (!bSide && Segment.TaperA >= 1.0f)
				{
					bSide = true;
					const FVector2D Across = FVector2D(Segment.B - Segment.A).GetSafeNormal().GetRotated(90.0);
					const FVector2D P = Middle + Across * (0.5 * (Segment.FloorHalfWidth + Segment.ValleyHalfWidth));
					const double Carved = Network->ApplyToHeight(P.X, P.Y, Ground.Height(P.X, P.Y));
					Sites.Add({ TEXT("Valley side"), MakeRequest(FVector(P, Carved)) });
				}
			}
		}
	}
	TestTrue(TEXT("Sites on floors, a side and a head were found"), Floors >= 2 && bSide && bHead);
	if (Floors > 0)
	{
		// A levelled line across a floor's chunk: the valleys come before the lines
		FSite Lined = Sites[bHead ? 1 : 0];
		Lined.Name = TEXT("Valley floor under a conditioning line");
		const FVector Corner = Lined.Request.GetChunkWorldPosition();
		FVoxelConditioningLineParams Params;
		Params.FalloffWidth = 4.0f * VoxelSize;
		Params.Blend = EVoxelConditioningLineBlend::Level;
		const float Target = static_cast<float>(Corner.Z + 0.5 * ChunkWorldSize);
		const FVector2D A(Corner.X - 600.0, Corner.Y + 300.0), B(Corner.X + ChunkWorldSize + 600.0, Corner.Y + ChunkWorldSize - 300.0);
		const int32 Steps = FMath::CeilToInt32(FVector2D::Distance(A, B) / (2.0 * VoxelSize));
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const FVector2D P = FMath::Lerp(A, B, static_cast<double>(Step) / Steps);
			Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(P.X, P.Y, 0.0), Target, 3.0f * VoxelSize));
		}
		Lined.Request.Conditioning.Lines.Add(FVoxelConditioningLine::Make(Params));
		Sites.Add(Lined);
	}

	bool bAllMoved = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Without = Site.Request;
		Without.Valleys.Reset();
		TArray<FVoxelData> With, Plain;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Plain);
		int32 Differ = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Plain.Num(); ++Index)
		{
			Differ += With[Index].Density != Plain[Index].Density ? 1 : 0;
		}
		FVoxelChunkValleySegments Segments;
		FVoxelChunkValleySegments::Build(Site.Request, Segments);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d valley segments, %d voxels changed by the valleys"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, Segments.Num(), Differ));
		if (Segments.Num() == 0 || Differ < 50)
		{
			AddError(FString::Printf(TEXT("%s: the valleys do not change the chunk (%d segments, %d voxels)"), *Site.Name, Segments.Num(), Differ));
			bAllMoved = false;
		}
	}
	CPUGenerator.Shutdown();

	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, Thresholds);
	}
	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestTrue(TEXT("The valleys move every test chunk"), bAllMoved);
	TestTrue(TEXT("GPU==CPU parity with valleys, across LOD 0/1/2"), bAllPass);
	return true;
}

namespace VoxelRavineParity
{
	/** A kept ravine and its pieces, upper to lower, as its ravine tile holds them */
	struct FFoundRavine
	{
		FVoxelRavine Ravine;
		TArray<FVoxelValleySegment> Pieces;
	};

	/**
	 * The kept ravines of the 3 x 3 ravine tiles about the tile that holds a point, tile after tile.
	 * @param Network A network with ravines
	 * @param Near The point (world X, Y)
	 * @return The ravines and their pieces
	 */
	static TArray<FFoundRavine> GatherRavines(const FVoxelValleyNetwork& Network, const FVector& Near)
	{
		TArray<FFoundRavine> Out;
		const FIntPoint Centre = Network.TileOf(Network.CellOf(FVector2D(Near)));
		for (int32 TY = -1; TY <= 1; ++TY)
		{
			for (int32 TX = -1; TX <= 1; ++TX)
			{
				const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(Centre + FIntPoint(TX, TY));
				for (const FVoxelRavine& Ravine : Tile->Ravines)
				{
					FFoundRavine& Found = Out.AddDefaulted_GetRef();
					Found.Ravine = Ravine;
					for (int32 Index = 0; Index < Ravine.NumSegments; ++Index)
					{
						Found.Pieces.Add(Tile->Segments[Ravine.FirstSegment + Index]);
					}
				}
			}
		}
		return Out;
	}

	/** @return A piece's middle in X and Y */
	static FVector2D Middle(const FVoxelValleySegment& Piece)
	{
		return FVector2D(0.5 * (Piece.A + Piece.B));
	}

	/** @return A piece's floor at its middle */
	static double MiddleFloor(const FVoxelValleySegment& Piece)
	{
		return 0.5 * (Piece.FloorA + Piece.FloorB);
	}

	/** @return The world's natural height at a point */
	static double NaturalAt(const VoxelGenerationTestRequests::FValleyParityWorld& World, const FVector2D& P)
	{
		return World.Ground.Height(P.X, P.Y);
	}

	/** @return The height with the valleys alone at a point of the world */
	static double ValleysAt(const VoxelGenerationTestRequests::FValleyParityWorld& World, const FVector2D& P)
	{
		return World.Network->ApplyValleysToHeight(P.X, P.Y, NaturalAt(World, P));
	}

	/** @return The height with the valleys and the ravines at a point of the world */
	static double HeightAt(const VoxelGenerationTestRequests::FValleyParityWorld& World, const FVector2D& P)
	{
		return World.Network->ApplyToHeight(P.X, P.Y, NaturalAt(World, P));
	}

	/**
	 * The floor site: the first piece at full taper whose middle's valley-carved ground stands 6 m or more over its
	 * floor.
	 * @param World The world, with ravines
	 * @param Ravines Its ravines (GatherRavines)
	 * @return The piece, or null
	 */
	static const FVoxelValleySegment* FindFloorPiece(const VoxelGenerationTestRequests::FValleyParityWorld& World, const TArray<FFoundRavine>& Ravines)
	{
		for (const FFoundRavine& Found : Ravines)
		{
			for (const FVoxelValleySegment& Piece : Found.Pieces)
			{
				if (Piece.TaperA >= 1.0f && Piece.TaperB >= 1.0f && ValleysAt(World, Middle(Piece)) - MiddleFloor(Piece) >= 600.0)
				{
					return &Piece;
				}
			}
		}
		return nullptr;
	}

	/** @return The point halfway across a piece's wall, at its middle */
	static FVector2D WallPoint(const FVoxelValleySegment& Piece)
	{
		const FVector2D Across = FVector2D(Piece.B - Piece.A).GetSafeNormal().GetRotated(90.0);
		return Middle(Piece) + Across * (0.5 * (Piece.FloorHalfWidth + Piece.ValleyHalfWidth));
	}

	/**
	 * The columns of a chunk whose ravine cut is decided by a row under a head's taper: the CPU's carve at each column
	 * (the world's natural height, the valleys' rows, then the ravine rows, as FVoxelChunkValleyColumns::Apply folds
	 * them), and the row whose fold is the deepest. A column counts when that cut is under 0, the row's weight is strictly
	 * between 0.05 and 0.95 and its taper there (the lerp of TaperA and TaperB) is under 0.99: a taper term wrong in the
	 * shader would move such a column by a share of its cut.
	 * @param World The world the request was made in (its natural height)
	 * @param Request The chunk's request
	 * @param OutDeepest The deepest such column's cut, uu (0 when none)
	 * @return How many columns count
	 */
	static int32 CountTaperedColumns(const VoxelGenerationTestRequests::FValleyParityWorld& World, const FVoxelNoiseGenerationRequest& Request,
		double& OutDeepest)
	{
		OutDeepest = 0.0;
		FVoxelChunkValleySegments Segments;
		FVoxelChunkValleySegments::Build(Request, Segments);
		const FVector Corner = Request.GetChunkWorldPosition();
		int32 Count = 0;
		for (int32 Y = 0; Y < Request.ChunkSize; ++Y)
		{
			for (int32 X = 0; X < Request.ChunkSize; ++X)
			{
				const FVector3f P(static_cast<float>(X) * Request.VoxelSize, static_cast<float>(Y) * Request.VoxelSize, 0.0f);
				const float Natural = static_cast<float>(World.Ground.Height(Corner.X + P.X, Corner.Y + P.Y));
				if (Natural < Segments.SeaLevel)
				{
					continue;
				}
				float Cut = 0.0f, Fill = 0.0f;
				for (int32 Segment = 0; Segment < Segments.Num(); ++Segment)
				{
					const FVector4f* Rows = &Segments.Data[Segment * VoxelValleyCarve::SegmentStride];
					float Weight = 0.0f, Floor = 0.0f;
					VoxelValleyCarve::SegmentAt(P, Rows[0], Rows[1], Rows[2], Weight, Floor);
					if (Weight > 0.0f)
					{
						VoxelValleyCarve::Fold(Weight, Floor, Natural, Cut, Fill);
					}
				}
				const float Carved = VoxelValleyCarve::Finish(Natural, Cut, Fill);
				float Deepest = 0.0f, DecidingWeight = 0.0f, DecidingTaper = 1.0f;
				const FVector2f P2(P.X, P.Y);
				for (int32 Segment = 0; Segment < Segments.NumRavines(); ++Segment)
				{
					const FVector4f* Rows = &Segments.RavineData[Segment * VoxelValleyCarve::SegmentStride];
					float Weight = 0.0f, Floor = 0.0f;
					VoxelValleyCarve::RavineSegmentAt(P2, Rows[0], Rows[1], Rows[2], Weight, Floor);
					const float Change = Weight * FMath::Min(Floor - Carved, 0.0f);
					if (Weight > 0.0f && Change < Deepest)
					{
						Deepest = Change;
						DecidingWeight = Weight;
						// The taper at the point's place along the piece: RavineSegmentAt's T, recomputed in XY (the rows'
						// z slots hold the predecessor's direction)
						const FVector2f A(Rows[0].X, Rows[0].Y), B(Rows[1].X, Rows[1].Y);
						const float Length2 = (B - A).SizeSquared();
						const float T = Length2 > 0.0f ? FMath::Clamp(FVector2f::DotProduct(P2 - A, B - A) / Length2, 0.0f, 1.0f) : 0.0f;
						DecidingTaper = Rows[2].Z + (Rows[2].W - Rows[2].Z) * T;
					}
				}
				if (Deepest < 0.0f && DecidingWeight > 0.05f && DecidingWeight < 0.95f && DecidingTaper < 0.99f)
				{
					++Count;
					OutDeepest = FMath::Max(OutDeepest, static_cast<double>(-Deepest));
				}
			}
		}
		return Count;
	}

	/**
	 * How far from a byte's step a voxel's density may lie before rounding for a one-step GPU/CPU difference to count as a
	 * tie, in density units. A floor column's height is the cancellation Carved + (Floor - Carved), which rounds by up to
	 * half a float step of the cut's magnitude: about 2.4e-4 uu at a cut of 7,000 uu, about 4e-4 of a byte at the
	 * density's 1.7 bytes per uu (V = 75). On the regions case's floor the differing voxels lay within 0.00044 of the step
	 * (D235, G378).
	 */
	static constexpr float TieDistance = 0.001f;

	/**
	 * The CPU generator's density before rounding at every voxel of a heightmap chunk, rebuilt from the column heights
	 * the generator reads (FVoxelColumnHeights::Build) with the operations of its voxel loop and of
	 * FInfinitePlaneWorldMode::SignedDistanceToDensity, without the truncation. Trusted only where it reproduces the
	 * generator: the rebuilt bytes must equal the CPU's bytes at every voxel, so a chunk the rebuild cannot follow (the
	 * 3D relief's band, a cave, a tube, a post-pass) is not rebuilt. The value is kept before the clamp to the density's
	 * range, so a voxel deep in the ground or high in the air lies far from a byte's step and is never a tie; the bytes
	 * are clamped as the generator clamps them.
	 * @param Request The chunk's request (a heightmap world mode)
	 * @param CPU The CPU generator's voxels for the request, at the LOD compared
	 * @param OutValues The value before the clamp and the rounding per voxel (valid when true is returned)
	 * @param OutReproduced How many voxels' rebuilt byte equals the CPU's
	 * @return Whether the rebuild reproduces the CPU's bytes at every voxel
	 */
	static bool RebuildDensityBeforeRounding(const FVoxelNoiseGenerationRequest& Request, const TArray<FVoxelData>& CPU,
		TArray<float>& OutValues, int32& OutReproduced)
	{
		OutReproduced = 0;
		const int32 N = Request.ChunkSize;
		if (CPU.Num() != N * N * N || (Request.WorldMode != EWorldMode::InfinitePlane && Request.WorldMode != EWorldMode::IslandBowl))
		{
			return false;
		}
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		const FVoxelBiomeSnapshot BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
		FVoxelColumnHeights Columns;
		if (Request.WorldMode == EWorldMode::InfinitePlane)
		{
			FVoxelColumnHeights::Build(Request, FInfinitePlaneWorldMode(TerrainParams), BiomeSnapshot, Columns);
		}
		else
		{
			FVoxelColumnHeights::Build(Request, FIslandBowlWorldMode(TerrainParams, Request.IslandParams), BiomeSnapshot, Columns);
		}
		if (Columns.Heights.Num() != N * N)
		{
			return false;
		}
		const bool bSlopeDivisors = Columns.SlopeDivisors.Num() == N * N;
		const float VoxelSize = Request.VoxelSize;
		const FVector Corner = Request.GetChunkWorldPosition();
		OutValues.SetNumUninitialized(N * N * N);
		for (int32 Z = 0; Z < N; ++Z)
		{
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					const int32 Column = X + Y * N;
					const int32 Index = Column + Z * N * N;
					// As the voxel loop forms the position and the signed distance
					const FVector WorldPos = Corner + FVector(X * VoxelSize, Y * VoxelSize, Z * VoxelSize);
					float SignedDistance = FInfinitePlaneWorldMode::CalculateSignedDistance(WorldPos.Z, Columns.Heights[Column]);
					if (bSlopeDivisors)
					{
						SignedDistance = SignedDistance / Columns.SlopeDivisors[Column];
					}
					// SignedDistanceToDensity before its clamp and its truncation: the clamp is applied to the byte below
					const float Value = (SignedDistance / VoxelSize + 1.0f) * 127.5f;
					OutValues[Index] = Value;
					OutReproduced += static_cast<uint8>(FMath::Clamp(Value, 0.0f, 255.0f)) == CPU[Index].Density ? 1 : 0;
				}
			}
		}
		return OutReproduced == N * N * N;
	}

	/**
	 * The voxels of a chunk whose GPU and CPU densities are a tie on a byte's step: they differ by exactly one step, the
	 * CPU's density before rounding (RebuildDensityBeforeRounding) lies within TieDistance of the value at which the
	 * truncation changes between the two bytes, and the two sides agree on the material, the biome and the metadata.
	 * The tie is judged on the CPU's value alone: where a site's floor lies on a byte's step, a GPU offset of that floor
	 * under half a byte shows only as ties; the other ravine cases, whose floors lie off the steps, still count it.
	 * @param Values The CPU's values before the clamp and the rounding
	 * @param CPU The CPU generator's voxels
	 * @param GPU The GPU generator's voxels
	 * @return How many voxels are ties
	 */
	static int32 CountTies(const TArray<float>& Values, const TArray<FVoxelData>& CPU, const TArray<FVoxelData>& GPU)
	{
		int32 Ties = 0;
		for (int32 Index = 0; Index < CPU.Num() && Index < GPU.Num() && Index < Values.Num(); ++Index)
		{
			const FVoxelData& C = CPU[Index];
			const FVoxelData& G = GPU[Index];
			if (FMath::Abs(static_cast<int32>(C.Density) - static_cast<int32>(G.Density)) != 1
				|| C.MaterialID != G.MaterialID || C.BiomeID != G.BiomeID || C.Metadata != G.Metadata)
			{
				continue;
			}
			const float Step = static_cast<float>(FMath::Max(C.Density, G.Density));
			Ties += FMath::Abs(Values[Index] - Step) <= TieDistance ? 1 : 0;
		}
		return Ties;
	}
}

// The ravines on the GPU (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5; D237): a chunk's ravine pieces
// (FVoxelChunkValleySegments::RavineData), built from the network its request carries, are uploaded as RavineData and
// folded by GpuApplyRavines (Ravines.ush) into the valleys' height, in the density shader's variant with ravines
// (VOXELGEN_RAVINES, chosen per world: the network's HasRavines); the GPU gives what the CPU generator gives from the same
// lists, at LOD 0/1/2. GPUvsCPUValleyParity's plane and network on a grid origin near the world's origin, with ravines
// (VoxelGenerationTestRequests::AddRavines): floor (a piece's middle at full taper, the chunk at its floor), wall (halfway
// across its wall), head (a ravine's first or second piece under the head's taper, alone in its chunk, at least 50
// of whose columns a tapered row of weight between 0.05 and 0.95 decides), end (a ravine's last piece, where the ground
// comes to its floor), border (a piece whose ends lie in two of the network's tiles), valley_side (a piece over a valley's
// side, both carves in one column), island (the floor chunk made an island whose falloff crosses it), relief (the wall
// chunk with MakeReliefPlane()'s 3D relief and the steep-face density: the neighbours' heights), wall_layers (a chunk
// across a wall with three layers of three materials: the wall's material reads the depth under the ground it was cut
// from, D240, its grass watched), regions (the floor site
// of the same plane with the erosion field and the noise shape on, its network over that height: both variants' bits)
// and far (the floor site with the plane's grid origin at (1,000,037.5, -1,999,887.5)). A CPU run with the same valleys
// and no ravines shows the ravines change at least 50 voxels of each chunk (non-vacuous). off_demo_a to _f:
// GPUvsCPUTerrainRegionsParity's six chunks of VoxelDemo's terrain (VoxelGenerationTestRequests::MakeDemoTerrainWorld,
// no ravines): the variant without ravines, whose lines are that test's recorded lines for the same chunks. The eleven
// ravine chunks are held tighter than the thresholds: at each LOD no voxel's density differs by more than 2 steps and at
// most 32 voxels' density differs at all, ties left out. A tie is a voxel whose two densities differ by one step, whose
// CPU density before rounding (rebuilt from the generator's column heights, and only where the rebuild reproduces the
// CPU's bytes at every voxel of the chunk) lies within VoxelRavineParity::TieDistance of that step, and whose material,
// biome and metadata agree. A ravine floor is flat to the bit; where it lies a float step from a byte's step, the two
// generators' natural heights, which differ in the last bits, round its height to either side and the truncation gives
// either byte across the whole floor (the regions case: D235, G378). What the hold cannot see: a tie is judged on the
// CPU's value alone, so at a site whose floor lies on a byte's step (regions) a GPU offset of that floor under half a byte
// shows only as ties; the other ravine cases, whose floors lie off the steps, still count it. The line per LOD gives
// every differing voxel and, where there are ties, how many.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPURavineParityTest, "VoxelWorlds.Generation.GPUvsCPURavineParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPURavineParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	using namespace VoxelRavineParity;
	TArray<UObject*> Rooted;

	/**
	 * A case: its label, its request, the same valleys without ravines (the non-vacuous check's), and whether its grass
	 * is watched (wall_layers: the voxels either side gives the surface material agree)
	 */
	struct FSite
	{
		FString Name;
		FVoxelNoiseGenerationRequest Request;
		TSharedPtr<FVoxelValleyNetwork> ValleysOnly;
		bool bWatchSurfaceMaterial = false;
	};
	TArray<FSite> Sites;

	UVoxelBiomeConfiguration* BiomeConfig = Requests::MakeDefaultParityBiomes();
	Rooted.Add(BiomeConfig);

	// The near world: GPUvsCPUValleyParity's plane and valleys with ravines, its grid origin near the world's origin
	const FVector NearOrigin(37.5, 112.5, 0.0);
	Requests::FValleyParityWorld World(BiomeConfig, NearOrigin);
	Requests::AddRavines(World);
	const TSharedPtr<FVoxelValleyNetwork> ValleysOnly = MakeShared<FVoxelValleyNetwork>(FVoxelValleySettings(), World.Ground);
	TestTrue(TEXT("The ravine world has ravines"), World.Network->HasRavines());
	const TArray<FFoundRavine> Ravines = GatherRavines(*World.Network, NearOrigin);
	AddInfo(FString::Printf(TEXT("Near world: %d kept ravines over the 3 x 3 tiles about the origin's"), Ravines.Num()));

	// floor; wall: halfway across the wall of the first piece cut as deep whose wall chunk is not the floor's
	const FVoxelValleySegment* FloorPiece = FindFloorPiece(World, Ravines);
	TestNotNull(TEXT("floor: a piece at full taper cut 6 m or more under the valleys' ground"), FloorPiece);
	FVoxelNoiseGenerationRequest WallRequest;
	bool bWall = false;
	if (FloorPiece)
	{
		const FVoxelNoiseGenerationRequest FloorRequest = World.MakeRequest(FVector(Middle(*FloorPiece), MiddleFloor(*FloorPiece)));
		Sites.Add({ TEXT("Ravines floor"), FloorRequest, ValleysOnly });
		for (const FFoundRavine& Found : Ravines)
		{
			for (const FVoxelValleySegment& Piece : Found.Pieces)
			{
				if (bWall || Piece.TaperA < 1.0f || Piece.TaperB < 1.0f || ValleysAt(World, Middle(Piece)) - MiddleFloor(Piece) < 600.0)
				{
					continue;
				}
				const FVector2D Wall = WallPoint(Piece);
				WallRequest = World.MakeRequest(FVector(Wall, HeightAt(World, Wall)));
				bWall = WallRequest.ChunkCoord != FloorRequest.ChunkCoord;
			}
		}
		TestTrue(TEXT("wall: a wall chunk that is not the floor's"), bWall);
		if (bWall)
		{
			Sites.Add({ TEXT("Ravines wall"), WallRequest, ValleysOnly });
		}
	}

	// head: a ravine's first or second piece whose taper lies strictly inside (0, 1) and whose floor lies 200 uu or more
	// under the valleys' ground somewhere on it (nine points along it), the chunk at the deepest of those points, in a
	// chunk no other ravine's bounds meet; of those, the chunk with the most columns whose cut a row under a head's taper
	// decides with a weight strictly between 0.05 and 0.95 (CountTaperedColumns), which must be 50 or more
	{
		FVoxelNoiseGenerationRequest Best;
		int32 BestColumns = -1;
		double BestColumnCut = 0.0, BestCut = 0.0;
		int32 Candidates = 0;
		for (int32 RavineIndex = 0; RavineIndex < Ravines.Num(); ++RavineIndex)
		{
			const FFoundRavine& Found = Ravines[RavineIndex];
			for (int32 PieceIndex = 0; PieceIndex < FMath::Min(2, Found.Pieces.Num()); ++PieceIndex)
			{
				const FVoxelValleySegment& Piece = Found.Pieces[PieceIndex];
				if (FMath::Min(Piece.TaperA, Piece.TaperB) >= 1.0f || FMath::Max(Piece.TaperA, Piece.TaperB) <= 0.0f)
				{
					continue;
				}
				FVector2D Deepest = Middle(Piece);
				double DeepestCut = -MAX_dbl;
				for (int32 Step = 0; Step <= 8; ++Step)
				{
					const double T = Step / 8.0;
					const FVector2D P = FMath::Lerp(FVector2D(Piece.A), FVector2D(Piece.B), T);
					const double Cut = ValleysAt(World, P) - FMath::Lerp(Piece.FloorA, Piece.FloorB, T);
					if (Cut > DeepestCut)
					{
						DeepestCut = Cut;
						Deepest = P;
					}
				}
				if (DeepestCut < 200.0)
				{
					continue;
				}
				const FVoxelNoiseGenerationRequest Request = World.MakeRequest(FVector(Deepest, HeightAt(World, Deepest)));
				const FVector Corner = Request.GetChunkWorldPosition();
				const FBox ChunkBox(FVector(Corner.X, Corner.Y, -UE_BIG_NUMBER), FVector(Corner.X + World.ChunkWorldSize, Corner.Y + World.ChunkWorldSize, UE_BIG_NUMBER));
				bool bAlone = true;
				for (int32 Other = 0; Other < Ravines.Num() && bAlone; ++Other)
				{
					const FBox& Bounds = Ravines[Other].Ravine.Bounds;
					bAlone = Other == RavineIndex || !(Bounds.Min.X <= ChunkBox.Max.X && Bounds.Max.X >= ChunkBox.Min.X
						&& Bounds.Min.Y <= ChunkBox.Max.Y && Bounds.Max.Y >= ChunkBox.Min.Y);
				}
				if (!bAlone)
				{
					continue;
				}
				++Candidates;
				double ColumnCut = 0.0;
				const int32 Columns = CountTaperedColumns(World, Request, ColumnCut);
				if (Columns > BestColumns)
				{
					BestColumns = Columns;
					BestColumnCut = ColumnCut;
					BestCut = DeepestCut;
					Best = Request;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("head: %d candidate pieces; the chosen one's floor %.1f uu under the valleys' ground at its deepest point, %d columns decided by a tapered row of weight in (0.05, 0.95), the deepest of them cut %.1f uu"),
			Candidates, BestCut, BestColumns, BestColumnCut));
		TestTrue(TEXT("head: a chunk with at least 50 columns whose cut a tapered row of weight in (0.05, 0.95) decides"), BestColumns >= 50);
		if (BestColumns >= 0)
		{
			Sites.Add({ TEXT("Ravines head"), Best, ValleysOnly });
		}
	}

	// end: the ravine whose last piece is cut deepest at its middle, a daylight end before any other, the chunk at that
	// middle (it holds the slot coming up to the ground at the piece's lower end)
	{
		const FFoundRavine* Best = nullptr;
		double BestCut = -1.0;
		for (const bool bDaylight : { true, false })
		{
			for (const FFoundRavine& Found : Ravines)
			{
				if (Found.Pieces.Num() == 0 || (bDaylight && Found.Ravine.End != EVoxelRavineEnd::Daylight))
				{
					continue;
				}
				const FVector2D P = Middle(Found.Pieces.Last());
				const double Cut = ValleysAt(World, P) - HeightAt(World, P);
				if (Cut > BestCut)
				{
					BestCut = Cut;
					Best = &Found;
				}
			}
			if (Best && BestCut >= 300.0)
			{
				break;
			}
		}
		TestNotNull(TEXT("end: a ravine's last piece"), Best);
		if (Best)
		{
			const FVector2D P = Middle(Best->Pieces.Last());
			AddInfo(FString::Printf(TEXT("end: a %s end, cut %.1f uu at the last piece's middle"),
				Best->Ravine.End == EVoxelRavineEnd::Daylight ? TEXT("daylight") : Best->Ravine.End == EVoxelRavineEnd::Valley ? TEXT("valley") : TEXT("shore"), BestCut));
			Sites.Add({ TEXT("Ravines end"), World.MakeRequest(FVector(P, HeightAt(World, P))), ValleysOnly });
		}
	}

	// border: the piece whose two ends lie in two of the network's tiles, cut deepest at its middle
	{
		const FVoxelValleySegment* Best = nullptr;
		double BestCut = 0.0;
		for (const FFoundRavine& Found : Ravines)
		{
			for (const FVoxelValleySegment& Piece : Found.Pieces)
			{
				const FIntPoint TileA = World.Network->TileOf(World.Network->CellOf(FVector2D(Piece.A)));
				const FIntPoint TileB = World.Network->TileOf(World.Network->CellOf(FVector2D(Piece.B)));
				if (TileA == TileB)
				{
					continue;
				}
				const double Cut = ValleysAt(World, Middle(Piece)) - MiddleFloor(Piece);
				if (Cut > BestCut)
				{
					BestCut = Cut;
					Best = &Piece;
				}
			}
		}
		TestNotNull(TEXT("border: a piece across two of the network's tiles, cut under the ground"), Best);
		if (Best)
		{
			AddInfo(FString::Printf(TEXT("border: a piece from (%.0f, %.0f) to (%.0f, %.0f), cut %.1f uu at its middle"),
				Best->A.X, Best->A.Y, Best->B.X, Best->B.Y, BestCut));
			Sites.Add({ TEXT("Ravines border"), World.MakeRequest(FVector(Middle(*Best), MiddleFloor(*Best))), ValleysOnly });
		}
	}

	// valley_side: the piece over a valley's side (the valleys move the natural height 1 m or more there) cut deepest at
	// its middle by the ravine
	{
		const FVoxelValleySegment* Best = nullptr;
		double BestCut = 0.0;
		double BestValley = 0.0;
		for (const FFoundRavine& Found : Ravines)
		{
			for (const FVoxelValleySegment& Piece : Found.Pieces)
			{
				const FVector2D P = Middle(Piece);
				const double Valleys = ValleysAt(World, P);
				const double ValleyChange = FMath::Abs(Valleys - NaturalAt(World, P));
				const double Cut = Valleys - HeightAt(World, P);
				if (ValleyChange >= 100.0 && Cut > BestCut)
				{
					BestCut = Cut;
					BestValley = ValleyChange;
					Best = &Piece;
				}
			}
		}
		TestNotNull(TEXT("valley_side: a piece over a valley's side, cut by the ravine"), Best);
		if (Best)
		{
			AddInfo(FString::Printf(TEXT("valley_side: the valleys move the height %.1f uu, the ravine cuts %.1f uu more"), BestValley, BestCut));
			Sites.Add({ TEXT("Ravines valley_side"), World.MakeRequest(FVector(Middle(*Best), HeightAt(World, Middle(*Best)))), ValleysOnly });
		}
	}

	// island: the floor chunk made an island (IslandBowl) whose falloff crosses it, as DigestExtra's island_all
	if (FloorPiece)
	{
		FVoxelNoiseGenerationRequest Request = World.MakeRequest(FVector(Middle(*FloorPiece), MiddleFloor(*FloorPiece)));
		const double Size = Request.ChunkSize * Request.VoxelSize;
		const FVector Chunk = Request.GetChunkWorldPosition();
		Request.WorldMode = EWorldMode::IslandBowl;
		Request.IslandParams.Shape = EIslandShape::Circular;
		Request.IslandParams.IslandRadius = 2000.0f;
		Request.IslandParams.SizeY = 2000.0f;
		Request.IslandParams.FalloffWidth = 2000.0f;
		Request.IslandParams.FalloffType = EIslandFalloffType::Smooth;
		Request.IslandParams.CenterX = static_cast<float>(Chunk.X - 0.5 * Size);
		Request.IslandParams.CenterY = static_cast<float>(Chunk.Y + 0.5 * Size);
		Request.IslandParams.EdgeHeight = static_cast<float>(Chunk.Z + 0.25 * Size);
		Sites.Add({ TEXT("Ravines island"), Request, ValleysOnly });
	}

	// relief: the wall chunk with MakeReliefPlane()'s 3D relief and the steep-face density
	if (bWall)
	{
		FVoxelNoiseGenerationRequest Request = WallRequest;
		const FVoxelNoiseGenerationRequest Relief = Requests::MakeReliefPlane();
		Request.Relief3D = Relief.Relief3D;
		Request.bSlopeCorrectedDensity = Relief.bSlopeCorrectedDensity;
		Sites.Add({ TEXT("Ravines relief"), Request, ValleysOnly });
	}

	// wall_layers: a chunk across a ravine's wall with MakeLayeredBiomes' three layers (grass to 1 voxel, dirt to 4, stone
	// under), where the wall reads the depth under the ground it was cut from (D240). Of the chunks across both walls at
	// the middles of the first eight pieces at full taper cut 15 m or more under the valleys' ground, each at the wall's
	// height there and one chunk over and under it, the one where the CPU gives stone to the most solid voxels within 3.5
	// voxels of their column's height (a layer only the wall's shift gives so near the surface), with 20 or more voxels of
	// each layer on the ravine's columns (its cut over 0); it must have 50 such voxels or more. Its grass is watched: the
	// voxels either side gives grass agree at 99 % or more (without the shift the wall's top voxels read grass).
	{
		UVoxelBiomeConfiguration* Layered = Requests::MakeLayeredBiomes();
		Rooted.Add(Layered);
		FVoxelCPUNoiseGenerator Scorer;
		Scorer.Initialize();
		const float VoxelSize = World.VoxelSize;
		const int32 N = World.ChunkSize;
		TSet<FIntVector> Seen;
		FVoxelNoiseGenerationRequest Best;
		int32 BestNear = -1, Candidates = 0, Pieces = 0;
		int32 BestLayers[3] = { 0, 0, 0 };
		for (const FFoundRavine& Found : Ravines)
		{
			for (const FVoxelValleySegment& Piece : Found.Pieces)
			{
				if (Pieces >= 8 || Piece.TaperA < 1.0f || Piece.TaperB < 1.0f || ValleysAt(World, Middle(Piece)) - MiddleFloor(Piece) < 1500.0)
				{
					continue;
				}
				++Pieces;
				const FVector2D Across = FVector2D(Piece.B - Piece.A).GetSafeNormal().GetRotated(90.0);
				for (const double Side : { -1.0, 1.0 })
				{
					const FVector2D P = Middle(Piece) + Across * (Side * 0.5 * (Piece.FloorHalfWidth + Piece.ValleyHalfWidth));
					const FVoxelNoiseGenerationRequest AtWall = World.MakeRequest(FVector(P, HeightAt(World, P)));
					for (int32 DZ = -1; DZ <= 1; ++DZ)
					{
						FVoxelNoiseGenerationRequest Request = AtWall;
						Request.ChunkCoord.Z += DZ;
						Request.BiomeConfiguration = Layered;
						bool bAlreadySeen = false;
						Seen.Add(Request.ChunkCoord, &bAlreadySeen);
						if (bAlreadySeen)
						{
							continue;
						}
						++Candidates;
						TArray<FVoxelData> Voxels;
						Scorer.GenerateChunkCPU(Request, Voxels);
						if (Voxels.Num() != N * N * N)
						{
							continue;
						}
						const FVector Corner = Request.GetChunkWorldPosition();
						int32 Near = 0;
						int32 Layers[3] = { 0, 0, 0 };
						for (int32 Y = 0; Y < N; ++Y)
						{
							for (int32 X = 0; X < N; ++X)
							{
								const double CX = Corner.X + X * VoxelSize;
								const double CY = Corner.Y + Y * VoxelSize;
								const double Natural = World.Ground.Height(CX, CY);
								const double Height = World.Network->ApplyToHeight(CX, CY, Natural);
								if (World.Network->ApplyValleysToHeight(CX, CY, Natural) - Height <= 0.0)
								{
									continue;
								}
								for (int32 Z = 0; Z < N; ++Z)
								{
									const FVoxelData& Voxel = Voxels[X + Y * N + Z * N * N];
									if (!Voxel.IsSolid())
									{
										continue;
									}
									const int32 Layer = Voxel.MaterialID == EVoxelMaterial::Grass ? 0 : Voxel.MaterialID == EVoxelMaterial::Dirt ? 1
										: Voxel.MaterialID == EVoxelMaterial::Stone ? 2 : INDEX_NONE;
									if (Layer != INDEX_NONE)
									{
										++Layers[Layer];
									}
									const double Depth = (Height - (Corner.Z + Z * VoxelSize)) / VoxelSize;
									Near += (Layer == 2 && Depth >= 0.0 && Depth < 3.5) ? 1 : 0;
								}
							}
						}
						if (Layers[0] >= 20 && Layers[1] >= 20 && Layers[2] >= 20 && Near > BestNear)
						{
							BestNear = Near;
							Best = Request;
							FMemory::Memcpy(BestLayers, Layers, sizeof(Layers));
						}
					}
				}
			}
		}
		Scorer.Shutdown();
		AddInfo(FString::Printf(TEXT("wall_layers: %d pieces, %d candidate chunks; the chosen chunk (%d, %d, %d): %d stone voxels within 3.5 voxels of their column's height, on the ravine's columns %d grass, %d dirt, %d stone"),
			Pieces, Candidates, Best.ChunkCoord.X, Best.ChunkCoord.Y, Best.ChunkCoord.Z, BestNear, BestLayers[0], BestLayers[1], BestLayers[2]));
		TestTrue(TEXT("wall_layers: a chunk across a wall with the three layers, 50 stone voxels or more within 3.5 voxels of their column's height"), BestNear >= 50);
		if (BestNear >= 0)
		{
			Sites.Add({ TEXT("Ravines wall_layers"), Best, ValleysOnly, true });
		}
	}

	// regions: the near plane with the erosion field and the noise shape on (Requests::MakeRegionsBiomes' settings), its
	// network over that natural height
	{
		UVoxelBiomeConfiguration* RegionsBiomes = Requests::MakeRegionsBiomes();
		Rooted.Add(RegionsBiomes);
		RegionsBiomes->bEnableErosion = true;
		RegionsBiomes->bEnableNoiseShape = true;
		RegionsBiomes->RebuildBakedCurves();
		RegionsBiomes->BuildGpuData();
		Requests::FValleyParityWorld RegionsWorld(RegionsBiomes, NearOrigin);
		RegionsWorld.Ground.Height = [Noise = RegionsWorld.Noise, Terrain = RegionsWorld.Terrain, Snapshot = FVoxelBiomeSnapshot::FromConfig(RegionsBiomes)](double X, double Y)
		{
			return static_cast<double>(FInfinitePlaneWorldMode::SampleTerrainColumn(static_cast<float>(X), static_cast<float>(Y), Terrain, Noise, &Snapshot).Height);
		};
		Requests::AddRavines(RegionsWorld);
		const TSharedPtr<FVoxelValleyNetwork> RegionsValleysOnly = MakeShared<FVoxelValleyNetwork>(FVoxelValleySettings(), RegionsWorld.Ground);
		const TArray<FFoundRavine> RegionsRavines = GatherRavines(*RegionsWorld.Network, NearOrigin);
		const FVoxelValleySegment* Piece = FindFloorPiece(RegionsWorld, RegionsRavines);
		TestNotNull(TEXT("regions: a floor site"), Piece);
		if (Piece)
		{
			Sites.Add({ TEXT("Ravines regions"), RegionsWorld.MakeRequest(FVector(Middle(*Piece), MiddleFloor(*Piece))), RegionsValleysOnly });
		}
	}

	// far: the floor site with the plane's grid origin at (1,000,037.5, -1,999,887.5)
	{
		Requests::FValleyParityWorld FarWorld(BiomeConfig);
		Requests::AddRavines(FarWorld);
		FVoxelNoiseGenerationRequest Request;
		const bool bFound = Requests::MakeRavineParityFloorRequest(FarWorld, Request);
		TestTrue(TEXT("far: a floor site"), bFound);
		if (bFound)
		{
			Sites.Add({ TEXT("Ravines far"), Request, MakeShared<FVoxelValleyNetwork>(FVoxelValleySettings(), FarWorld.Ground) });
		}
	}

	// Non-vacuous: each chunk's list holds ravine pieces, and its CPU voxels with the ravines differ from those with the
	// same valleys and none in at least 50 voxels
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	bool bAllCut = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Without = Site.Request;
		Without.Valleys = Site.ValleysOnly;
		TArray<FVoxelData> With, Plain;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Plain);
		int32 Differ = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Plain.Num(); ++Index)
		{
			Differ += With[Index].Density != Plain[Index].Density ? 1 : 0;
		}
		FVoxelChunkValleySegments Segments;
		FVoxelChunkValleySegments::Build(Site.Request, Segments);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d valley segments, %d ravine pieces, %d voxels changed by the ravines"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, Segments.Num(), Segments.NumRavines(), Differ));
		if (Segments.NumRavines() == 0 || Differ < 50)
		{
			AddError(FString::Printf(TEXT("%s: the ravines do not change the chunk (%d pieces, %d voxels)"), *Site.Name, Segments.NumRavines(), Differ));
			bAllCut = false;
		}
	}
	CPUGenerator.Shutdown();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		TArray<FIntPoint> Differ;
		VoxelParityHarness::FParityThresholds SiteThresholds = Thresholds;
		if (Site.bWatchSurfaceMaterial)
		{
			SiteThresholds.WatchMaterialID = EVoxelMaterial::Grass;
			SiteThresholds.WatchMaterialMatch = 99.0f;
		}
		// The ties per LOD, in the LODs' order, from the CPU's density before rounding where the rebuild reproduces the CPU's
		// bytes; a LOD it does not reproduce has no tie
		TArray<int32> Ties;
		FString Rebuilt;
		const auto CountSiteTies = [&Site, &Ties, &Rebuilt](int32 LOD, const TArray<FVoxelData>& CPU, const TArray<FVoxelData>& GPU)
		{
			TArray<float> Values;
			int32 Reproduced = 0;
			const bool bRebuilt = RebuildDensityBeforeRounding(Site.Request, CPU, Values, Reproduced);
			Ties.Add(bRebuilt ? CountTies(Values, CPU, GPU) : 0);
			Rebuilt += FString::Printf(TEXT("%sLOD%d %s (%d of %d bytes)"), Rebuilt.IsEmpty() ? TEXT("") : TEXT(", "), LOD,
				bRebuilt ? TEXT("rebuilt") : TEXT("not rebuilt"), Reproduced, CPU.Num());
			return true;
		};
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, SiteThresholds, { 0, 1, 2 }, nullptr, &Differ,
			CountSiteTies);
		AddInfo(FString::Printf(TEXT("%s: the density before rounding: %s"), *Site.Name, *Rebuilt));
		for (int32 LOD = 0; LOD < Differ.Num(); ++LOD)
		{
			const int32 NumTies = Ties.IsValidIndex(LOD) ? Ties[LOD] : 0;
			const int32 Counted = Differ[LOD].X - NumTies;
			AddInfo(FString::Printf(TEXT("%s LOD%d: %d voxels' density differs, by at most %d%s"), *Site.Name, LOD, Differ[LOD].X, Differ[LOD].Y,
				NumTies > 0 ? *FString::Printf(TEXT(", %d of them ties on a byte's step"), NumTies) : TEXT("")));
			if (Differ[LOD].Y > 2 || Counted > 32)
			{
				AddError(FString::Printf(TEXT("%s LOD%d: %d voxels' density differs, %d of them ties on a byte's step, %d counted (32 allowed), by at most %d (2 allowed)"),
					*Site.Name, LOD, Differ[LOD].X, NumTies, Counted, Differ[LOD].Y));
				bAllPass = false;
			}
		}
		TestEqual(*FString::Printf(TEXT("%s: a bound per LOD"), *Site.Name), Differ.Num(), 3);
	}

	// off_demo_a to _f: GPUvsCPUTerrainRegionsParity's six chunks of VoxelDemo's terrain with no ravines, at that test's
	// thresholds: the density shader's variant without ravines, whose lines must be that test's recorded ones
	UVoxelBiomeConfiguration* DemoBiomes = nullptr;
	UVoxelWorldConfiguration* DemoWorld = Requests::MakeDemoTerrainWorld(DemoBiomes);
	Rooted.Add(DemoBiomes);
	Rooted.Add(DemoWorld);
	{
		const TCHAR* Labels[] = { TEXT("Ravines off_demo_a"), TEXT("Ravines off_demo_b"), TEXT("Ravines off_demo_c"), TEXT("Ravines off_demo_d"),
			TEXT("Ravines off_demo_e"), TEXT("Ravines off_demo_f") };
		const FIntVector Chunks[] = { FIntVector(-5, -11, -1), FIntVector(-4, -10, -1), FIntVector(-5, -10, -1),
			FIntVector(-5, -14, 0), FIntVector(-3, -14, 0), FIntVector(-3, -11, -1) };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Chunks); ++Index)
		{
			bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Requests::MakeWorldRequest(*DemoWorld, Chunks[Index]), Labels[Index]);
		}
	}
	GPUGenerator.Shutdown();
	for (UObject* Object : Rooted)
	{
		Object->RemoveFromRoot();
	}
	TestTrue(TEXT("The ravines change every ravine test chunk"), bAllCut);
	TestTrue(TEXT("GPU==CPU parity with ravines and on VoxelDemo's terrain without them, across LOD 0/1/2"), bAllPass);
	return true;
}

// A brook on a ravine's wall on the GPU (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5.1; D238): a river reach
// FVoxelHydrology builds down a ravine's wall and onto its floor, its bed line among a chunk's conditioning lines and its
// water body among the chunk's water levels, generated by the density shader's variant with ravines as the CPU generator
// generates it, at LOD 0/1/2. GPUvsCPURavineParity's near world (its plane and ravine network about its grid origin) with
// a sea at the plane's sea level, hydrology at its defaults over the 12 by 12 km about the grid origin, the springs'
// spacing lowered until 150 springs or more lie in it. Of the window's systems with a run on a ravine (NumRavineRuns over
// 0), the lined run, not a join's, with an arc onto the floor, whose entry falls the most from its first vertex to its
// first on the centre line, 300 uu or more (vacuous without one); two chunks: across the wall at the entry (at the
// entry's vertex halfway down its fall) and on the floor below (at the first vertex on the line whose chunk is not the
// wall's). A CPU run without the reach's body and bed shows each chunk changed by 50 voxels or more and holding 20 water
// voxels or more (non-vacuous). The thresholds are GPUvsCPUWaterBodiesParity's.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPURavineBrookParityTest, "VoxelWorlds.Generation.GPUvsCPURavineBrookParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPURavineBrookParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	using namespace VoxelSphericalParity;

	// The water bodies test's biomes: underwater materials no biome gives on dry land, so the brook's bed shows in the
	// material channel
	UVoxelBiomeConfiguration* BiomeConfig = Requests::MakeWaterBodiesParityBiomes(false);
	const FVector NearOrigin(37.5, 112.5, 0.0);
	Requests::FValleyParityWorld World(BiomeConfig, NearOrigin);
	Requests::AddRavines(World);
	TestTrue(TEXT("The ravine world has ravines"), World.Network->HasRavines());

	// The hydrology's ground: the plane's natural height with the valleys and the ravines carved, a sea at its sea level
	FVoxelHydrologyGround Ground;
	Ground.Height = [Network = World.Network, Natural = World.Ground.Height](double X, double Y) { return Network->ApplyToHeight(X, Y, Natural(X, Y)); };
	Ground.bSea = true;
	Ground.SeaLevel = World.Terrain.SeaLevel;
	Ground.VoxelSize = World.VoxelSize;
	Ground.ChunkWorldSize = World.ChunkWorldSize;
	Ground.Seed = World.Noise.Seed;
	Ground.Valleys = World.Network;
	const double WindowHalf = 600000.0;
	const FBox2D Window(FVector2D(NearOrigin) - FVector2D(WindowHalf), FVector2D(NearOrigin) + FVector2D(WindowHalf));
	FVoxelHydrologySettings Base;
	FVoxelHydrologySettings Settings;
	int32 WindowSprings = 0;
	for (;;)
	{
		Settings = FVoxelHydrology::Sanitize(Base, Ground);
		FVoxelHydrologyHeights Heights(Ground, Settings);
		const double Square = Settings.SpringSpacingCells * Heights.GetCellSize();
		WindowSprings = 0;
		for (int32 Y = FMath::FloorToInt32(Window.Min.Y / Square); Y <= FMath::FloorToInt32(Window.Max.Y / Square); ++Y)
		{
			for (int32 X = FMath::FloorToInt32(Window.Min.X / Square); X <= FMath::FloorToInt32(Window.Max.X / Square); ++X)
			{
				FIntPoint Cell;
				WindowSprings += FVoxelHydrology::GetSpring(Settings, Heights, FIntPoint(X, Y), Cell) && Window.IsInside(FVector2D(Heights.PlaceOf(Cell))) ? 1 : 0;
			}
		}
		if (Base.SpringSpacingCells <= 8 || WindowSprings >= 150)
		{
			break;
		}
		Base.SpringSpacingCells -= 8;
	}
	FVoxelHydrologyRegion Region;
	FVoxelHydrology::BuildRegion(Settings, Ground, Window, nullptr, Region);

	// The reach: of the systems' lined runs (not a join's) with an arc onto the floor, the one whose entry falls the most
	const FVoxelHydrologyReach* Brook = nullptr;
	const FVoxelHydrologyRavineRun* BrookRun = nullptr;
	double BrookFall = 0.0;
	int32 WithRun = 0, LinedRuns = 0;
	for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
	{
		if (System->bValleyRiver || System->NumRavineRuns == 0)
		{
			continue;
		}
		++WithRun;
		for (const FVoxelHydrologyReach& Reach : System->Reaches)
		{
			const TArray<FVoxelWaterReachVertex>& Vertices = Reach.Body.Reach->GetVertices();
			for (const FVoxelHydrologyRavineRun& Run : Reach.RavineRuns)
			{
				if (!Run.bLined || Run.bJoin || Run.FirstVertex == INDEX_NONE || Run.ArcVertex == INDEX_NONE || Run.LineVertex == INDEX_NONE
					|| Run.LineVertex >= Vertices.Num() || !Reach.Bed.IsValid())
				{
					continue;
				}
				++LinedRuns;
				const double Fall = Vertices[Run.FirstVertex].SurfaceLevel - Vertices[Run.LineVertex].SurfaceLevel;
				if (Fall > BrookFall)
				{
					BrookFall = Fall;
					Brook = &Reach;
					BrookRun = &Run;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Brook: %d springs in the window (spacing %d cells), %d systems kept (%d refused), %d with a run on a ravine, %d lined runs with an arc onto the floor; the chosen entry falls %.1f uu"),
		WindowSprings, Settings.SpringSpacingCells, Region.Systems.Num(), Region.Refused.Num(), WithRun, LinedRuns, BrookFall));
	if (!TestTrue(TEXT("a reach comes down a ravine's wall, its entry falling 300 uu or more (else the test is vacuous)"), Brook && BrookFall >= 300.0))
	{
		BiomeConfig->RemoveFromRoot();
		return false;
	}

	// The two chunks: across the wall at the entry's vertex halfway down its fall, and on the floor at the first vertex on
	// the line whose chunk is not the wall's
	const TArray<FVoxelWaterReachVertex>& Vertices = Brook->Body.Reach->GetVertices();
	const double Halfway = 0.5 * (Vertices[BrookRun->FirstVertex].SurfaceLevel + Vertices[BrookRun->LineVertex].SurfaceLevel);
	int32 WallVertex = BrookRun->FirstVertex;
	for (int32 K = BrookRun->FirstVertex; K <= BrookRun->LineVertex; ++K)
	{
		if (FMath::Abs(Vertices[K].SurfaceLevel - Halfway) < FMath::Abs(Vertices[WallVertex].SurfaceLevel - Halfway))
		{
			WallVertex = K;
		}
	}
	auto At = [&Vertices](int32 K) { return FVector(Vertices[K].Position.X, Vertices[K].Position.Y, Vertices[K].SurfaceLevel); };
	const FIntVector WallChunk = World.MakeRequest(At(WallVertex)).ChunkCoord;
	int32 FloorVertex = INDEX_NONE;
	for (int32 K = BrookRun->LineVertex; K < Vertices.Num() && K <= BrookRun->LastVertex; ++K)
	{
		if (World.MakeRequest(At(K)).ChunkCoord != WallChunk)
		{
			FloorVertex = K;
			break;
		}
	}
	AddInfo(FString::Printf(TEXT("Brook: the reach from cell (%d, %d), %d vertices, on the ravine (%d, %d): its entry from vertex %d (surface %.1f) to the line at vertex %d (surface %.1f); the wall's chunk at vertex %d (%.0f, %.0f, surface %.1f), the floor's at vertex %d"),
		Brook->StartCell.X, Brook->StartCell.Y, Vertices.Num(), BrookRun->Seed.X, BrookRun->Seed.Y, BrookRun->FirstVertex, Vertices[BrookRun->FirstVertex].SurfaceLevel,
		BrookRun->LineVertex, Vertices[BrookRun->LineVertex].SurfaceLevel, WallVertex, Vertices[WallVertex].Position.X, Vertices[WallVertex].Position.Y,
		Vertices[WallVertex].SurfaceLevel, FloorVertex));
	TestTrue(TEXT("a vertex on the ravine's line lies in a chunk other than the wall's"), FloorVertex != INDEX_NONE);

	// A chunk's request as a world gives it: the sea, the reach's bed among the lines and its body among the water levels
	const FVoxelSeaSurface Sea = FVoxelSeaSurface::MakePlane(World.Terrain.SeaLevel);
	auto MakeBrookRequest = [&](int32 K)
	{
		FVoxelNoiseGenerationRequest Request = World.MakeRequest(At(K));
		Request.bEnableWaterLevel = true;
		Request.WaterLevel = World.Terrain.SeaLevel;
		Request.Conditioning.Lines.Add(Brook->Bed.ToSharedRef());
		Requests::CarryWaterLevels(Request, Sea, FVoxelWaterFrame(), { Brook->Body });
		return Request;
	};
	struct FSite { FString Name; FVoxelNoiseGenerationRequest Request; };
	TArray<FSite> Sites;
	Sites.Add({ TEXT("Ravine brook down the wall"), MakeBrookRequest(WallVertex) });
	if (FloorVertex != INDEX_NONE)
	{
		Sites.Add({ TEXT("Ravine brook on the floor"), MakeBrookRequest(FloorVertex) });
	}

	// Non-vacuous: the reach changes each chunk's voxels on the CPU and puts water in it
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	bool bAllChanged = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Without = Site.Request;
		Without.Conditioning.Lines.Reset();
		Requests::CarryWaterLevels(Without, Sea, FVoxelWaterFrame(), {});
		TArray<FVoxelData> With, Bare;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Bare);
		int32 Differ = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Bare.Num(); ++Index)
		{
			Differ += (With[Index].Density != Bare[Index].Density || With[Index].MaterialID != Bare[Index].MaterialID
				|| With[Index].Metadata != Bare[Index].Metadata) ? 1 : 0;
		}
		FVoxelChunkValleySegments Segments;
		FVoxelChunkValleySegments::Build(Site.Request, Segments);
		const FCounts WithCounts = Count(With);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d ravine pieces, %d voxels changed by the reach, water %d against %d without, underwater materials %d"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, Segments.NumRavines(), Differ,
			WithCounts.Water, Count(Bare).Water, WithCounts.UnderwaterMaterial));
		if (Segments.NumRavines() == 0 || Differ < 50 || WithCounts.Water < 20)
		{
			AddError(FString::Printf(TEXT("%s: the reach does not change the chunk as meant (%d ravine pieces, %d voxels changed, %d water)"),
				*Site.Name, Segments.NumRavines(), Differ, WithCounts.Water));
			bAllChanged = false;
		}
	}
	CPUGenerator.Shutdown();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.9f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, Thresholds);
	}
	GPUGenerator.Shutdown();
	BiomeConfig->RemoveFromRoot();
	TestEqual(TEXT("Two chunks: the wall's and the floor's"), Sites.Num(), 2);
	TestTrue(TEXT("The reach changes both chunks"), bAllChanged);
	TestTrue(TEXT("GPU==CPU parity with a brook down a ravine's wall and on its floor, across LOD 0/1/2"), bAllPass);
	return true;
}

// The valleys on a planet's GPU (Documentation/VALLEYS_PLAN.md, V5): a planet chunk's valley segments
// (FVoxelChunkValleySegments::BuildOnSphere: datum points less the anchor's, the conditioning lines' frame) are uploaded
// as ValleyData and walked by GpuApplyValleys (Valleys.ush) in the planet branch (SphericalPlanet.ush) at each voxel's
// datum point, before the lines; the GPU gives what the CPU generator gives from the same list, at LOD 0/1/2. On the
// parity planet (Review_Planet's size and terrain, off the world origin, biomes and a sea) with the default valley
// settings scaled to its size (0.3: a 105 m lattice, the widths alike): chunks at the floor's altitude on valley floors, on a side, at a head, on a valley that runs across a cube
// face's edge where there is one, and one with a planet conditioning line over a floor (the valleys come before the
// lines). A CPU run without the network shows the valleys change the voxels of each chunk (non-vacuous).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUValleyPlanetParityTest, "VoxelWorlds.Generation.GPUvsCPUValleyPlanetParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUValleyPlanetParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	const float Radius = 250000.0f;
	const float WaterRadius = Radius - 500.0f;
	const float VoxelSize = 100.0f;
	const int32 ChunkSize = 32;
	const double ChunkWorldSize = ChunkSize * VoxelSize;
	UVoxelBiomeConfiguration* PlanetBiomes = NewObject<UVoxelBiomeConfiguration>();
	PlanetBiomes->AddToRoot();
	PlanetBiomes->InitializeDefaults();
	PlanetBiomes->bEnableContinentalness = true;
	PlanetBiomes->RebuildCaches();
	PlanetBiomes->BuildGpuData();
	UVoxelValleyConfiguration* ValleyConfig = NewObject<UVoxelValleyConfiguration>();
	ValleyConfig->AddToRoot();
	// D181's lattice and widths scaled to the 2.5 km planet (0.3: a 105 m lattice); at 350 m its land holds one valley link
	{
		FVoxelValleySettings& V = ValleyConfig->Settings;
		const float Scale = 0.3f;
		V.CellSize *= Scale;
		V.FloorHalfWidthMin *= Scale;
		V.FloorHalfWidthMax *= Scale;
		V.ValleyHalfWidthMin *= Scale;
		V.ValleyHalfWidthMax *= Scale;
		V.RiverHalfWidthMin *= Scale;
		V.RiverHalfWidthMax *= Scale;
	}
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->AddToRoot();
	Config->WorldMode = EWorldMode::SphericalPlanet;
	Config->WorldOrigin = FVector(12345.0, 54321.0, 0.0);
	Config->WorldRadius = Radius;
	Config->PlanetHeightScale = 6000.0f;
	Config->BaseHeight = 0.0f;
	Config->PlanetMaxTerrainHeight = 6500.0f;
	Config->PlanetMaxTerrainDepth = 6500.0f;
	Config->VoxelSize = VoxelSize;
	Config->ChunkSize = ChunkSize;
	Config->NoiseParams.NoiseType = EVoxelNoiseType::Simplex;
	Config->NoiseParams.Seed = 248675;
	Config->NoiseParams.Octaves = 3;
	Config->NoiseParams.Frequency = 0.000025f;
	Config->NoiseParams.Lacunarity = 1.681f;
	Config->NoiseParams.Persistence = 0.5f;
	Config->BiomeConfiguration = PlanetBiomes;
	Config->bEnableBiomes = true;
	Config->bEnableCaves = false;
	Config->bEnableWaterLevel = true;
	Config->WaterRadius = WaterRadius;
	Config->ValleyConfiguration = ValleyConfig;
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*Mode);
	const TSharedPtr<const FVoxelValleyNetwork> Network = Mode->GetValleyNetwork();
	if (!TestTrue(TEXT("the planet has a valley network"), Network.IsValid()))
	{
		Config->RemoveFromRoot();
		ValleyConfig->RemoveFromRoot();
		PlanetBiomes->RemoveFromRoot();
		return false;
	}
	const FVector Origin = Config->WorldOrigin;
	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	auto MakePlanetRequest = [&](const FVector& Direction, double Altitude)
	{
		FVoxelNoiseGenerationRequest Request;
		const FVector Local = (Origin + Direction * (Radius + Altitude) - Origin) / ChunkWorldSize;
		Request.ChunkCoord = FIntVector(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
		Request.ChunkSize = Config->ChunkSize;
		Request.VoxelSize = Config->VoxelSize;
		Request.NoiseParams = Config->NoiseParams;
		FVoxelWorldModeFactory::FillGenerationRequest(*Config, Request);
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = Config->BiomeConfiguration;
		Request.bEnableWaterLevel = true;
		Request.WaterRadius = Config->WaterRadius;
		Request.Valleys = Network;
		return Request;
	};
	auto Natural = [&](const FVector& Direction)
	{
		return static_cast<double>(FSphericalPlanetWorldMode::SampleRadialDisplacement(Direction, Radius, Planet.GetTerrainParams(), Config->NoiseParams, &Planet.GetBiomeSnapshot()));
	};

	// The sites: every tile's segments, the chunk at the floor's (or the carved side's) altitude
	struct FSite { FString Name; FVoxelNoiseGenerationRequest Request; };
	TArray<FSite> Sites;
	bool bHead = false, bSide = false, bEdge = false;
	int32 Floors = 0, Segments = 0;
	const int32 PerEdge = Network->GetLattice().GetTilesPerEdge();
	const int32 CellsPerEdge = Network->GetLattice().GetCells().GetCellsPerEdge();
	for (int32 TY = 0; TY < PerEdge; ++TY)
	{
		for (int32 TX = 0; TX < 6 * PerEdge; ++TX)
		{
			for (const FVoxelValleySegment& Segment : Network->GetTile(FIntPoint(TX, TY))->Segments)
			{
				++Segments;
				const FVector Middle = (0.5 * (Segment.A + Segment.B)).GetSafeNormal();
				const double Floor = 0.5 * (Segment.FloorA + Segment.FloorB);
				const double Ground = Natural(Middle);
				if (Ground - Floor < 600.0)
				{
					continue; // a cut of 6 m or more: the chunk at the floor holds the valley's surface, not the natural one
				}
				const bool bAcross = Network->GetLattice().CellOf(Segment.A).X / CellsPerEdge != Network->GetLattice().CellOf(Segment.B).X / CellsPerEdge;
				if (!bEdge && bAcross)
				{
					bEdge = true;
					Sites.Add({ TEXT("Planet valley across a face's edge"), MakePlanetRequest(Middle, Network->ApplyToAltitude(Middle, Ground)) });
				}
				else if (!bHead && Segment.TaperA < 0.5f)
				{
					bHead = true;
					Sites.Add({ TEXT("Planet valley head"), MakePlanetRequest(Middle, Network->ApplyToAltitude(Middle, Ground)) });
				}
				else if (Floors < 3 && Segment.TaperA >= 1.0f)
				{
					++Floors;
					Sites.Add({ FString::Printf(TEXT("Planet valley floor %d"), Floors), MakePlanetRequest(Middle, Floor) });
				}
				else if (!bSide && Segment.TaperA >= 1.0f)
				{
					bSide = true;
					const FVector Across = FVector::CrossProduct(Middle, (Segment.B - Segment.A).GetSafeNormal()).GetSafeNormal();
					const FVector P = (Middle * Radius + Across * (0.5 * (Segment.FloorHalfWidth + Segment.ValleyHalfWidth))).GetSafeNormal();
					Sites.Add({ TEXT("Planet valley side"), MakePlanetRequest(P, Network->ApplyToAltitude(P, Natural(P))) });
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d valley segments on the planet; a valley across a face's edge with a cut of 6 m: %s"), Segments, bEdge ? TEXT("yes") : TEXT("none")));
	TestTrue(TEXT("Sites on floors, a side and a head were found"), Floors >= 2 && bSide && bHead);
	if (Floors > 0)
	{
		// A levelled planet line across a floor's chunk: the valleys come before the lines
		FSite Lined = Sites.Last();
		for (const FSite& Site : Sites)
		{
			if (Site.Name.StartsWith(TEXT("Planet valley floor")))
			{
				Lined = Site;
				break;
			}
		}
		Lined.Name = TEXT("Planet valley floor under a conditioning line");
		const FVector Through = Lined.Request.GetPlanetAnchorRelative().GetSafeNormal();
		const FVector Tangent = FVector::CrossProduct(Through, FVector::UpVector).GetSafeNormal();
		FVoxelConditioningLineParams Params;
		Params.bRadial = true;
		Params.FalloffWidth = 4.0f * VoxelSize;
		Params.Blend = EVoxelConditioningLineBlend::Level;
		const float Target = static_cast<float>(Lined.Request.GetPlanetAnchorRelative().Size() - Radius + 0.25 * ChunkWorldSize);
		for (int32 Step = -16; Step <= 16; ++Step)
		{
			const double Angle = Step * 2.0 * VoxelSize / Radius;
			Params.Vertices.Add(FVoxelConditioningLineVertex((Through * FMath::Cos(Angle) + Tangent * FMath::Sin(Angle)).GetSafeNormal(), Target, 3.0f * VoxelSize));
		}
		Lined.Request.Conditioning.Lines.Add(FVoxelConditioningLine::Make(Params));
		Sites.Add(Lined);
	}

	bool bAllMoved = true;
	for (const FSite& Site : Sites)
	{
		FVoxelNoiseGenerationRequest Without = Site.Request;
		Without.Valleys.Reset();
		TArray<FVoxelData> With, Plain;
		CPUGenerator.GenerateChunkCPU(Site.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Plain);
		int32 Differ = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Plain.Num(); ++Index)
		{
			Differ += With[Index].Density != Plain[Index].Density ? 1 : 0;
		}
		FVoxelChunkValleySegments List;
		FVoxelChunkValleySegments::Build(Site.Request, List);
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), %d valley segments, %d voxels changed by the valleys"),
			*Site.Name, Site.Request.ChunkCoord.X, Site.Request.ChunkCoord.Y, Site.Request.ChunkCoord.Z, List.Num(), Differ));
		if (List.Num() == 0 || Differ < 50)
		{
			AddError(FString::Printf(TEXT("%s: the valleys do not change the chunk (%d segments, %d voxels)"), *Site.Name, List.Num(), Differ));
			bAllMoved = false;
		}
	}
	CPUGenerator.Shutdown();

	VoxelParityHarness::FParityThresholds Thresholds;
	Thresholds.DensityClose = 99.5f;
	Thresholds.Mat = 99.0f;
	Thresholds.Biome = 99.9f;
	Thresholds.Meta = 99.0f;
	Thresholds.MatWhenDensEq = 99.5f;
	bool bAllPass = true;
	for (const FSite& Site : Sites)
	{
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Site.Request, *Site.Name, Thresholds);
	}
	GPUGenerator.Shutdown();
	Config->RemoveFromRoot();
	ValleyConfig->RemoveFromRoot();
	PlanetBiomes->RemoveFromRoot();
	TestTrue(TEXT("The valleys move every test chunk"), bAllMoved);
	TestTrue(TEXT("GPU==CPU parity with valleys on a planet, across LOD 0/1/2"), bAllPass);
	return true;
}

// The steep-face density on the GPU (Request.bSlopeCorrectedDensity): within the reach of the surface the density
// shader divides the signed distance by the slope divisor of the column's four neighbours' heights
// (GpuHeightmapHeightAt, SlopeDensityDivisor) as the CPU generator does (FVoxelColumnHeights, FVoxelTerrainShape::
// SlopeDivisor), at LOD 0/1/2 with the harness's default thresholds. The cases: the steep plane with its grid
// origin about 10 km and 20 km out along X and Y at a voxel size of 75 and of 100 (a neighbour's position formed from
// its column index, a float world position 0.06 uu coarse there), the island's falloff edge with continentalness, a
// valley's side, a levelled line on a grade (the segment lists gathered one voxel wider), and the steep plane at 100 with
// the caves and a water level through the chunk (the cave carve on the divided density, the cave flags and the underwater
// test; the CPU chunk must hold a voxel a cave carved within the reach of the surface and a water voxel). A CPU run
// without the flag shows the flag changes the density of at least 1 % of each case's voxels (non-vacuous).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUSlopeDensityParityTest, "VoxelWorlds.Generation.GPUvsCPUSlopeDensityParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUSlopeDensityParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	UVoxelBiomeConfiguration* IslandBiomes = VoxelGenerationTestRequests::MakeIslandBowlParityBiomes();
	UVoxelBiomeConfiguration* DefaultBiomes = VoxelGenerationTestRequests::MakeDefaultParityBiomes();

	struct FCase
	{
		const TCHAR* Label;
		FVoxelNoiseGenerationRequest Request;
	};
	TArray<FCase> Cases;

	// The steep plane with its grid origin about 10 km and 20 km from the world's, at a voxel size that is not a power of two
	FVoxelNoiseGenerationRequest Steep = VoxelGenerationTestRequests::MakeSteepPlane();
	Steep.WorldOrigin = FVector(1000037.5, -1999887.5, 0.0);
	Cases.Add({ TEXT("steep"), Steep });
	// The same at a voxel size of 100 and a chunk of 16
	FVoxelNoiseGenerationRequest Steep100 = Steep;
	Steep100.VoxelSize = 100.0f;
	Steep100.ChunkSize = 16;
	Cases.Add({ TEXT("steep100"), Steep100 });
	// The island's smooth falloff edge, continentalness on (GPUvsCPUIslandBowlParity's first request)
	Cases.Add({ TEXT("island"), VoxelGenerationTestRequests::MakeIslandBowlParityRequest(IslandBiomes) });
	// A valley's side (GPUvsCPUValleyParity's world and request; MakeValleyParitySideRequest): the chunk at the carved
	// height halfway between the floor's edge and the valley's, across the middle of MakeValleyParityFloorRequest's
	// segment. The floor itself is flat: the flag changes none of its chunk's voxels.
	const VoxelGenerationTestRequests::FValleyParityWorld ValleyWorld(DefaultBiomes);
	FVoxelNoiseGenerationRequest ValleySide;
	const bool bValleyFound = VoxelGenerationTestRequests::MakeValleyParitySideRequest(ValleyWorld, ValleySide);
	if (bValleyFound)
	{
		Cases.Add({ TEXT("valleys"), ValleySide });
	}
	TestTrue(TEXT("valleys: a valley's side was found"), bValleyFound);
	// A diagonal levelled line on a grade (GPUvsCPULineParity's first site)
	Cases.Add({ TEXT("lines"), VoxelGenerationTestRequests::MakeLineParityDiagonalRequest(DefaultBiomes) });
	// The steep plane at 100 with the caves and the water (MakeSlopeCavesWaterRequest): the first chunk in which a cave
	// carved a voxel within the reach of the surface and the water fill flagged a voxel, on the CPU
	UVoxelBiomeConfiguration* WaterBiomes = VoxelGenerationTestRequests::MakeWaterParityBiomes();
	UVoxelCaveConfiguration* Caves = VoxelGenerationTestRequests::MakeCavesParityCaves();
	{
		FVoxelCPUNoiseGenerator SearchGenerator;
		SearchGenerator.Initialize();
		FVoxelNoiseGenerationRequest CavesWater;
		VoxelGenerationTestRequests::FSlopeCavesWaterCounts Counts;
		const bool bCavesWaterFound = VoxelGenerationTestRequests::MakeSlopeCavesWaterRequest(WaterBiomes, Caves, SearchGenerator, CavesWater, Counts);
		SearchGenerator.Shutdown();
		if (bCavesWaterFound)
		{
			AddInfo(FString::Printf(TEXT("caves_water: chunk (%d, %d, %d), water level %.0f: %d voxels a cave carved within %.2f voxels under the surface, %d water voxels, of %d"),
				CavesWater.ChunkCoord.X, CavesWater.ChunkCoord.Y, CavesWater.ChunkCoord.Z, CavesWater.WaterLevel, Counts.CarvedInReach,
				VOXELGEN_DENSITY_REACH_VOXELS, Counts.Water, Counts.Total));
			Cases.Add({ TEXT("caves_water"), CavesWater });
		}
		TestTrue(TEXT("caves_water: a chunk holds a voxel a cave carved within the reach of the surface and a water voxel"),
			bCavesWaterFound && Counts.CarvedInReach > 0 && Counts.Water > 0);
	}

	for (FCase& Case : Cases)
	{
		Case.Request.bSlopeCorrectedDensity = true;
	}

	// CPU with the flag against CPU without: each case exercises the divisor
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	for (const FCase& Case : Cases)
	{
		FVoxelNoiseGenerationRequest Without = Case.Request;
		Without.bSlopeCorrectedDensity = false;
		TArray<FVoxelData> With, Plain;
		CPUGenerator.GenerateChunkCPU(Case.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, Plain);
		const int32 Total = With.Num();
		int32 Changed = 0;
		for (int32 Index = 0; Index < With.Num() && Index < Plain.Num(); ++Index)
		{
			Changed += With[Index].Density != Plain[Index].Density ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), the flag changes the density of %d of %d voxels (%.2f %%)"), Case.Label,
			Case.Request.ChunkCoord.X, Case.Request.ChunkCoord.Y, Case.Request.ChunkCoord.Z, Changed, Total,
			Total > 0 ? 100.0 * Changed / Total : 0.0));
		TestTrue(FString::Printf(TEXT("%s: the CPU gives a chunk with and without the flag"), Case.Label), Total > 0 && Plain.Num() == Total);
		TestTrue(*FString::Printf(TEXT("%s: the flag changes the density of at least 1 %% of the voxels"), Case.Label), Changed * 100 >= Total);
	}
	CPUGenerator.Shutdown();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	// steep's material threshold: with biomes off the two generators' material bands under the surface differ at a voxel
	// size other than 100 (the CPU's FInfinitePlaneWorldMode::GetMaterialAtDepth at fixed depths of 100 and 400 uu, the
	// shader's GetMaterialForInfinitePlane at 1 and 4 voxel sizes; G363), so at 75 a few percent of the near-surface
	// voxels differ with the flag off as with it on. Its material(density==) threshold is one point under the flag-off
	// value (97.57 %), rounded down; steep100 checks the materials of the same terrain at the default threshold, and the
	// flag-off run below checks that the flag makes the agreement no worse.
	VoxelParityHarness::FParityThresholds SteepThresholds;
	SteepThresholds.MatWhenDensEq = 96.0f;
	bool bAllPass = true;
	TArray<float> SteepOn, SteepOff;
	for (const FCase& Case : Cases)
	{
		const bool bSteep = FCString::Strcmp(Case.Label, TEXT("steep")) == 0;
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Case.Request, *FString::Printf(TEXT("Slope density %s"), Case.Label),
			bSteep ? SteepThresholds : VoxelParityHarness::FParityThresholds(), { 0, 1, 2 }, bSteep ? &SteepOn : nullptr);
		if (bSteep)
		{
			// The same request with the flag off: the generators' existing material agreement at voxel size 75
			FVoxelNoiseGenerationRequest Off = Case.Request;
			Off.bSlopeCorrectedDensity = false;
			bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Off, TEXT("Slope density steep, flag off"),
				SteepThresholds, { 0, 1, 2 }, &SteepOff);
		}
	}
	// The flag does not make steep's material agreement worse: flag on within 0.25 points of flag off at each LOD
	TestEqual(TEXT("steep: material(density==) measured at 3 LODs with the flag on"), SteepOn.Num(), 3);
	TestEqual(TEXT("steep: material(density==) measured at 3 LODs with the flag off"), SteepOff.Num(), 3);
	for (int32 LOD = 0; LOD < SteepOn.Num() && LOD < SteepOff.Num(); ++LOD)
	{
		AddInfo(FString::Printf(TEXT("steep LOD%d: material(density==) %.2f %% with the flag, %.2f %% without"), LOD, SteepOn[LOD], SteepOff[LOD]));
		TestTrue(*FString::Printf(TEXT("steep LOD%d: the flag does not lower the material agreement by more than 0.25 points"), LOD),
			SteepOn[LOD] >= SteepOff[LOD] - 0.25f);
	}
	GPUGenerator.Shutdown();
	IslandBiomes->RemoveFromRoot();
	DefaultBiomes->RemoveFromRoot();
	WaterBiomes->RemoveFromRoot();
	Caves->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU parity with the steep-face density, across LOD 0/1/2"), bAllPass);
	return true;
}

namespace VoxelRelief3DParity
{
	/**
	 * A plane chunk's columns as the CPU generator builds them (FVoxelColumnHeights: the heights, the amplitudes).
	 * @param Request A plane request
	 * @param Out The columns
	 */
	static void BuildPlaneColumns(const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const FInfinitePlaneWorldMode Mode(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Out);
	}

	/**
	 * The masked case's chunk: the first chunk, X and Y -6 to 6, whose columns' relief amplitudes hold a 0 and the full
	 * amplitude (the region mask's 0 and 1), at the Z of the chunk that holds the median height of its columns with the
	 * relief.
	 * @param Base The plane request with the mask on
	 * @param OutRequest The request found
	 * @return Whether a chunk was found
	 */
	static bool FindMaskedChunk(const FVoxelNoiseGenerationRequest& Base, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const double ChunkWorldSize = Base.ChunkSize * Base.VoxelSize;
		for (int32 Y = -6; Y <= 6; ++Y)
		{
			for (int32 X = -6; X <= 6; ++X)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = FIntVector(X, Y, 0);
				FVoxelColumnHeights Columns;
				BuildPlaneColumns(Request, Columns);
				bool bZero = false;
				bool bFull = false;
				TArray<float> Heights;
				for (int32 Column = 0; Column < Columns.ReliefAmplitudes.Num(); ++Column)
				{
					const float Amplitude = Columns.ReliefAmplitudes[Column];
					bZero |= Amplitude == 0.0f;
					bFull |= Amplitude == Request.Relief3D.Amplitude;
					if (Amplitude > 0.0f)
					{
						Heights.Add(Columns.Heights[Column]);
					}
				}
				if (!bZero || !bFull || Heights.Num() == 0)
				{
					continue;
				}
				Heights.Sort();
				const double Median = Heights[Heights.Num() / 2];
				Request.ChunkCoord.Z = FMath::FloorToInt32((Median - Request.WorldOrigin.Z) / ChunkWorldSize);
				OutRequest = Request;
				return true;
			}
		}
		return false;
	}

	/**
	 * The chunk whose columns read both weights most: of every other chunk, X and Y -16 to 14, the one with the most
	 * columns where the region mask is strictly between 0 and 1 or the slope weight strictly between its floor and 1, and
	 * the relief has an amplitude, at the Z of the chunk that holds the median height of those columns.
	 * @param Base The plane request with the mask and the slope weight on
	 * @param OutRequest The request found
	 * @return Whether a chunk with at least 100 such columns was found
	 */
	static bool FindWeightedChunk(const FVoxelNoiseGenerationRequest& Base, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const double ChunkWorldSize = Base.ChunkSize * Base.VoxelSize;
		int32 Most = 99;
		for (int32 Y = -16; Y < 16; Y += 2)
		{
			for (int32 X = -16; X < 16; X += 2)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = FIntVector(X, Y, 0);
				FVoxelColumnHeights Columns;
				BuildPlaneColumns(Request, Columns);
				int32 Count = 0;
				TArray<float> Heights;
				for (int32 Column = 0; Column < Columns.HeightGradients.Num(); ++Column)
				{
					const FVector3f Offset((Column % Base.ChunkSize) * Base.VoxelSize, (Column / Base.ChunkSize) * Base.VoxelSize, 0.0f);
					const float Mask = FVoxelRelief3D::RegionMask(Request.Relief3D, Request.GetChunkWorldPosition(), Offset);
					const float Weight = FVoxelRelief3D::SlopeWeight(Request.Relief3D, Columns.HeightGradients[Column].Size());
					const bool bBetween = (Mask > 0.01f && Mask < 0.99f) || (Weight > Request.Relief3D.MinSlopeWeight + 0.01f && Weight < 0.99f);
					if (bBetween && Columns.ReliefAmplitudes[Column] > 0.0f)
					{
						++Count;
						Heights.Add(Columns.Heights[Column]);
					}
				}
				if (Count <= Most)
				{
					continue;
				}
				Most = Count;
				Heights.Sort();
				Request.ChunkCoord.Z = FMath::FloorToInt32((Heights[Heights.Num() / 2] - Request.WorldOrigin.Z) / ChunkWorldSize);
				OutRequest = Request;
			}
		}
		return Most >= 100;
	}

	/**
	 * The nearest chunk to a request's, X and Y within 3 chunks of it, whose keep table holds a column at 0 and one over
	 * 0.5, at the Z of the chunk that holds the median height of its columns with the relief (the valley's floor chunk keeps
	 * nothing: the floor's keep is 0 on every column).
	 * @param Base A plane request with the relief
	 * @param OutRequest The request found
	 * @return Whether a chunk was found
	 */
	static bool FindKeepChunk(const FVoxelNoiseGenerationRequest& Base, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const double ChunkWorldSize = Base.ChunkSize * Base.VoxelSize;
		for (int32 Ring = 0; Ring <= 3; ++Ring)
		{
			for (int32 DY = -Ring; DY <= Ring; ++DY)
			{
				for (int32 DX = -Ring; DX <= Ring; ++DX)
				{
					if (FMath::Max(FMath::Abs(DX), FMath::Abs(DY)) != Ring)
					{
						continue;
					}
					FVoxelNoiseGenerationRequest Request = Base;
					Request.ChunkCoord += FIntVector(DX, DY, 0);
					FVoxelChunkReliefColumns Keep;
					FVoxelChunkReliefColumns::Build(Request, Keep);
					bool bZero = false;
					bool bHigh = false;
					for (const float Weight : Keep.Keep)
					{
						bZero |= Weight == 0.0f;
						bHigh |= Weight > 0.5f;
					}
					if (!bZero || !bHigh)
					{
						continue;
					}
					FVoxelColumnHeights Columns;
					BuildPlaneColumns(Request, Columns);
					TArray<float> Heights;
					for (int32 Column = 0; Column < Columns.ReliefAmplitudes.Num(); ++Column)
					{
						if (Columns.ReliefAmplitudes[Column] > 0.0f)
						{
							Heights.Add(Columns.Heights[Column]);
						}
					}
					if (Heights.Num() == 0)
					{
						continue;
					}
					Heights.Sort();
					const double Median = Heights[Heights.Num() / 2];
					Request.ChunkCoord.Z = FMath::FloorToInt32((Median - Request.WorldOrigin.Z) / ChunkWorldSize);
					OutRequest = Request;
					return true;
				}
			}
		}
		return false;
	}
}

// The 3D relief on the GPU (Request.Relief3D, the terrain variety plan): in a column's band the density shader takes the
// relief's field over its gradient's length, the materials the depth under the relief's surface and the caves the depth
// under the lowest ground the relief can make (Relief3D.ush), as the CPU generator does (FVoxelRelief3D), at LOD 0/1/2
// with the harness's default thresholds. The cases: the material request's plane 1,000 km out at a voxel size of 75, the
// region mask's edge, a zone and a line, a zone of strength 0 (a POI with no pad), a valley's floor, a lake, the steep
// plane with caves and water, the island's edge, and the plane with a negative bias, a pull, a vertical scale and the
// slope weight at a voxel size of 100. Three block cases (T7a: the relief with the steep-face density off, "Relief blocks"
// with the region mask and the slope weight on, "Relief blocks lines" with a line and a valley through the chunk, "Relief
// blocks caves" with the cave layers, a cave entrance's tunnel and an underground depth) are held to no voxel more than 2
// density steps apart, no material difference and at most 8 voxels a chunk that differ in being solid; all take the biome
// blend (G363). A CPU run without the relief shows each case's relief changes at least 2 % of its voxels (non-vacuous); the
// zone and line, the strength-0 zone, the valley, the lake and the block lines cases' keep tables hold a column at 0 and
// one over 0.5; the cave layers and the tunnel each carve at least 50 voxels of the block caves case's chunk.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPURelief3DParityTest, "VoxelWorlds.Generation.GPUvsCPURelief3DParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPURelief3DParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	const FVoxelRelief3DParams Relief = Requests::MakeReliefPlane().Relief3D;
	// caves_slope's slope weight: from 0.3 at a slope of 0.3 to 1 at a slope of 1
	constexpr float CavesSlopeWeightStart = 0.3f;
	constexpr float CavesSlopeWeightFull = 1.0f;
	constexpr float CavesSlopeMinWeight = 0.3f;

	struct FCase
	{
		const TCHAR* Label;
		FVoxelNoiseGenerationRequest Request;
		/** The case's keep table must hold a column at 0 and one over 0.5 */
		bool bCheckKeep = false;
		/** A block world's case: no steep-face density, held to the block bound */
		bool bBlocks = false;
	};
	TArray<FCase> Cases;

	// plain: the material parity request (biomes, a height rule, an ore vein) 1,000 km out at a voxel size of 75
	Requests::FHeldRequest PlaneBiomes = Requests::MakePlaneBiomes();
	FVoxelNoiseGenerationRequest Plain = PlaneBiomes.Request;
	Plain.WorldOrigin = FVector(1000037.5, -1999887.5, 0.0);
	Plain.VoxelSize = 75.0f;
	Plain.Relief3D = Relief;
	Plain.Relief3D.bRegionMask = false;
	Plain.bSlopeCorrectedDensity = true;
	Cases.Add({ TEXT("plain"), Plain });

	// masked: the same with the region mask at a 6 km wavelength, on a chunk across the mask's edge
	{
		FVoxelNoiseGenerationRequest MaskBase = Plain;
		MaskBase.Relief3D.bRegionMask = true;
		MaskBase.Relief3D.MaskFrequency = 1.0f / 6000.0f;
		FVoxelNoiseGenerationRequest Masked;
		const bool bMaskedFound = VoxelRelief3DParity::FindMaskedChunk(MaskBase, Masked);
		TestTrue(TEXT("masked: a chunk's amplitudes hold a 0 and the full amplitude"), bMaskedFound);
		if (bMaskedFound)
		{
			AddInfo(FString::Printf(TEXT("masked: chunk (%d, %d, %d)"), Masked.ChunkCoord.X, Masked.ChunkCoord.Y, Masked.ChunkCoord.Z));
			Cases.Add({ TEXT("masked"), Masked });
		}
	}

	// zone_line: GPUvsCPULineParity's diagonal line on a grade, with the material request's zone at the same place on its
	// chunk (the chunk's origin corner)
	UVoxelBiomeConfiguration* DefaultBiomes = Requests::MakeDefaultParityBiomes();
	{
		FVoxelNoiseGenerationRequest ZoneLine = Requests::MakeLineParityDiagonalRequest(PlaneBiomes.Request.BiomeConfiguration);
		const FVector Corner = ZoneLine.GetChunkWorldPosition();
		ZoneLine.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(Corner.X, Corner.Y), 800.0f, 1200.0f, 500.0f, 1.0f));
		Cases.Add({ TEXT("zone_line"), ZoneLine, true });
	}

	// zone_no_pad: plain with a zone of strength 0 at its chunk's origin corner, as the POI plugin gives a POI with no pad on
	// a relief world: no height moves, the relief is kept off by the zone's profile
	{
		FVoxelNoiseGenerationRequest NoPad = Plain;
		const FVector Corner = NoPad.GetChunkWorldPosition();
		NoPad.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(Corner.X, Corner.Y), 800.0f, 1200.0f, 0.0f, 0.0f));
		Cases.Add({ TEXT("zone_no_pad"), NoPad, true });
	}

	// valley: GPUvsCPUValleyParity's "Valley floor 1" segment; its chunk keeps nothing (the floor's keep is 0 on every
	// column), so the nearest chunk with a column on the floor and one off it, at the height of its relief
	{
		const Requests::FValleyParityWorld ValleyWorld(DefaultBiomes);
		FVoxelNoiseGenerationRequest Floor;
		bool bValleyFound = Requests::MakeValleyParityFloorRequest(ValleyWorld, Floor);
		TestTrue(TEXT("valley: a valley's floor was found"), bValleyFound);
		FVoxelNoiseGenerationRequest Valley;
		if (bValleyFound)
		{
			Floor.Relief3D = Relief;
			Floor.bSlopeCorrectedDensity = true;
			bValleyFound = VoxelRelief3DParity::FindKeepChunk(Floor, Valley);
			TestTrue(TEXT("valley: a chunk beside the floor keeps the relief on part of its columns"), bValleyFound);
		}
		if (bValleyFound)
		{
			AddInfo(FString::Printf(TEXT("valley: the floor's chunk (%d, %d, %d), the case's (%d, %d, %d)"), Floor.ChunkCoord.X, Floor.ChunkCoord.Y,
				Floor.ChunkCoord.Z, Valley.ChunkCoord.X, Valley.ChunkCoord.Y, Valley.ChunkCoord.Z));
			Cases.Add({ TEXT("valley"), Valley, true });
		}
	}

	// lake: GPUvsCPUWaterBodiesParity's plane lake with the sea on
	UVoxelBiomeConfiguration* WaterBodiesBiomes = Requests::MakeWaterBodiesParityBiomes(false);
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	{
		TArray<int32> Tops;
		const double LakeLevel = Requests::MakeWaterBodiesParityLakeLevel(CPUGenerator, WaterBodiesBiomes, Tops);
		Cases.Add({ TEXT("lake"), Requests::MakeWaterBodiesParityLakeRequest(WaterBodiesBiomes, LakeLevel, Requests::MakeWaterBodiesParityFootprint()), true });
	}

	// caves_water: the steep plane at 100 with the caves and a water level through the chunk
	UVoxelBiomeConfiguration* WaterBiomes = Requests::MakeWaterParityBiomes();
	UVoxelCaveConfiguration* Caves = Requests::MakeCavesParityCaves();
	{
		FVoxelNoiseGenerationRequest CavesWater;
		Requests::FSlopeCavesWaterCounts Counts;
		const bool bCavesWaterFound = Requests::MakeSlopeCavesWaterRequest(WaterBiomes, Caves, CPUGenerator, CavesWater, Counts);
		TestTrue(TEXT("caves_water: a chunk with caves and water was found"), bCavesWaterFound);
		if (bCavesWaterFound)
		{
			Cases.Add({ TEXT("caves_water"), CavesWater });

			// caves_slope: the same chunk with the relief's slope weight, which varies over the chunk, so the caves read
			// the slope-weighted amplitude (ReliefCaveDepthVoxels) outside the band too
			FVoxelNoiseGenerationRequest CavesSlope = CavesWater;
			CavesSlope.Relief3D = Relief;
			CavesSlope.Relief3D.bSlopeWeight = true;
			CavesSlope.Relief3D.SlopeWeightStart = CavesSlopeWeightStart;
			CavesSlope.Relief3D.SlopeWeightFull = CavesSlopeWeightFull;
			CavesSlope.Relief3D.MinSlopeWeight = CavesSlopeMinWeight;
			CavesSlope.bSlopeCorrectedDensity = true;

			// The weight over the chunk's columns (the CPU's own amplitudes' input)
			FVoxelColumnHeights Columns;
			VoxelRelief3DParity::BuildPlaneColumns(CavesSlope, Columns);
			float MinSlope = TNumericLimits<float>::Max();
			float MaxSlope = 0.0f;
			float MinWeight = 1.0f;
			float MaxWeight = 0.0f;
			for (const FVector2f& Gradient : Columns.HeightGradients)
			{
				const float Slope = Gradient.Size();
				const float Weight = FVoxelRelief3D::SlopeWeight(CavesSlope.Relief3D, Slope);
				MinSlope = FMath::Min(MinSlope, Slope);
				MaxSlope = FMath::Max(MaxSlope, Slope);
				MinWeight = FMath::Min(MinWeight, Weight);
				MaxWeight = FMath::Max(MaxWeight, Weight);
			}
			AddInfo(FString::Printf(TEXT("caves_slope: %d columns, slope %.3f to %.3f, weight %.3f to %.3f"), Columns.HeightGradients.Num(),
				MinSlope, MaxSlope, MinWeight, MaxWeight));
			TestTrue(TEXT("caves_slope: a column's slope weight is under 0.9 and another's over 0.99"), MinWeight < 0.9f && MaxWeight > 0.99f);

			// The relief's cave depth changes the carve: the cave-carved voxels (solid without the caves, air with them)
			// against the same chunk with the relief off, and against it with the slope weight off. The carve moves only
			// where the cave depth crosses the caves' minimum depth, which the relief pushes down by up to 18 voxels (the
			// slope weight by up to 12.6 of them), so the first chunk from caves_water's down, at most 4 under it, where at
			// least 50 differ with the relief off and some with the slope weight off.
			auto Carved = [&CPUGenerator](const FVoxelNoiseGenerationRequest& Request, TArray<bool>& OutCarved)
			{
				FVoxelNoiseGenerationRequest NoCaves = Request;
				NoCaves.bEnableCaves = false;
				NoCaves.CaveConfiguration = nullptr;
				TArray<FVoxelData> With, Without;
				CPUGenerator.GenerateChunkCPU(Request, With);
				CPUGenerator.GenerateChunkCPU(NoCaves, Without);
				OutCarved.SetNumZeroed(With.Num());
				for (int32 Index = 0; Index < With.Num() && Index < Without.Num(); ++Index)
				{
					OutCarved[Index] = Without[Index].Density >= 127 && With[Index].Density < 127;
				}
			};
			auto CountDiffer = [](const TArray<bool>& A, const TArray<bool>& B)
			{
				int32 Differ = 0;
				for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
				{
					Differ += A[Index] != B[Index] ? 1 : 0;
				}
				return Differ;
			};
			int32 ReliefOffDiffer = 0;
			int32 SlopeOffDiffer = 0;
			const int32 CavesWaterZ = CavesWater.ChunkCoord.Z;
			for (int32 Down = 0; Down <= 4; ++Down)
			{
				CavesSlope.ChunkCoord.Z = CavesWaterZ - Down;
				FVoxelNoiseGenerationRequest Unweighted = CavesSlope;
				Unweighted.Relief3D.bSlopeWeight = false;
				FVoxelNoiseGenerationRequest NoRelief = CavesSlope;
				NoRelief.Relief3D = FVoxelRelief3DParams();
				TArray<bool> Weighted, Flat, Off;
				Carved(CavesSlope, Weighted);
				Carved(Unweighted, Flat);
				Carved(NoRelief, Off);
				int32 CarvedWeighted = 0;
				for (const bool bCarved : Weighted)
				{
					CarvedWeighted += bCarved ? 1 : 0;
				}
				ReliefOffDiffer = CountDiffer(Weighted, Off);
				SlopeOffDiffer = CountDiffer(Weighted, Flat);
				AddInfo(FString::Printf(TEXT("caves_slope: chunk (%d, %d, %d), %d cave-carved voxels; carved differently with the relief off: %d, with the slope weight off: %d"),
					CavesSlope.ChunkCoord.X, CavesSlope.ChunkCoord.Y, CavesSlope.ChunkCoord.Z, CarvedWeighted, ReliefOffDiffer, SlopeOffDiffer));
				if (ReliefOffDiffer >= 50 && SlopeOffDiffer > 0)
				{
					break;
				}
			}
			TestTrue(TEXT("caves_slope: the relief's cave depth changes at least 50 cave-carved voxels, and the slope weight some"),
				ReliefOffDiffer >= 50 && SlopeOffDiffer > 0);
			Cases.Add({ TEXT("caves_slope"), CavesSlope });
		}
	}

	// island: GPUvsCPUIslandBowlParity's first request, the falloff edge with continentalness
	UVoxelBiomeConfiguration* IslandBiomes = Requests::MakeIslandBowlParityBiomes();
	Cases.Add({ TEXT("island"), Requests::MakeIslandBowlParityRequest(IslandBiomes) });

	// shaped: plain with a negative bias, a pull, a vertical scale and the slope weight, at a voxel size of 100 and a
	// chunk of 16
	{
		FVoxelNoiseGenerationRequest Shaped = Plain;
		Shaped.VoxelSize = 100.0f;
		Shaped.ChunkSize = 16;
		Shaped.Relief3D.Bias = -0.5f;
		Shaped.Relief3D.AboveHeightPull = 2.0f;
		Shaped.Relief3D.VerticalScale = 2.0f;
		Shaped.Relief3D.bSlopeWeight = true;
		Cases.Add({ TEXT("shaped"), Shaped });
	}

	// Every case but plain's, masked's, shaped's and caves_slope's takes the relief plane's relief (the mask off: the
	// plane's own setting)
	for (FCase& Case : Cases)
	{
		if (FCString::Strcmp(Case.Label, TEXT("plain")) != 0 && FCString::Strcmp(Case.Label, TEXT("masked")) != 0
			&& FCString::Strcmp(Case.Label, TEXT("shaped")) != 0 && FCString::Strcmp(Case.Label, TEXT("caves_slope")) != 0)
		{
			Case.Request.Relief3D = Relief;
		}
		Case.Request.bSlopeCorrectedDensity = true;
	}

	// The three block cases (T7a): the relief with the steep-face density off, as a block world's request has it, so they are
	// added after the loop that turns the flag on. A voxel on the other side of the surface threshold there is a whole
	// block, so these are held to the block bound below rather than to the harness's defaults alone.
	{
		FVoxelNoiseGenerationRequest Base = Requests::MakeReliefBlockPlane();
		const FVoxelRelief3DSettings Defaults;
		Base.Relief3D.bRegionMask = true;
		// With the biome blend: without it the two generators' material bands differ at any voxel size but 100 (G363)
		Base.bEnableBiomes = true;
		Base.BiomeConfiguration = DefaultBiomes;
		Base.Relief3D.bSlopeWeight = true;
		Base.Relief3D.MinSlopeWeight = Defaults.MinSlopeWeight;
		FVoxelNoiseGenerationRequest Weighted;
		const bool bWeightedFound = VoxelRelief3DParity::FindWeightedChunk(Base, Weighted);
		TestTrue(TEXT("Relief blocks: a chunk where the region mask or the slope weight varies"), bWeightedFound);
		if (bWeightedFound)
		{
			Cases.Add({ TEXT("Relief blocks"), Weighted, false, true });
		}
	}
	{
		// A valley and a conditioning line through the chunk, so the gathers widened for the relief are read
		const Requests::FValleyParityWorld ValleyWorld(DefaultBiomes);
		FVoxelNoiseGenerationRequest Floor;
		bool bLinesFound = Requests::MakeValleyParityFloorRequest(ValleyWorld, Floor);
		FVoxelNoiseGenerationRequest Blocks;
		if (bLinesFound)
		{
			Floor.Relief3D = Relief;
			bLinesFound = VoxelRelief3DParity::FindKeepChunk(Floor, Blocks);
		}
		TestTrue(TEXT("Relief blocks lines: a chunk beside a valley floor"), bLinesFound);
		if (bLinesFound)
		{
			// Along the chunk's side whose columns the valley keeps the least relief on, so the line leaves the relief the
			// other side has; at the height of that side's middle column
			FVoxelColumnHeights Columns;
			VoxelRelief3DParity::BuildPlaneColumns(Blocks, Columns);
			FVoxelChunkReliefColumns ValleyKeep;
			FVoxelChunkReliefColumns::Build(Blocks, ValleyKeep);
			const int32 N = Blocks.ChunkSize;
			const FIntPoint SideStarts[4] = { FIntPoint(0, 0), FIntPoint(0, N - 1), FIntPoint(0, 0), FIntPoint(N - 1, 0) };
			const FIntPoint SideSteps[4] = { FIntPoint(1, 0), FIntPoint(1, 0), FIntPoint(0, 1), FIntPoint(0, 1) };
			int32 Side = 0;
			float Least = TNumericLimits<float>::Max();
			for (int32 Candidate = 0; Candidate < 4 && ValleyKeep.Keep.Num() == N * N; ++Candidate)
			{
				float Sum = 0.0f;
				for (int32 I = 0; I < N; ++I)
				{
					const FIntPoint Column = SideStarts[Candidate] + SideSteps[Candidate] * I;
					Sum += ValleyKeep.Keep[Column.X + Column.Y * N];
				}
				if (Sum < Least)
				{
					Least = Sum;
					Side = Candidate;
				}
			}
			const FIntPoint Middle = SideStarts[Side] + SideSteps[Side] * (N / 2);
			const float Target = Columns.Heights[Middle.X + Middle.Y * N];
			const FVector Corner = Blocks.GetChunkWorldPosition();
			const double Size = N * Blocks.VoxelSize;
			const FVector2D Start(Corner.X + SideStarts[Side].X * Blocks.VoxelSize, Corner.Y + SideStarts[Side].Y * Blocks.VoxelSize);
			FVoxelConditioningLineParams Params;
			Params.FalloffWidth = 300.0f;
			Params.Blend = EVoxelConditioningLineBlend::Level;
			Params.Id = 1;
			for (int32 Step = -1; Step <= 9; ++Step)
			{
				const double T = Step / 8.0;
				Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(Start.X + T * Size * SideSteps[Side].X,
					Start.Y + T * Size * SideSteps[Side].Y, 0.0), Target, 150.0f));
			}
			Blocks.Conditioning.Lines.Add(FVoxelConditioningLine::Make(Params));
			FVoxelChunkLineSegments LineList;
			FVoxelChunkLineSegments::Build(Blocks, LineList);
			FVoxelChunkValleySegments ValleyList;
			FVoxelChunkValleySegments::Build(Blocks, ValleyList);
			AddInfo(FString::Printf(TEXT("Relief blocks lines: %d line segments, %d valley segments"), LineList.Num(), ValleyList.Num()));
			TestTrue(TEXT("Relief blocks lines: the chunk takes the line and a valley"), LineList.Num() > 0 && ValleyList.Num() > 0);
			Cases.Add({ TEXT("Relief blocks lines"), Blocks, true, true });
		}
	}
	// Relief blocks caves: the entrance tests' relief world meshed as blocks with an underground depth of 200 m, so the
	// caves' depth under the relief, the entrances and the floor's flag are all in the shader's variant. The first chunk
	// along the tunnels near the origin that the relief changes, where the cave layers and the tunnel both carve. Held to
	// the end of the test: its request reads the world's biomes, caves and store.
	Requests::FHeldWorld CaveBlocksHeld = Requests::MakeEntranceReliefWorld();
	CaveBlocksHeld.Config->MeshingMode = EMeshingMode::Cubic;
	CaveBlocksHeld.Config->UndergroundDepth = 200.0f;
	const VoxelCaveEntranceParity::FEntranceWorld CaveBlocks(MoveTemp(CaveBlocksHeld));
	{
		constexpr int32 MinCarved = 50;
		constexpr int32 MaxTries = 48;
		TArray<VoxelCaveEntranceParity::FCellRef> Cells;
		if (CaveBlocks.Store.IsValid())
		{
			Cells = CaveBlocks.ComputeWindow(FIntPoint(-3, -3), 6);
		}
		TSet<FIntVector> Tried;
		bool bFound = false;
		for (const FVoxelCaveEntranceSite* Site : VoxelCaveEntranceParity::SitesOf(Cells, 2))
		{
			for (const FVector& Point : Site->Points)
			{
				const FIntVector Chunk = CaveBlocks.ChunkOf(Point);
				if (bFound || Tried.Num() >= MaxTries || Tried.Contains(Chunk))
				{
					continue;
				}
				Tried.Add(Chunk);
				const FVoxelNoiseGenerationRequest Request = CaveBlocks.MakeRequest(Chunk);
				// The tunnel alone, the cave layers alone and the relief alone, each against the chunk without it
				const VoxelCaveEntranceParity::FProbe Tunnel = VoxelCaveEntranceParity::Probe(CPUGenerator, Request);
				if (Tunnel.Carved < MinCarved)
				{
					continue;
				}
				FVoxelNoiseGenerationRequest NoCaves = Request;
				NoCaves.CaveEntrances = nullptr;
				NoCaves.bEnableCaves = false;
				NoCaves.CaveConfiguration = nullptr;
				FVoxelNoiseGenerationRequest NoRelief = Request;
				NoRelief.Relief3D = FVoxelRelief3DParams();
				TArray<FVoxelData> Uncarved, OnHeight;
				CPUGenerator.GenerateChunkCPU(NoCaves, Uncarved);
				CPUGenerator.GenerateChunkCPU(NoRelief, OnHeight);
				int32 LayersCarved = 0;
				int32 ReliefChanged = 0;
				for (int32 Index = 0; Index < Uncarved.Num() && Index < OnHeight.Num() && Index < Tunnel.With.Num(); ++Index)
				{
					LayersCarved += Uncarved[Index].IsSolid() && !Tunnel.Without[Index].IsSolid() ? 1 : 0;
					ReliefChanged += Tunnel.With[Index].Density != OnHeight[Index].Density ? 1 : 0;
				}
				if (LayersCarved < MinCarved || ReliefChanged * 50 < Tunnel.With.Num())
				{
					continue;
				}
				AddInfo(FString::Printf(TEXT("Relief blocks caves: chunk (%d, %d, %d), the tunnel chunk tried as number %d; the cave layers carve %d voxels, the tunnel %d more"),
					Chunk.X, Chunk.Y, Chunk.Z, Tried.Num(), LayersCarved, Tunnel.Carved));
				TestTrue(TEXT("Relief blocks caves: the request has the relief, the caves, the entrances and the floor, and no steep-face density"),
					Request.Relief3D.bEnabled && Request.bEnableCaves && Request.CaveEntrances.IsValid() && Request.bCaveFloor && !Request.bSlopeCorrectedDensity);
				Cases.Add({ TEXT("Relief blocks caves"), Request, false, true });
				bFound = true;
			}
		}
		TestTrue(TEXT("Relief blocks caves: a chunk the relief changes, carved by the cave layers and by a tunnel"), bFound);
	}

	// CPU with the relief against CPU without it (T1's flag alone; for the block cases neither flag nor relief): the
	// case exercises the term; the keep tables
	for (const FCase& Case : Cases)
	{
		const TCHAR* Label = Case.Label;
		FVoxelNoiseGenerationRequest Without = Case.Request;
		Without.Relief3D = FVoxelRelief3DParams();
		TArray<FVoxelData> With, FlagAlone;
		CPUGenerator.GenerateChunkCPU(Case.Request, With);
		CPUGenerator.GenerateChunkCPU(Without, FlagAlone);
		const int32 Total = With.Num();
		int32 Changed = 0;
		for (int32 Index = 0; Index < With.Num() && Index < FlagAlone.Num(); ++Index)
		{
			Changed += With[Index].Density != FlagAlone[Index].Density ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), the relief changes the density of %d of %d voxels (%.2f %%)"), Label,
			Case.Request.ChunkCoord.X, Case.Request.ChunkCoord.Y, Case.Request.ChunkCoord.Z, Changed, Total,
			Total > 0 ? 100.0 * Changed / Total : 0.0));
		TestTrue(FString::Printf(TEXT("%s: the CPU gives a chunk with and without the relief"), Label), Total > 0 && FlagAlone.Num() == Total);
		TestTrue(*FString::Printf(TEXT("%s: the relief changes the density of at least 2 %% of the voxels"), Label), Changed * 50 >= Total);
		if (Case.bCheckKeep)
		{
			FVoxelChunkReliefColumns Keep;
			FVoxelChunkReliefColumns::Build(Case.Request, Keep);
			bool bZero = false;
			bool bHigh = false;
			for (const float Weight : Keep.Keep)
			{
				bZero |= Weight == 0.0f;
				bHigh |= Weight > 0.5f;
			}
			AddInfo(FString::Printf(TEXT("%s: %d keep weights, a column at 0: %d, a column over 0.5: %d"), Label, Keep.Keep.Num(), bZero ? 1 : 0, bHigh ? 1 : 0));
			TestTrue(*FString::Printf(TEXT("%s: the chunk's keep table has a column at 0 and a column over 0.5"), Label), bZero && bHigh);
		}
	}
	CPUGenerator.Shutdown();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	bool bAllPass = true;
	for (const FCase& Case : Cases)
	{
		if (!Case.bBlocks)
		{
			bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Case.Request, *FString::Printf(TEXT("Relief3D %s"), Case.Label),
				VoxelParityHarness::FParityThresholds(), { 0, 1, 2 });
			continue;
		}
		// A block world (D435): no voxel more than 2 density steps apart, no material difference, and the voxels solid on
		// one generator and air on the other, each a block one machine has and the other has not, counted: 8 a chunk at most
		VoxelParityHarness::FParityThresholds Thresholds;
		Thresholds.DensityClose = 100.0f;
		Thresholds.Mat = 100.0f;
		Thresholds.MatWhenDensEq = 100.0f;
		const auto CountSolidity = [this, &Case](int32 LOD, const TArray<FVoxelData>& CPUData, const TArray<FVoxelData>& GPUData)
		{
			int32 Differ = 0;
			for (int32 Index = 0; Index < CPUData.Num() && Index < GPUData.Num(); ++Index)
			{
				Differ += (CPUData[Index].Density >= VOXEL_SURFACE_THRESHOLD) != (GPUData[Index].Density >= VOXEL_SURFACE_THRESHOLD) ? 1 : 0;
			}
			AddInfo(FString::Printf(TEXT("%s LOD%d: %d voxels solid on one generator and air on the other"), Case.Label, LOD, Differ));
			if (Differ > 8)
			{
				AddError(FString::Printf(TEXT("%s LOD%d: %d voxels differ in being solid, over 8 a chunk"), Case.Label, LOD, Differ));
				return false;
			}
			return true;
		};
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Case.Request, *FString::Printf(TEXT("Relief3D %s"), Case.Label),
			Thresholds, { 0, 1, 2 }, nullptr, nullptr, CountSolidity);
	}
	GPUGenerator.Shutdown();
	DefaultBiomes->RemoveFromRoot();
	WaterBodiesBiomes->RemoveFromRoot();
	WaterBiomes->RemoveFromRoot();
	Caves->RemoveFromRoot();
	IslandBiomes->RemoveFromRoot();
	TestTrue(TEXT("GPU==CPU parity with the 3D relief, across LOD 0/1/2"), bAllPass);
	return true;
}

namespace VoxelTerrainRegionsParity
{
	/** The settings a case turns on, each a flag of the biome configuration */
	struct FSettings
	{
		/** bFineContinentalnessCurves */
		bool bFine = false;
		/** bEnableErosion */
		bool bErosion = false;
		/** bEnableNoiseShape */
		bool bShape = false;
	};

	/**
	 * A case: its label, its request, the biome configuration whose settings the case turns on, those settings, whether
	 * its chunk may be moved in Z to one its settings change more, and the distinct biomes its chunk must hold
	 */
	struct FCase
	{
		const TCHAR* Label;
		FVoxelNoiseGenerationRequest Request;
		UVoxelBiomeConfiguration* Biomes;
		FSettings Settings;
		/** The chunk was chosen for other settings: it may be moved up to two chunks in Z (else the case fails instead) */
		bool bMayMoveInZ = false;
		/** The distinct dominant biomes the CPU writes in the chunk at LOD 0, at least (0: not checked) */
		int32 MinBiomes = 0;
		/** Every setting off: the case holds the GPU's off path (its crc line against the record), not a setting's effect */
		bool bOffPath = false;
	};

	/**
	 * Turns a configuration's settings on or off (only those named) and bakes its curves and its GPU data again.
	 * @param Biomes The configuration
	 * @param Settings The settings to set
	 * @param bOn Whether they are on
	 */
	static void SetSettings(UVoxelBiomeConfiguration* Biomes, const FSettings& Settings, bool bOn)
	{
		if (Settings.bFine)
		{
			Biomes->bFineContinentalnessCurves = bOn;
		}
		if (Settings.bErosion)
		{
			Biomes->bEnableErosion = bOn;
		}
		if (Settings.bShape)
		{
			Biomes->bEnableNoiseShape = bOn;
		}
		Biomes->RebuildBakedCurves();
		Biomes->BuildGpuData();
	}

	/**
	 * Turns a configuration's fine bake on or off and bakes its curves and its GPU data again.
	 * @param Biomes The configuration
	 * @param bFine The flag
	 */
	static void SetFine(UVoxelBiomeConfiguration* Biomes, bool bFine)
	{
		FSettings Fine;
		Fine.bFine = true;
		SetSettings(Biomes, Fine, bFine);
	}

	/**
	 * The voxels a case's settings change on the CPU over a request's chunks at LOD 0, 1 and 2 (the chunks the parity
	 * runs over): the request with the settings on against the same with them off. Leaves the settings on.
	 * @param CPUGenerator An initialized CPU generator
	 * @param Case The case
	 * @return The voxels that differ in density, material, biome or metadata
	 */
	static int32 CountChanged(FVoxelCPUNoiseGenerator& CPUGenerator, const FCase& Case)
	{
		int32 Changed = 0;
		for (const int32 LOD : { 0, 1, 2 })
		{
			FVoxelNoiseGenerationRequest Request = Case.Request;
			Request.LODLevel = LOD;
			TArray<FVoxelData> On, Off;
			SetSettings(Case.Biomes, Case.Settings, true);
			CPUGenerator.GenerateChunkCPU(Request, On);
			SetSettings(Case.Biomes, Case.Settings, false);
			CPUGenerator.GenerateChunkCPU(Request, Off);
			SetSettings(Case.Biomes, Case.Settings, true);
			if (On.Num() != Off.Num())
			{
				return 0;
			}
			for (int32 Index = 0; Index < On.Num(); ++Index)
			{
				const FVoxelData& A = On[Index];
				const FVoxelData& B = Off[Index];
				Changed += (A.Density != B.Density || A.MaterialID != B.MaterialID || A.BiomeID != B.BiomeID || A.Metadata != B.Metadata) ? 1 : 0;
			}
		}
		return Changed;
	}

	/**
	 * A plane case at the chunk where its settings move the height (VoxelGenerationTestRequests::FindRegionsChunk), its
	 * settings left on.
	 * @param Test The test, for the assertion that a chunk was found
	 * @param Label The case's label
	 * @param Base The plane's request with the biomes (its X and Y the search's start)
	 * @param Settings The settings the case turns on (on in the configuration when called)
	 * @param OutCases The cases, the new one added when a chunk was found
	 */
	static void AddPlaneCase(FAutomationTestBase& Test, const TCHAR* Label, const FVoxelNoiseGenerationRequest& Base, const FSettings& Settings,
		TArray<FCase>& OutCases)
	{
		UVoxelBiomeConfiguration* Biomes = Base.BiomeConfiguration;
		SetSettings(Biomes, Settings, true);
		const FVoxelBiomeSnapshot On = FVoxelBiomeSnapshot::FromConfig(Biomes);
		SetSettings(Biomes, Settings, false);
		const FVoxelBiomeSnapshot Off = FVoxelBiomeSnapshot::FromConfig(Biomes);
		SetSettings(Biomes, Settings, true);
		FVoxelNoiseGenerationRequest Request;
		const bool bFound = VoxelGenerationTestRequests::FindRegionsChunk(Base, On, Off, Request);
		Test.TestTrue(*FString::Printf(TEXT("%s: a chunk where the setting moves the height"), Label), bFound);
		if (bFound)
		{
			OutCases.Add({ Label, Request, Biomes, Settings });
		}
	}

	/**
	 * The fine plane's chunk: the first chunk, in rings of X and Y out to 8 from (0, 0), with at least 8 columns whose
	 * heights with the fine bake and with the 32-sample bake differ by more than a voxel, at the Z of the chunk that holds
	 * the median of those columns' midpoints.
	 * @param Base The fine plane's request, its configuration's fine bake on
	 * @param OutRequest The request found
	 * @return Whether a chunk was found
	 */
	static bool FindFinePlaneChunk(const FVoxelNoiseGenerationRequest& Base, FVoxelNoiseGenerationRequest& OutRequest)
	{
		const FVoxelBiomeSnapshot Fine = FVoxelBiomeSnapshot::FromConfig(Base.BiomeConfiguration);
		FVoxelBiomeSnapshot Coarse = Fine;
		FVoxelCurveBake::Bake(Base.BiomeConfiguration->ContinentalnessHeightCurve, UVoxelBiomeConfiguration::CONTINENTALNESS_CURVE_SAMPLE_COUNT, 0.0f, Coarse.BakedHeightCurve);
		FVoxelCurveBake::Bake(Base.BiomeConfiguration->ContinentalnessHeightScaleCurve, UVoxelBiomeConfiguration::CONTINENTALNESS_CURVE_SAMPLE_COUNT, 1.0f, Coarse.BakedHeightScaleCurve);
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
					TArray<float> Midpoints;
					for (int32 VY = 0; VY < Base.ChunkSize; ++VY)
					{
						for (int32 VX = 0; VX < Base.ChunkSize; ++VX)
						{
							const float X = static_cast<float>(Base.WorldOrigin.X + (DX * Base.ChunkSize + VX) * Base.VoxelSize);
							const float Y = static_cast<float>(Base.WorldOrigin.Y + (DY * Base.ChunkSize + VY) * Base.VoxelSize);
							const float HeightFine = FInfinitePlaneWorldMode::SampleTerrainHeight(X, Y, Terrain, Base.NoiseParams, &Fine);
							const float HeightCoarse = FInfinitePlaneWorldMode::SampleTerrainHeight(X, Y, Terrain, Base.NoiseParams, &Coarse);
							if (FMath::Abs(HeightFine - HeightCoarse) > Base.VoxelSize)
							{
								Midpoints.Add(0.5f * (HeightFine + HeightCoarse));
							}
						}
					}
					if (Midpoints.Num() < 8)
					{
						continue;
					}
					Midpoints.Sort();
					FVoxelNoiseGenerationRequest Request = Base;
					Request.ChunkCoord = FIntVector(DX, DY,
						FMath::FloorToInt32((Midpoints[Midpoints.Num() / 2] - Base.WorldOrigin.Z) / ChunkWorldSize));
					OutRequest = Request;
					return true;
				}
			}
		}
		return false;
	}

	/**
	 * GPUvsCPUSphericalParity's planet with its continentalness height curve a step 0.01 wide at the equator's
	 * continentalness, 300 under and over the curve's value there, and the fine bake on; the request is the surface chunk
	 * at the equator.
	 * @param Test The test, for the information line
	 * @param Label The case's label
	 * @param PlanetBiomes The planet's biomes (MakeSphericalParityBiomes), given the step and the fine bake
	 * @param Planet The planet (MakeSphericalParityWorld of PlanetBiomes)
	 * @return The request
	 */
	static FVoxelNoiseGenerationRequest MakeFinePlanetRequest(FAutomationTestBase& Test, const TCHAR* Label, UVoxelBiomeConfiguration* PlanetBiomes,
		const UVoxelWorldConfiguration* Planet)
	{
		const FVector Direction(1.0, 0.0, 0.0);
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(PlanetBiomes);
		float Continentalness = 0.0f;
		FSphericalPlanetWorldMode::ComputeEffectiveTerrainParams(Direction, Planet->WorldRadius,
			FVoxelWorldModeFactory::MakePlanetTerrainParams(*Planet), Planet->NoiseParams, &Snapshot, Continentalness);
		float Offset = 0.0f;
		float ScaleMult = 1.0f;
		Snapshot.GetContinentalnessTerrainParams(Continentalness, Offset, ScaleMult);
		VoxelGenerationTestRequests::SetContinentalnessStep(PlanetBiomes, Continentalness - 0.005f, Continentalness + 0.005f, Offset - 300.0f, Offset + 300.0f);
		SetFine(PlanetBiomes, true);
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Planet);
		const FVector Origin = Planet->WorldOrigin;
		const FVector Surface = Mode->GetSurfacePoint(Origin + Direction * Planet->WorldRadius, Planet->NoiseParams).Position;
		const FVector Local = (Surface - Origin) / (Planet->ChunkSize * Planet->VoxelSize);
		const FIntVector Chunk(FMath::FloorToInt(Local.X), FMath::FloorToInt(Local.Y), FMath::FloorToInt(Local.Z));
		Test.AddInfo(FString::Printf(TEXT("%s: continentalness %.4f at the equator, the step %.0f to %.0f, chunk (%d, %d, %d)"),
			Label, Continentalness, Offset - 300.0f, Offset + 300.0f, Chunk.X, Chunk.Y, Chunk.Z));
		return VoxelGenerationTestRequests::MakeWorldRequest(*Planet, Chunk);
	}

	/**
	 * The distinct dominant biomes the CPU writes in a request's chunk.
	 * @param CPUGenerator An initialized CPU generator
	 * @param Request The request
	 * @return The number of distinct BiomeIDs over the chunk's voxels (0 when the chunk could not be generated)
	 */
	static int32 CountBiomes(FVoxelCPUNoiseGenerator& CPUGenerator, const FVoxelNoiseGenerationRequest& Request)
	{
		TArray<FVoxelData> Voxels;
		if (!CPUGenerator.GenerateChunkCPU(Request, Voxels))
		{
			return 0;
		}
		TSet<uint8> Seen;
		for (const FVoxelData& Voxel : Voxels)
		{
			Seen.Add(Voxel.BiomeID);
		}
		return Seen.Num();
	}
}

// The fine bake of the continentalness curves on the GPU (UVoxelBiomeConfiguration::bFineContinentalnessCurves): with it
// the density shader reads the two curves from the curve tables (TerrainRegions.ush) at 256 samples, as the CPU reads its
// 256-sample arrays, at LOD 0/1/2 with the harness's default thresholds. The cases: fine_plane, the steep plane with an
// equalised continentalness at frequency 0.0008 and a height curve that steps from 0 to 8,000 between 0.30 and 0.31, at a
// chunk where the two bakes give other heights; fine_island, GPUvsCPUIslandBowlParity's first request with the flag;
// fine_planet, GPUvsCPUSphericalParity's planet (without its caves) at the equator's surface chunk, its height curve a
// step 0.01 wide at the continentalness there, 300 under and over the curve's value.
// The erosion field and the noise shape on the GPU (GpuHeightmapHeightAt, TerrainRegions.ush), each case's biomes with
// VoxelGenerationTestRequests::ApplyRegionsSettings' field (frequency 0.0008, equalised), banded shape weight and four
// terraces: scale (the height scale curve alone), ridge (the default ridge curve alone), terraces (the shape with the
// field off), weight_band (the shape under the banded weight), all (every setting with the fine bake), island
// (fine_island's request), valleys (the valley side chunk), relief (the relief plane: the neighbours'
// heights) and far (all, 10 km and 20 km out); the plane cases at a chunk where the settings move the height.
// A biome's range of the erosion field: biome_range (three biomes, one to a part of the field, each with its own surface
// material: the blend's erosion gate; its chunk holds at least two of them), ridged_world (the steep plane with its own
// noise ridged and the erosion field on: both forms on the turned gradient table, D235; a CPU run with the noise plain
// shows the ridged noise changes at least 100 voxels) and planet_ignores (fine_planet's planet
// with the erosion field, the noise shape and erosion ranges no planet column is in: the planet ignores all three, the
// CPU's voxels equal those without the field and the shape).
// The off path: off_demo_a to _f (VoxelDemo's terrain built in code, VoxelGenerationTestRequests::MakeDemoTerrainWorld,
// every setting off, at six of its chunks): their GPU crc lines are the base's, so a change of the off path's code
// generation (a rounding in the height) differs from the record.
// A CPU run without each case's settings shows they change at least 100 voxels over its chunks (non-vacuous); the off
// path's cases have no setting and are not checked so.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGPUvsCPUTerrainRegionsParityTest, "VoxelWorlds.Generation.GPUvsCPUTerrainRegionsParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGPUvsCPUTerrainRegionsParityTest::RunTest(const FString& Parameters)
{
	if (GUsingNullRHI) { AddInfo(TEXT("Skipped: GPU test requires a real RHI (run without -nullrhi)")); return true; }

	namespace Requests = VoxelGenerationTestRequests;
	using namespace VoxelTerrainRegionsParity;
	TArray<FCase> Cases;
	TArray<UObject*> Rooted;
	FSettings Fine;
	Fine.bFine = true;

	// fine_plane
	UVoxelBiomeConfiguration* PlaneBiomes = Requests::MakeFinePlaneBiomes();
	SetFine(PlaneBiomes, true);
	{
		FVoxelNoiseGenerationRequest Plane;
		const bool bFound = FindFinePlaneChunk(Requests::MakeFinePlaneRequest(PlaneBiomes), Plane);
		TestTrue(TEXT("fine_plane: a chunk where the two bakes give other heights"), bFound);
		if (bFound)
		{
			Cases.Add({ TEXT("fine_plane"), Plane, PlaneBiomes, Fine });
		}
	}

	// fine_island
	UVoxelBiomeConfiguration* IslandBiomes = Requests::MakeIslandBowlParityBiomes();
	SetFine(IslandBiomes, true);
	Cases.Add({ TEXT("fine_island"), Requests::MakeIslandBowlParityRequest(IslandBiomes), IslandBiomes, Fine });

	// fine_planet: the step at the equator's continentalness, then the surface chunk there with the step
	UVoxelBiomeConfiguration* PlanetBiomes = Requests::MakeSphericalParityBiomes();
	UVoxelWorldConfiguration* Planet = Requests::MakeSphericalParityWorld(PlanetBiomes);
	Cases.Add({ TEXT("fine_planet"), MakeFinePlanetRequest(*this, TEXT("fine_planet"), PlanetBiomes, Planet), PlanetBiomes, Fine });

	// The erosion field and the noise shape (each case's biomes: Requests::ApplyRegionsSettings' field, banded shape
	// weight and four terraces; the settings named are turned on, the others stay off)
	FSettings Erosion;
	Erosion.bErosion = true;
	FSettings Shape;
	Shape.bShape = true;
	FSettings ErosionShape;
	ErosionShape.bErosion = true;
	ErosionShape.bShape = true;
	FSettings All = ErosionShape;
	All.bFine = true;
	auto RegionsBiomes = [&Rooted]()
	{
		UVoxelBiomeConfiguration* Biomes = Requests::MakeRegionsBiomes();
		Rooted.Add(Biomes);
		return Biomes;
	};
	// The steep plane with the biome blend on: the legacy depth material (biomes off) puts its bands at 100 and 400 uu on
	// the CPU and at one and four voxels on the GPU, which differ at the plane's 75 uu voxels
	auto SteepPlaneWith = [](UVoxelBiomeConfiguration* Biomes)
	{
		FVoxelNoiseGenerationRequest Request = Requests::MakeSteepPlane();
		Request.bEnableBiomes = true;
		Request.BiomeConfiguration = Biomes;
		return Request;
	};

	// scale: the height scale curve alone (the ridge constant 0)
	{
		UVoxelBiomeConfiguration* Biomes = RegionsBiomes();
		Requests::SetLinearCurveKeys(Biomes->ErosionRidgeCurve, { { -1.0f, 0.0f }, { 1.0f, 0.0f } });
		AddPlaneCase(*this, TEXT("scale"), SteepPlaneWith(Biomes), Erosion, Cases);
	}
	// ridge: the ridge curve alone, its default (the height scale constant 1)
	{
		UVoxelBiomeConfiguration* Biomes = RegionsBiomes();
		Requests::SetLinearCurveKeys(Biomes->ErosionHeightScaleCurve, { { -1.0f, 1.0f }, { 1.0f, 1.0f } });
		AddPlaneCase(*this, TEXT("ridge"), SteepPlaneWith(Biomes), Erosion, Cases);
	}
	// terraces: the noise shape on, the erosion field off (the whole curve everywhere)
	AddPlaneCase(*this, TEXT("terraces"), SteepPlaneWith(RegionsBiomes()), Shape, Cases);
	// weight_band: the shape weighted by the banded weight; the height scale constant 1 and the ridge constant 0
	{
		UVoxelBiomeConfiguration* Biomes = RegionsBiomes();
		Requests::SetLinearCurveKeys(Biomes->ErosionHeightScaleCurve, { { -1.0f, 1.0f }, { 1.0f, 1.0f } });
		Requests::SetLinearCurveKeys(Biomes->ErosionRidgeCurve, { { -1.0f, 0.0f }, { 1.0f, 0.0f } });
		AddPlaneCase(*this, TEXT("weight_band"), SteepPlaneWith(Biomes), ErosionShape, Cases);
	}
	// all: every setting with the fine continentalness bake (the digest's "regions")
	{
		bool bFound = false;
		UVoxelBiomeConfiguration* Biomes = Requests::MakeAllRegionsBiomes();
		Rooted.Add(Biomes);
		const FVoxelNoiseGenerationRequest Request = Requests::MakeAllRegionsRequest(Biomes, FVector::ZeroVector, bFound);
		TestTrue(TEXT("all: a chunk where the settings move the height"), bFound);
		if (bFound)
		{
			Cases.Add({ TEXT("all"), Request, Biomes, All });
		}
	}
	// island: GPUvsCPUIslandBowlParity's first request (continentalness and the biome blend on), erosion and the shape on
	{
		UVoxelBiomeConfiguration* Biomes = Requests::MakeIslandBowlParityBiomes();
		Rooted.Add(Biomes);
		Requests::ApplyRegionsSettings(Biomes);
		SetSettings(Biomes, ErosionShape, true);
		Cases.Add({ TEXT("island"), Requests::MakeIslandBowlParityRequest(Biomes), Biomes, ErosionShape, /*bMayMoveInZ*/ true });
	}
	// valleys: GPUvsCPUSlopeDensityParity's valley side chunk, where the carve blends the natural height into the floor's
	// (on the floor itself the floor's height replaces the natural one, so the settings change nothing there); the network
	// is traced over the height without the settings and carved into the height with them. Erosion and the shape on.
	{
		UVoxelBiomeConfiguration* Biomes = Requests::MakeDefaultParityBiomes();
		Rooted.Add(Biomes);
		Requests::ApplyRegionsSettings(Biomes);
		const Requests::FValleyParityWorld World(Biomes);
		FVoxelNoiseGenerationRequest Request;
		const bool bFound = Requests::MakeValleyParitySideRequest(World, Request);
		TestTrue(TEXT("valleys: the valley side site is found"), bFound);
		SetSettings(Biomes, ErosionShape, true);
		if (bFound)
		{
			Cases.Add({ TEXT("valleys"), Request, Biomes, ErosionShape, /*bMayMoveInZ*/ true });
		}
	}
	// relief: MakeReliefPlane()'s 3D relief (the steep-face density, the neighbours' heights), erosion and the shape on,
	// with the biome blend on as the other steep-plane cases (the legacy depth material differs between the two at 75 uu)
	{
		FVoxelNoiseGenerationRequest Base = Requests::MakeReliefPlane();
		Base.bEnableBiomes = true;
		Base.BiomeConfiguration = RegionsBiomes();
		AddPlaneCase(*this, TEXT("relief"), Base, ErosionShape, Cases);
	}
	// far: "all" on a grid origin 10 km and 20 km out
	{
		bool bFound = false;
		UVoxelBiomeConfiguration* Biomes = Requests::MakeAllRegionsBiomes();
		Rooted.Add(Biomes);
		const FVoxelNoiseGenerationRequest Request = Requests::MakeAllRegionsRequest(Biomes, FVector(1000037.5, -1999887.5, 0.0), bFound);
		TestTrue(TEXT("far: a chunk where the settings move the height"), bFound);
		if (bFound)
		{
			Cases.Add({ TEXT("far"), Request, Biomes, All });
		}
	}
	// biome_range: three biomes, one to a part of the erosion field, each with its own surface material
	// (Requests::SetErosionRangeBiomes), on the steep plane with the erosion field on: the biome blend's erosion gate
	{
		UVoxelBiomeConfiguration* Biomes = RegionsBiomes();
		Requests::SetErosionRangeBiomes(Biomes);
		AddPlaneCase(*this, TEXT("biome_range"), SteepPlaneWith(Biomes), Erosion, Cases);
		if (Cases.Num() > 0 && FCString::Strcmp(Cases.Last().Label, TEXT("biome_range")) == 0)
		{
			Cases.Last().MinBiomes = 2;
		}
	}
	// ridged_world: the steep plane with its own noise ridged (D235: both forms on the turned table, form 0 by the uploaded
	// mode) and the erosion field on
	int32 RidgedWorldIndex = INDEX_NONE;
	{
		FVoxelNoiseGenerationRequest Base = SteepPlaneWith(RegionsBiomes());
		Base.NoiseParams.bRidged = true;
		AddPlaneCase(*this, TEXT("ridged_world"), Base, Erosion, Cases);
		if (Cases.Num() > 0 && FCString::Strcmp(Cases.Last().Label, TEXT("ridged_world")) == 0)
		{
			RidgedWorldIndex = Cases.Num() - 1;
		}
	}
	// planet_ignores: fine_planet's planet with the erosion field and the noise shape on in its biome configuration and
	// every biome's erosion range (0.5, 1), which the erosion at a planet's columns (none, so 0) is outside of: a planet
	// ignores both, on the CPU and on the GPU. The fine bake is on as well, so the case's settings change voxels; the
	// CPU's voxels with the erosion field and the shape are checked against the same planet's without them below.
	FSettings PlanetAll = ErosionShape;
	PlanetAll.bFine = true;
	int32 PlanetIgnoresIndex = INDEX_NONE;
	UVoxelBiomeConfiguration* IgnoringBiomes = Requests::MakeSphericalParityBiomes();
	Rooted.Add(IgnoringBiomes);
	{
		for (FBiomeDefinition& Biome : IgnoringBiomes->Biomes)
		{
			Biome.ErosionRange = FVector2D(0.5, 1.0);
		}
		Requests::ApplyRegionsSettings(IgnoringBiomes);
		UVoxelWorldConfiguration* IgnoringPlanet = Requests::MakeSphericalParityWorld(IgnoringBiomes);
		Rooted.Add(IgnoringPlanet);
		const FVoxelNoiseGenerationRequest Request = MakeFinePlanetRequest(*this, TEXT("planet_ignores"), IgnoringBiomes, IgnoringPlanet);
		SetSettings(IgnoringBiomes, PlanetAll, true);
		PlanetIgnoresIndex = Cases.Add({ TEXT("planet_ignores"), Request, IgnoringBiomes, PlanetAll });
	}

	// off_demo_a to _f: VoxelDemo's terrain (Requests::MakeDemoTerrainWorld, no asset) with every setting off, at six of
	// its chunks whose heights showed a rounding change in the GPU's height step when the region terms' code sat on the
	// off path (a to c with one form of it, d to f with others). The off path is the density shader's variant without the
	// terms, the base's code: their GPU crc lines are the record's, so a change of the off path's code generation shows.
	UVoxelBiomeConfiguration* DemoBiomes = nullptr;
	UVoxelWorldConfiguration* DemoWorld = Requests::MakeDemoTerrainWorld(DemoBiomes);
	Rooted.Add(DemoBiomes);
	Rooted.Add(DemoWorld);
	{
		const FSettings Off;
		const TCHAR* Labels[] = { TEXT("off_demo_a"), TEXT("off_demo_b"), TEXT("off_demo_c"), TEXT("off_demo_d"), TEXT("off_demo_e"),
			TEXT("off_demo_f") };
		const FIntVector Chunks[] = { FIntVector(-5, -11, -1), FIntVector(-4, -10, -1), FIntVector(-5, -10, -1),
			FIntVector(-5, -14, 0), FIntVector(-3, -14, 0), FIntVector(-3, -11, -1) };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Chunks); ++Index)
		{
			FCase Case{ Labels[Index], Requests::MakeWorldRequest(*DemoWorld, Chunks[Index]), DemoBiomes, Off };
			Case.bOffPath = true;
			Cases.Add(Case);
		}
	}

	// CPU with the case's settings against CPU without them: the case exercises its settings. A case whose chunk was
	// chosen for other settings (the island's and the valley's) and whose settings change fewer than 100 voxels there is
	// moved up to two chunks in Z, keeping the first that passes; any other case stays at its chunk and fails instead.
	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	for (FCase& Case : Cases)
	{
		if (Case.bOffPath)
		{
			continue;
		}
		int32 Changed = CountChanged(CPUGenerator, Case);
		const FIntVector Start = Case.Request.ChunkCoord;
		for (const int32 DZ : { -1, 1, -2, 2 })
		{
			if (Changed >= 100 || !Case.bMayMoveInZ)
			{
				break;
			}
			FCase Moved = Case;
			Moved.Request.ChunkCoord = Start + FIntVector(0, 0, DZ);
			const int32 MovedChanged = CountChanged(CPUGenerator, Moved);
			if (MovedChanged >= 100)
			{
				Case = Moved;
				Changed = MovedChanged;
			}
		}
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d, %d), the setting changes %d voxels over LOD 0/1/2"), Case.Label,
			Case.Request.ChunkCoord.X, Case.Request.ChunkCoord.Y, Case.Request.ChunkCoord.Z, Changed));
		TestTrue(*FString::Printf(TEXT("%s: the setting changes at least 100 voxels"), Case.Label), Changed >= 100);
		if (Case.MinBiomes > 0)
		{
			const int32 DistinctBiomes = CountBiomes(CPUGenerator, Case.Request);
			AddInfo(FString::Printf(TEXT("%s: %d distinct biomes in the chunk"), Case.Label, DistinctBiomes));
			TestTrue(*FString::Printf(TEXT("%s: the chunk holds at least %d biomes"), Case.Label, Case.MinBiomes), DistinctBiomes >= Case.MinBiomes);
		}
	}

	// planet_ignores: the CPU's voxels with the erosion field and the noise shape on equal, bit for bit, those of the same
	// planet with them off (the fine bake on in both), at LOD 0, 1 and 2
	if (PlanetIgnoresIndex != INDEX_NONE)
	{
		const FCase& Case = Cases[PlanetIgnoresIndex];
		int32 Differing = 0;
		for (const int32 LOD : { 0, 1, 2 })
		{
			FVoxelNoiseGenerationRequest Request = Case.Request;
			Request.LODLevel = LOD;
			TArray<FVoxelData> With, Without;
			SetSettings(Case.Biomes, ErosionShape, true);
			CPUGenerator.GenerateChunkCPU(Request, With);
			SetSettings(Case.Biomes, ErosionShape, false);
			CPUGenerator.GenerateChunkCPU(Request, Without);
			SetSettings(Case.Biomes, ErosionShape, true);
			if (With.Num() != Without.Num() || With.Num() == 0)
			{
				AddError(TEXT("planet_ignores: a chunk could not be generated"));
				continue;
			}
			for (int32 Index = 0; Index < With.Num(); ++Index)
			{
				const FVoxelData& A = With[Index];
				const FVoxelData& B = Without[Index];
				Differing += (A.Density != B.Density || A.MaterialID != B.MaterialID || A.BiomeID != B.BiomeID || A.Metadata != B.Metadata) ? 1 : 0;
			}
		}
		TestEqual(TEXT("planet_ignores: CPU voxels the erosion field and the noise shape change on the planet"), Differing, 0);
	}

	// ridged_world: the ridged noise moves the CPU's voxels against the same request with the noise plain, at LOD 0, 1 and 2
	if (RidgedWorldIndex != INDEX_NONE)
	{
		const FCase& Case = Cases[RidgedWorldIndex];
		int32 Differing = 0;
		for (const int32 LOD : { 0, 1, 2 })
		{
			FVoxelNoiseGenerationRequest Request = Case.Request;
			Request.LODLevel = LOD;
			FVoxelNoiseGenerationRequest PlainRequest = Request;
			PlainRequest.NoiseParams.bRidged = false;
			TArray<FVoxelData> Ridged, Plain;
			CPUGenerator.GenerateChunkCPU(Request, Ridged);
			CPUGenerator.GenerateChunkCPU(PlainRequest, Plain);
			if (Ridged.Num() != Plain.Num() || Ridged.Num() == 0)
			{
				AddError(TEXT("ridged_world: a chunk could not be generated"));
				continue;
			}
			for (int32 Index = 0; Index < Ridged.Num(); ++Index)
			{
				const FVoxelData& A = Ridged[Index];
				const FVoxelData& B = Plain[Index];
				Differing += (A.Density != B.Density || A.MaterialID != B.MaterialID || A.BiomeID != B.BiomeID || A.Metadata != B.Metadata) ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("ridged_world: the ridged noise changes %d voxels over LOD 0/1/2 against the plain"), Differing));
		TestTrue(TEXT("ridged_world: the ridged noise changes at least 100 voxels"), Differing >= 100);
	}
	CPUGenerator.Shutdown();

	FVoxelGPUNoiseGenerator GPUGenerator;
	GPUGenerator.Initialize();
	bool bAllPass = true;
	for (const FCase& Case : Cases)
	{
		bAllPass &= VoxelParityHarness::RunGpuCpuParity(*this, GPUGenerator, Case.Request, *FString::Printf(TEXT("TerrainRegions %s"), Case.Label),
			VoxelParityHarness::FParityThresholds(), { 0, 1, 2 });
	}
	GPUGenerator.Shutdown();
	PlaneBiomes->RemoveFromRoot();
	IslandBiomes->RemoveFromRoot();
	PlanetBiomes->RemoveFromRoot();
	Planet->RemoveFromRoot();
	for (UObject* Object : Rooted)
	{
		Object->RemoveFromRoot();
	}
	TestTrue(TEXT("GPU==CPU parity with the terrain regions (the fine bake, the erosion field, the noise shape), across LOD 0/1/2"), bAllPass);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
