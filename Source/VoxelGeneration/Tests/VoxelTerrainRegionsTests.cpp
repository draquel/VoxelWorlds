// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include <initializer_list>
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelBiomeConfiguration.h"
#include "InfinitePlaneWorldMode.h"
#include "IVoxelWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelColumnHeights.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelSurfaceQuery.h"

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

// ---------------------------------------------------------------------------
// The erosion field on the CPU (D225): a height scale and a ridge weight per region.
//
// - Generation.TerrainRegions.Defaults: the settings' defaults (off), the default curves and their 256-sample bake, a
//   snapshot's defaults and the gain of 1 with the field off.
// - Generation.TerrainRegions.HeightScale: a scale curve constant 0.5 halves the height's distance from its centre; the
//   column's Erosion is SampleErosion's.
// - Generation.TerrainRegions.Ridge: a ridge curve constant 0 is the world with erosion off, constant 1 the world with
//   the ridged terrain noise, both bit for bit; 0.5 their mean.
// - Generation.TerrainRegions.Bounds: GetTerrainHeightBounds contains the heights with the default curves and widens by
//   the scale table's maximum.
// - Generation.TerrainRegions.CopiesAgree: the mode's height, the column pass's and the valley network's ground agree
//   bit for bit on the plane and the island where no valley carves; the column pass's Erosion is SampleErosion's.
// - Generation.TerrainRegions.PlanetIgnores: a planet with erosion and the shape on has the surface of its twin without,
//   and the settings check warns once, naming each.
//
// The shape curve on the hill noise (D234):
//
// - Generation.TerrainRegions.ShapeIdentity: the shape on with the identity curve changes no height; the shape off is the
//   chain's bits.
// - Generation.TerrainRegions.Terraces: a four-step curve puts the heights on four levels.
// - Generation.TerrainRegions.ShapeWeight: the erosion's third table says where the curve acts.
// ---------------------------------------------------------------------------

namespace VoxelTerrainRegionsTest
{
	/**
	 * Sets a curve to a constant: one key.
	 * @param Curve The curve
	 * @param Value Its value everywhere
	 */
	static void SetConstant(FRuntimeFloatCurve& Curve, float Value)
	{
		if (FRichCurve* Rich = Curve.GetRichCurve())
		{
			Rich->Reset();
			Rich->AddKey(0.0f, Value);
		}
	}

	/**
	 * Sets a curve to linear keys.
	 * @param Curve The curve
	 * @param Keys The keys (time, value), in time order
	 */
	static void SetKeys(FRuntimeFloatCurve& Curve, std::initializer_list<FVector2f> Keys)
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
	 * Sets the shape curve to four steps: -1 up to -0.52, -0.33 from -0.48 to -0.02, 0.33 from 0.02 to 0.48, 1 from 0.52.
	 * @param Curve The shape curve
	 */
	static void SetFourSteps(FRuntimeFloatCurve& Curve)
	{
		SetKeys(Curve, { { -1.0f, -1.0f }, { -0.52f, -1.0f }, { -0.48f, -0.33f }, { -0.02f, -0.33f },
			{ 0.02f, 0.33f }, { 0.48f, 0.33f }, { 0.52f, 1.0f }, { 1.0f, 1.0f } });
	}

	/**
	 * A snapshot of the regions plane's configuration with the settings given.
	 * @param Biomes The configuration (its curves already set and baked)
	 * @param bErosion Whether the erosion field is on
	 * @param bShape Whether the noise shape is on
	 * @return The snapshot
	 */
	static FVoxelBiomeSnapshot Snapshot(UVoxelBiomeConfiguration* Biomes, bool bErosion, bool bShape)
	{
		Biomes->bEnableErosion = bErosion;
		Biomes->bEnableNoiseShape = bShape;
		return FVoxelBiomeSnapshot::FromConfig(Biomes);
	}

	/**
	 * Bakes a configuration's curves and GPU data, as a test that sets curves must.
	 * @param Biomes The configuration
	 */
	static void Rebake(UVoxelBiomeConfiguration* Biomes)
	{
		Biomes->RebuildBakedCurves();
		Biomes->BuildGpuData();
	}

	/**
	 * @param Request A heightmap request
	 * @return Its sea level, height scale and base height
	 */
	static FWorldModeTerrainParams TerrainOf(const FVoxelNoiseGenerationRequest& Request)
	{
		return FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
	}

	/**
	 * A column of a Side x Side grid 397 uu apart, off the origin (about a third of the erosion field's wavelength at
	 * 0.0008, so the grid crosses gentle and rugged regions).
	 * @param Index The column, 0 to Side x Side - 1
	 * @param Side The grid's side
	 * @return The column's world (X, Y)
	 */
	static FVector2f ColumnAt(int32 Index, int32 Side)
	{
		return FVector2f(-3170.5f + static_cast<float>(Index % Side) * 397.0f, 1250.25f + static_cast<float>(Index / Side) * 397.0f);
	}

	/**
	 * @param A A float
	 * @param B A float
	 * @return Whether the two have the same bits
	 */
	static bool SameBits(float A, float B)
	{
		return FMemory::Memcmp(&A, &B, sizeof(float)) == 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsDefaultsTest,
	"VoxelWorlds.Generation.TerrainRegions.Defaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsDefaultsTest::RunTest(const FString& Parameters)
{
	const UVoxelBiomeConfiguration* Config = NewObject<UVoxelBiomeConfiguration>();
	TestFalse(TEXT("erosion is off by default"), Config->bEnableErosion);
	TestTrue(TEXT("the field's frequency"), Config->ErosionNoiseFrequency == 0.00001f);
	TestEqual(TEXT("the field's seed offset"), Config->ErosionSeedOffset, 3456);
	TestTrue(TEXT("the field is equalised"), Config->bEqualizeErosion);

	auto CheckKeys = [this](const TCHAR* Name, const FRuntimeFloatCurve& Curve, const TArray<FVector2f>& Expected)
	{
		const FRichCurve* Rich = Curve.GetRichCurveConst();
		if (!Rich || Rich->GetNumKeys() != Expected.Num())
		{
			AddError(FString::Printf(TEXT("%s: %d keys, %d expected"), Name, Rich ? Rich->GetNumKeys() : -1, Expected.Num()));
			return;
		}
		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			TestEqual(*FString::Printf(TEXT("%s key %d time"), Name, Index), Rich->Keys[Index].Time, Expected[Index].X);
			TestEqual(*FString::Printf(TEXT("%s key %d value"), Name, Index), Rich->Keys[Index].Value, Expected[Index].Y);
		}
	};
	CheckKeys(TEXT("height scale"), Config->ErosionHeightScaleCurve, { { -1.0f, 0.35f }, { 0.0f, 1.0f }, { 1.0f, 1.6f } });
	CheckKeys(TEXT("ridge"), Config->ErosionRidgeCurve, { { -1.0f, 0.0f }, { 0.2f, 0.0f }, { 0.7f, 1.0f }, { 1.0f, 1.0f } });
	CheckKeys(TEXT("shape weight"), Config->ErosionShapeWeightCurve, { { -1.0f, 1.0f }, { 1.0f, 1.0f } });

	TestEqual(TEXT("256 height scale samples"), Config->BakedErosionHeightScale.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	TestEqual(TEXT("256 ridge samples"), Config->BakedErosionRidge.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	TestEqual(TEXT("256 shape weight samples"), Config->BakedErosionShapeWeight.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	if (Config->BakedErosionHeightScale.Num() == VOXELGEN_FINE_CURVE_SAMPLES && Config->BakedErosionRidge.Num() == VOXELGEN_FINE_CURVE_SAMPLES)
	{
		TestEqual(TEXT("the height scale table at -1"), Config->BakedErosionHeightScale[0], 0.35f, 1e-6f);
		TestEqual(TEXT("the height scale table at 1"), Config->BakedErosionHeightScale.Last(), 1.6f, 1e-6f);
		TestEqual(TEXT("the ridge table at -1"), Config->BakedErosionRidge[0], 0.0f);
		TestEqual(TEXT("the ridge table at 1"), Config->BakedErosionRidge.Last(), 1.0f);
	}
	TestTrue(TEXT("erosion off: nothing described"), Config->DescribeTerrainRegions(true).IsEmpty());

	const FVoxelBiomeSnapshot Empty;
	TestFalse(TEXT("a snapshot's erosion is off"), Empty.bEnableErosion);
	TestEqual(TEXT("a snapshot's seed offset"), Empty.ErosionSeedOffset, 3456);
	TestTrue(TEXT("a snapshot's frequency"), Empty.ErosionNoiseFrequency == 0.00001f);
	TestFalse(TEXT("a snapshot is not equalised"), Empty.bEqualizeErosion);
	TestEqual(TEXT("a snapshot's gain"), Empty.GetTerrainNoiseGain(), 1.0f);

	const FVoxelBiomeSnapshot Off = FVoxelBiomeSnapshot::FromConfig(Config);
	TestFalse(TEXT("the default configuration's snapshot: erosion off"), Off.bEnableErosion);
	TestEqual(TEXT("the default configuration's snapshot: gain 1"), Off.GetTerrainNoiseGain(), 1.0f);
	TestEqual(TEXT("erosion off: SampleErosion is 0"), FInfinitePlaneWorldMode::SampleErosion(1234.5f, -987.25f, 203652, Off), 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsHeightScaleTest,
	"VoxelWorlds.Generation.TerrainRegions.HeightScale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsHeightScaleTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	SetConstant(Biomes->ErosionHeightScaleCurve, 0.5f);
	SetConstant(Biomes->ErosionRidgeCurve, 0.0f);
	Rebake(Biomes);

	const FVoxelBiomeSnapshot On = FVoxelBiomeSnapshot::FromConfig(Biomes);
	FVoxelBiomeSnapshot Off = On;
	Off.bEnableErosion = false;
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	int32 Columns = 0;
	int32 Outside = 0;
	int32 ErosionMismatches = 0;
	float WorstError = 0.0f;
	float MinErosion = 1.0f;
	float MaxErosion = -1.0f;
	for (int32 Index = 0; Index < 1024; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 32);
		const FVoxelTerrainColumnSample WithErosion = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &On);
		const FVoxelTerrainColumnSample Without = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Off);
		float Continentalness = 0.0f;
		const FWorldModeTerrainParams Effective = FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams(P.X, P.Y, Terrain, Request.NoiseParams, &On, Continentalness);
		const float Centre = Effective.SeaLevel + Effective.BaseHeight;
		const float Error = FMath::Abs((WithErosion.Height - Centre) - 0.5f * (Without.Height - Centre));
		WorstError = FMath::Max(WorstError, Error);
		Outside += Error > 1e-2f ? 1 : 0;
		ErosionMismatches += SameBits(WithErosion.Erosion, FInfinitePlaneWorldMode::SampleErosion(P.X, P.Y, Request.NoiseParams.Seed, On)) ? 0 : 1;
		MinErosion = FMath::Min(MinErosion, WithErosion.Erosion);
		MaxErosion = FMath::Max(MaxErosion, WithErosion.Erosion);
		++Columns;
	}
	AddInfo(FString::Printf(TEXT("worst error %.6f uu; erosion over the grid %.3f to %.3f"), WorstError, MinErosion, MaxErosion));
	TestEqual(TEXT("columns checked"), Columns, 1024);
	TestEqual(TEXT("columns whose distance from the centre is not half the erosion-off one's"), Outside, 0);
	TestEqual(TEXT("columns whose Erosion is not SampleErosion's"), ErosionMismatches, 0);
	TestTrue(TEXT("the field varies over the grid"), MaxErosion - MinErosion > 0.5f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsRidgeTest,
	"VoxelWorlds.Generation.TerrainRegions.Ridge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsRidgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	SetConstant(Biomes->ErosionHeightScaleCurve, 1.0f);
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	// The snapshot with the ridge curve a constant
	auto SnapshotWithRidge = [Biomes](float Ridge)
	{
		SetConstant(Biomes->ErosionRidgeCurve, Ridge);
		Rebake(Biomes);
		return FVoxelBiomeSnapshot::FromConfig(Biomes);
	};
	const FVoxelBiomeSnapshot Ridge0 = SnapshotWithRidge(0.0f);
	const FVoxelBiomeSnapshot Ridge1 = SnapshotWithRidge(1.0f);
	const FVoxelBiomeSnapshot RidgeHalf = SnapshotWithRidge(0.5f);
	FVoxelBiomeSnapshot Off = Ridge0;
	Off.bEnableErosion = false;
	FVoxelNoiseParams RidgedNoise = Request.NoiseParams;
	RidgedNoise.bRidged = true;

	int32 Ridge0Mismatches = 0;
	int32 Ridge1Mismatches = 0;
	int32 HalfOutside = 0;
	int32 RidgedDiffers = 0;
	float WorstHalfError = 0.0f;
	for (int32 Index = 0; Index < 1024; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 32);
		const float Plain = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Off).Height;
		const float Ridged = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, RidgedNoise, &Off).Height;
		const float At0 = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Ridge0).Height;
		const float At1 = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Ridge1).Height;
		const float AtHalf = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &RidgeHalf).Height;
		Ridge0Mismatches += SameBits(At0, Plain) ? 0 : 1;
		Ridge1Mismatches += SameBits(At1, Ridged) ? 0 : 1;
		const float HalfError = FMath::Abs(AtHalf - 0.5f * (Plain + Ridged));
		WorstHalfError = FMath::Max(WorstHalfError, HalfError);
		HalfOutside += HalfError > 1e-2f ? 1 : 0;
		RidgedDiffers += FMath::Abs(Ridged - Plain) > 1.0f ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("ridge 0.5: worst error %.6f uu; %d of 1024 columns where the ridged form is over 1 uu from the plain one"),
		WorstHalfError, RidgedDiffers));
	TestTrue(TEXT("the ridged form differs from the plain one"), RidgedDiffers > 512);
	TestEqual(TEXT("ridge 0: columns that differ from erosion off"), Ridge0Mismatches, 0);
	TestEqual(TEXT("ridge 1: columns that differ from the ridged world"), Ridge1Mismatches, 0);
	TestEqual(TEXT("ridge 0.5: columns not at the mean of the two"), HalfOutside, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsBoundsTest,
	"VoxelWorlds.Generation.TerrainRegions.Bounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsBoundsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	// The default curves: every height inside the bounds
	const FVoxelBiomeSnapshot Defaults = FVoxelBiomeSnapshot::FromConfig(Biomes);
	float Min = 0.0f;
	float Max = 0.0f;
	FInfinitePlaneWorldMode::GetTerrainHeightBounds(Terrain, &Defaults, Min, Max);
	int32 Outside = 0;
	float Lowest = MAX_FLT;
	float Highest = -MAX_FLT;
	for (int32 Index = 0; Index < 16384; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 128);
		const float Height = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Defaults).Height;
		Outside += (Height < Min || Height > Max) ? 1 : 0;
		Lowest = FMath::Min(Lowest, Height);
		Highest = FMath::Max(Highest, Height);
	}
	AddInfo(FString::Printf(TEXT("default curves: heights %.1f to %.1f, bounds %.1f to %.1f"), Lowest, Highest, Min, Max));
	TestEqual(TEXT("default curves: heights outside the bounds"), Outside, 0);

	// The scale curve a constant 1.6: the bounds' amplitude 1.6 times the erosion-off one's
	SetConstant(Biomes->ErosionHeightScaleCurve, 1.6f);
	Rebake(Biomes);
	const FVoxelBiomeSnapshot Scaled = FVoxelBiomeSnapshot::FromConfig(Biomes);
	FVoxelBiomeSnapshot Off = Scaled;
	Off.bEnableErosion = false;
	Off.RefreshTerrainNoiseGain();
	float ScaledMin = 0.0f, ScaledMax = 0.0f, OffMin = 0.0f, OffMax = 0.0f;
	FInfinitePlaneWorldMode::GetTerrainHeightBounds(Terrain, &Scaled, ScaledMin, ScaledMax);
	FInfinitePlaneWorldMode::GetTerrainHeightBounds(Terrain, &Off, OffMin, OffMax);
	const float ScaledAmplitude = 0.5f * (ScaledMax - ScaledMin);
	const float OffAmplitude = 0.5f * (OffMax - OffMin);
	AddInfo(FString::Printf(TEXT("amplitude %.3f with the scale 1.6, %.3f with erosion off"), ScaledAmplitude, OffAmplitude));
	TestEqual(TEXT("the gain"), Scaled.GetTerrainNoiseGain(), 1.6f, 1e-6f);
	TestEqual(TEXT("the amplitude with the scale 1.6"), ScaledAmplitude, 1.6f * OffAmplitude, 1e-2f);
	TestEqual(TEXT("the same centre"), 0.5f * (ScaledMax + ScaledMin), 0.5f * (OffMax + OffMin), 1e-2f);

	// A shape curve reaching 1.3 (erosion off): the amplitude 1.3 times the plain one's, and the heights inside
	SetKeys(Biomes->NoiseShapeCurve, { { -1.0f, -1.3f }, { 1.0f, 1.3f } });
	Rebake(Biomes);
	const FVoxelBiomeSnapshot Plain = Snapshot(Biomes, false, false);
	const FVoxelBiomeSnapshot Shaped = Snapshot(Biomes, false, true);
	float PlainMin = 0.0f, PlainMax = 0.0f, ShapedMin = 0.0f, ShapedMax = 0.0f;
	FInfinitePlaneWorldMode::GetTerrainHeightBounds(Terrain, &Plain, PlainMin, PlainMax);
	FInfinitePlaneWorldMode::GetTerrainHeightBounds(Terrain, &Shaped, ShapedMin, ShapedMax);
	TestEqual(TEXT("the gain with the shape off"), Plain.GetTerrainNoiseGain(), 1.0f);
	TestEqual(TEXT("the gain with a shape reaching 1.3"), Shaped.GetTerrainNoiseGain(), 1.3f, 1e-6f);
	TestEqual(TEXT("the amplitude with a shape reaching 1.3"), 0.5f * (ShapedMax - ShapedMin), 1.3f * 0.5f * (PlainMax - PlainMin), 1e-2f);
	int32 ShapedOutside = 0;
	for (int32 Index = 0; Index < 16384; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 128);
		const float Height = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Shaped).Height;
		ShapedOutside += (Height < ShapedMin || Height > ShapedMax) ? 1 : 0;
	}
	TestEqual(TEXT("shape reaching 1.3: heights outside the bounds"), ShapedOutside, 0);

	// A shape that stays inside [-1, 1] adds nothing; with the erosion's scale the gains multiply
	SetFourSteps(Biomes->NoiseShapeCurve);
	Rebake(Biomes);
	TestEqual(TEXT("the gain with a shape inside [-1, 1]"), Snapshot(Biomes, false, true).GetTerrainNoiseGain(), 1.0f);
	SetKeys(Biomes->NoiseShapeCurve, { { -1.0f, -1.3f }, { 1.0f, 1.3f } });
	Rebake(Biomes);
	TestEqual(TEXT("the gain with erosion (1.6) and a shape reaching 1.3"), Snapshot(Biomes, true, true).GetTerrainNoiseGain(), 1.6f * 1.3f, 1e-5f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsShapeIdentityTest,
	"VoxelWorlds.Generation.TerrainRegions.ShapeIdentity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsShapeIdentityTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	// The defaults: the shape curve is the identity, and a curve with no keys bakes to the same ramp
	const FRichCurve* Keys = Biomes->NoiseShapeCurve.GetRichCurveConst();
	TestFalse(TEXT("the shape is off by default"), NewObject<UVoxelBiomeConfiguration>()->bEnableNoiseShape);
	TestEqual(TEXT("256 shape samples"), Biomes->BakedNoiseShape.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	TestEqual(TEXT("the default shape curve's keys"), Keys ? Keys->GetNumKeys() : -1, 2);
	TArray<float> FromKeys = Biomes->BakedNoiseShape;
	Biomes->NoiseShapeCurve.GetRichCurve()->Reset();
	Rebake(Biomes);
	TestEqual(TEXT("a curve with no keys bakes to the identity ramp"), Biomes->BakedNoiseShape.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	int32 RampOff = 0;
	for (int32 Index = 0; Index < Biomes->BakedNoiseShape.Num() && Index < FromKeys.Num(); ++Index)
	{
		RampOff += FMath::Abs(Biomes->BakedNoiseShape[Index] - (-1.0f + 2.0f * static_cast<float>(Index) / 255.0f)) > 1e-6f ? 1 : 0;
		RampOff += FMath::Abs(Biomes->BakedNoiseShape[Index] - FromKeys[Index]) > 1e-5f ? 1 : 0;
	}
	TestEqual(TEXT("samples off the identity ramp"), RampOff, 0);
	SetKeys(Biomes->NoiseShapeCurve, { { -1.0f, -1.0f }, { 1.0f, 1.0f } });
	Rebake(Biomes);

	// Erosion off: the shape off is the chain's bits, the shape on with the identity within 1e-2 uu
	const FVoxelBiomeSnapshot Off = Snapshot(Biomes, false, false);
	const FVoxelBiomeSnapshot On = Snapshot(Biomes, false, true);
	TestEqual(TEXT("the shape table is not copied with the shape off"), Off.BakedNoiseShape.Num(), 0);
	int32 OffMismatches = 0;
	int32 Outside = 0;
	float Worst = 0.0f;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 64);
		float C = 0.0f;
		const float Chain = FInfinitePlaneWorldMode::NoiseToTerrainHeight(
			FInfinitePlaneWorldMode::SampleTerrainNoise2D(P.X, P.Y, Request.NoiseParams),
			FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams(P.X, P.Y, Terrain, Request.NoiseParams, &Off, C));
		const float WithOff = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Off).Height;
		const float WithOn = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &On).Height;
		OffMismatches += SameBits(WithOff, Chain) ? 0 : 1;
		Worst = FMath::Max(Worst, FMath::Abs(WithOn - WithOff));
		Outside += FMath::Abs(WithOn - WithOff) > 1e-2f ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("identity shape: worst difference %.6f uu"), Worst));
	TestEqual(TEXT("shape off: heights that differ from the chain"), OffMismatches, 0);
	TestEqual(TEXT("identity shape: heights more than 1e-2 uu from the shape off"), Outside, 0);

	// Erosion on with a constant scale 1 and ridge 0: the same with the weight 1 (the default curve)
	SetConstant(Biomes->ErosionHeightScaleCurve, 1.0f);
	SetConstant(Biomes->ErosionRidgeCurve, 0.0f);
	Rebake(Biomes);
	const FVoxelBiomeSnapshot ErosionOff = Snapshot(Biomes, true, false);
	const FVoxelBiomeSnapshot ErosionOn = Snapshot(Biomes, true, true);
	int32 ErosionOutside = 0;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 64);
		const float WithOff = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &ErosionOff).Height;
		const float WithOn = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &ErosionOn).Height;
		ErosionOutside += FMath::Abs(WithOn - WithOff) > 1e-2f ? 1 : 0;
	}
	TestEqual(TEXT("erosion on, identity shape: heights more than 1e-2 uu from the shape off"), ErosionOutside, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsTerracesTest,
	"VoxelWorlds.Generation.TerrainRegions.Terraces",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsTerracesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	SetFourSteps(Biomes->NoiseShapeCurve);
	Rebake(Biomes);
	const FVoxelBiomeSnapshot Snap = Snapshot(Biomes, false, true);
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	// The fixture has no continentalness: the centre is SeaLevel + BaseHeight
	const float Centre = Request.SeaLevel + Request.BaseHeight;
	const float Levels[4] = { -1.0f, -0.33f, 0.33f, 1.0f };
	int32 OnALevel = 0;
	constexpr int32 Columns = 16384;
	for (int32 Index = 0; Index < Columns; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 128);
		const float Height = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Snap).Height;
		for (const float Level : Levels)
		{
			if (FMath::Abs(Height - (Centre + Level * Request.HeightScale)) <= 0.01f * Request.HeightScale)
			{
				++OnALevel;
				break;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d of %d columns within 1 %% of the height scale of a level"), OnALevel, Columns));
	TestTrue(TEXT("at least 85 % of the heights on one of the four levels"), OnALevel * 100 >= Columns * 85);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsShapeWeightTest,
	"VoxelWorlds.Generation.TerrainRegions.ShapeWeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsShapeWeightTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	const FWorldModeTerrainParams Terrain = TerrainOf(Request);

	// Erosion on with the scale constant 1 and the ridge constant 0, so only the weight acts
	SetConstant(Biomes->ErosionHeightScaleCurve, 1.0f);
	SetConstant(Biomes->ErosionRidgeCurve, 0.0f);
	SetFourSteps(Biomes->NoiseShapeCurve);
	auto SnapshotWithWeight = [Biomes](std::initializer_list<FVector2f> Keys)
	{
		SetKeys(Biomes->ErosionShapeWeightCurve, Keys);
		Rebake(Biomes);
		return Snapshot(Biomes, true, true);
	};
	const FVoxelBiomeSnapshot Weight0 = SnapshotWithWeight({ { -1.0f, 0.0f }, { 1.0f, 0.0f } });
	const FVoxelBiomeSnapshot Weight1 = SnapshotWithWeight({ { -1.0f, 1.0f }, { 1.0f, 1.0f } });
	const FVoxelBiomeSnapshot Stepped = SnapshotWithWeight({ { -1.0f, 0.0f }, { 0.2f, 0.0f }, { 0.3f, 1.0f }, { 1.0f, 1.0f } });
	const FVoxelBiomeSnapshot ShapeOff = Snapshot(Biomes, true, false);
	const FVoxelBiomeSnapshot Terraced = Snapshot(Biomes, false, true);

	int32 Weight0Mismatches = 0;
	int32 Weight1Outside = 0;
	int32 Low = 0, High = 0, Between = 0;
	int32 LowMismatches = 0, HighOutside = 0;
	float Worst = 0.0f;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		const FVector2f P = ColumnAt(Index, 64);
		const FVoxelTerrainColumnSample Plain = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &ShapeOff);
		const float Full = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Terraced).Height;
		const float At0 = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Weight0).Height;
		const float At1 = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Weight1).Height;
		const FVoxelTerrainColumnSample AtStepped = FInfinitePlaneWorldMode::SampleTerrainColumn(P.X, P.Y, Terrain, Request.NoiseParams, &Stepped);
		Weight0Mismatches += SameBits(At0, Plain.Height) ? 0 : 1;
		Weight1Outside += FMath::Abs(At1 - Full) > 1e-2f ? 1 : 0;
		Worst = FMath::Max(Worst, FMath::Abs(At1 - Full));
		// A key that falls between two of the table's 256 samples is spread over one sample spacing (2/255), so the
		// columns within a spacing of the keys 0.2 and 0.3 are not compared
		if (Plain.Erosion < 0.19f)
		{
			++Low;
			LowMismatches += SameBits(AtStepped.Height, Plain.Height) ? 0 : 1;
		}
		else if (Plain.Erosion > 0.31f)
		{
			++High;
			HighOutside += FMath::Abs(AtStepped.Height - Full) > 1e-2f ? 1 : 0;
		}
		else
		{
			++Between;
		}
	}
	AddInfo(FString::Printf(TEXT("weight 1 against the shape alone: worst %.6f uu; columns below 0.19: %d, above 0.31: %d, between: %d"),
		Worst, Low, High, Between));
	TestTrue(TEXT("at least 256 columns compared under the ramp"), Low >= 256);
	TestTrue(TEXT("at least 256 columns compared over the ramp"), High >= 256);
	TestEqual(TEXT("weight 0: columns that differ from the shape off"), Weight0Mismatches, 0);
	TestEqual(TEXT("weight 1: columns more than 1e-2 uu from the shape alone"), Weight1Outside, 0);
	TestEqual(TEXT("stepped weight, erosion under 0.19: columns that differ from the shape off"), LowMismatches, 0);
	TestEqual(TEXT("stepped weight, erosion over 0.31: columns more than 1e-2 uu from the shape alone"), HighOutside, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsCopiesAgreeTest,
	"VoxelWorlds.Generation.TerrainRegions.CopiesAgree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsCopiesAgreeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	const FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Plane.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };

	// The fixture as a world configuration, with a valley configuration of the default settings
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	Config->NoiseParams = Plane.NoiseParams;
	Config->SeaLevel = Plane.SeaLevel;
	Config->HeightScale = Plane.HeightScale;
	Config->BaseHeight = Plane.BaseHeight;
	Config->ChunkSize = Plane.ChunkSize;
	Config->VoxelSize = Plane.VoxelSize;
	Config->BiomeConfiguration = Biomes;
	Config->ValleyConfiguration = NewObject<UVoxelValleyConfiguration>();
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Biomes);

	for (const EWorldMode Kind : { EWorldMode::InfinitePlane, EWorldMode::IslandBowl })
	{
		const TCHAR* Name = Kind == EWorldMode::InfinitePlane ? TEXT("plane") : TEXT("island");
		Config->WorldMode = Kind;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
		const TSharedPtr<const FVoxelValleyNetwork> Network = Mode->GetValleyNetwork();
		if (!Network.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: no valley network"), Name));
			continue;
		}
		const FVoxelValleyGround& Ground = Network->GetGround();

		// The first chunk off the origin, on a walk 5 chunks a step, where a valley carves at most half the sampled columns
		// (every second voxel along X and Y, as the comparison below samples them)
		FIntVector ChunkCoord(3, -2, 0);
		for (int32 Step = 0; Step < 64; ++Step)
		{
			const FIntVector Candidate(3 + 5 * (Step % 8), -2 - 5 * (Step / 8), 0);
			const FVoxelNoiseGenerationRequest Probe = VoxelGenerationTestRequests::MakeWorldRequest(*Config, Candidate);
			const FVector Origin = Probe.GetChunkWorldPosition();
			int32 Uncarved = 0;
			for (int32 Y = 0; Y < Probe.ChunkSize; Y += 2)
			{
				for (int32 X = 0; X < Probe.ChunkSize; X += 2)
				{
					const FVector WorldPos = Origin + FVector(X * Probe.VoxelSize, Y * Probe.VoxelSize, 0.0f);
					Uncarved += Network->GetCarveWeightAt(WorldPos.X, WorldPos.Y) > 0.0f ? 0 : 1;
				}
			}
			if (Uncarved >= 128)
			{
				ChunkCoord = Candidate;
				break;
			}
		}
		FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeWorldRequest(*Config, ChunkCoord);
		Request.Valleys = Network;
		FVoxelColumnHeights Columns;
		FVoxelColumnHeights::Build(Request, *Mode, Snapshot, Columns);
		const int32 ChunkSize = Request.ChunkSize;
		if (Columns.Heights.Num() != ChunkSize * ChunkSize || Columns.Erosion.Num() != ChunkSize * ChunkSize)
		{
			AddError(FString::Printf(TEXT("%s: the column pass built %d heights and %d erosion values"), Name, Columns.Heights.Num(), Columns.Erosion.Num()));
			continue;
		}

		const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
		int32 Compared = 0;
		int32 Carved = 0;
		int32 ModeMismatches = 0;
		int32 GroundMismatches = 0;
		int32 ErosionMismatches = 0;
		for (int32 Y = 0; Y < ChunkSize; Y += 2)
		{
			for (int32 X = 0; X < ChunkSize; X += 2)
			{
				// The column's world position as the column pass forms it
				const FVector WorldPos = ChunkWorldPos + FVector(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f);
				const float FX = static_cast<float>(WorldPos.X);
				const float FY = static_cast<float>(WorldPos.Y);
				const int32 Column = X + Y * ChunkSize;
				ErosionMismatches += SameBits(Columns.Erosion[Column], FInfinitePlaneWorldMode::SampleErosion(FX, FY, Request.NoiseParams.Seed, Snapshot)) ? 0 : 1;
				if (Network->GetCarveWeightAt(WorldPos.X, WorldPos.Y) > 0.0f)
				{
					++Carved;
					continue;
				}
				const float ColumnHeight = Columns.Heights[Column];
				const float ModeHeight = Kind == EWorldMode::InfinitePlane
					? static_cast<const FInfinitePlaneWorldMode&>(*Mode).GetTerrainHeightAt(FX, FY, Request.NoiseParams)
					: static_cast<const FIslandBowlWorldMode&>(*Mode).GetTerrainHeightAt(FX, FY, Request.NoiseParams);
				const float GroundHeight = static_cast<float>(Ground.Height(WorldPos.X, WorldPos.Y));
				ModeMismatches += SameBits(ModeHeight, ColumnHeight) ? 0 : 1;
				GroundMismatches += SameBits(GroundHeight, ColumnHeight) ? 0 : 1;
				++Compared;
			}
		}
		AddInfo(FString::Printf(TEXT("%s: chunk (%d, %d): %d columns compared, %d carved by a valley"), Name, ChunkCoord.X, ChunkCoord.Y, Compared, Carved));
		TestTrue(*FString::Printf(TEXT("%s: at least 64 of the 256 columns uncarved"), Name), Compared >= 64);
		TestEqual(*FString::Printf(TEXT("%s: the mode's height differs from the column pass's"), Name), ModeMismatches, 0);
		TestEqual(*FString::Printf(TEXT("%s: the valley network's ground differs from the column pass's"), Name), GroundMismatches, 0);
		TestEqual(*FString::Printf(TEXT("%s: the column pass's Erosion differs from SampleErosion's"), Name), ErosionMismatches, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsPlanetIgnoresTest,
	"VoxelWorlds.Generation.TerrainRegions.PlanetIgnores",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsPlanetIgnoresTest::RunTest(const FString& Parameters)
{
	UVoxelBiomeConfiguration* BiomesOn = VoxelGenerationTestRequests::MakeSphericalParityBiomes();
	UVoxelBiomeConfiguration* BiomesOff = VoxelGenerationTestRequests::MakeSphericalParityBiomes();
	UVoxelWorldConfiguration* On = VoxelGenerationTestRequests::MakeSphericalParityWorld(BiomesOn);
	UVoxelWorldConfiguration* Off = VoxelGenerationTestRequests::MakeSphericalParityWorld(BiomesOff);
	ON_SCOPE_EXIT
	{
		BiomesOn->RemoveFromRoot();
		BiomesOff->RemoveFromRoot();
		On->RemoveFromRoot();
		Off->RemoveFromRoot();
	};
	BiomesOn->bEnableErosion = true;
	BiomesOn->ErosionNoiseFrequency = 0.0008f;
	VoxelTerrainRegionsTest::SetConstant(BiomesOn->ErosionHeightScaleCurve, 1.6f);
	VoxelTerrainRegionsTest::SetConstant(BiomesOn->ErosionRidgeCurve, 1.0f);
	BiomesOn->bEnableNoiseShape = true;
	VoxelTerrainRegionsTest::SetFourSteps(BiomesOn->NoiseShapeCurve);
	VoxelTerrainRegionsTest::Rebake(BiomesOn);

	const TSharedRef<IVoxelWorldMode> ModeOn = FVoxelWorldModeFactory::Create(*On);
	const TSharedRef<IVoxelWorldMode> ModeOff = FVoxelWorldModeFactory::Create(*Off);
	int32 Mismatches = 0;
	constexpr int32 Directions = 64;
	for (int32 Index = 0; Index < Directions; ++Index)
	{
		// A Fibonacci sphere's directions
		const double Z = 1.0 - (2.0 * Index + 1.0) / Directions;
		const double Ring = FMath::Sqrt(FMath::Max(0.0, 1.0 - Z * Z));
		const double Angle = Index * UE_DOUBLE_PI * (3.0 - FMath::Sqrt(5.0));
		const FVector Direction(Ring * FMath::Cos(Angle), Ring * FMath::Sin(Angle), Z);
		const FVector At = On->WorldOrigin + Direction * static_cast<double>(On->WorldRadius);
		const FVoxelTerrainSurfacePoint SurfaceOn = ModeOn->GetSurfaceOnUpLine(At, On->GetNoiseParams());
		const FVoxelTerrainSurfacePoint SurfaceOff = ModeOff->GetSurfaceOnUpLine(At, Off->GetNoiseParams());
		Mismatches += SurfaceOn.Position == SurfaceOff.Position ? 0 : 1;
	}
	TestEqual(TEXT("directions whose surface differs from the twin's without erosion"), Mismatches, 0);

	auto ErosionWarnings = [](const UVoxelWorldConfiguration& Config)
	{
		int32 Count = 0;
		for (const FString& Warning : Config.GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("erosion"), ESearchCase::IgnoreCase) ? 1 : 0;
		}
		return Count;
	};
	TestEqual(TEXT("the settings check: one warning that names erosion"), ErosionWarnings(*On), 1);
	TestEqual(TEXT("the twin without erosion: none"), ErosionWarnings(*Off), 0);
	auto ShapeWarnings = [](const UVoxelWorldConfiguration& Config)
	{
		int32 Count = 0;
		for (const FString& Warning : Config.GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("noise shape"), ESearchCase::IgnoreCase) ? 1 : 0;
		}
		return Count;
	};
	TestEqual(TEXT("the settings check: the same warning names the noise shape"), ShapeWarnings(*On), 1);
	TestEqual(TEXT("the twin without the shape: none"), ShapeWarnings(*Off), 0);

	// The shape alone is named too
	BiomesOn->bEnableErosion = false;
	TestEqual(TEXT("the shape alone: one warning that names it"), ShapeWarnings(*On), 1);
	TestEqual(TEXT("the shape alone: none that names erosion"), ErosionWarnings(*On), 0);
	return true;
}

// ---------------------------------------------------------------------------
// A biome's range of the erosion field.
//
// - Biome.ErosionRange.ClimateMatchesGeneration: on the regions plane with three biomes, one to a part of the erosion
//   field, the dominant biome the CPU generator writes in each column of a chunk is the climate query's at that column,
//   and the query's erosion is SampleErosion's; the surface conditions' and the material mix's biome at the column are
//   the generated dominant biome too.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelErosionRangeClimateMatchesGenerationTest,
	"VoxelWorlds.Biome.ErosionRange.ClimateMatchesGeneration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelErosionRangeClimateMatchesGenerationTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTerrainRegionsTest;
	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeRegionsPlane();
	UVoxelBiomeConfiguration* Biomes = Request.BiomeConfiguration;
	ON_SCOPE_EXIT { Biomes->RemoveFromRoot(); };
	VoxelGenerationTestRequests::SetErosionRangeBiomes(Biomes);
	Request.bEnableBiomes = true;
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Biomes);
	TestTrue(TEXT("the regions plane has the erosion field on"), Snapshot.bEnableErosion);

	FVoxelCPUNoiseGenerator CPUGenerator;
	CPUGenerator.Initialize();
	TArray<FVoxelData> Voxels;
	const bool bGenerated = CPUGenerator.GenerateChunkCPU(Request, Voxels);
	CPUGenerator.Shutdown();
	const int32 ChunkSize = Request.ChunkSize;
	if (!TestTrue(TEXT("the chunk is generated"), bGenerated && Voxels.Num() == ChunkSize * ChunkSize * ChunkSize))
	{
		return false;
	}

	FInfinitePlaneWorldMode Mode(TerrainOf(Request));
	Mode.SetBiomeSnapshot(Snapshot);
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	int32 Columns = 0;
	int32 BiomeMismatches = 0;
	int32 ErosionMismatches = 0;
	int32 ConditionsBiomeMismatches = 0;
	int32 MixBiomeMismatches = 0;
	TSet<uint8> Seen;
	for (int32 Y = 0; Y < ChunkSize; ++Y)
	{
		for (int32 X = 0; X < ChunkSize; ++X)
		{
			// The column's position as the generator forms it; every voxel of a column carries its dominant biome
			const FVector Column = ChunkWorldPos + FVector(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f);
			const uint8 Generated = Voxels[X + Y * ChunkSize].BiomeID;
			FVoxelClimateSample Climate;
			if (!FVoxelSurfaceQuery::QueryClimateAt(Mode, Column, Request.NoiseParams, Snapshot, nullptr, Climate))
			{
				AddError(TEXT("QueryClimateAt failed"));
				return false;
			}
			BiomeMismatches += Climate.BiomeID == Generated ? 0 : 1;
			ErosionMismatches += SameBits(Climate.Erosion, FInfinitePlaneWorldMode::SampleErosion(static_cast<float>(Column.X),
				static_cast<float>(Column.Y), Request.NoiseParams.Seed, Snapshot)) ? 0 : 1;
			// The surface conditions' and the material mix's biome at the column's generated height, with no sea and no conditioning
			const float Height = FVoxelSurfaceQuery::GetSurfaceHeight(Mode, static_cast<float>(Column.X), static_cast<float>(Column.Y), Request.NoiseParams);
			uint8 ConditionsMaterial = 0;
			uint8 ConditionsBiome = 0;
			FVoxelSurfaceQuery::QuerySurfaceConditions(static_cast<float>(Column.X), static_cast<float>(Column.Y), Height, Request.VoxelSize,
				Snapshot, Request.NoiseParams.Seed, false, 0.0f, ConditionsMaterial, ConditionsBiome);
			const FVoxelSurfaceMaterialMix Mix = FVoxelSurfaceQuery::QuerySurfaceMaterialMix(static_cast<float>(Column.X), static_cast<float>(Column.Y),
				Height, Snapshot, Request.NoiseParams.Seed, false, 0.0f);
			ConditionsBiomeMismatches += ConditionsBiome == Generated ? 0 : 1;
			MixBiomeMismatches += Mix.BiomeID == Generated ? 0 : 1;
			Seen.Add(Generated);
			++Columns;
		}
	}
	AddInfo(FString::Printf(TEXT("%d columns, %d distinct biomes in the chunk"), Columns, Seen.Num()));
	TestEqual(TEXT("columns checked"), Columns, ChunkSize * ChunkSize);
	TestTrue(TEXT("the chunk crosses at least two of the erosion ranges (two biomes)"), Seen.Num() >= 2);
	TestEqual(TEXT("columns whose generated biome is not the climate query's"), BiomeMismatches, 0);
	TestEqual(TEXT("columns whose climate erosion is not SampleErosion's"), ErosionMismatches, 0);
	TestEqual(TEXT("columns whose surface conditions' biome is not the generated one"), ConditionsBiomeMismatches, 0);
	TestEqual(TEXT("columns whose material mix's biome is not the generated one"), MixBiomeMismatches, 0);
	return true;
}


// ---------------------------------------------------------------------------
// The cost of the region terms on the CPU.
//
// - Generation.TerrainRegions.Timing: the same 64 chunks of the steep plane's terrain with continentalness on, five
//   passes each, with the region settings off, erosion alone, the shape alone and everything (the fine bake of the
//   continentalness curves included); logs "[RegionTiming] <setting> median_ms=<ms a chunk>" and asserts that every chunk
//   generated and that each setting's chunks differ from the off chunks, and nothing about a time.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTerrainRegionsTimingTest,
	"VoxelWorlds.Generation.TerrainRegions.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTerrainRegionsTimingTest::RunTest(const FString& Parameters)
{
	namespace Requests = VoxelGenerationTestRequests;

	// The four settings: continentalness on in each (frequency 0.0008, equalised, the default curves); the regions' erosion
	// field, banded shape weight and four terraces as the parity cases set them
	struct FSetting
	{
		const TCHAR* Name;
		bool bFine;
		bool bErosion;
		bool bShape;
	};
	const FSetting Settings[] = {
		{ TEXT("off"), false, false, false },
		{ TEXT("erosion"), false, true, false },
		{ TEXT("shape"), false, false, true },
		{ TEXT("all"), true, true, true },
	};
	constexpr int32 SettingCount = UE_ARRAY_COUNT(Settings);

	TArray<UVoxelBiomeConfiguration*> Configurations;
	ON_SCOPE_EXIT
	{
		for (UVoxelBiomeConfiguration* Configuration : Configurations)
		{
			Configuration->RemoveFromRoot();
		}
	};
	TArray<FVoxelNoiseGenerationRequest> Bases;
	for (const FSetting& Setting : Settings)
	{
		UVoxelBiomeConfiguration* Biomes = Requests::MakeRegionsBiomes();
		Configurations.Add(Biomes);
		Biomes->bEnableContinentalness = true;
		Biomes->ContinentalnessNoiseFrequency = 0.0008f;
		Biomes->bEqualizeContinentalness = true;
		Biomes->bFineContinentalnessCurves = Setting.bFine;
		Biomes->bEnableErosion = Setting.bErosion;
		Biomes->bEnableNoiseShape = Setting.bShape;
		Biomes->RebuildBakedCurves();
		Biomes->BuildGpuData();
		FVoxelNoiseGenerationRequest Base = Requests::MakeSteepPlane();
		Base.BiomeConfiguration = Biomes;
		Bases.Add(Base);
	}

	// 64 chunks: 4 x 4 columns of chunks, 4 layers around the surface (the terrain reaches +-3000 uu, a chunk is 2400)
	TArray<FIntVector> Chunks;
	for (int32 Z = -2; Z <= 1; ++Z)
	{
		for (int32 Y = -2; Y <= 1; ++Y)
		{
			for (int32 X = -2; X <= 1; ++X)
			{
				Chunks.Add(FIntVector(X, Y, Z));
			}
		}
	}

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	auto Generate = [&](int32 SettingIndex, const FIntVector& Coord, TArray<FVoxelData>& OutVoxels)
	{
		FVoxelNoiseGenerationRequest Request = Bases[SettingIndex];
		Request.ChunkCoord = Coord;
		Request.LODLevel = 0;
		return Generator.GenerateChunkCPU(Request, OutVoxels);
	};

	// Every chunk generated, and each setting's differ from the off chunks
	int32 NotGenerated = 0;
	int32 Differing[SettingCount] = {};
	for (const FIntVector& Coord : Chunks)
	{
		TArray<FVoxelData> Off;
		NotGenerated += Generate(0, Coord, Off) ? 0 : 1;
		for (int32 Index = 1; Index < SettingCount; ++Index)
		{
			TArray<FVoxelData> On;
			NotGenerated += Generate(Index, Coord, On) ? 0 : 1;
			const bool bSame = On.Num() == Off.Num() && FMemory::Memcmp(On.GetData(), Off.GetData(), On.Num() * sizeof(FVoxelData)) == 0;
			Differing[Index] += bSame ? 0 : 1;
		}
	}
	TestEqual(TEXT("chunks that did not generate"), NotGenerated, 0);
	for (int32 Index = 1; Index < SettingCount; ++Index)
	{
		TestTrue(FString::Printf(TEXT("%s: some chunk differs from the off chunks"), Settings[Index].Name), Differing[Index] > 0);
		AddInfo(FString::Printf(TEXT("%s: %d of %d chunks differ from off"), Settings[Index].Name, Differing[Index], Chunks.Num()));
	}

	// Five timed passes, the settings alternated inside each pass so a drift in the machine falls on all four
	constexpr int32 Passes = 5;
	TArray<double> PassMs[SettingCount];
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		for (int32 Index = 0; Index < SettingCount; ++Index)
		{
			const double Start = FPlatformTime::Seconds();
			for (const FIntVector& Coord : Chunks)
			{
				TArray<FVoxelData> Voxels;
				NotGenerated += Generate(Index, Coord, Voxels) ? 0 : 1;
			}
			PassMs[Index].Add((FPlatformTime::Seconds() - Start) * 1000.0 / Chunks.Num());
		}
	}
	TestEqual(TEXT("chunks that did not generate in the timed passes"), NotGenerated, 0);
	for (int32 Index = 0; Index < SettingCount; ++Index)
	{
		PassMs[Index].Sort();
		const double Median = PassMs[Index][Passes / 2];
		const FString Line = FString::Printf(TEXT("[RegionTiming] %s median_ms=%.3f min_ms=%.3f max_ms=%.3f"), Settings[Index].Name, Median, PassMs[Index][0], PassMs[Index].Last());
		UE_LOG(LogTemp, Display, TEXT("%s"), *Line);
		AddInfo(Line);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
