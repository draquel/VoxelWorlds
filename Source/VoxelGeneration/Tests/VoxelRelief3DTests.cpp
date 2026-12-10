// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShape.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "IVoxelWorldMode.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The 3D relief's settings, parameters and fingerprint (the terrain variety plan).
//
// - Generation.Relief3D.Fingerprint: a world with the relief on, on a smooth plane or island, has a term of its own,
//   different from the steep-face flag's; the relief off, or with no amplitude, is the plain world; a planet and a block
//   world have no term; the flag's term is unchanged.
// - Generation.Relief3D.Params: the relief reaches the request and the world mode, with the flag, on the same worlds;
//   the parameters resolved from the settings; an amplitude past the reach limit is clamped, with a warning.
// ---------------------------------------------------------------------------

namespace VoxelRelief3DTest
{
	/** A configuration of the given kind naming an asset made by Edit (null: none), with 75 uu voxels */
	UVoxelWorldConfiguration* MakeConfig(EWorldMode Mode, EMeshingMode Meshing, TFunctionRef<void(FVoxelTerrainShapeSettings&)> Edit)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Edit(Asset->Settings);
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->VoxelSize = 75.0f;
		Config->WorldSeed = 1234;
		Config->TerrainShapeConfiguration = Asset;
		return Config;
	}

	void ReliefOn(FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; }
	void ReliefOff(FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = false; }
	void FlagOnly(FVoxelTerrainShapeSettings& S) { S.bSlopeCorrectedDensity = true; }
	void Nothing(FVoxelTerrainShapeSettings&) {}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DFingerprintTest,
	"VoxelWorlds.Generation.Relief3D.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DFingerprintTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const UVoxelWorldConfiguration* Plain = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, Nothing);
	const UVoxelWorldConfiguration* FlagOnlyConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, FlagOnly);
	const UVoxelWorldConfiguration* Relief = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefAmplitude1200 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 1200.0f; });
	const UVoxelWorldConfiguration* ReliefMargin400 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.WaterMargin = 400.0f; });
	const UVoxelWorldConfiguration* ReliefOffConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOff);
	const UVoxelWorldConfiguration* ReliefZero = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 0.0f; });
	const UVoxelWorldConfiguration* ReliefPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, ReliefOn);

	const FVoxelWorldFingerprint FPlain = FVoxelWorldModeFactory::MakeFingerprint(*Plain);
	const FVoxelWorldFingerprint FFlagOnly = FVoxelWorldModeFactory::MakeFingerprint(*FlagOnlyConfig);
	const FVoxelWorldFingerprint FRelief = FVoxelWorldModeFactory::MakeFingerprint(*Relief);
	const FVoxelWorldFingerprint FReliefAmplitude1200 = FVoxelWorldModeFactory::MakeFingerprint(*ReliefAmplitude1200);
	const FVoxelWorldFingerprint FReliefMargin400 = FVoxelWorldModeFactory::MakeFingerprint(*ReliefMargin400);
	const FVoxelWorldFingerprint FReliefOff = FVoxelWorldModeFactory::MakeFingerprint(*ReliefOffConfig);
	const FVoxelWorldFingerprint FReliefZero = FVoxelWorldModeFactory::MakeFingerprint(*ReliefZero);

	TestEqual(TEXT("T1's world keeps its term"), FVoxelTerrainShape::GetFingerprintTerm(*FlagOnlyConfig),
		FString::Printf(TEXT("TerrainShape=1:%08X"), FCrc::StrCrc32(TEXT("SlopeDensity=1"))));
	TestFalse(TEXT("the relief has a term"), FVoxelTerrainShape::GetFingerprintTerm(*Relief).IsEmpty());
	TestFalse(TEXT("the relief's saves are not T1's"), FRelief.Matches(FFlagOnly));
	TestFalse(TEXT("another amplitude is another world"), FRelief.Matches(FReliefAmplitude1200));
	TestFalse(TEXT("another water margin is another world"), FRelief.Matches(FReliefMargin400));
	TestTrue(TEXT("relief off in the asset: the plain world's fingerprint"), FReliefOff.Matches(FPlain));
	TestTrue(TEXT("amplitude 0: the plain world's fingerprint"), FReliefZero.Matches(FPlain));
	TestEqual(TEXT("the generation version does not move"), FRelief.GenerationVersion, FVoxelWorldModeFactory::GenerationVersion);
	TestTrue(TEXT("a planet has no term"), FVoxelTerrainShape::GetFingerprintTerm(*ReliefPlanet).IsEmpty());
	TestTrue(TEXT("a block world has no term"), FVoxelTerrainShape::GetFingerprintTerm(*ReliefCubic).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DParamsTest,
	"VoxelWorlds.Generation.Relief3D.Params",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DParamsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const UVoxelWorldConfiguration* Relief = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefIsland = MakeConfig(EWorldMode::IslandBowl, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefOffConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOff);
	const UVoxelWorldConfiguration* Plain = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, Nothing);
	const UVoxelWorldConfiguration* ReliefPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, ReliefOn);

	struct FCase { const TCHAR* Name; const UVoxelWorldConfiguration* Config; bool bExpected; };
	const FCase Cases[] = {
		{ TEXT("Relief"), Relief, true },
		{ TEXT("ReliefIsland"), ReliefIsland, true },
		{ TEXT("ReliefOff"), ReliefOffConfig, false },
		{ TEXT("Plain"), Plain, false },
		{ TEXT("ReliefPlanet"), ReliefPlanet, false },
		{ TEXT("ReliefCubic"), ReliefCubic, false },
	};
	for (const FCase& Case : Cases)
	{
		FVoxelNoiseGenerationRequest Request;
		FVoxelWorldModeFactory::FillGenerationRequest(*Case.Config, Request);
		TestEqual(FString::Printf(TEXT("%s: the request's relief"), Case.Name), Request.Relief3D.bEnabled, Case.bExpected);
		TestEqual(FString::Printf(TEXT("%s: the request's flag"), Case.Name), Request.bSlopeCorrectedDensity, Case.bExpected);
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Case.Config);
		TestEqual(FString::Printf(TEXT("%s: the mode has a relief"), Case.Name), Mode->GetRelief3D() != nullptr, Case.bExpected);
		TestEqual(FString::Printf(TEXT("%s: the mode's flag"), Case.Name), Mode->UsesSlopeCorrectedDensity(), Case.bExpected);
	}

	const FVoxelRelief3DParams Params = FVoxelRelief3D::MakeParams(*Relief);
	TestEqual(TEXT("frequency is 1 / wavelength"), Params.Frequency, 1.0f / 3300.0f);
	TestEqual(TEXT("reach under the height"), Params.ReachBelow(), 1800.0f);
	TestEqual(TEXT("reach over the height"), Params.ReachAbove(), 1200.0f);
	TestEqual(TEXT("the mask's seed follows the relief's"), Params.MaskSeed, Params.Seed + 1);
	TestEqual(TEXT("the seed is the world's plus the offset"), Params.Seed, 1234 + 7919);

	const UVoxelWorldConfiguration* Large = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 9000.0f; S.Relief3D.Bias = -0.5f; });
	bool bClamped = false;
	const FVoxelRelief3DParams Clamped = FVoxelRelief3D::MakeParams(*Large, &bClamped);
	TestEqual(TEXT("an amplitude past 64 voxels of reach is clamped"), Clamped.ReachBelow(), 4800.0f);
	TestTrue(TEXT("the clamp is reported"), bClamped);
	bool bPlainClamped = true;
	FVoxelRelief3D::MakeParams(*Relief, &bPlainClamped);
	TestFalse(TEXT("no clamp is reported for a small amplitude"), bPlainClamped);

	// The one warning comes from making the world mode; the request, filled for every chunk, logs nothing
	AddExpectedError(TEXT("3D relief"), EAutomationExpectedErrorFlags::Contains, 1);
	const TSharedRef<IVoxelWorldMode> LargeMode = FVoxelWorldModeFactory::Create(*Large);
	TestEqual(TEXT("the mode carries the clamped reach"), LargeMode->GetRelief3D()->ReachBelow(), 4800.0f);
	for (int32 Call = 0; Call < 3; ++Call)
	{
		FVoxelNoiseGenerationRequest Request;
		FVoxelWorldModeFactory::FillGenerationRequest(*Large, Request);
		TestEqual(TEXT("the request carries the clamped reach"), Request.Relief3D.ReachBelow(), 4800.0f);
	}

	const UVoxelWorldConfiguration* Inverted = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.SlopeWeightStart = 1.0f; S.Relief3D.SlopeWeightFull = 0.5f; });
	const FVoxelRelief3DParams InvertedParams = FVoxelRelief3D::MakeParams(*Inverted);
	TestTrue(TEXT("the slope weight's full is over its start"), InvertedParams.SlopeWeightFull > InvertedParams.SlopeWeightStart);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
