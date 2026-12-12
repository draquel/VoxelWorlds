// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ==================== FVoxelBiomeSnapshot Parity Tests ====================
//
// FVoxelBiomeSnapshot::FromConfig must capture EVERYTHING the shared biome/material pipeline
// needs: for any input, the snapshot's blend / material / height-rule results must equal the
// UVoxelBiomeConfiguration's (both delegate to the same static cores, so the algorithms cannot
// diverge — what this test guards is the CAPTURE: a field FromConfig forgets to copy, or a
// sort it forgets to apply, shows up here as a mismatch).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBiomeSnapshotParityTest, "VoxelWorlds.Biome.SnapshotParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBiomeSnapshotParityTest::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>(GetTransientPackage());
	Config->AddToRoot();
	// Ctor defaults give Plains/Forest/Mountain/Ocean + snow/stone height rules + underwater
	// materials. Enable continentalness (curves are baked by the ctor's default keys).
	Config->bEnableContinentalness = true;

	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Config);
	TestTrue(TEXT("Snapshot of a valid config is valid"), Snapshot.bIsValid);

	// --- 1. Biome blend parity over a T/M/C grid ---
	int32 BlendMismatches = 0;
	for (float T = -1.0f; T <= 1.0f; T += 0.25f)
	{
		for (float M = -1.0f; M <= 1.0f; M += 0.25f)
		{
			for (float C = -1.0f; C <= 1.0f; C += 0.25f)
			{
				const FBiomeBlend A = Config->GetBiomeBlend(T, M, C);
				const FBiomeBlend B = Snapshot.GetBiomeBlendWithoutErosion(T, M, C);

				bool bEqual = (A.BiomeCount == B.BiomeCount);
				for (int32 i = 0; bEqual && i < A.BiomeCount; ++i)
				{
					bEqual = (A.BiomeIDs[i] == B.BiomeIDs[i])
						&& FMath::IsNearlyEqual(A.Weights[i], B.Weights[i], KINDA_SMALL_NUMBER);
				}
				if (!bEqual)
				{
					++BlendMismatches;
				}

				// --- 2. Material parity for this blend (surface + at depth, dry + underwater) ---
				if (Config->GetBlendedMaterial(A, 0.0f) != Snapshot.GetBlendedMaterial(B, 0.0f) ||
					Config->GetBlendedMaterial(A, 5.0f) != Snapshot.GetBlendedMaterial(B, 5.0f) ||
					Config->GetBlendedMaterialWithWater(A, 0.0f, -500.0f, 0.0f) != Snapshot.GetBlendedMaterialWithWater(B, 0.0f, -500.0f, 0.0f) ||
					Config->GetBlendedMaterialWithWater(A, 0.0f, 500.0f, 0.0f) != Snapshot.GetBlendedMaterialWithWater(B, 0.0f, 500.0f, 0.0f))
				{
					++BlendMismatches;
				}
			}
		}
	}
	TestEqual(TEXT("Biome blend + blended material parity across T/M/C grid (mismatches)"), BlendMismatches, 0);

	// --- 3. Height-rule parity across altitudes ---
	int32 RuleMismatches = 0;
	for (float H = -2000.0f; H <= 8000.0f; H += 250.0f)
	{
		for (uint8 Mat = 0; Mat < 4; ++Mat)
		{
			if (Config->ApplyHeightMaterialRules(Mat, H, 0.0f) != Snapshot.ApplyHeightMaterialRules(Mat, H, 0.0f))
			{
				++RuleMismatches;
			}
		}
	}
	TestEqual(TEXT("Height material rule parity across altitudes (mismatches)"), RuleMismatches, 0);

	// --- 4. Full surface pipeline: QuerySurfaceConditions(snapshot) equals a config-driven
	//        reference built the same way the pre-snapshot implementation did. ---
	const int32 WorldSeed = 13371337;
	FVoxelNoiseParams TempNP, MoistNP, ContNP;
	auto InitClimate = [](FVoxelNoiseParams& P)
	{
		P.NoiseType = EVoxelNoiseType::Simplex;
		P.Octaves = 2;
		P.Persistence = 0.5f;
		P.Lacunarity = 2.0f;
	};
	InitClimate(TempNP);   TempNP.Seed = WorldSeed + Config->TemperatureSeedOffset;    TempNP.Frequency = Config->TemperatureNoiseFrequency;
	InitClimate(MoistNP);  MoistNP.Seed = WorldSeed + Config->MoistureSeedOffset;      MoistNP.Frequency = Config->MoistureNoiseFrequency;
	InitClimate(ContNP);   ContNP.Seed = WorldSeed + Config->ContinentalnessSeedOffset; ContNP.Frequency = Config->ContinentalnessNoiseFrequency;

	int32 PipelineMismatches = 0;
	FRandomStream Rand(4242);
	for (int32 i = 0; i < 64; ++i)
	{
		const float X = Rand.FRandRange(-200000.0f, 200000.0f);
		const float Y = Rand.FRandRange(-200000.0f, 200000.0f);
		const float Height = Rand.FRandRange(-3000.0f, 6000.0f);
		const bool bWater = (i % 2) == 0;
		const float WaterLevel = 0.0f;

		uint8 SnapMat = 0, SnapBiome = 0;
		FVoxelSurfaceQuery::QuerySurfaceConditions(X, Y, Height, 100.0f,
			Snapshot, WorldSeed, bWater, WaterLevel, SnapMat, SnapBiome);

		// Config-driven reference (identical noise pipeline through the UObject methods)
		const FVector Pos(X, Y, 0.0f);
		const float T = FVoxelCPUNoiseGenerator::FBM3D(Pos, TempNP);
		const float M = FVoxelCPUNoiseGenerator::FBM3D(Pos, MoistNP);
		const float C = FVoxelCPUNoiseGenerator::FBM3D(Pos, ContNP);
		const FBiomeBlend Blend = Config->GetBiomeBlend(T, M, C);
		// The blend zones' dither at the surface's voxel, as the query keys it (G39)
		const FVoxelBlendDitherKey Dither(FVoxelBiomeBlendDither::KeyAt(FVector(X, Y, Height), 100.0f), WorldSeed);
		uint8 RefMat = (bWater && Height < WaterLevel)
			? Config->GetBlendedMaterialWithWater(Blend, 0.0f, Height, WaterLevel, Dither)
			: Config->GetBlendedMaterial(Blend, 0.0f, Dither);
		RefMat = Config->ApplyHeightMaterialRules(RefMat, Height, 0.0f);
		const uint8 RefBiome = Blend.GetDominantBiome();

		if (SnapMat != RefMat || SnapBiome != RefBiome)
		{
			++PipelineMismatches;
		}
	}
	TestEqual(TEXT("QuerySurfaceConditions(snapshot) matches config-driven reference (mismatches)"), PipelineMismatches, 0);

	// --- 5. Invalid snapshot behaves like the former null-config path ---
	uint8 Mat = 99, Biome = 99;
	FVoxelSurfaceQuery::QuerySurfaceConditions(0.0f, 0.0f, 100.0f, 100.0f,
		FVoxelBiomeSnapshot(), WorldSeed, false, 0.0f, Mat, Biome);
	TestEqual(TEXT("Invalid snapshot yields material 0"), (int32)Mat, 0);
	TestEqual(TEXT("Invalid snapshot yields biome 0"), (int32)Biome, 0);

	// --- 6. Biome blend parity with the erosion field on, over a T/M/C grid and an erosion axis: the snapshot captures
	//        the flag and each biome's erosion range. ---
	UVoxelBiomeConfiguration* ErosionConfig = NewObject<UVoxelBiomeConfiguration>(GetTransientPackage());
	ErosionConfig->AddToRoot();
	ErosionConfig->bEnableContinentalness = true;
	ErosionConfig->bEnableErosion = true;
	{
		const FVector2D Ranges[] = { FVector2D(-1.0, 0.2), FVector2D(-0.5, 0.6), FVector2D(0.3, 1.0), FVector2D(-1.0, 1.0) };
		for (int32 Index = 0; Index < ErosionConfig->Biomes.Num(); ++Index)
		{
			ErosionConfig->Biomes[Index].ErosionRange = Ranges[Index % UE_ARRAY_COUNT(Ranges)];
		}
	}
	ErosionConfig->RebuildBakedCurves();
	ErosionConfig->BuildGpuData();
	const FVoxelBiomeSnapshot ErosionSnapshot = FVoxelBiomeSnapshot::FromConfig(ErosionConfig);
	TestTrue(TEXT("The erosion snapshot has the field on"), ErosionSnapshot.bEnableErosion);

	int32 ErosionMismatches = 0;
	int32 ErosionBlends = 0;
	for (float T = -1.0f; T <= 1.0f; T += 0.25f)
	{
		for (float M = -1.0f; M <= 1.0f; M += 0.25f)
		{
			for (float C = -1.0f; C <= 1.0f; C += 0.25f)
			{
				for (const float E : { -1.0f, -0.5f, 0.0f, 0.5f, 1.0f })
				{
					const FBiomeBlend A = ErosionConfig->GetBiomeBlend(T, M, C, E);
					const FBiomeBlend B = ErosionSnapshot.GetBiomeBlend(T, M, C, E);
					bool bEqual = (A.BiomeCount == B.BiomeCount);
					for (int32 i = 0; bEqual && i < A.BiomeCount; ++i)
					{
						bEqual = (A.BiomeIDs[i] == B.BiomeIDs[i])
							&& FMath::IsNearlyEqual(A.Weights[i], B.Weights[i], KINDA_SMALL_NUMBER);
					}
					ErosionMismatches += bEqual ? 0 : 1;
					++ErosionBlends;
				}
			}
		}
	}
	TestEqual(TEXT("Erosion axis: blends compared"), ErosionBlends, 9 * 9 * 9 * 5);
	TestEqual(TEXT("Biome blend parity with the erosion field on, across T/M/C and erosion (mismatches)"), ErosionMismatches, 0);

	ErosionConfig->RemoveFromRoot();
	Config->RemoveFromRoot();
	return true;
}

// ==================== A biome's range of the erosion field ====================
//
// - Biome.ErosionRange.OffIgnoresRange: with the erosion field off a biome's erosion range is not read: the blend of
//   biomes with ranges equals, IDs and weights bit for bit, the blend of the same biomes with the default range, at any
//   erosion passed.
// - Biome.ErosionRange.Gates: with the field on, the ranges gate the weights: one biome inside its range alone, two
//   sharing the weight at their common end.

namespace BiomeErosionRangeTest
{
	/**
	 * @param A A blend
	 * @param B A blend
	 * @return Whether the two have the same count, IDs and weights' bits
	 */
	static bool SameBlend(const FBiomeBlend& A, const FBiomeBlend& B)
	{
		if (A.BiomeCount != B.BiomeCount)
		{
			return false;
		}
		for (int32 i = 0; i < A.BiomeCount; ++i)
		{
			if (A.BiomeIDs[i] != B.BiomeIDs[i] || FMemory::Memcmp(&A.Weights[i], &B.Weights[i], sizeof(float)) != 0)
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * A configuration with the erosion range biomes (VoxelGenerationTestRequests::MakeErosionRangeBiomeList).
	 * @param bWithRanges Whether the biomes name their erosion ranges
	 * @param bErosion Whether the erosion field is on
	 * @return The configuration, rooted; the caller removes it from the root
	 */
	static UVoxelBiomeConfiguration* MakeConfig(bool bWithRanges, bool bErosion)
	{
		UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>(GetTransientPackage());
		Config->AddToRoot();
		Config->bEnableErosion = bErosion;
		VoxelGenerationTestRequests::SetErosionRangeBiomes(Config, bWithRanges);
		return Config;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBiomeErosionRangeOffIgnoresRangeTest, "VoxelWorlds.Biome.ErosionRange.OffIgnoresRange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBiomeErosionRangeOffIgnoresRangeTest::RunTest(const FString& Parameters)
{
	using namespace BiomeErosionRangeTest;
	UVoxelBiomeConfiguration* WithRanges = MakeConfig(true, false);
	UVoxelBiomeConfiguration* Defaults = MakeConfig(false, false);
	ON_SCOPE_EXIT
	{
		WithRanges->RemoveFromRoot();
		Defaults->RemoveFromRoot();
	};
	const FVoxelBiomeSnapshot WithRangesSnapshot = FVoxelBiomeSnapshot::FromConfig(WithRanges);
	const FVoxelBiomeSnapshot DefaultsSnapshot = FVoxelBiomeSnapshot::FromConfig(Defaults);
	TestFalse(TEXT("The field is off"), WithRangesSnapshot.bEnableErosion);

	int32 Compared = 0;
	int32 Mismatches = 0;
	for (float T = -1.0f; T <= 1.0f; T += 0.25f)
	{
		for (float M = -1.0f; M <= 1.0f; M += 0.25f)
		{
			for (float C = -1.0f; C <= 1.0f; C += 0.25f)
			{
				const FBiomeBlend Reference = Defaults->GetBiomeBlend(T, M, C);
				Mismatches += SameBlend(DefaultsSnapshot.GetBiomeBlendWithoutErosion(T, M, C), Reference) ? 0 : 1;
				for (const float E : { -1.0f, -0.6f, -0.2f, 0.0f, 0.4f, 0.7f, 1.0f })
				{
					Mismatches += SameBlend(WithRanges->GetBiomeBlend(T, M, C, E), Reference) ? 0 : 1;
					Mismatches += SameBlend(WithRangesSnapshot.GetBiomeBlend(T, M, C, E), Reference) ? 0 : 1;
					Compared += 2;
				}
			}
		}
	}
	TestEqual(TEXT("blends compared"), Compared, 9 * 9 * 9 * 7 * 2);
	TestEqual(TEXT("blends with the field off that differ from the default ranges' (IDs and weights, bit for bit)"), Mismatches, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBiomeErosionRangeGatesTest, "VoxelWorlds.Biome.ErosionRange.Gates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBiomeErosionRangeGatesTest::RunTest(const FString& Parameters)
{
	using namespace BiomeErosionRangeTest;
	UVoxelBiomeConfiguration* Config = MakeConfig(true, true);
	ON_SCOPE_EXIT { Config->RemoveFromRoot(); };
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Config);
	TestTrue(TEXT("The field is on"), Snapshot.bEnableErosion);

	// The weight a blend gives a biome (0 when it is not in the blend)
	auto WeightOf = [](const FBiomeBlend& Blend, uint8 BiomeID)
	{
		for (int32 i = 0; i < Blend.BiomeCount; ++i)
		{
			if (Blend.BiomeIDs[i] == BiomeID)
			{
				return Blend.Weights[i];
			}
		}
		return 0.0f;
	};
	auto WeightSum = [](const FBiomeBlend& Blend)
	{
		float Sum = 0.0f;
		for (int32 i = 0; i < Blend.BiomeCount; ++i)
		{
			Sum += Blend.Weights[i];
		}
		return Sum;
	};

	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		const TCHAR* Who = Pass == 0 ? TEXT("configuration") : TEXT("snapshot");
		auto Blend = [&](float Erosion)
		{
			return Pass == 0 ? Config->GetBiomeBlend(0.0f, 0.0f, 0.0f, Erosion) : Snapshot.GetBiomeBlend(0.0f, 0.0f, 0.0f, Erosion);
		};

		// -0.6: inside the first range by 0.4, outside the second by 0.4 (beyond the blend width of 0.15): the first alone
		const FBiomeBlend Gentle = Blend(-0.6f);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.6: one biome"), Who), Gentle.BiomeCount, 1);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.6: the first"), Who), static_cast<int32>(Gentle.GetDominantBiome()), 0);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.6: its weight"), Who), WeightOf(Gentle, 0), 1.0f, 1e-6f);

		// 0.7: inside the third range by 0.3, outside the second by 0.3: the third alone
		const FBiomeBlend Rugged = Blend(0.7f);
		TestEqual(*FString::Printf(TEXT("%s, erosion 0.7: one biome"), Who), Rugged.BiomeCount, 1);
		TestEqual(*FString::Printf(TEXT("%s, erosion 0.7: the third"), Who), static_cast<int32>(Rugged.GetDominantBiome()), 2);
		TestEqual(*FString::Printf(TEXT("%s, erosion 0.7: its weight"), Who), WeightOf(Rugged, 2), 1.0f, 1e-6f);

		// -0.2: the common end of the first two ranges (each gate at half), the third outside by 0.6: the first two share
		const FBiomeBlend Shared = Blend(-0.2f);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.2: two biomes"), Who), Shared.BiomeCount, 2);
		TestTrue(*FString::Printf(TEXT("%s, erosion -0.2: the first has weight"), Who), WeightOf(Shared, 0) > 0.0f);
		TestTrue(*FString::Printf(TEXT("%s, erosion -0.2: the second has weight"), Who), WeightOf(Shared, 1) > 0.0f);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.2: the third has none"), Who), WeightOf(Shared, 2), 0.0f);
		TestEqual(*FString::Printf(TEXT("%s, erosion -0.2: the two share it equally"), Who), WeightOf(Shared, 0), WeightOf(Shared, 1), 1e-5f);

		for (const FBiomeBlend* Each : { &Gentle, &Rugged, &Shared })
		{
			TestEqual(*FString::Printf(TEXT("%s: the weights sum to 1"), Who), WeightSum(*Each), 1.0f, 1e-5f);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
