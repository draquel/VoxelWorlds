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
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelGenerationTestRequests.h"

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

	/** The default relief's parameters on a plane, with the mask and the slope weight as asked */
	FVoxelRelief3DParams MakeParamsWith(bool bMask, bool bSlope, bool bSea = false)
	{
		const UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
			[&](FVoxelTerrainShapeSettings& S)
			{
				S.Relief3D.bEnabled = true;
				S.Relief3D.bRegionMask = bMask;
				S.Relief3D.bSlopeWeight = bSlope;
				S.Relief3D.bSuppressUnderSea = bSea;
			});
		return FVoxelRelief3D::MakeParams(*Config);
	}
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DNoiseTest,
	"VoxelWorlds.Generation.Relief3D.Noise",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DNoiseTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelRelief3DParams Relief = MakeParamsWith(false, false);
	const FVector Origin(1000037.5, -1999887.5, 0.0);
	float Min = TNumericLimits<float>::Max();
	float Max = TNumericLimits<float>::Lowest();
	int32 OutOfRange = 0;
	float WorstSplit = 0.0f;
	float WorstScale = 0.0f;
	FVoxelRelief3DParams Scaled = Relief;
	Scaled.VerticalScale = 2.0f;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		const FVector3f Offset(300.0f * (Index % 16), 300.0f * ((Index / 16) % 16), 300.0f * (Index / 256));
		const float Value = FVoxelRelief3D::Noise(Relief, Origin, Offset);
		OutOfRange += (Value < -1.0f || Value > 1.0f) ? 1 : 0;
		Min = FMath::Min(Min, Value);
		Max = FMath::Max(Max, Value);
		const float Moved = FVoxelRelief3D::Noise(Relief, Origin + FVector(Offset), FVector3f::ZeroVector);
		WorstSplit = FMath::Max(WorstSplit, FMath::Abs(Value - Moved));
		const float ScaledValue = FVoxelRelief3D::Noise(Scaled, Origin, Offset);
		const float Doubled = FVoxelRelief3D::Noise(Relief, Origin, FVector3f(Offset.X, Offset.Y, 2.0f * Offset.Z));
		WorstScale = FMath::Max(WorstScale, FMath::Abs(ScaledValue - Doubled));
	}
	TestEqual(TEXT("every value is in [-1, 1]"), OutOfRange, 0);
	TestTrue(FString::Printf(TEXT("the values span at least 1.0 (%.3f to %.3f)"), Min, Max), Max - Min >= 1.0f);
	TestTrue(FString::Printf(TEXT("origin + offset is the position's noise (worst %g)"), WorstSplit), WorstSplit <= 1e-3f);
	TestTrue(FString::Printf(TEXT("the vertical scale multiplies z (worst %g)"), WorstScale), WorstScale <= 1e-3f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DMaskTest,
	"VoxelWorlds.Generation.Relief3D.Mask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DMaskTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const FVector Origin(1000037.5, -1999887.5, 0.0);
	const FVoxelRelief3DParams Off = MakeParamsWith(false, false);
	const FVoxelRelief3DParams On = MakeParamsWith(true, false);
	int32 NotOne = 0;
	int32 OutOfRange = 0;
	int32 Zeros = 0;
	int32 Ones = 0;
	int32 Over = 0;
	for (int32 Y = 0; Y < 64; ++Y)
	{
		for (int32 X = 0; X < 64; ++X)
		{
			const FVector3f Offset(2000.0f * X, 2000.0f * Y, 0.0f);
			NotOne += FVoxelRelief3D::RegionMask(Off, Origin, Offset) != 1.0f ? 1 : 0;
			const float Mask = FVoxelRelief3D::RegionMask(On, Origin, Offset);
			OutOfRange += (Mask < 0.0f || Mask > 1.0f) ? 1 : 0;
			Zeros += Mask == 0.0f ? 1 : 0;
			Ones += Mask == 1.0f ? 1 : 0;
			Over += Mask > 0.0f ? 1 : 0;
		}
	}
	TestEqual(TEXT("no mask is 1 everywhere"), NotOne, 0);
	TestEqual(TEXT("the mask is in [0, 1]"), OutOfRange, 0);
	TestTrue(TEXT("the mask has a 0 and a 1"), Zeros > 0 && Ones > 0);
	TestTrue(FString::Printf(TEXT("between 20%% and 80%% of the columns are over 0 (%d of 4096)"), Over), Over >= 819 && Over <= 3277);

	const FVoxelRelief3DParams SlopeOff = MakeParamsWith(false, false);
	const FVoxelRelief3DParams SlopeOn = MakeParamsWith(false, true);
	TestEqual(TEXT("no slope weight is 1"), FVoxelRelief3D::SlopeWeight(SlopeOff, 0.0f), 1.0f);
	TestTrue(TEXT("the weight at 0.5"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 0.5f), 0.25f, 1e-4f));
	TestTrue(TEXT("the weight at 1.5"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 1.5f), 1.0f, 1e-4f));
	TestTrue(TEXT("the weight at 1.0"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 1.0f), 0.625f, 1e-4f));

	FVoxelRelief3DParams SeaOff = MakeParamsWith(false, false, false);
	FVoxelRelief3DParams SeaOn = MakeParamsWith(false, false, true);
	SeaOn.WaterMargin = 800.0f;
	TestEqual(TEXT("no suppression keeps 1"), FVoxelRelief3D::SeaKeep(SeaOff, -10.0f, true, 0.0f), 1.0f);
	TestEqual(TEXT("no water level keeps 1"), FVoxelRelief3D::SeaKeep(SeaOn, -10.0f, false, 0.0f), 1.0f);
	TestEqual(TEXT("under the sea"), FVoxelRelief3D::SeaKeep(SeaOn, -10.0f, true, 0.0f), 0.0f);
	TestTrue(TEXT("half the margin"), FMath::IsNearlyEqual(FVoxelRelief3D::SeaKeep(SeaOn, 400.0f, true, 0.0f), 0.5f, 1e-4f));
	TestEqual(TEXT("past the margin"), FVoxelRelief3D::SeaKeep(SeaOn, 900.0f, true, 0.0f), 1.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DColumnAmplitudesTest,
	"VoxelWorlds.Generation.Relief3D.ColumnAmplitudes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DColumnAmplitudesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	auto BuildColumns = [](const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		FInfinitePlaneWorldMode Mode(TerrainParams);
		Mode.SetBiomeContext(Request.BiomeConfiguration);
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
		FVoxelColumnHeights::Build(Request, Mode, Snapshot, Out);
	};

	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeSteepPlane();
	Request.bSlopeCorrectedDensity = true;
	Request.Relief3D = MakeParamsWith(false, false);
	const int32 N = Request.ChunkSize;
	FVoxelColumnHeights Columns;
	BuildColumns(Request, Columns);
	TestEqual(TEXT("an amplitude a column"), Columns.ReliefAmplitudes.Num(), N * N);
	TestEqual(TEXT("a gradient a column"), Columns.HeightGradients.Num(), N * N);
	int32 Wrong = 0;
	for (const float Amplitude : Columns.ReliefAmplitudes)
	{
		Wrong += Amplitude != Request.Relief3D.Amplitude ? 1 : 0;
	}
	TestEqual(TEXT("every amplitude is the setting's"), Wrong, 0);
	if (Columns.HeightGradients.Num() == N * N)
	{
		const int32 Column = 5 + 7 * N;
		const FVector2f Expected((Columns.Heights[Column + 1] - Columns.Heights[Column - 1]) / (2.0f * Request.VoxelSize),
			(Columns.Heights[Column + N] - Columns.Heights[Column - N]) / (2.0f * Request.VoxelSize));
		TestTrue(TEXT("an interior gradient is the central difference"), Columns.HeightGradients[Column].Equals(Expected, 1e-6f));
	}

	// Off: nothing is built
	FVoxelNoiseGenerationRequest OffRequest = VoxelGenerationTestRequests::MakeSteepPlane();
	OffRequest.bSlopeCorrectedDensity = true;
	FVoxelColumnHeights OffColumns;
	BuildColumns(OffRequest, OffColumns);
	TestEqual(TEXT("off: no amplitudes"), OffColumns.ReliefAmplitudes.Num(), 0);
	TestEqual(TEXT("off: no gradients"), OffColumns.HeightGradients.Num(), 0);

	// The slope weight scales each column
	FVoxelNoiseGenerationRequest Weighted = Request;
	Weighted.Relief3D = MakeParamsWith(false, true);
	FVoxelColumnHeights WeightedColumns;
	BuildColumns(Weighted, WeightedColumns);
	float Worst = 0.0f;
	if (WeightedColumns.ReliefAmplitudes.Num() == N * N)
	{
		for (int32 Column = 0; Column < N * N; ++Column)
		{
			const float Expected = Weighted.Relief3D.Amplitude
				* FVoxelRelief3D::SlopeWeight(Weighted.Relief3D, WeightedColumns.HeightGradients[Column].Size());
			Worst = FMath::Max(Worst, FMath::Abs(WeightedColumns.ReliefAmplitudes[Column] - Expected));
		}
	}
	else
	{
		AddError(TEXT("the weighted build has no amplitudes"));
	}
	TestTrue(FString::Printf(TEXT("a weighted amplitude is Amplitude * SlopeWeight (worst %g)"), Worst), Worst <= 1e-3f);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
