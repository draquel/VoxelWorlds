// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UnrealType.h"
#include "VoxelRegionComponent.h"
#include "VoxelWorldActor.h"
#if WITH_EDITOR
#include "Interfaces/ITargetPlatformManagerModule.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G342: a cooked game had no LOD crossfade. The region component found its fade material by a name derived from the
// terrain material's base (M_VoxelMaster -> M_VoxelMaster_Fade), and a name is no reference the cooker follows, so the
// fade material was not cooked. The world actor now names it at the cook: a save with a target platform (a cook) records
// the companion as the actor's FadeMaterial, a soft reference its save writes and the cooker takes; an editor save keeps
// None. And the component draws with the world's fade material before the name. No cook here: what a cook would see of
// the actor (the property differs from the class default, so the save writes it) and what the component does with it.
// ---------------------------------------------------------------------------

namespace VoxelFadeMaterialCookTest
{
	const TCHAR* MasterPath = TEXT("/VoxelWorlds/Materials/M_VoxelMaster.M_VoxelMaster");
	const TCHAR* InstancePath = TEXT("/VoxelWorlds/Materials/MI_VoxelDefault.MI_VoxelDefault");
	const TCHAR* FadePath = TEXT("/VoxelWorlds/Materials/M_VoxelMaster_Fade.M_VoxelMaster_Fade");

	/** Whether the actor's save writes FadeMaterial: tagged property serialization skips a value equal to the archetype's */
	bool SaveWritesFadeMaterial(const AVoxelWorldActor* Actor)
	{
		const FProperty* Property = FindFProperty<FProperty>(AVoxelWorldActor::StaticClass(), TEXT("FadeMaterial"));
		return Property && !Property->Identical_InContainer(Actor, Actor->GetArchetype());
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelFadeMaterialCookTest,
	"VoxelWorlds.Streaming.CookedFadeMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelFadeMaterialCookTest::RunTest(const FString& Parameters)
{
	using namespace VoxelFadeMaterialCookTest;

	UMaterialInterface* Master = LoadObject<UMaterialInterface>(nullptr, MasterPath);
	UMaterialInterface* Instance = LoadObject<UMaterialInterface>(nullptr, InstancePath);
	if (!TestNotNull(TEXT("The terrain master loads"), Master) || !TestNotNull(TEXT("The demo's terrain instance loads"), Instance))
	{
		return false;
	}

	// The companion by name, from the base and through an instance; none for an engine material or none at all
	const FSoftObjectPath Fade(FadePath);
	TestEqual(TEXT("The master's companion"), UVoxelRegionComponent::GetDerivedFadeMaterialPath(Master), Fade);
	TestEqual(TEXT("An instance's companion is its base's"), UVoxelRegionComponent::GetDerivedFadeMaterialPath(Instance), Fade);
	TestTrue(TEXT("An engine material has none"), UVoxelRegionComponent::GetDerivedFadeMaterialPath(UMaterial::GetDefaultMaterial(MD_Surface)).IsNull());
	TestTrue(TEXT("No material, none"), UVoxelRegionComponent::GetDerivedFadeMaterialPath(nullptr).IsNull());
	TestTrue(TEXT("The companion exists"), FPackageName::DoesPackageExist(Fade.GetLongPackageName()));

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false, TEXT("VoxelFadeMaterialCookTestWorld"));
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);

	// The actor: never begins play (the world does not), so it streams nothing
	AVoxelWorldActor* Actor = World->SpawnActor<AVoxelWorldActor>();
	if (TestNotNull(TEXT("The world actor spawns"), Actor))
	{
		Actor->VoxelMaterial = Instance;
		TestFalse(TEXT("None: the save writes no fade material"), SaveWritesFadeMaterial(Actor));

		// An editor save (no target platform) leaves None, so the companion keeps following VoxelMaterial there
		{
			FObjectSaveContextData Data;
			Actor->PreSave(FObjectPreSaveContext(Data));
			TestTrue(TEXT("An editor save keeps None"), Actor->FadeMaterial.IsNull());
		}

#if WITH_EDITOR
		// A cook's save (a target platform) records the companion
		if (ITargetPlatformManagerModule* Platforms = GetTargetPlatformManager())
		{
			if (const ITargetPlatform* Platform = Platforms->GetRunningTargetPlatform())
			{
				FObjectSaveContextData Data(World->GetPackage(), Platform, TEXT(""), SAVE_None);
				const FObjectPreSaveContext Context(Data);
				TestTrue(TEXT("The context is a cook's"), Context.IsCooking());
				Actor->PreSave(Context);
				TestEqual(TEXT("A cook records the companion"), Actor->FadeMaterial.ToSoftObjectPath(), Fade);
				TestTrue(TEXT("The cooked save writes it (a soft reference the cooker follows)"), SaveWritesFadeMaterial(Actor));
				Actor->FadeMaterial.Reset();
			}
		}
#endif

		// RecordFadeMaterialForCook's rules
		TestTrue(TEXT("Recorded when None"), Actor->RecordFadeMaterialForCook());
		TestEqual(TEXT("The companion recorded"), Actor->FadeMaterial.ToSoftObjectPath(), Fade);
		TestFalse(TEXT("A world's own is kept"), Actor->RecordFadeMaterialForCook());
		const FSoftObjectPath Own(MasterPath);
		Actor->FadeMaterial = TSoftObjectPtr<UMaterialInterface>(Own);
		TestFalse(TEXT("A world's own is not replaced"), Actor->RecordFadeMaterialForCook());
		TestEqual(TEXT("A world's own stays"), Actor->FadeMaterial.ToSoftObjectPath(), Own);
		Actor->FadeMaterial.Reset();
		Actor->VoxelMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
		TestFalse(TEXT("No companion for an engine material: nothing recorded"), Actor->RecordFadeMaterialForCook());
		TestTrue(TEXT("Still None"), Actor->FadeMaterial.IsNull());
		Actor->Destroy();
	}

	// The component: the world's fade material before the name; a path that does not load falls back to the name
	UVoxelRegionComponent* Component = NewObject<UVoxelRegionComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	Component->SetMaterial(0, Instance);
	UMaterialInterface* FadeMaterial = Cast<UMaterialInterface>(Fade.TryLoad());
	TestNotNull(TEXT("The companion loads"), FadeMaterial);
	TestEqual(TEXT("Nothing set: the companion by name"), Component->GetFadeMaterial(), FadeMaterial);
	Component->SetWorldFadeMaterial(FSoftObjectPath(InstancePath));
	TestEqual(TEXT("The world's fade material comes first"), Component->GetFadeMaterial(), Instance);
	AddExpectedError(TEXT("does not load; the companion by name is used"), EAutomationExpectedErrorFlags::Contains, 1);
	AddExpectedError(TEXT("M_NoSuchFade"), EAutomationExpectedErrorFlags::Contains, 0); // the loader's own lines, if any
	Component->SetWorldFadeMaterial(FSoftObjectPath(TEXT("/VoxelWorlds/Materials/M_NoSuchFade.M_NoSuchFade")));
	TestEqual(TEXT("A path that does not load: the companion by name"), Component->GetFadeMaterial(), FadeMaterial);
	Component->SetWorldFadeMaterial(FSoftObjectPath());
	TestEqual(TEXT("Cleared: the companion by name"), Component->GetFadeMaterial(), FadeMaterial);
	Component->SetFadeMaterial(nullptr);
	Component->SetWorldFadeMaterial(Fade);
	TestNull(TEXT("An explicit SetFadeMaterial is kept"), Component->GetFadeMaterial());

	GEngine->DestroyWorldContext(World);
	World->DestroyWorld(false);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
