// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "LocalVertexFactory.h"
#include "PSOPrecacheMaterial.h"
#include "VoxelPSOPrecache.h"
#include "VoxelRegionComponent.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The region component reports the materials it draws to the engine's PSO precaching (G346): the terrain material,
// the crossfade's and the water's, each once, through the local vertex factory the chunk meshes use. A packaged game
// created those pipeline states at their first draw while the component reported none. Runs headless: the component
// is never registered, so nothing is requested; the test reads what it would report.
// ---------------------------------------------------------------------------

namespace VoxelPSOPrecacheTestUtils
{
	/** A material instance of the default surface material: a distinct UMaterialInterface for the test. */
	UMaterialInterface* NewMaterial(const TCHAR* Name)
	{
		UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage(), Name);
		Instance->Parent = UMaterial::GetDefaultMaterial(MD_Surface);
		return Instance;
	}

	bool ListsMaterial(const FMaterialInterfacePSOPrecacheParamsList& List, const UMaterialInterface* Material)
	{
		return List.ContainsByPredicate([Material](const FMaterialInterfacePSOPrecacheParams& Entry) { return Entry.MaterialInterface == Material; });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPSOPrecacheRegionReportsTest,
	"VoxelWorlds.Rendering.PSOPrecache.RegionReportsItsMaterials",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPSOPrecacheRegionReportsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelPSOPrecacheTestUtils;

	UMaterialInterface* Terrain = NewMaterial(TEXT("G346_Terrain"));
	UMaterialInterface* Fade = NewMaterial(TEXT("G346_Fade"));
	UMaterialInterface* Water = NewMaterial(TEXT("G346_Water"));

	UVoxelRegionComponent* Component = NewObject<UVoxelRegionComponent>(GetTransientPackage());
	// The fade material first: an explicit one stops the companion's derivation by name from the terrain material's
	Component->SetFadeMaterial(Fade);
	Component->SetMaterial(0, Terrain);
	Component->SetWaterMaterial(Water);

	FPSOPrecacheParams Params;
	Component->SetupPrecachePSOParams(Params);
	FMaterialInterfacePSOPrecacheParamsList List;
	Component->CollectPSOPrecacheData(Params, List);

	TestEqual(TEXT("One entry per material"), List.Num(), 3);
	TestTrue(TEXT("The terrain material is reported"), ListsMaterial(List, Terrain));
	TestTrue(TEXT("The crossfade's material is reported"), ListsMaterial(List, Fade));
	TestTrue(TEXT("The water material is reported"), ListsMaterial(List, Water));
	for (const FMaterialInterfacePSOPrecacheParams& Entry : List)
	{
		TestEqual(TEXT("High priority"), Entry.Priority, EPSOPrecachePriority::High);
		TestEqual(TEXT("One vertex factory"), Entry.VertexFactoryDataList.Num(), 1);
		if (Entry.VertexFactoryDataList.Num() == 1)
		{
			TestTrue(TEXT("The local vertex factory"), Entry.VertexFactoryDataList[0].VertexFactoryType == &FLocalVertexFactory::StaticType);
		}
	}

	// A material drawn twice is reported once; a component with no water reports none for it
	UVoxelRegionComponent* Shared = NewObject<UVoxelRegionComponent>(GetTransientPackage());
	Shared->SetFadeMaterial(Terrain);
	Shared->SetMaterial(0, Terrain);
	FMaterialInterfacePSOPrecacheParamsList SharedList;
	Shared->CollectPSOPrecacheData(Params, SharedList);
	TestEqual(TEXT("A shared material once, no water"), SharedList.Num(), 1);
	TestTrue(TEXT("The shared material is reported"), ListsMaterial(SharedList, Terrain));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPSOPrecacheAddMaterialsTest,
	"VoxelWorlds.Rendering.PSOPrecache.AddMaterials",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPSOPrecacheAddMaterialsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelPSOPrecacheTestUtils;

	UMaterialInterface* A = NewMaterial(TEXT("G346_A"));
	UMaterialInterface* B = NewMaterial(TEXT("G346_B"));
	const FPSOPrecacheVertexFactoryDataList VertexFactoryData = VoxelPSOPrecache::GetChunkVertexFactoryDataList();
	TestEqual(TEXT("The chunk meshes' vertex factory: one entry"), VertexFactoryData.Num(), 1);

	FMaterialInterfacePSOPrecacheParamsList List;
	const int32 Added = VoxelPSOPrecache::AddMaterials({ A, nullptr, B, A }, VertexFactoryData, FPSOPrecacheParams(),
		EPSOPrecachePriority::Medium, List);
	TestEqual(TEXT("Null and repeated materials skipped"), Added, 2);
	TestEqual(TEXT("Two entries"), List.Num(), 2);
	TestTrue(TEXT("A listed"), ListsMaterial(List, A));
	TestTrue(TEXT("B listed"), ListsMaterial(List, B));
	for (const FMaterialInterfacePSOPrecacheParams& Entry : List)
	{
		TestEqual(TEXT("The priority given"), Entry.Priority, EPSOPrecachePriority::Medium);
	}

	// Nothing to request without a component
	TestEqual(TEXT("No component: nothing requested"), VoxelPSOPrecache::RequestLocalVertexFactoryMaterials(nullptr, { A }), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
