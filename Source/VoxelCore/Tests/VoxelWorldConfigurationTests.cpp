// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelTerrainShapeConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// UVoxelWorldConfiguration::GetSettingsWarnings: settings that load and run but give wrong results, reported
// when the asset loads and when a world starts with it (WORLD_MODES_REVIEW_PLAN.md KC10, WM-H4). Pure, headless.
// ---------------------------------------------------------------------------

namespace VoxelWorldConfigurationTestUtils
{
	bool AnyWarningContains(const TArray<FString>& Warnings, const TCHAR* Text)
	{
		return Warnings.ContainsByPredicate([Text](const FString& W) { return W.Contains(Text); });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelConfigTreeTemplateMaterialsTest,
	"VoxelWorlds.Configuration.TreeTemplateMaterials",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelConfigTreeTemplateMaterialsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldConfigurationTestUtils;

	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	TestEqual(TEXT("The default templates (Wood 20, Leaves 21) raise no warning"), Config->GetSettingsWarnings().Num(), 0);

	// DemoSmoothWorldConfig's templates as shipped: leaves 22 and 23, and template 2's trunk on Leaves (21).
	TestTrue(TEXT("Three default templates"), Config->TreeTemplates.Num() == 3);
	if (Config->TreeTemplates.Num() == 3)
	{
		Config->TreeTemplates[0].LeafMaterialID = 22;
		Config->TreeTemplates[1].LeafMaterialID = 23;
		Config->TreeTemplates[2].TrunkMaterialID = EVoxelMaterial::Leaves;
		Config->TreeTemplates[2].AllowedMaterials = { 0, 200 };
	}
	const TArray<FString> Warnings = Config->GetSettingsWarnings();
	for (const FString& Warning : Warnings)
	{
		AddInfo(Warning);
	}
	TestEqual(TEXT("One warning per unregistered id (22, 23, 200)"), Warnings.Num(), 3);
	TestTrue(TEXT("Names the leaf id 22"), AnyWarningContains(Warnings, TEXT("LeafMaterialID 22")));
	TestTrue(TEXT("Names the leaf id 23"), AnyWarningContains(Warnings, TEXT("LeafMaterialID 23")));
	TestTrue(TEXT("Names the allowed ground id 200"), AnyWarningContains(Warnings, TEXT("200")));
	TestFalse(TEXT("A trunk on a registered id is not flagged, even if it is Leaves"), AnyWarningContains(Warnings, TEXT("TrunkMaterialID")));

	// A world whose atlas defines 22 and 23 checks its templates against its own table (G101): only 200 is unknown there.
	TArray<FVoxelMaterialTextureConfig> Atlas;
	for (const uint8 ID : { static_cast<uint8>(22), static_cast<uint8>(23) })
	{
		FVoxelMaterialTextureConfig& Entry = Atlas.AddDefaulted_GetRef();
		Entry.MaterialID = ID;
		Entry.MaterialName = FString::Printf(TEXT("Leaves%d"), ID);
	}
	const TArray<FString> WorldWarnings = Config->GetSettingsWarningsAgainst(*FVoxelMaterialTable::FromAtlas(Atlas, 4, 8));
	TestEqual(TEXT("Against an atlas defining 22 and 23, one warning (200)"), WorldWarnings.Num(), 1);
	TestTrue(TEXT("Names the allowed ground id 200"), AnyWarningContains(WorldWarnings, TEXT("200")));
	TestEqual(TEXT("The asset's own check still uses the built-in ids"), Config->GetSettingsWarnings().Num(), 3);

	// G223: the asset's load cannot know its world's atlas, so it logs no tree material warning.
	TestEqual(TEXT("The load's warnings leave the trees' materials to the world"), Config->GetLoadWarnings().Num(), 0);
	return true;
}

/**
 * Spherical Phase 0 guardrails (SPHERICAL_PLANET_REQUIREMENTS.md SP-A5, SP-B3): the terrain shell must cover the
 * terrain's real amplitude. Since spherical Phase 2 (SP-B4) a planet may generate on the GPU like any other world mode;
 * since Phase 4 (SP-G2, SP-G3) every water consumer reads the sea sphere, so water on a planet is no longer flagged.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelConfigPlanetSettingsTest,
	"VoxelWorlds.Configuration.PlanetSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelConfigPlanetSettingsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldConfigurationTestUtils;

	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::SphericalPlanet;
	Config->bEnableWaterLevel = false;

	// The defaults: PlanetHeightScale 5,000 puts the terrain 2,500 uu either side of the radius, and the shell
	// is 5,000 up but only 2,000 down, so the deepest valleys are cut off.
	TArray<FString> Warnings = Config->GetSettingsWarnings();
	TestEqual(TEXT("Defaults: one warning"), Warnings.Num(), 1);
	TestTrue(TEXT("Defaults: the depth does not cover the valleys"), AnyWarningContains(Warnings, TEXT("PlanetMaxTerrainDepth")));
	TestTrue(TEXT("The load logs the shell's warning too (it needs no material table, G223)"),
		AnyWarningContains(Config->GetLoadWarnings(), TEXT("PlanetMaxTerrainDepth")));

	Config->PlanetMaxTerrainDepth = 2500.0f;
	TestEqual(TEXT("A shell that covers the amplitude raises nothing"), Config->GetSettingsWarnings().Num(), 0);

	// BaseHeight shifts the whole surface: 3,000 lifts the peaks to 5,500 and the valleys to 500 above the radius.
	Config->BaseHeight = 3000.0f;
	Warnings = Config->GetSettingsWarnings();
	TestTrue(TEXT("BaseHeight lifts the peaks past the shell"), AnyWarningContains(Warnings, TEXT("PlanetMaxTerrainHeight")));
	TestFalse(TEXT("... and the valleys clear of the depth"), AnyWarningContains(Warnings, TEXT("PlanetMaxTerrainDepth")));
	Config->BaseHeight = 0.0f;

	Config->bEnableWaterLevel = true;
	Warnings = Config->GetSettingsWarnings();
	TestFalse(TEXT("Water on a planet is not flagged since Phase 4 (the map and PCG read the sea sphere)"), AnyWarningContains(Warnings, TEXT("WaterLevel")));

	// The same settings on a heightmap world raise none of the planet warnings.
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->PlanetMaxTerrainDepth = 100.0f;
	TestEqual(TEXT("Planet checks are planet-only"), Config->GetSettingsWarnings().Num(), 0);

	// GPU generation follows bUseGPUGeneration in every mode: planets too since spherical Phase 2 (SP-B4; SP-B3 held
	// them on the CPU before the GPU generator had a planet branch).
	Config->bUseGPUGeneration = true;
	TestTrue(TEXT("InfinitePlane may generate on the GPU"), Config->ShouldUseGPUGeneration());
	Config->WorldMode = EWorldMode::IslandBowl;
	TestTrue(TEXT("IslandBowl may generate on the GPU"), Config->ShouldUseGPUGeneration());
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestTrue(TEXT("A planet may generate on the GPU (SP-B4)"), Config->ShouldUseGPUGeneration());
	Config->bUseGPUGeneration = false;
	TestFalse(TEXT("bUseGPUGeneration off keeps a planet on the CPU"), Config->ShouldUseGPUGeneration());
	return true;
}

// ---------------------------------------------------------------------------
// The two cave-depth warnings (G399, G400): an island with an underground depth, and a layer with no greatest depth on a
// world with no depth. Each case below names why it warns or why it does not.
// ---------------------------------------------------------------------------

namespace VoxelWorldConfigurationTestUtils
{
	/** A world with caves on: the flag, a cave configuration with one enabled layer of the given greatest depth. */
	UVoxelWorldConfiguration* MakeCaveWorld(EWorldMode Mode, EMeshingMode Meshing, float UndergroundDepth, float LayerMaxDepth)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->bEnableWaterLevel = false;
		Config->UndergroundDepth = UndergroundDepth;
		Config->bEnableCaves = true;
		UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
		Caves->bEnableCaves = true;
		Caves->CaveLayers.Reset();
		FCaveLayerConfig Layer;
		Layer.bEnabled = true;
		Layer.MaxDepth = LayerMaxDepth;
		Caves->CaveLayers.Add(Layer);
		Config->CaveConfiguration = Caves;
		return Config;
	}

	const TCHAR* IslandDepthSentence = TEXT("the island sets an underground depth (UndergroundDepth 200 m): its boundary wall stops a chunk under the lowest ground, and its caves run under the wall");
	const TCHAR* NoDepthSentence0 = TEXT("cave layer 0 of ");
	const TCHAR* NoDepthSentenceTail = TEXT(" has no greatest depth (MaxDepth 0) and the world has no underground depth: the layer carves down to the world's bound, where a cave can open onto the space under it");
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelConfigTerrainShapeWarningsTest,
	"VoxelWorlds.Core.WorldConfiguration.TerrainShapeWarnings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelConfigTerrainShapeWarningsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldConfigurationTestUtils;

	const TCHAR* PlanetText = TEXT("a planet ignores the terrain shape");
	const TCHAR* BlockText = TEXT("a block world ignores the steep-face density");
	auto Make = [](EWorldMode Mode, EMeshingMode Meshing, bool bFlag, bool bRelief)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->TerrainShapeConfiguration = NewObject<UVoxelTerrainShapeConfiguration>();
		Config->TerrainShapeConfiguration->Settings.bSlopeCorrectedDensity = bFlag;
		Config->TerrainShapeConfiguration->Settings.Relief3D.bEnabled = bRelief;
		return Config;
	};
	struct FCase { const TCHAR* Name; EWorldMode Mode; EMeshingMode Meshing; bool bFlag; bool bRelief; bool bPlanet; bool bBlock; };
	const FCase Cases[] = {
		{ TEXT("planet, relief"), EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, false, true, true, false },
		{ TEXT("planet, flag"), EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, true, false, true, false },
		{ TEXT("block planet, flag"), EWorldMode::SphericalPlanet, EMeshingMode::Cubic, true, false, true, false },
		{ TEXT("planet, nothing on"), EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, false, false, false, false },
		{ TEXT("block plane, flag"), EWorldMode::InfinitePlane, EMeshingMode::Cubic, true, false, false, true },
		{ TEXT("block plane, flag and relief"), EWorldMode::InfinitePlane, EMeshingMode::Cubic, true, true, false, true },
		{ TEXT("block island, flag"), EWorldMode::IslandBowl, EMeshingMode::Cubic, true, false, false, true },
		{ TEXT("block plane, relief alone"), EWorldMode::InfinitePlane, EMeshingMode::Cubic, false, true, false, false },
		{ TEXT("block plane, nothing on"), EWorldMode::InfinitePlane, EMeshingMode::Cubic, false, false, false, false },
		{ TEXT("smooth plane, flag and relief"), EWorldMode::InfinitePlane, EMeshingMode::DualContouring, true, true, false, false },
	};
	for (const FCase& Case : Cases)
	{
		const UVoxelWorldConfiguration* Config = Make(Case.Mode, Case.Meshing, Case.bFlag, Case.bRelief);
		const TArray<FString> Warnings = Config->GetSettingsWarnings();
		TestEqual(FString::Printf(TEXT("%s: the planet's warning"), Case.Name), AnyWarningContains(Warnings, PlanetText), Case.bPlanet);
		TestEqual(FString::Printf(TEXT("%s: the block world's warning"), Case.Name), AnyWarningContains(Warnings, BlockText), Case.bBlock);
		TestEqual(FString::Printf(TEXT("%s: the load's warnings carry the same"), Case.Name),
			AnyWarningContains(Config->GetLoadWarnings(), PlanetText) || AnyWarningContains(Config->GetLoadWarnings(), BlockText),
			Case.bPlanet || Case.bBlock);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelConfigCaveDepthWarningsTest,
	"VoxelWorlds.Core.WorldConfiguration.CaveDepthWarnings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelConfigCaveDepthWarningsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldConfigurationTestUtils;

	// G399: an island with a depth and caves on.
	{
		UVoxelWorldConfiguration* Island = MakeCaveWorld(EWorldMode::IslandBowl, EMeshingMode::DualContouring, 200.0f, 50.0f);
		TestTrue(TEXT("An island meshed smooth with a depth of 200 m and caves on warns, with the sentence verbatim"),
			AnyWarningContains(Island->GetSettingsWarnings(), IslandDepthSentence));
		TestTrue(TEXT("... and the load's warnings carry it too"), AnyWarningContains(Island->GetLoadWarnings(), IslandDepthSentence));

		Island->bEnableCaves = false;
		TestFalse(TEXT("The world's flag off: no warning"), AnyWarningContains(Island->GetSettingsWarnings(), TEXT("its caves run under the wall")));
		Island->bEnableCaves = true;
		Island->CaveConfiguration->bEnableCaves = false;
		TestFalse(TEXT("The configuration's flag off: no warning"), AnyWarningContains(Island->GetSettingsWarnings(), TEXT("its caves run under the wall")));
		Island->CaveConfiguration->bEnableCaves = true;
		Island->CaveConfiguration->CaveLayers[0].bEnabled = false;
		TestFalse(TEXT("No enabled layer: no warning"), AnyWarningContains(Island->GetSettingsWarnings(), TEXT("its caves run under the wall")));
		Island->CaveConfiguration->CaveLayers[0].bEnabled = true;
		Island->CaveConfiguration = nullptr;
		TestFalse(TEXT("No cave configuration: no warning"), AnyWarningContains(Island->GetSettingsWarnings(), TEXT("its caves run under the wall")));

		UVoxelWorldConfiguration* Plane = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 200.0f, 50.0f);
		TestFalse(TEXT("A plane with a depth has no boundary wall: no warning"), AnyWarningContains(Plane->GetSettingsWarnings(), TEXT("its caves run under the wall")));

		UVoxelWorldConfiguration* Block = MakeCaveWorld(EWorldMode::IslandBowl, EMeshingMode::Cubic, 200.0f, 50.0f);
		TestTrue(TEXT("A block island with a depth of 200 m and caves on warns as a smooth one does"),
			AnyWarningContains(Block->GetSettingsWarnings(), IslandDepthSentence));
		TestFalse(TEXT("... and no warning says it ignores the depth"), AnyWarningContains(Block->GetSettingsWarnings(), TEXT("ignores it")));

		UVoxelWorldConfiguration* Deep = MakeCaveWorld(EWorldMode::IslandBowl, EMeshingMode::DualContouring, 5000.0f, 50.0f);
		TestTrue(TEXT("An island set to 5000 m names the depth it takes, 1000 m"), AnyWarningContains(Deep->GetSettingsWarnings(),
			TEXT("the island sets an underground depth (UndergroundDepth 1000 m): its boundary wall stops a chunk under the lowest ground, and its caves run under the wall")));
		TestFalse(TEXT("... not the depth as set"), AnyWarningContains(Deep->GetSettingsWarnings(), TEXT("(UndergroundDepth 5000 m)")));

		UVoxelWorldConfiguration* NoDepth = MakeCaveWorld(EWorldMode::IslandBowl, EMeshingMode::DualContouring, 0.0f, 50.0f);
		TestFalse(TEXT("An island with no depth: no warning"), AnyWarningContains(NoDepth->GetSettingsWarnings(), TEXT("its caves run under the wall")));
	}

	// G400: an enabled layer with no greatest depth on a world with no effective depth.
	{
		UVoxelWorldConfiguration* Plane = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 0.0f, 0.0f);
		const FString PlaneSentence = FString(NoDepthSentence0) + Plane->CaveConfiguration->GetName() + NoDepthSentenceTail;
		TestTrue(TEXT("A plane with no depth and a layer with MaxDepth 0 warns, with the sentence verbatim"),
			AnyWarningContains(Plane->GetSettingsWarnings(), *PlaneSentence));
		TestTrue(TEXT("... and the load's warnings carry it too"), AnyWarningContains(Plane->GetLoadWarnings(), *PlaneSentence));

		FCaveLayerConfig Second;
		Second.bEnabled = true;
		Second.MaxDepth = 0.0f;
		Plane->CaveConfiguration->CaveLayers.Add(Second);
		FCaveLayerConfig Third;
		Third.bEnabled = true;
		Third.MaxDepth = 80.0f;
		Plane->CaveConfiguration->CaveLayers.Add(Third);
		int32 Count = 0;
		for (const FString& W : Plane->GetSettingsWarnings())
		{
			Count += W.Contains(TEXT("has no greatest depth (MaxDepth 0)")) ? 1 : 0;
		}
		TestEqual(TEXT("Once for each such layer, not for the layer with a MaxDepth"), Count, 2);
		TestTrue(TEXT("The second names its own index"),
			AnyWarningContains(Plane->GetSettingsWarnings(), *(FString(TEXT("cave layer 1 of ")) + Plane->CaveConfiguration->GetName() + NoDepthSentenceTail)));
		TestFalse(TEXT("The layer with a MaxDepth is not named"), AnyWarningContains(Plane->GetSettingsWarnings(), TEXT("cave layer 2 of ")));

		// Five enabled layers: the world takes the first four (D243); the fifth is left out and carves nothing
		UVoxelWorldConfiguration* Five = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 0.0f, 0.0f);
		FCaveLayerConfig More;
		More.bEnabled = true;
		More.MaxDepth = 0.0f;
		for (int32 i = 0; i < 4; ++i)
		{
			Five->CaveConfiguration->CaveLayers.Add(More);
		}
		const TArray<FString> FiveWarnings = Five->GetSettingsWarnings();
		int32 FiveCount = 0;
		for (const FString& W : FiveWarnings)
		{
			FiveCount += W.Contains(TEXT("has no greatest depth (MaxDepth 0)")) ? 1 : 0;
		}
		TestEqual(TEXT("Five enabled layers with no MaxDepth: the sentence is raised four times"), FiveCount, 4);
		for (int32 i = 0; i < 4; ++i)
		{
			TestTrue(*FString::Printf(TEXT("... for layer %d, which the world takes"), i),
				AnyWarningContains(FiveWarnings, *FString::Printf(TEXT("cave layer %d of "), i)));
		}
		TestFalse(TEXT("... and not for layer 4, which the limit leaves out"), AnyWarningContains(FiveWarnings, TEXT("cave layer 4 of ")));

		UVoxelWorldConfiguration* Island = MakeCaveWorld(EWorldMode::IslandBowl, EMeshingMode::DualContouring, 0.0f, 0.0f);
		TestTrue(TEXT("An island with no depth warns too"), AnyWarningContains(Island->GetSettingsWarnings(), TEXT("has no greatest depth (MaxDepth 0)")));

		UVoxelWorldConfiguration* Block = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::Cubic, 200.0f, 0.0f);
		TestFalse(TEXT("A block world with a depth: no warning"), AnyWarningContains(Block->GetSettingsWarnings(), TEXT("has no greatest depth")));
		UVoxelWorldConfiguration* BlockZero = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::Cubic, 0.0f, 0.0f);
		TestTrue(TEXT("A block world with no depth warns too"), AnyWarningContains(BlockZero->GetSettingsWarnings(), TEXT("has no greatest depth (MaxDepth 0)")));

		UVoxelWorldConfiguration* Deep = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 200.0f, 0.0f);
		TestFalse(TEXT("A world with an effective depth: no warning"), AnyWarningContains(Deep->GetSettingsWarnings(), TEXT("has no greatest depth")));

		UVoxelWorldConfiguration* Bounded = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 0.0f, 60.0f);
		TestFalse(TEXT("A layer with a MaxDepth over 0: no warning"), AnyWarningContains(Bounded->GetSettingsWarnings(), TEXT("has no greatest depth")));

		UVoxelWorldConfiguration* Disabled = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 0.0f, 0.0f);
		Disabled->CaveConfiguration->CaveLayers[0].bEnabled = false;
		TestFalse(TEXT("A disabled layer: no warning"), AnyWarningContains(Disabled->GetSettingsWarnings(), TEXT("has no greatest depth")));

		UVoxelWorldConfiguration* Planet = MakeCaveWorld(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, 0.0f, 0.0f);
		TestFalse(TEXT("A planet: no warning"), AnyWarningContains(Planet->GetSettingsWarnings(), TEXT("has no greatest depth")));

		UVoxelWorldConfiguration* Off = MakeCaveWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, 0.0f, 0.0f);
		Off->bEnableCaves = false;
		TestFalse(TEXT("The world's flag off: no warning"), AnyWarningContains(Off->GetSettingsWarnings(), TEXT("has no greatest depth")));
		Off->bEnableCaves = true;
		Off->CaveConfiguration->bEnableCaves = false;
		TestFalse(TEXT("The configuration's flag off: no warning"), AnyWarningContains(Off->GetSettingsWarnings(), TEXT("has no greatest depth")));
		Off->CaveConfiguration->bEnableCaves = true;
		Off->CaveConfiguration = nullptr;
		TestFalse(TEXT("No cave configuration: no warning"), AnyWarningContains(Off->GetSettingsWarnings(), TEXT("has no greatest depth")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
