// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "VoxelBillboardMeshGenerator.h"
#include "VoxelRegionComponent.h"
#include "VoxelScatterConfiguration.h"
#include "VoxelWorldConfiguration.h"
#if WITH_EDITOR
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G349: two materials a cooked game reached only by a path in code, which a cook takes only if something else references
// them: voxel.Render.Nanite.Material's MI_VoxelMaster_Nanite (a world whose terrain is on Nanite and names no
// NaniteMaterial) and M_Billboard_Master (a scatter type drawn as a cross billboard). G342's way: a save with a target
// platform (a cook) records a soft reference where the world needs the material, the world configuration's
// CookedNaniteMaterial and each cross billboard's CookedBillboardMaterial, which the cooker follows; an editor save
// clears them. The runtime takes the record before the path. No cook here: what a cook's save does to the assets, read
// by reflection (the records' properties), and what the runtime does with a record.
// ---------------------------------------------------------------------------

namespace VoxelCookedMaterialsTest
{
	const TCHAR* BillboardPath = TEXT("/VoxelWorlds/Materials/M_Billboard_Master.M_Billboard_Master");
	const TCHAR* OtherPath = TEXT("/VoxelWorlds/Materials/MI_VoxelDefault.MI_VoxelDefault");

	/** A soft reference property's value, read by reflection; false when the property does not exist */
	bool ReadSoftPath(const UStruct* Struct, const void* Container, const TCHAR* Name, FSoftObjectPath& OutPath)
	{
		const FSoftObjectProperty* Property = FindFProperty<FSoftObjectProperty>(Struct, Name);
		if (!Property)
		{
			OutPath.Reset();
			return false;
		}
		OutPath = Property->GetPropertyValue_InContainer(Container).ToSoftObjectPath();
		return true;
	}

	/** The configuration's recorded Nanite material (CookedNaniteMaterial) */
	bool ReadNaniteRecord(const UVoxelWorldConfiguration* Config, FSoftObjectPath& OutPath)
	{
		return ReadSoftPath(UVoxelWorldConfiguration::StaticClass(), Config, TEXT("CookedNaniteMaterial"), OutPath);
	}

	/** A definition's recorded billboard material (CookedBillboardMaterial) */
	bool ReadBillboardRecord(const FScatterDefinition& Definition, FSoftObjectPath& OutPath)
	{
		return ReadSoftPath(FScatterDefinition::StaticStruct(), &Definition, TEXT("CookedBillboardMaterial"), OutPath);
	}

	/** A save as the cooker makes it (a target platform), or null when the process has no target platform */
	bool CookSave(UObject* Object)
	{
#if WITH_EDITOR
		if (ITargetPlatformManagerModule* Platforms = GetTargetPlatformManager())
		{
			if (const ITargetPlatform* Platform = Platforms->GetRunningTargetPlatform())
			{
				FObjectSaveContextData Data(Object->GetPackage(), Platform, TEXT(""), SAVE_None);
				const FObjectPreSaveContext Context(Data);
				if (Context.IsCooking())
				{
					Object->PreSave(Context);
					return true;
				}
			}
		}
#endif
		return false;
	}

	/** A save as the editor makes it (no target platform) */
	void EditorSave(UObject* Object)
	{
		FObjectSaveContextData Data;
		Object->PreSave(FObjectPreSaveContext(Data));
	}

	/** voxel.Render.Nanite.Material's value, the material a cook records */
	FString NaniteCvarValue()
	{
		const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Render.Nanite.Material"));
		return Var ? Var->GetString() : FString();
	}

	/** Whether the project draws with virtual shadow maps (what a world's Auto with ShadowMethod Project follows) */
	bool ProjectVirtualShadows()
	{
		const IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.Virtual.Enable"));
		return Var && Var->GetInt() != 0;
	}
}

// ---------------------------------------------------------------------------
// The world configuration's record of its Nanite material at a cook
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCookedNaniteMaterialRecordTest,
	"VoxelWorlds.Streaming.CookedNaniteMaterial.Record",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCookedNaniteMaterialRecordTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCookedMaterialsTest;

	const FString CvarValue = NaniteCvarValue();
	const FSoftObjectPath CvarMaterial(CvarValue);
	if (!TestFalse(TEXT("voxel.Render.Nanite.Material names a material"), CvarValue.IsEmpty())
		|| !TestTrue(TEXT("The cvar's material exists"), FPackageName::DoesPackageExist(CvarMaterial.GetLongPackageName())))
	{
		return false;
	}

	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>(GetTransientPackage(), NAME_None, RF_Transient);
	FSoftObjectPath Record;
	if (!TestTrue(TEXT("The configuration has a cook's record of its Nanite material (CookedNaniteMaterial)"), ReadNaniteRecord(Config, Record)))
	{
		return false;
	}
	TestTrue(TEXT("A new configuration records nothing"), Record.IsNull());

	// On, naming none: a cook records the cvar's material; the property then differs from the class default, so the
	// cooked save writes it (a soft reference the cooker follows)
	Config->NaniteTerrain = EVoxelNaniteTerrain::On;
	if (!CookSave(Config))
	{
		AddError(TEXT("No target platform in this process: a cook's save cannot be made"));
		return false;
	}
	ReadNaniteRecord(Config, Record);
	TestEqual(TEXT("On, naming none: a cook records the cvar's material"), Record, CvarMaterial);
	const FProperty* RecordProperty = FindFProperty<FProperty>(UVoxelWorldConfiguration::StaticClass(), TEXT("CookedNaniteMaterial"));
	TestTrue(TEXT("The cooked save writes the record"), RecordProperty && !RecordProperty->Identical_InContainer(Config, Config->GetArchetype()));

	// An editor save clears it, so no asset on disk holds one
	EditorSave(Config);
	ReadNaniteRecord(Config, Record);
	TestTrue(TEXT("An editor save clears the record"), Record.IsNull());

	// A world that does not need it: nothing recorded
	Config->NaniteTerrain = EVoxelNaniteTerrain::Off;
	CookSave(Config);
	ReadNaniteRecord(Config, Record);
	TestTrue(TEXT("Off: nothing recorded"), Record.IsNull());

	// Auto follows the virtual shadow maps the world will run with
	Config->NaniteTerrain = EVoxelNaniteTerrain::Auto;
	Config->ShadowMethod = EVoxelShadowMethod::VirtualShadowMaps;
	CookSave(Config);
	ReadNaniteRecord(Config, Record);
	TestEqual(TEXT("Auto with the world's virtual shadow maps: recorded"), Record, CvarMaterial);
	Config->ShadowMethod = EVoxelShadowMethod::ShadowMaps;
	CookSave(Config);
	ReadNaniteRecord(Config, Record);
	TestTrue(TEXT("Auto with the world's shadow maps: nothing recorded"), Record.IsNull());
	Config->ShadowMethod = EVoxelShadowMethod::Project;
	CookSave(Config);
	ReadNaniteRecord(Config, Record);
	TestEqual(TEXT("Auto with the project's shadows: recorded as r.Shadow.Virtual.Enable says"), !Record.IsNull(), ProjectVirtualShadows());

	// voxel.Render.Nanite at the cook overrides the setting, as it does at runtime
	if (IConsoleVariable* Override = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Render.Nanite")))
	{
		const int32 Was = Override->GetInt();
		Config->NaniteTerrain = EVoxelNaniteTerrain::On;
		Override->Set(0, ECVF_SetByCode);
		CookSave(Config);
		ReadNaniteRecord(Config, Record);
		TestTrue(TEXT("On under voxel.Render.Nanite 0: nothing recorded"), Record.IsNull());
		Config->NaniteTerrain = EVoxelNaniteTerrain::Off;
		Override->Set(1, ECVF_SetByCode);
		CookSave(Config);
		ReadNaniteRecord(Config, Record);
		TestEqual(TEXT("Off under voxel.Render.Nanite 1: recorded"), Record, CvarMaterial);
		Override->Set(Was, ECVF_SetByCode);
	}

	// A world's own material is kept, and nothing is recorded beside it
	Config->NaniteTerrain = EVoxelNaniteTerrain::On;
	const FSoftObjectPath Own(OtherPath);
	Config->NaniteMaterial = TSoftObjectPtr<UMaterialInterface>(Own);
	CookSave(Config);
	ReadNaniteRecord(Config, Record);
	TestTrue(TEXT("A world's own NaniteMaterial: nothing recorded"), Record.IsNull());
	TestEqual(TEXT("A world's own NaniteMaterial is kept"), Config->NaniteMaterial.ToSoftObjectPath(), Own);
	return true;
}

// ---------------------------------------------------------------------------
// The scatter configuration's record of the billboard master at a cook
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCookedBillboardMaterialRecordTest,
	"VoxelWorlds.Streaming.CookedBillboardMaterial.Record",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCookedBillboardMaterialRecordTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCookedMaterialsTest;

	const FSoftObjectPath Master(BillboardPath);
	if (!TestTrue(TEXT("M_Billboard_Master exists"), FPackageName::DoesPackageExist(Master.GetLongPackageName())))
	{
		return false;
	}

	UVoxelScatterConfiguration* Config = NewObject<UVoxelScatterConfiguration>(GetTransientPackage(), NAME_None, RF_Transient);
	const EScatterMeshType Types[] = { EScatterMeshType::StaticMesh, EScatterMeshType::CrossBillboard, EScatterMeshType::VoxelInjection, EScatterMeshType::CrossBillboard };
	for (int32 i = 0; i < UE_ARRAY_COUNT(Types); ++i)
	{
		FScatterDefinition& Definition = Config->ScatterDefinitions.AddDefaulted_GetRef();
		Definition.ScatterID = i;
		Definition.MeshType = Types[i];
	}

	FSoftObjectPath Record;
	if (!TestTrue(TEXT("A definition has a cook's record of its billboard material (CookedBillboardMaterial)"), ReadBillboardRecord(Config->ScatterDefinitions[0], Record)))
	{
		return false;
	}

	// A cook records the master on each cross billboard and on nothing else
	if (!CookSave(Config))
	{
		AddError(TEXT("No target platform in this process: a cook's save cannot be made"));
		return false;
	}
	for (int32 i = 0; i < Config->ScatterDefinitions.Num(); ++i)
	{
		ReadBillboardRecord(Config->ScatterDefinitions[i], Record);
		if (Types[i] == EScatterMeshType::CrossBillboard)
		{
			TestEqual(FString::Printf(TEXT("Type %d, a cross billboard: the master recorded"), i), Record, Master);
		}
		else
		{
			TestTrue(FString::Printf(TEXT("Type %d, no cross billboard: nothing recorded"), i), Record.IsNull());
		}
	}

	// An editor save clears them, so no asset on disk holds one
	EditorSave(Config);
	for (int32 i = 0; i < Config->ScatterDefinitions.Num(); ++i)
	{
		ReadBillboardRecord(Config->ScatterDefinitions[i], Record);
		TestTrue(FString::Printf(TEXT("Type %d: an editor save clears the record"), i), Record.IsNull());
	}

	// A configuration with no cross billboard: a cook records nothing (its world cooks nothing more)
	Config->ScatterDefinitions[1].MeshType = EScatterMeshType::StaticMesh;
	Config->ScatterDefinitions[3].MeshType = EScatterMeshType::StaticMesh;
	CookSave(Config);
	bool bAny = false;
	for (const FScatterDefinition& Definition : Config->ScatterDefinitions)
	{
		ReadBillboardRecord(Definition, Record);
		bAny |= !Record.IsNull();
	}
	TestFalse(TEXT("No cross billboard: nothing recorded"), bAny);
	return true;
}

// ---------------------------------------------------------------------------
// The runtime: the record before the path
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCookedNaniteMaterialRuntimeTest,
	"VoxelWorlds.Streaming.CookedNaniteMaterial.Runtime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCookedNaniteMaterialRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCookedMaterialsTest;

	const FSoftObjectPath Own(OtherPath);
	const FSoftObjectPath Recorded(TEXT("/VoxelWorlds/Materials/MI_VoxelMaster_Tessellated.MI_VoxelMaster_Tessellated"));
	const FString Cvar = TEXT("/VoxelWorlds/Materials/MI_VoxelMaster_Nanite.MI_VoxelMaster_Nanite");
	const FSoftObjectPath CvarMaterial(Cvar);
	const FSoftObjectPath None;

	// The world's own first, whatever else there is
	TestEqual(TEXT("A world's own NaniteMaterial wins over a record"), UVoxelRegionComponent::ResolveNaniteMaterialPath(Own, Recorded, Cvar, false), Own);
	TestEqual(TEXT("A world's own NaniteMaterial wins over a cvar set"), UVoxelRegionComponent::ResolveNaniteMaterialPath(Own, Recorded, Cvar, true), Own);

	// The cook's record before the cvar's path, while the cvar is at its default
	TestEqual(TEXT("The record before the path"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, Recorded, Cvar, false), Recorded);

	// A cvar set by anything stays the runtime's override
	TestEqual(TEXT("A cvar set overrides the record"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, Recorded, Cvar, true), CvarMaterial);
	TestTrue(TEXT("A cvar set empty: the terrain material"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, Recorded, FString(), true).IsNull());

	// No record (the editor, an uncooked game): the cvar's path as before
	TestEqual(TEXT("No record: the cvar's path"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, None, Cvar, false), CvarMaterial);
	TestEqual(TEXT("No record, a cvar set: the cvar's path"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, None, Cvar, true), CvarMaterial);
	TestTrue(TEXT("No record, the cvar empty: the terrain material"), UVoxelRegionComponent::ResolveNaniteMaterialPath(None, None, FString(), false).IsNull());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCookedBillboardMaterialRuntimeTest,
	"VoxelWorlds.Streaming.CookedBillboardMaterial.Runtime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCookedBillboardMaterialRuntimeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCookedMaterialsTest;

	const FSoftObjectPath Master(BillboardPath);
	const FSoftObjectPath Other(OtherPath);
	TestEqual(TEXT("No record: the master's path"), FVoxelBillboardMeshGenerator::GetBillboardMaterialPath(FSoftObjectPath()), Master);
	TestEqual(TEXT("A record: its path (what the renderer loads ahead)"), FVoxelBillboardMeshGenerator::GetBillboardMaterialPath(Other), Other);

	UMaterialInterface* MasterMaterial = Cast<UMaterialInterface>(Master.TryLoad());
	UMaterialInterface* OtherMaterial = Cast<UMaterialInterface>(Other.TryLoad());
	if (!TestNotNull(TEXT("The master loads"), MasterMaterial) || !TestNotNull(TEXT("The other material loads"), OtherMaterial))
	{
		return false;
	}

	UObject* Outer = GetTransientPackage();
	UMaterialInstanceDynamic* FromPath = FVoxelBillboardMeshGenerator::CreateBillboardMaterial(nullptr, Outer);
	TestTrue(TEXT("No record: the master by its path"), FromPath && FromPath->Parent == MasterMaterial);
	UMaterialInstanceDynamic* FromRecord = FVoxelBillboardMeshGenerator::CreateBillboardMaterial(nullptr, Outer, Other);
	TestTrue(TEXT("A record: taken before the path"), FromRecord && FromRecord->Parent == OtherMaterial);

	// A record that does not load: the master by its path, with a warning (once a process)
	AddExpectedError(TEXT("does not load; /VoxelWorlds/Materials/M_Billboard_Master.M_Billboard_Master by its path is used"), EAutomationExpectedErrorFlags::Contains, 0);
	AddExpectedError(TEXT("M_NoSuchBillboard"), EAutomationExpectedErrorFlags::Contains, 0); // the loader's own lines, if any
	UMaterialInstanceDynamic* FromMissing = FVoxelBillboardMeshGenerator::CreateBillboardMaterial(nullptr, Outer,
		FSoftObjectPath(TEXT("/VoxelWorlds/Materials/M_NoSuchBillboard.M_NoSuchBillboard")));
	TestTrue(TEXT("A record that does not load: the master by its path"), FromMissing && FromMissing->Parent == MasterMaterial);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
