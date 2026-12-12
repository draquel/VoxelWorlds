// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Ravines on the valley network (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5; D226, D237).
//
// - Generation.Ravines.Fingerprint: a valley world with ravines off has the fingerprint string it had (the valleys' term
//   and nothing more); with them on it gains a term of its own and the valleys' term does not move; each ravine setting
//   moves the term; a planet ignores ravines and has no term.
// - Generation.Ravines.Settings: Sanitize holds each ravine setting in its range; the description is empty with
//   ravines off.
// - Generation.Ravines.PlanetWarns: a planet whose valleys have ravines on has one settings warning; a plane has none.
// ---------------------------------------------------------------------------

namespace VoxelRavineTest
{
	/** The text of a valley world's default settings as the base build describes them: pinned, so a change of the format fails here */
	static const TCHAR* DefaultValleyDescription = TEXT("lattice=35000.000,0.7000,200.000;breach=6;drainage=4,3,40;shape=0.2000,300.000,4000.000,12000.000,12000.000,30000.000;river=450.000,1500.000,0.8000,2");

	/** @return The ravine term's text of the settings on a plane world */
	static FString RavineTermOf(const FVoxelValleySettings& Settings)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
		Valleys->Settings = Settings;
		Config->ValleyConfiguration = Valleys;
		return FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineFingerprintTest,
	"VoxelWorlds.Generation.Ravines.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineFingerprintTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
	Config->ValleyConfiguration = Valleys;

	// Ravines off (the default): the valleys' term is the one the base build gives, and there is no other
	TestEqual(TEXT("the default valley description is the base build's"), Valleys->Settings.DescribeGeneration(), FString(VoxelRavineTest::DefaultValleyDescription));
	const FString ValleyTerm = FString::Printf(TEXT("Valleys=3:%08X"), FCrc::StrCrc32(VoxelRavineTest::DefaultValleyDescription));
	TestEqual(TEXT("the valleys' term is Valleys=3 and the hash of that text"), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	TestTrue(TEXT("ravines are off by default"), !Valleys->Settings.bEnableRavines);
	TestTrue(TEXT("... so the ravine term is empty"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	TestTrue(TEXT("... and the description is empty"), Valleys->Settings.DescribeRavines().IsEmpty());
	const FVoxelWorldFingerprint Off = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestFalse(TEXT("the shape has no ravine term"), Off.Shape.Contains(TEXT("Ravines")));
	TestTrue(TEXT("... and holds the valleys' term"), Off.Shape.Contains(ValleyTerm));

	// Ravines on: a term of their own after the valleys', and the valleys' term does not move
	Valleys->Settings.bEnableRavines = true;
	const FString RavineTerm = FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config);
	TestTrue(TEXT("the ravine term starts Ravines=1:"), RavineTerm.StartsWith(TEXT("Ravines=1:")));
	TestEqual(TEXT("the valleys' term is unchanged"), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("the shape holds the ravine term"), On.Shape.Contains(RavineTerm));
	TestTrue(TEXT("... after the valleys' term"), On.Shape.Find(RavineTerm) > On.Shape.Find(ValleyTerm));
	TestFalse(TEXT("... so a save made without ravines is refused"), On.Matches(Off));
	TestEqual(TEXT("... and the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);

	// Each of the twelve other settings moves the ravine term and not the valleys'
	const FVoxelValleySettings Base = Valleys->Settings;
	struct FChange
	{
		const TCHAR* Name;
		TFunction<void(FVoxelValleySettings&)> Apply;
	};
	const FChange Changes[] = {
		{ TEXT("RavineDensity"), [](FVoxelValleySettings& S) { S.RavineDensity = 0.3f; } },
		{ TEXT("RavineDepthMin"), [](FVoxelValleySettings& S) { S.RavineDepthMin = 2500.0f; } },
		{ TEXT("RavineDepthMax"), [](FVoxelValleySettings& S) { S.RavineDepthMax = 4500.0f; } },
		{ TEXT("RavineFloorHalfWidthMin"), [](FVoxelValleySettings& S) { S.RavineFloorHalfWidthMin = 450.0f; } },
		{ TEXT("RavineFloorHalfWidthMax"), [](FVoxelValleySettings& S) { S.RavineFloorHalfWidthMax = 850.0f; } },
		{ TEXT("RavineWallWidth"), [](FVoxelValleySettings& S) { S.RavineWallWidth = 600.0f; } },
		{ TEXT("RavineMaxLinks"), [](FVoxelValleySettings& S) { S.RavineMaxLinks = 3; } },
		{ TEXT("RavineRunMin"), [](FVoxelValleySettings& S) { S.RavineRunMin = 0.6f; } },
		{ TEXT("RavineRunMax"), [](FVoxelValleySettings& S) { S.RavineRunMax = 1.4f; } },
		{ TEXT("RavineMinCut"), [](FVoxelValleySettings& S) { S.RavineMinCut = 400.0f; } },
		{ TEXT("RavineWander"), [](FVoxelValleySettings& S) { S.RavineWander = 2500.0f; } },
		{ TEXT("RavineWanderLength"), [](FVoxelValleySettings& S) { S.RavineWanderLength = 16000.0f; } },
	};
	for (const FChange& Change : Changes)
	{
		Valleys->Settings = Base;
		Change.Apply(Valleys->Settings);
		TestNotEqual(FString::Printf(TEXT("%s moves the ravine term"), Change.Name), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config), RavineTerm);
		TestEqual(FString::Printf(TEXT("%s leaves the valleys' term"), Change.Name), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	}
	Valleys->Settings = Base;

	// An island has the term too; a planet ignores ravines and has none
	Config->WorldMode = EWorldMode::IslandBowl;
	TestEqual(TEXT("an island has the same term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config), RavineTerm);
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestTrue(TEXT("a planet with ravines on has no ravine term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	TestFalse(TEXT("... and none in its shape"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("Ravines")));
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->ValleyConfiguration = nullptr;
	TestTrue(TEXT("a world with no valleys has no ravine term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineSettingsTest,
	"VoxelWorlds.Generation.Ravines.Settings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineSettingsTest::RunTest(const FString& Parameters)
{
	FVoxelValleySettings Defaults;
	Defaults.bEnableRavines = true;
	TestEqual(TEXT("the defaults are in range already"), FVoxelValleyNetwork::Sanitize(Defaults).DescribeRavines(), Defaults.DescribeRavines());

	FVoxelValleySettings S = Defaults;
	S.RavineDensity = -1.0f;
	TestEqual(TEXT("a density of -1 gives 0"), FVoxelValleyNetwork::Sanitize(S).RavineDensity, 0.0f);
	S.RavineDensity = 2.0f;
	TestEqual(TEXT("a density of 2 gives 1"), FVoxelValleyNetwork::Sanitize(S).RavineDensity, 1.0f);

	S = Defaults;
	S.RavineDepthMin = 4000.0f;
	S.RavineDepthMax = 2000.0f;
	FVoxelValleySettings Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a depth range given upside down: the max is the min"), Out.RavineDepthMax, 4000.0f);
	TestEqual(TEXT("... and the min stays"), Out.RavineDepthMin, 4000.0f);
	S.RavineDepthMin = 5.0f;
	TestEqual(TEXT("a depth under 100 gives 100"), FVoxelValleyNetwork::Sanitize(S).RavineDepthMin, 100.0f);

	S = Defaults;
	S.RavineWallWidth = 0.0f;
	TestEqual(TEXT("a wall width of 0 gives 50"), FVoxelValleyNetwork::Sanitize(S).RavineWallWidth, 50.0f);

	S = Defaults;
	S.RavineMaxLinks = 0;
	TestEqual(TEXT("0 links gives 1"), FVoxelValleyNetwork::Sanitize(S).RavineMaxLinks, 1);
	S.RavineMaxLinks = 99;
	TestEqual(TEXT("99 links gives 6"), FVoxelValleyNetwork::Sanitize(S).RavineMaxLinks, 6);

	S = Defaults;
	S.RavineMaxLinks = 2;
	S.RavineRunMin = 3.0f;
	S.RavineRunMax = 1.0f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a run range (3, 1) with 2 links: the min is 2"), Out.RavineRunMin, 2.0f);
	TestEqual(TEXT("... and the max is 2"), Out.RavineRunMax, 2.0f);
	S.RavineRunMin = 0.0f;
	TestEqual(TEXT("a run of 0 gives a quarter of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineRunMin, 0.25f);

	S = Defaults;
	S.RavineMinCut = -5.0f;
	TestEqual(TEXT("a least cut under 0 gives 0"), FVoxelValleyNetwork::Sanitize(S).RavineMinCut, 0.0f);

	S = Defaults;
	S.RavineWander = S.CellSize;
	TestEqual(TEXT("a wander of one cell gives a quarter of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineWander, S.CellSize * 0.25f);
	S.RavineWander = -1.0f;
	TestEqual(TEXT("a wander under 0 gives 0 (the curve)"), FVoxelValleyNetwork::Sanitize(S).RavineWander, 0.0f);
	S = Defaults;
	S.RavineWanderLength = 1.0f;
	TestEqual(TEXT("a wander length under a sixth of a cell gives a sixth of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineWanderLength, S.CellSize / 6.0f);

	S = Defaults;
	S.RavineFloorHalfWidthMax = S.CellSize * 0.5f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a floor half width of half a cell gives a quarter of a cell less the wall"), Out.RavineFloorHalfWidthMax, S.CellSize * 0.25f - S.RavineWallWidth);
	TestTrue(TEXT("... the floor and the wall stay within a quarter of a cell"), Out.RavineFloorHalfWidthMax + Out.RavineWallWidth <= S.CellSize * 0.25f + 0.01f);
	S.RavineFloorHalfWidthMin = 5.0f;
	S.RavineFloorHalfWidthMax = 5.0f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a floor half width under 100 gives 100 (max)"), Out.RavineFloorHalfWidthMax, 100.0f);
	TestEqual(TEXT("... (min)"), Out.RavineFloorHalfWidthMin, 100.0f);

	// The description is empty with ravines off, whatever the other values, and not with them on
	S = Defaults;
	S.RavineDensity = 0.9f;
	S.RavineDepthMax = 9000.0f;
	S.bEnableRavines = false;
	TestTrue(TEXT("the description is empty with ravines off"), S.DescribeRavines().IsEmpty());
	S.bEnableRavines = true;
	TestTrue(TEXT("... the format with them on"), S.DescribeRavines().StartsWith(TEXT("ravines=0.9000;depth=2000.000,9000.000;floor=400.000,800.000;wall=500.000;links=4;run=0.5000,1.5000;cut=300.000;wander=2000.000,15000.000")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavinePlanetWarnsTest,
	"VoxelWorlds.Generation.Ravines.PlanetWarns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavinePlanetWarnsTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
	Config->ValleyConfiguration = Valleys;
	auto CountWarnings = [Config]()
	{
		int32 Count = 0;
		for (const FString& Warning : Config->GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("turns on ravines")) ? 1 : 0;
		}
		return Count;
	};

	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestEqual(TEXT("a planet with ravines off has no ravine warning"), CountWarnings(), 0);
	Valleys->Settings.bEnableRavines = true;
	TestEqual(TEXT("a planet with ravines on has the warning once"), CountWarnings(), 1);
	bool bText = false;
	for (const FString& Warning : Config->GetSettingsWarnings())
	{
		bText |= Warning == FString::Printf(TEXT("the valley configuration %s turns on ravines, but a planet ignores ravines: the terrain generates without them"), *Valleys->GetName());
	}
	TestTrue(TEXT("... in the words of the plan"), bText);

	Config->WorldMode = EWorldMode::InfinitePlane;
	TestEqual(TEXT("a plane has none"), CountWarnings(), 0);
	Config->WorldMode = EWorldMode::IslandBowl;
	TestEqual(TEXT("an island has none"), CountWarnings(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
