// Copyright Daniel Raquel. All Rights Reserved.

#include "Algo/Count.h"
#include "CoreMinimal.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "ProceduralMeshComponent.h"
#include "Testing/VoxelScatterTestDefinitions.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelChunkShowcase.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelScatterConfiguration.h"
#include "VoxelShowcaseState.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The chunk showcase (the demo videos' plan, P2): what is drawn follows from the stage alone.
// ---------------------------------------------------------------------------

namespace VoxelShowcaseTestUtils
{
	/** A plane with one plant type that has a mesh, for a showcase of 4 x 4 chunks. */
	void Configure(VoxelTesting::FTestChunkWorld& W)
	{
		W.ConfigureCommon(50.0f, 32, 4000.0f);
		W.Config->HeightScale = 800.0f;
		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>(W.Config);
		Biomes->InitializeDefaults();
		W.Config->bEnableBiomes = true;
		W.Config->BiomeConfiguration = Biomes;
		UVoxelScatterConfiguration* Plants = NewObject<UVoxelScatterConfiguration>(W.Config);
		Plants->ScatterDefinitions = VoxelScatterTesting::SmoothDefinitions();
		Plants->SurfacePointSpacing = 100.0f;
		for (FScatterDefinition& Def : Plants->ScatterDefinitions)
		{
			Def.AllowedMaterials.Reset();
			Def.AllowedBiomes.Reset();
			Def.Density = 1.0f;
			Def.SpawnDistance = 0.0f;
			Def.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")));
		}
		W.Config->ScatterConfiguration = Plants;
		W.Config->bEnableScatter = true;
	}

	/** An atlas of one material with a small white texture: all the texture arrays need to be made. */
	void AddTexture(UVoxelMaterialAtlas* Atlas)
	{
		constexpr int32 Size = 64;
		UTexture2D* White = NewObject<UTexture2D>(Atlas, NAME_None, RF_Transient);
		White->Source.Init(Size, Size, 1, 1, TSF_BGRA8);
		FMemory::Memset(White->Source.LockMip(0), 255, Size * Size * sizeof(FColor));
		White->Source.UnlockMip(0);
		Atlas->TextureArraySize = Size;
		Atlas->MaterialConfigs.AddDefaulted_GetRef().AlbedoTexture = White;
	}

	AVoxelChunkShowcase* Spawn(VoxelTesting::FTestChunkWorld& W, bool bConfigured = true, int32 Rings = 0, bool bTextures = true)
	{
		AVoxelChunkShowcase* Actor = W.World->SpawnActor<AVoxelChunkShowcase>();
		UMaterialInterface* Plain = UMaterial::GetDefaultMaterial(MD_Surface);
		Actor->Configuration = bConfigured ? W.Config : nullptr;
		Actor->MaterialAtlas = NewObject<UVoxelMaterialAtlas>(Actor);
		if (bTextures)
		{
			AddTexture(Actor->MaterialAtlas);
		}
		Actor->TerrainMaterial = Actor->HeightMaterial = Actor->WireMaterial = Actor->BiomeMaterial = Actor->WallMaterial = Actor->LineMaterial = Plain;
		Actor->TileMin = FIntPoint(-2, -2);
		Actor->TileChunks = 4;
		Actor->Rings = Rings;
		Actor->FocusChunk = FIntVector(0, 0, 0);
		if (!Actor->HasActorBegunPlay())
		{
			Actor->DispatchBeginPlay();
		}
		return Actor;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelShowcaseStateTest, "VoxelWorlds.Editor.Showcase.State",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelShowcaseStateTest::RunTest(const FString& Parameters)
{
	const auto Check = [this](double Stage, double Rise, double Biome, double Terrain, double Plants)
	{
		const FVoxelShowcaseState S = FVoxelShowcaseState::At(Stage, 1000.0, 100.0);
		TestEqual(FString::Printf(TEXT("Stage %.1f: the rise"), Stage), S.Rise, Rise);
		TestEqual(FString::Printf(TEXT("Stage %.1f: the biomes"), Stage), S.Biome, Biome);
		TestEqual(FString::Printf(TEXT("Stage %.1f: the terrain"), Stage), S.Terrain, Terrain);
		TestEqual(FString::Printf(TEXT("Stage %.1f: the plants"), Stage), S.Plants, Plants);
	};
	Check(0.0, -100.0, -100.0, -100.0, -100.0);
	Check(1.0, 1100.0, -100.0, -100.0, -100.0);
	Check(2.5, 1100.0, 1100.0, 500.0, -100.0);
	Check(5.0, 1100.0, 1100.0, 1100.0, 1100.0);

	TestEqual(TEXT("A plant the front has just reached"), FVoxelShowcaseState::PlantScale(500.0, 500.0, 100.0), 0.0);
	TestEqual(TEXT("A plant half a band behind it"), FVoxelShowcaseState::PlantScale(500.0, 550.0, 100.0), 0.5);
	TestEqual(TEXT("A plant a band behind it"), FVoxelShowcaseState::PlantScale(500.0, 600.0, 100.0), 1.0);

	TestEqual(TEXT("Stage 4: ring 1 has not begun"), FVoxelShowcaseState::RingIn(4.0, 1, 2), 0.0);
	TestEqual(TEXT("Stage 4.25: ring 1 is nearly there and slowing"), FVoxelShowcaseState::RingIn(4.25, 1, 2), 0.875);
	TestEqual(TEXT("Stage 4.5: ring 1 stands"), FVoxelShowcaseState::RingIn(4.5, 1, 2), 1.0);
	TestEqual(TEXT("Stage 4.5: ring 2 has not begun"), FVoxelShowcaseState::RingIn(4.5, 2, 2), 0.0);
	TestEqual(TEXT("Stage 5: ring 1 stands"), FVoxelShowcaseState::RingIn(5.0, 1, 2), 1.0);
	TestEqual(TEXT("Stage 5: ring 2 stands"), FVoxelShowcaseState::RingIn(5.0, 2, 2), 1.0);

	// The sides light up with the window as a whole: its edge would cross them in one frame
	TestEqual(TEXT("Window shut: the sides are as dark as the rest"), FVoxelShowcaseState::SideLight(0.0, 0.06), 0.06);
	TestEqual(TEXT("Window open: the sides are lit"), FVoxelShowcaseState::SideLight(1.0, 0.06), 1.0);
	double Widest = 0.0;
	for (int32 i = 0; i < 50; ++i)
	{
		Widest = FMath::Max(Widest, FVoxelShowcaseState::SideLight((i + 1) / 50.0, 0.06) - FVoxelShowcaseState::SideLight(i / 50.0, 0.06));
	}
	TestTrue(TEXT("The sides light up without a jump"), Widest < 0.1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelShowcaseAnyOrderTest, "VoxelWorlds.Editor.Showcase.AnyOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelShowcaseAnyOrderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelShowcaseTestUtils;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("ShowcaseAnyOrder"));
	Configure(W);

	// 3.5: the plants' front in the middle of the tile. The window half open hides those outside it.
	AVoxelChunkShowcase* Used = Spawn(W);
	Used->ShowAt(5.0f, 1.0f, 1.0f);
	const TArray<float> Full = Used->GetPlantScales();
	Used->ShowAt(3.5f, 0.5f, 0.2f);
	AVoxelChunkShowcase* Fresh = Spawn(W);
	Fresh->ShowAt(3.5f, 0.5f, 0.2f);

	TestTrue(TEXT("There are plants"), Full.Num() > 20);
	TestTrue(TEXT("At stage 5 every plant stands"), !Full.ContainsByPredicate([](float S) { return S < 1.0f; }));
	const TArray<float> Half = Fresh->GetPlantScales();
	TestTrue(TEXT("Set back from stage 5 the plants are a fresh actor's"), Used->GetPlantScales() == Half);
	TestTrue(TEXT("What the components hold is what was asked for"), Used->GetDrawnPlantScales() == Half);

	// Every look is in the scene from the start: its first frame drawn, the engine shows a stand-in material
	Fresh->ShowAt(0.0f, 1.0f, 1.0f);
	for (const TCHAR* Look : { TEXT("Heights"), TEXT("Wire"), TEXT("Biomes"), TEXT("Terrain") })
	{
		const UProceduralMeshComponent* Mesh = FindObject<UProceduralMeshComponent>(Fresh, Look);
		TestTrue(FString::Printf(TEXT("At stage 0 there is already: %s"), Look), Mesh && Mesh->IsVisible());
	}

	// The tile's border is a straight line, so that its sides are flat and its neighbours meet it
	UProceduralMeshComponent* Ground = FindObject<UProceduralMeshComponent>(Fresh, TEXT("Terrain"));
	if (TestNotNull(TEXT("The ground is there"), Ground))
	{
		const FBox Box = Ground->GetProcMeshSection(0)->SectionLocalBox;
		TestTrue(TEXT("The ground starts at the tile's corner"), FVector2D(Box.Min).Equals(FVector2D::ZeroVector, 0.01));
		TestTrue(TEXT("The ground ends at the tile's far corner"), FVector2D(Box.Max).Equals(FVector2D(4 * 1600.0), 0.01));
	}

	Fresh->ShowAt(3.5f, 1.0f, 1.0f);
	const TArray<float> Open = Fresh->GetPlantScales();
	const auto Standing = [](const TArray<float>& Scales) { return Algo::CountIf(Scales, [](float S) { return S > 0.0f; }); };
	TestTrue(TEXT("At stage 3.5 some stand"), Open.Contains(1.0f));
	TestTrue(TEXT("At stage 3.5 some do not"), Open.Contains(0.0f));
	TestTrue(TEXT("A window half open hides some of them"), Standing(Half) > 0 && Standing(Half) < Standing(Open));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelShowcaseRingsTest, "VoxelWorlds.Editor.Showcase.Rings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelShowcaseRingsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelShowcaseTestUtils;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("ShowcaseRings"));
	Configure(W);
	AVoxelChunkShowcase* Actor = Spawn(W, /*bConfigured=*/true, /*Rings=*/1);

	const auto Lowest = [this, Actor](const TCHAR* Name)
	{
		const UProceduralMeshComponent* Mesh = FindObject<UProceduralMeshComponent>(Actor, Name);
		return TestNotNull(Name, Mesh) ? Mesh->Bounds.GetBox().Min.Z : 0.0;
	};
	const TCHAR* Neighbour = TEXT("Tile_2_-2_Terrain");
	Actor->ShowAt(5.0f, 1.0f, 0.0f);
	const double Standing = Lowest(Neighbour);
	Actor->ShowAt(4.001f, 1.0f, 0.0f);
	const double Rising = Lowest(Neighbour);
	TestTrue(TEXT("A neighbour comes from below"), Rising < Standing - 1000.0);
	TestTrue(TEXT("The middle tile's sides hide the hollow under it while the neighbours rise"), Lowest(TEXT("Walls")) < Rising);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelShowcaseFailsTest, "VoxelWorlds.Editor.Showcase.Fails",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelShowcaseFailsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelShowcaseTestUtils;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("ShowcaseFails"));
	const auto Refuses = [&](const TCHAR* Why, bool bConfigured, bool bTextures, TFunctionRef<void()> Spoil)
	{
		AddExpectedError(FString::Printf(TEXT("\\[Showcase\\] FAILED: %s"), Why), EAutomationExpectedErrorFlags::Contains, 1);
		Configure(W);
		Spoil();
		AVoxelChunkShowcase* Actor = Spawn(W, bConfigured, /*Rings=*/0, bTextures);
		Actor->ShowAt(2.0f, 1.0f, 1.0f);
		TArray<UPrimitiveComponent*> Drawn;
		Actor->GetComponents(Drawn);
		TestEqual(FString::Printf(TEXT("Nothing is drawn: %s"), Why), Drawn.Num(), 0);
	};
	Refuses(TEXT("Configuration is not set"), false, true, [] {});
	Refuses(TEXT("the configuration has plants on and no ScatterConfiguration"), true, true, [&] { W.Config->ScatterConfiguration = nullptr; });
	Refuses(TEXT("the configuration has biomes on and no BiomeConfiguration"), true, true, [&] { W.Config->BiomeConfiguration = nullptr; });
	Refuses(TEXT("the configuration has water on and no WaterMeshMaterial"), true, true, [&]
	{
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterMeshMaterial = nullptr;
	});
	W.Config->bEnableWaterLevel = false;
	Refuses(TEXT("MaterialAtlas has no texture arrays"), true, false, [] {});
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelShowcaseMissingMaterialTest, "VoxelWorlds.Editor.Showcase.MissingMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelShowcaseMissingMaterialTest::RunTest(const FString& Parameters)
{
	using namespace VoxelShowcaseTestUtils;
	AddExpectedError(TEXT("\\[Showcase\\] plant type .* has no material /Game/NoSuchMaterial.NoSuchMaterial"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("(Failed to find object|SkipPackage|LoadPackage|Failed to load).*NoSuchMaterial"), EAutomationExpectedErrorFlags::Contains, -1);
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("ShowcaseMissingMaterial"));
	Configure(W);
	for (FScatterDefinition& Def : W.Config->ScatterConfiguration->ScatterDefinitions)
	{
		Def.OverrideMaterials = { TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(TEXT("/Game/NoSuchMaterial.NoSuchMaterial"))) };
	}
	TestTrue(TEXT("The plants are placed all the same"), Spawn(W)->GetPlantScales().Num() > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
