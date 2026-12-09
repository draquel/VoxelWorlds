// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelNoiseTypes.h"
#include "VoxelTerrainShape.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The terrain shape setting: the steep-face density (D220, D222; the terrain variety plan, task 2).
//
// - Generation.TerrainShape.Fingerprint: a world that names the asset with the flag on, on a smooth plane or island,
//   has the save fingerprint's term; one that names none, names one with the flag off, or is a planet or a block world
//   has the fingerprint it had; the generation version does not move.
// - Generation.TerrainShape.Flag: the flag reaches the generation request and the world mode, on the same worlds.
// - Generation.TerrainShape.SlopeDivisor: the divisor of the steep-face density (task 5): 1 on flat ground,
//   sqrt(1 + slope^2) on a slope, clamped at slope 8; and a face's density from the divided distance.
// ---------------------------------------------------------------------------

namespace VoxelTerrainShapeTest
{
	/** The six worlds the tests compare: the plain plane, the same naming an asset with the flag off, and the flag on in four kinds of world */
	struct FWorlds
	{
		UVoxelWorldConfiguration* Plain = nullptr;
		UVoxelWorldConfiguration* Off = nullptr;
		UVoxelWorldConfiguration* On = nullptr;
		UVoxelWorldConfiguration* OnIsland = nullptr;
		UVoxelWorldConfiguration* OnPlanet = nullptr;
		UVoxelWorldConfiguration* OnCubic = nullptr;

		FWorlds()
		{
			Plain = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, nullptr);
			UVoxelTerrainShapeConfiguration* OffAsset = NewObject<UVoxelTerrainShapeConfiguration>();
			OffAsset->Settings.bSlopeCorrectedDensity = false;
			Off = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, OffAsset);
			UVoxelTerrainShapeConfiguration* OnAsset = NewObject<UVoxelTerrainShapeConfiguration>();
			OnAsset->Settings.bSlopeCorrectedDensity = true;
			On = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, OnAsset);
			OnIsland = MakeConfig(EWorldMode::IslandBowl, EMeshingMode::DualContouring, OnAsset);
			OnPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, OnAsset);
			OnCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, OnAsset);
		}

		static UVoxelWorldConfiguration* MakeConfig(EWorldMode Mode, EMeshingMode Meshing, UVoxelTerrainShapeConfiguration* Asset)
		{
			UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
			Config->WorldMode = Mode;
			Config->MeshingMode = Meshing;
			Config->TerrainShapeConfiguration = Asset;
			return Config;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainShapeFingerprintTest,
	"VoxelWorlds.Generation.TerrainShape.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainShapeFingerprintTest::RunTest(const FString& Parameters)
{
	VoxelTerrainShapeTest::FWorlds W;
	const FVoxelWorldFingerprint FPlain = FVoxelWorldModeFactory::MakeFingerprint(*W.Plain);
	const FVoxelWorldFingerprint FOff = FVoxelWorldModeFactory::MakeFingerprint(*W.Off);
	const FVoxelWorldFingerprint FOn = FVoxelWorldModeFactory::MakeFingerprint(*W.On);

	TestTrue(TEXT("no asset: no term"), FVoxelTerrainShape::GetFingerprintTerm(*W.Plain).IsEmpty());
	TestTrue(TEXT("flag off: no term"), FVoxelTerrainShape::GetFingerprintTerm(*W.Off).IsEmpty());
	TestTrue(TEXT("flag off: the fingerprint is the plain world's"), FOff.Matches(FPlain));
	TestEqual(TEXT("flag off: the shape string is byte-identical"), FOff.Shape, FPlain.Shape);
	TestEqual(TEXT("flag on: the term"), FVoxelTerrainShape::GetFingerprintTerm(*W.On),
		FString::Printf(TEXT("TerrainShape=1:%08X"), W.On->TerrainShapeConfiguration->Settings.GetGenerationHash()));
	TestFalse(TEXT("flag on: earlier saves are refused"), FOn.Matches(FPlain));
	TestEqual(TEXT("the generation version does not move"), FOn.GenerationVersion, FVoxelWorldModeFactory::GenerationVersion);
	TestFalse(TEXT("an island has the term"), FVoxelTerrainShape::GetFingerprintTerm(*W.OnIsland).IsEmpty());
	TestTrue(TEXT("a planet has none"), FVoxelTerrainShape::GetFingerprintTerm(*W.OnPlanet).IsEmpty());
	TestTrue(TEXT("a block world has none"), FVoxelTerrainShape::GetFingerprintTerm(*W.OnCubic).IsEmpty());
	TestFalse(TEXT("a planet's fingerprint has no TerrainShape"), FVoxelWorldModeFactory::MakeFingerprint(*W.OnPlanet).Shape.Contains(TEXT("TerrainShape")));
	TestFalse(TEXT("a block world's fingerprint has no TerrainShape"), FVoxelWorldModeFactory::MakeFingerprint(*W.OnCubic).Shape.Contains(TEXT("TerrainShape")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainShapeFlagTest,
	"VoxelWorlds.Generation.TerrainShape.Flag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainShapeFlagTest::RunTest(const FString& Parameters)
{
	VoxelTerrainShapeTest::FWorlds W;
	struct FCase { const TCHAR* Name; const UVoxelWorldConfiguration* Config; bool bExpected; };
	const FCase Cases[] = {
		{ TEXT("On"), W.On, true },
		{ TEXT("OnIsland"), W.OnIsland, true },
		{ TEXT("Off"), W.Off, false },
		{ TEXT("Plain"), W.Plain, false },
		{ TEXT("OnPlanet"), W.OnPlanet, false },
		{ TEXT("OnCubic"), W.OnCubic, false },
	};
	for (const FCase& Case : Cases)
	{
		FVoxelNoiseGenerationRequest Request;
		FVoxelWorldModeFactory::FillGenerationRequest(*Case.Config, Request);
		TestEqual(FString::Printf(TEXT("%s: the request's flag"), Case.Name), Request.bSlopeCorrectedDensity, Case.bExpected);
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Case.Config);
		TestEqual(FString::Printf(TEXT("%s: the mode's flag"), Case.Name), Mode->UsesSlopeCorrectedDensity(), Case.bExpected);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainShapeSlopeDivisorTest,
	"VoxelWorlds.Generation.TerrainShape.SlopeDivisor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainShapeSlopeDivisorTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("flat"), FVoxelTerrainShape::SlopeDivisor(500.f, 500.f, 500.f, 500.f, 100.f), 1.0f);
	TestEqual(TEXT("slope 3 and 4"), FVoxelTerrainShape::SlopeDivisor(0.f, 600.f, 0.f, 800.f, 100.f), 5.09902f, 1e-4f);
	TestEqual(TEXT("clamped at slope 8"), FVoxelTerrainShape::SlopeDivisor(0.f, 4000.f, 0.f, 0.f, 100.f), 8.06226f, 1e-4f);
	TestEqual(TEXT("a face at slope 3-4, 2.55 voxels under the height"),
		FInfinitePlaneWorldMode::SignedDistanceToDensity(255.f / 5.09902f, 100.f), static_cast<uint8>(191));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
