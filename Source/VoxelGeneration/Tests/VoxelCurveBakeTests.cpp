// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCurveBake.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The baked continentalness curves.
//
// - Biome.CurveBake.Coarse32: a default configuration bakes each curve to 32 samples, sample i at the curve's value at
//   -1 + 2 i / 31, and the lookup is the lerp between the two neighbouring samples with no clamp of its input.
// - Biome.CurveBake.Fine256: with bFineContinentalnessCurves the curves bake to 256 samples, so a step 0.01 wide in the
//   height curve stays a step (the 32-sample bake ramps it over a sample's width), and the GPU tables hold the two curves.
// - Biome.CurveBake.Lookup: FVoxelCurveBake::Eval on a 256-sample table: the samples, a midpoint, the ends past [-1, 1],
//   an empty table.
// - Biome.CurveBake.Degenerate: the erosion tables' identities and clamps: a scale curve with no keys bakes to 1, one
//   at -3 to 0; a ridge curve from -1 to 2 stays in [0, 1]; a shape weight curve with no keys bakes to 1.
// - Generation.TerrainRegions.Fingerprint: the fine bake adds the save fingerprint's TerrainRegions term only when the
//   continentalness is on; with the flag off the fingerprint is the one it was. The erosion field adds the term, and a
//   key of one of its curves moved changes it.
// ---------------------------------------------------------------------------

namespace VoxelCurveBakeTest
{
	/**
	 * The lookup of a baked table written out: the index (Value + 1) / 2 x (N - 1), its floor clamped to [0, N - 2], the
	 * lerp A + Frac x (B - A); no clamp of Value.
	 * @param Samples The table
	 * @param Value Where it is read
	 * @return The value
	 */
	static float ExpectedLerp(const TArray<float>& Samples, float Value)
	{
		const int32 N = Samples.Num();
		const float FIdx = (Value + 1.0f) * 0.5f * static_cast<float>(N - 1);
		const int32 Idx0 = FMath::Clamp(FMath::FloorToInt(FIdx), 0, N - 2);
		const float Frac = FIdx - static_cast<float>(Idx0);
		return Samples[Idx0] + Frac * (Samples[Idx0 + 1] - Samples[Idx0]);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCurveBakeCoarse32Test, "VoxelWorlds.Biome.CurveBake.Coarse32",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCurveBakeCoarse32Test::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>();
	Config->RebuildBakedCurves();

	TestEqual(TEXT("32 height samples"), Config->BakedHeightCurve.Num(), 32);
	TestEqual(TEXT("32 height scale samples"), Config->BakedHeightScaleCurve.Num(), 32);
	if (Config->BakedHeightCurve.Num() != 32 || Config->BakedHeightScaleCurve.Num() != 32)
	{
		return false;
	}

	const FRichCurve* Height = Config->ContinentalnessHeightCurve.GetRichCurveConst();
	const FRichCurve* Scale = Config->ContinentalnessHeightScaleCurve.GetRichCurveConst();
	for (const int32 Index : { 0, 7, 15, 31 })
	{
		const float T = -1.0f + 2.0f * static_cast<float>(Index) / static_cast<float>(31);
		TestTrue(*FString::Printf(TEXT("height sample %d is the curve at %f"), Index, T), Config->BakedHeightCurve[Index] == Height->Eval(T));
		TestTrue(*FString::Printf(TEXT("height scale sample %d is the curve at %f"), Index, T), Config->BakedHeightScaleCurve[Index] == Scale->Eval(T));
	}

	for (const float Value : { -1.0f, -0.37f, 0.0f, 0.5f, 1.0f, 1.2f })
	{
		float Offset = 0.0f;
		float ScaleMult = 0.0f;
		FVoxelBiomeSnapshot::EvalBakedCurves(Config->BakedHeightCurve, Config->BakedHeightScaleCurve, Value, Offset, ScaleMult);
		const float ExpectedOffset = VoxelCurveBakeTest::ExpectedLerp(Config->BakedHeightCurve, Value);
		const float ExpectedScale = VoxelCurveBakeTest::ExpectedLerp(Config->BakedHeightScaleCurve, Value);
		TestTrue(*FString::Printf(TEXT("offset at %f: %f, the lerp %f"), Value, Offset, ExpectedOffset), Offset == ExpectedOffset);
		TestTrue(*FString::Printf(TEXT("scale at %f: %f, the lerp %f"), Value, ScaleMult, ExpectedScale), ScaleMult == ExpectedScale);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCurveBakeFine256Test, "VoxelWorlds.Biome.CurveBake.Fine256",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCurveBakeFine256Test::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>();
	Config->bEnableContinentalness = true;
	VoxelGenerationTestRequests::SetContinentalnessStep(Config, 0.30f, 0.31f, 0.0f, 8000.0f);

	// The fine bake
	Config->bFineContinentalnessCurves = true;
	Config->RebuildBakedCurves();
	Config->BuildGpuData();
	TestEqual(TEXT("fine: 256 height samples"), Config->BakedHeightCurve.Num(), 256);
	TestEqual(TEXT("fine: 256 height scale samples"), Config->BakedHeightScaleCurve.Num(), 256);
	float Offset = 0.0f;
	float ScaleMult = 0.0f;
	Config->GetContinentalnessTerrainParams(0.29f, Offset, ScaleMult);
	AddInfo(FString::Printf(TEXT("fine: offset %.1f at 0.29"), Offset));
	TestTrue(TEXT("fine: under 100 at 0.29"), Offset < 100.0f);
	Config->GetContinentalnessTerrainParams(0.32f, Offset, ScaleMult);
	AddInfo(FString::Printf(TEXT("fine: offset %.1f at 0.32"), Offset));
	TestTrue(TEXT("fine: over 7,900 at 0.32"), Offset > 7900.0f);

	// The GPU tables: VOXELGEN_CURVE_TABLE_COUNT tables of VOXELGEN_FINE_CURVE_SAMPLES floats, the two curves in tables 0 and 1
	constexpr int32 Float4sPerTable = VOXELGEN_FINE_CURVE_SAMPLES / 4;
	TestEqual(TEXT("fine: the GPU tables' size"), Config->BakedGpuCurveTables.Num(), VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable);
	if (Config->BakedGpuCurveTables.Num() == VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable && Config->BakedHeightCurve.Num() == 256)
	{
		int32 Mismatches = 0;
		for (int32 Index = 0; Index < VOXELGEN_FINE_CURVE_SAMPLES; ++Index)
		{
			const FVector4f& Offsets = Config->BakedGpuCurveTables[VOXELGEN_CURVE_TABLE_CONT_OFFSET * Float4sPerTable + Index / 4];
			const FVector4f& Scales = Config->BakedGpuCurveTables[VOXELGEN_CURVE_TABLE_CONT_SCALE * Float4sPerTable + Index / 4];
			Mismatches += Offsets[Index % 4] != Config->BakedHeightCurve[Index] ? 1 : 0;
			Mismatches += Scales[Index % 4] != Config->BakedHeightScaleCurve[Index] ? 1 : 0;
		}
		TestEqual(TEXT("fine: the GPU tables hold the baked curves"), Mismatches, 0);
	}

	// The coarse bake of the same curve ramps over the sample around the step
	Config->bFineContinentalnessCurves = false;
	Config->RebuildBakedCurves();
	Config->BuildGpuData();
	TestEqual(TEXT("coarse: 32 height samples"), Config->BakedHeightCurve.Num(), 32);
	TestEqual(TEXT("coarse: no GPU tables"), Config->BakedGpuCurveTables.Num(), 0);
	Config->GetContinentalnessTerrainParams(0.32f, Offset, ScaleMult);
	AddInfo(FString::Printf(TEXT("coarse: offset %.1f at 0.32"), Offset));
	TestTrue(TEXT("coarse: between 500 and 7,500 at 0.32"), Offset > 500.0f && Offset < 7500.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCurveBakeLookupTest, "VoxelWorlds.Biome.CurveBake.Lookup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCurveBakeLookupTest::RunTest(const FString& Parameters)
{
	TArray<float> Samples;
	Samples.SetNum(256);
	for (int32 Index = 0; Index < Samples.Num(); ++Index)
	{
		Samples[Index] = 100.0f * FMath::Sin(0.1f * Index) + static_cast<float>(Index);
	}
	auto At = [](float Index) { return -1.0f + 2.0f * Index / 255.0f; };
	constexpr float Missing = -7.0f;

	for (const int32 Index : { 0, 100, 255 })
	{
		TestEqual(*FString::Printf(TEXT("sample %d"), Index), FVoxelCurveBake::Eval(Samples, At(Index), Missing), Samples[Index], 1e-3f);
	}
	TestEqual(TEXT("midway between 100 and 101"), FVoxelCurveBake::Eval(Samples, At(100.5f), Missing),
		0.5f * (Samples[100] + Samples[101]), 1e-3f);
	TestEqual(TEXT("-1.5 reads the first sample"), FVoxelCurveBake::Eval(Samples, -1.5f, Missing), Samples[0], 1e-3f);
	TestEqual(TEXT("1.5 reads the last sample"), FVoxelCurveBake::Eval(Samples, 1.5f, Missing), Samples[255], 1e-3f);
	TestEqual(TEXT("an empty table gives the missing value"), FVoxelCurveBake::Eval(TArray<float>(), 0.3f, Missing), Missing);
	TestEqual(TEXT("a table of one sample gives the missing value"), FVoxelCurveBake::Eval(TArray<float>({ 5.0f }), 0.3f, Missing), Missing);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCurveBakeDegenerateTest, "VoxelWorlds.Biome.CurveBake.Degenerate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCurveBakeDegenerateTest::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>();

	// Every sample of a table equal to a value
	auto AllEqual = [this](const TCHAR* Name, const TArray<float>& Samples, float Value)
	{
		TestEqual(*FString::Printf(TEXT("%s: 256 samples"), Name), Samples.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
		int32 Others = 0;
		for (const float Sample : Samples)
		{
			Others += Sample == Value ? 0 : 1;
		}
		TestEqual(*FString::Printf(TEXT("%s: samples not %f"), Name, Value), Others, 0);
	};

	// The scale curve with no keys: its identity, 1
	Config->ErosionHeightScaleCurve.GetRichCurve()->Reset();
	Config->RebuildBakedCurves();
	AllEqual(TEXT("scale, no keys"), Config->BakedErosionHeightScale, 1.0f);

	// The scale curve at -3: clamped to 0
	Config->ErosionHeightScaleCurve.GetRichCurve()->AddKey(0.0f, -3.0f);
	Config->RebuildBakedCurves();
	AllEqual(TEXT("scale, a key at -3"), Config->BakedErosionHeightScale, 0.0f);

	// The ridge curve from -1 to 2: clamped to [0, 1]
	{
		FRichCurve* Ridge = Config->ErosionRidgeCurve.GetRichCurve();
		Ridge->Reset();
		Ridge->AddKey(-1.0f, -1.0f);
		Ridge->AddKey(1.0f, 2.0f);
		for (auto It = Ridge->GetKeyHandleIterator(); It; ++It)
		{
			Ridge->SetKeyInterpMode(*It, RCIM_Linear);
		}
	}
	Config->RebuildBakedCurves();
	TestEqual(TEXT("ridge: 256 samples"), Config->BakedErosionRidge.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	int32 OutOfRange = 0;
	for (const float Sample : Config->BakedErosionRidge)
	{
		OutOfRange += (Sample < 0.0f || Sample > 1.0f) ? 1 : 0;
	}
	TestEqual(TEXT("ridge: samples outside [0, 1]"), OutOfRange, 0);
	if (Config->BakedErosionRidge.Num() == VOXELGEN_FINE_CURVE_SAMPLES)
	{
		TestEqual(TEXT("ridge: 0 at -1"), Config->BakedErosionRidge[0], 0.0f);
		TestEqual(TEXT("ridge: 1 at 1"), Config->BakedErosionRidge.Last(), 1.0f);
	}

	// The shape weight curve with no keys: its identity, 1
	Config->ErosionShapeWeightCurve.GetRichCurve()->Reset();
	Config->RebuildBakedCurves();
	AllEqual(TEXT("shape weight, no keys"), Config->BakedErosionShapeWeight, 1.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsFingerprintTest, "VoxelWorlds.Generation.TerrainRegions.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsFingerprintTest::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>();
	Biomes->bEnableContinentalness = true;
	Biomes->RebuildBakedCurves();
	Biomes->BuildGpuData();
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->BiomeConfiguration = Biomes;

	const FString Before = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;

	Biomes->bFineContinentalnessCurves = false;
	const FString Off = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestFalse(TEXT("flag off: no TerrainRegions term"), Off.Contains(TEXT("TerrainRegions")));
	TestEqual(TEXT("flag off: the fingerprint it had"), Off, Before);
	TestTrue(TEXT("flag off: nothing described"), Biomes->DescribeTerrainRegions(true).IsEmpty());

	Biomes->bFineContinentalnessCurves = true;
	const FString On = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestEqual(TEXT("flag on: the description"), Biomes->DescribeTerrainRegions(true), FString(TEXT("FineCont=1")));
	TestTrue(TEXT("flag on: the term"), On.Contains(FString::Printf(TEXT("TerrainRegions=1:%08X"), FCrc::StrCrc32(TEXT("FineCont=1")))));

	Biomes->bEnableContinentalness = false;
	const FString ContOff = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestFalse(TEXT("continentalness off: the flag adds no term"), ContOff.Contains(TEXT("TerrainRegions")));

	// The erosion field: on, it adds the term, with the line's parts joined by ';' and none leading
	Biomes->bFineContinentalnessCurves = false;
	Biomes->bEnableErosion = true;
	Biomes->RebuildBakedCurves();
	Biomes->BuildGpuData();
	const uint32 Curves = FVoxelCurveBake::Hash(Biomes->BakedErosionShapeWeight,
		FVoxelCurveBake::Hash(Biomes->BakedErosionRidge, FVoxelCurveBake::Hash(Biomes->BakedErosionHeightScale)));
	const FString ErosionLine = FString::Printf(TEXT("Erosion=1;EroFreq=%.9g;EroSeed=%d;EroEq=%d;EroCurves=%08X"),
		Biomes->ErosionNoiseFrequency, Biomes->ErosionSeedOffset, Biomes->bEqualizeErosion ? 1 : 0, Curves);
	TestEqual(TEXT("erosion on: the description"), Biomes->DescribeTerrainRegions(true), ErosionLine);
	const FString ErosionOn = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestTrue(TEXT("erosion on: the term"), ErosionOn.Contains(FString::Printf(TEXT("TerrainRegions=1:%08X"), FCrc::StrCrc32(*ErosionLine))));

	// With the fine bake too, the fine bake's part first
	Biomes->bEnableContinentalness = true;
	Biomes->bFineContinentalnessCurves = true;
	TestEqual(TEXT("fine bake and erosion: the description"), Biomes->DescribeTerrainRegions(true), FString(TEXT("FineCont=1;")) + ErosionLine);
	Biomes->bEnableContinentalness = false;
	Biomes->bFineContinentalnessCurves = false;

	// One key of the ridge curve moved: another term
	if (FRichCurve* Ridge = Biomes->ErosionRidgeCurve.GetRichCurve(); Ridge && Ridge->Keys.Num() > 2)
	{
		Ridge->Keys[2].Value = 0.9f;
	}
	else
	{
		AddError(TEXT("the default ridge curve has under 3 keys"));
	}
	Biomes->RebuildBakedCurves();
	Biomes->BuildGpuData();
	const FString RidgeMoved = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestTrue(TEXT("a ridge key moved: still a term"), RidgeMoved.Contains(TEXT("TerrainRegions=1:")));
	TestNotEqual(TEXT("a ridge key moved: another fingerprint"), RidgeMoved, ErosionOn);

	// The noise shape (D234): on, it adds its part after the erosion's; a moved key changes it
	Biomes->bEnableErosion = false;
	TestTrue(TEXT("shape off: nothing described"), Biomes->DescribeTerrainRegions(true).IsEmpty());
	Biomes->bEnableNoiseShape = true;
	Biomes->RebuildBakedCurves();
	Biomes->BuildGpuData();
	const FString ShapeLine = FString::Printf(TEXT("NoiseShape=%08X"), FVoxelCurveBake::Hash(Biomes->BakedNoiseShape));
	TestEqual(TEXT("shape on: the description"), Biomes->DescribeTerrainRegions(true), ShapeLine);
	const FString ShapeOn = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestTrue(TEXT("shape on: the term"), ShapeOn.Contains(FString::Printf(TEXT("TerrainRegions=1:%08X"), FCrc::StrCrc32(*ShapeLine))));
	Biomes->bEnableErosion = true;
	const uint32 MovedCurves = FVoxelCurveBake::Hash(Biomes->BakedErosionShapeWeight,
		FVoxelCurveBake::Hash(Biomes->BakedErosionRidge, FVoxelCurveBake::Hash(Biomes->BakedErosionHeightScale)));
	const FString MovedErosionLine = FString::Printf(TEXT("Erosion=1;EroFreq=%.9g;EroSeed=%d;EroEq=%d;EroCurves=%08X"),
		Biomes->ErosionNoiseFrequency, Biomes->ErosionSeedOffset, Biomes->bEqualizeErosion ? 1 : 0, MovedCurves);
	TestEqual(TEXT("erosion and shape: the description"), Biomes->DescribeTerrainRegions(true), MovedErosionLine + TEXT(";") + ShapeLine);
	Biomes->bEnableErosion = false;
	if (FRichCurve* Shape = Biomes->NoiseShapeCurve.GetRichCurve(); Shape && Shape->Keys.Num() > 1)
	{
		Shape->Keys[1].Value = 0.9f;
	}
	else
	{
		AddError(TEXT("the default shape curve has under 2 keys"));
	}
	Biomes->RebuildBakedCurves();
	Biomes->BuildGpuData();
	const FString ShapeMoved = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestTrue(TEXT("a shape key moved: still a term"), ShapeMoved.Contains(TEXT("TerrainRegions=1:")));
	TestNotEqual(TEXT("a shape key moved: another fingerprint"), ShapeMoved, ShapeOn);

	// A planet ignores the erosion field and the noise shape: they change no voxel, so they add no term
	Biomes->bEnableErosion = true;
	Config->WorldMode = EWorldMode::SphericalPlanet;
	const FString PlanetOn = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestFalse(TEXT("planet: erosion and shape on add no term"), PlanetOn.Contains(TEXT("TerrainRegions")));
	Biomes->bEnableErosion = false;
	Biomes->bEnableNoiseShape = false;
	const FString PlanetOff = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestEqual(TEXT("planet: the same fingerprint as with both off"), PlanetOn, PlanetOff);
	Biomes->bEnableContinentalness = true;
	Biomes->bFineContinentalnessCurves = true;
	const FString PlanetFine = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
	TestNotEqual(TEXT("planet: the fine bake still changes it"), PlanetFine, PlanetOff);
	TestTrue(TEXT("planet: the fine bake's term"), PlanetFine.Contains(TEXT("TerrainRegions=1:")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
