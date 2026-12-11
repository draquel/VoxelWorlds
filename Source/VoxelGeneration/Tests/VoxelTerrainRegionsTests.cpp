// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelBiomeConfiguration.h"
#include "InfinitePlaneWorldMode.h"
#include "IVoxelWorldMode.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Terrain regions (relief per region).
//
// - Generation.TerrainRegions.OffIsFree: the one function for a heightmap column's natural height gives, bit for bit,
//   the chain it replaced (the noise, the continentalness-modulated params, the height), with the continentalness on
//   (custom curves) and with no biome snapshot.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsOffIsFreeTest,
	"VoxelWorlds.Generation.TerrainRegions.OffIsFree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsOffIsFreeTest::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Biomes = VoxelGenerationTestRequests::MakeIslandBowlParityBiomes();
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Biomes);

	FVoxelNoiseParams Noise;
	Noise.NoiseType = EVoxelNoiseType::Simplex;
	Noise.Seed = 4325;
	Noise.Frequency = 0.0025f;
	Noise.Octaves = 4;
	Noise.Lacunarity = 2.0f;
	Noise.Persistence = 0.5f;
	const FWorldModeTerrainParams Terrain(0.0f, 3000.0f, 0.0f);

	int32 HeightMismatches = 0;
	int32 ContinentalnessMismatches = 0;
	int32 ErosionMismatches = 0;
	int32 Columns = 0;
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		const FVoxelBiomeSnapshot* Snap = Pass == 0 ? &Snapshot : nullptr;
		for (int32 J = 0; J < 64; ++J)
		{
			for (int32 I = 0; I < 64; ++I)
			{
				const float X = 1000037.5f + static_cast<float>(I) * 1733.0f;
				const float Y = -1999887.5f + static_cast<float>(J) * 1733.0f;

				float C = 0.0f;
				const float Expected = FInfinitePlaneWorldMode::NoiseToTerrainHeight(
					FInfinitePlaneWorldMode::SampleTerrainNoise2D(X, Y, Noise),
					FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams(X, Y, Terrain, Noise, Snap, C));

				const FVoxelTerrainColumnSample Sample = FInfinitePlaneWorldMode::SampleTerrainColumn(X, Y, Terrain, Noise, Snap);
				HeightMismatches += FMemory::Memcmp(&Sample.Height, &Expected, sizeof(float)) != 0 ? 1 : 0;
				ContinentalnessMismatches += FMemory::Memcmp(&Sample.Continentalness, &C, sizeof(float)) != 0 ? 1 : 0;
				ErosionMismatches += Sample.Erosion != 0.0f ? 1 : 0;
				++Columns;
			}
		}
	}

	TestEqual(TEXT("Columns checked"), Columns, 2 * 4096);
	TestEqual(TEXT("Heights that differ from the chain"), HeightMismatches, 0);
	TestEqual(TEXT("Continentalness values that differ from the chain"), ContinentalnessMismatches, 0);
	TestEqual(TEXT("Columns with an erosion value"), ErosionMismatches, 0);

	Biomes->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
