// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Cave entrances (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6; D227, D241).
//
// - Generation.CaveEntrances.Settings: the defaults, Sanitized holding each value in its range, Describe empty when off
//   and the same for two settings that sanitise alike.
// - Generation.CaveEntrances.Fingerprint: the save fingerprint's term and the settings warnings.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceSettingsTest,
	"VoxelWorlds.Generation.CaveEntrances.Settings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceSettingsTest::RunTest(const FString& Parameters)
{
	const FVoxelCaveEntranceSettings Defaults;
	TestFalse(TEXT("entrances are off by default"), Defaults.bEnableEntrances);
	TestEqual(TEXT("CellSize"), Defaults.CellSize, 30000.0f);
	TestEqual(TEXT("Candidates"), Defaults.Candidates, 8);
	TestEqual(TEXT("Probability"), Defaults.Probability, 1.0f);
	TestEqual(TEXT("DescentAngle"), Defaults.DescentAngle, 30.0f);
	TestEqual(TEXT("MaxLength"), Defaults.MaxLength, 20000.0f);
	TestEqual(TEXT("Width"), Defaults.Width, 400.0f);
	TestEqual(TEXT("SlopeMin"), Defaults.SlopeMin, 0.0f);
	TestEqual(TEXT("SlopeMax"), Defaults.SlopeMax, 90.0f);
	TestEqual(TEXT("IntoSlopeMinAngle"), Defaults.IntoSlopeMinAngle, 10.0f);
	TestTrue(TEXT("a default struct is already inside its ranges"), Defaults.Sanitized(75.0f).Describe().IsEmpty());

	// Each setting at its edges, with a voxel of 75
	FVoxelCaveEntranceSettings Low;
	Low.Candidates = 0;
	Low.Probability = 2.0f;
	Low.CellSize = 10.0f;
	Low.Width = 10.0f;
	Low.DescentAngle = 0.0f;
	Low.MaxLength = 0.0f;
	Low.SlopeMin = 60.0f;
	Low.SlopeMax = 20.0f;
	Low.IntoSlopeMinAngle = -5.0f;
	const FVoxelCaveEntranceSettings HeldLow = Low.Sanitized(75.0f);
	TestEqual(TEXT("Candidates 0 is held to 1"), HeldLow.Candidates, 1);
	TestEqual(TEXT("Probability 2 is held to 1"), HeldLow.Probability, 1.0f);
	TestEqual(TEXT("CellSize 10 is held to 5000"), HeldLow.CellSize, 5000.0f);
	TestEqual(TEXT("Width 10 is held to two voxels"), HeldLow.Width, 150.0f);
	TestEqual(TEXT("DescentAngle 0 is held to 10"), HeldLow.DescentAngle, 10.0f);
	TestEqual(TEXT("MaxLength 0 is held to 600"), HeldLow.MaxLength, 600.0f);
	TestEqual(TEXT("the slope range given upside down is swapped (min)"), HeldLow.SlopeMin, 20.0f);
	TestEqual(TEXT("... (max)"), HeldLow.SlopeMax, 60.0f);
	TestEqual(TEXT("IntoSlopeMinAngle -5 is held to 0"), HeldLow.IntoSlopeMinAngle, 0.0f);

	FVoxelCaveEntranceSettings High;
	High.Candidates = 64;
	High.Probability = -1.0f;
	High.CellSize = 1.0e7f;
	High.Width = 100000.0f;
	High.DescentAngle = 90.0f;
	High.MaxLength = 1.0e7f;
	High.SlopeMin = -10.0f;
	High.SlopeMax = 200.0f;
	High.IntoSlopeMinAngle = 400.0f;
	const FVoxelCaveEntranceSettings HeldHigh = High.Sanitized(75.0f);
	TestEqual(TEXT("Candidates 64 is held to 32"), HeldHigh.Candidates, 32);
	TestEqual(TEXT("Probability -1 is held to 0"), HeldHigh.Probability, 0.0f);
	TestEqual(TEXT("CellSize is held to 400000"), HeldHigh.CellSize, 400000.0f);
	TestEqual(TEXT("Width 100000 is held to 1600"), HeldHigh.Width, 1600.0f);
	TestEqual(TEXT("DescentAngle 90 is held to 60"), HeldHigh.DescentAngle, 60.0f);
	TestEqual(TEXT("MaxLength is held to 60000"), HeldHigh.MaxLength, 60000.0f);
	TestEqual(TEXT("SlopeMin -10 is held to 0"), HeldHigh.SlopeMin, 0.0f);
	TestEqual(TEXT("SlopeMax 200 is held to 90"), HeldHigh.SlopeMax, 90.0f);
	TestEqual(TEXT("IntoSlopeMinAngle is held to 90"), HeldHigh.IntoSlopeMinAngle, 90.0f);

	// A coarse voxel raises the least width, and the range stays whole
	FVoxelCaveEntranceSettings Narrow;
	Narrow.Width = 100.0f;
	TestEqual(TEXT("a voxel of 400 holds the width to 800"), Narrow.Sanitized(400.0f).Width, 800.0f);

	// The description: empty when off, and one text for settings that sanitise alike
	FVoxelCaveEntranceSettings A;
	TestTrue(TEXT("Describe is empty when entrances are off"), A.Describe().IsEmpty());
	A.bEnableEntrances = true;
	TestEqual(TEXT("the format with the defaults on"), A.Describe(),
		FString(TEXT("Cell=30000.0;Candidates=8;Probability=1.0000;Angle=30.00;Length=20000.0;Width=400.0;Slope=0.00-90.00;Into=10.00")));
	FVoxelCaveEntranceSettings B;
	B.bEnableEntrances = true;
	B.Candidates = 100;
	B.Probability = 5.0f;
	FVoxelCaveEntranceSettings C;
	C.bEnableEntrances = true;
	C.Candidates = 32;
	TestEqual(TEXT("two settings that sanitise alike describe alike"), B.Sanitized(75.0f).Describe(), C.Sanitized(75.0f).Describe());
	C.Candidates = 31;
	TestNotEqual(TEXT("... and a setting that sanitises differently does not"), B.Sanitized(75.0f).Describe(), C.Sanitized(75.0f).Describe());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceFingerprintTest,
	"VoxelWorlds.Generation.CaveEntrances.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceFingerprintTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Config->CaveConfiguration = Caves;
	Config->bEnableCaves = true;

	auto CountWarnings = [Config](const TCHAR* Text)
	{
		int32 Count = 0;
		for (const FString& Warning : Config->GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("cave entrances")) && Warning.Contains(Text) ? 1 : 0;
		}
		return Count;
	};

	// Off (the default): no term, no warning, and the string is the one a world with no cave configuration has
	const FString Bare = [Config]()
	{
		UVoxelCaveConfiguration* Saved = Config->CaveConfiguration;
		const bool bSavedCaves = Config->bEnableCaves;
		Config->CaveConfiguration = nullptr;
		Config->bEnableCaves = false;
		const FString Shape = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
		Config->CaveConfiguration = Saved;
		Config->bEnableCaves = bSavedCaves;
		return Shape;
	}();
	const FVoxelWorldFingerprint Off = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("a world that never touched Entrances has no entrance term"), !Off.Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("... and the string a world without caves has"), Off.Shape, Bare);
	TestTrue(TEXT("... and the term is empty"), FVoxelCaveEntrances::GetFingerprintTerm(*Config).IsEmpty());
	TestEqual(TEXT("... and there is no warning"), CountWarnings(TEXT("")), 0);

	// On: the off string plus one term, after every other
	Caves->Entrances.bEnableEntrances = true;
	TestTrue(TEXT("a plane with caves applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("the shape is the off shape plus the term"), On.Shape.StartsWith(Off.Shape + TEXT(";CaveEntrances=1:")));
	const FString Digits = On.Shape.Mid(Off.Shape.Len() + FString(TEXT(";CaveEntrances=1:")).Len());
	TestEqual(TEXT("... and eight hex digits end it"), Digits.Len(), 8);
	bool bHex = true;
	for (const TCHAR Char : Digits)
	{
		bHex &= FChar::IsHexDigit(Char) && !FChar::IsLower(Char);
	}
	TestTrue(TEXT("... upper-case hex"), bHex);
	TestEqual(TEXT("the term is the one the world's own accessor gives"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=1:")) + Digits);
	TestFalse(TEXT("a save made without entrances is refused"), On.Matches(Off));
	TestEqual(TEXT("the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);
	TestEqual(TEXT("an applicable world has no warning"), CountWarnings(TEXT("")), 0);

	// A setting moves the digits; two settings that sanitise alike do not
	Caves->Entrances.Width = 800.0f;
	const FString Wider = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	TestNotEqual(TEXT("changing Width changes the digits"), Wider, FString(TEXT("CaveEntrances=1:")) + Digits);
	Caves->Entrances.Width = 400.0f;
	Caves->Entrances.Candidates = 99;
	const FString Many = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	Caves->Entrances.Candidates = 32;
	TestEqual(TEXT("a setting held to the same value gives the same term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), Many);
	Caves->Entrances.Candidates = 8;

	// A planet and a block world ignore them: no term, one warning each
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestFalse(TEXT("a planet does not apply"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("a planet has no term"), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("a planet has one warning"), CountWarnings(TEXT("a planet ignores them")), 1);
	TestEqual(TEXT("... and no other entrance warning"), CountWarnings(TEXT("")), 1);

	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::Cubic;
	TestFalse(TEXT("a block world does not apply"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("a block world has no term"), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("a block world has one warning"), CountWarnings(TEXT("a block world")), 1);
	TestEqual(TEXT("... and no other entrance warning"), CountWarnings(TEXT("")), 1);

	// An island with smooth meshing applies
	Config->WorldMode = EWorldMode::IslandBowl;
	Config->MeshingMode = EMeshingMode::DualContouring;
	TestTrue(TEXT("an island applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("... and has the term"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances=1:")));
	Config->WorldMode = EWorldMode::InfinitePlane;

	// No enabled layer, caves off in the world, caves off in the asset: no term, the second warning
	for (int32 Case = 0; Case < 3; ++Case)
	{
		TArray<FCaveLayerConfig> Layers = Caves->CaveLayers;
		if (Case == 0)
		{
			for (FCaveLayerConfig& Layer : Caves->CaveLayers)
			{
				Layer.bEnabled = false;
			}
		}
		else if (Case == 1)
		{
			Config->bEnableCaves = false;
		}
		else
		{
			Caves->bEnableCaves = false;
		}
		TestFalse(FString::Printf(TEXT("case %d does not apply"), Case), FVoxelCaveEntrances::AppliesToWorld(*Config));
		TestTrue(FString::Printf(TEXT("case %d has no term"), Case), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
		TestEqual(FString::Printf(TEXT("case %d has the warning"), Case), CountWarnings(TEXT("no tunnel can reach a cave")), 1);
		Caves->CaveLayers = Layers;
		Config->bEnableCaves = true;
		Caves->bEnableCaves = true;
	}
	TestEqual(TEXT("the warning goes with the setting restored"), CountWarnings(TEXT("")), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
