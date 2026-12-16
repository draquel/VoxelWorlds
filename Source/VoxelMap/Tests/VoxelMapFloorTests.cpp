// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "IVoxelWorldMode.h"
#include "VoxelMapSubsystem.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The map of a world with an underground depth (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7, D228).
//
// - Map.Floor.Shading: the heightmap shading's lowest Z (UVoxelMapSubsystem::GetHeightmapShadingMinZ, the tile frame's
//   MinAltitude) is the lowest ground: at a depth of 200 m it equals the one at 0, on a plane and an island, while the
//   world's bounds' minimum is 20,000 uu lower; at 0 it is the bounds' minimum, the value the shading read before.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMapFloorShadingTest, "VoxelWorlds.Map.Floor.Shading",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMapFloorShadingTest::RunTest(const FString& Parameters)
{
	for (const EWorldMode Mode : { EWorldMode::InfinitePlane, EWorldMode::IslandBowl })
	{
		const TCHAR* Name = Mode == EWorldMode::IslandBowl ? TEXT("island") : TEXT("plane");
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = Mode;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->VoxelSize = 75.0f;
		Config->ChunkSize = 64;
		Config->SeaLevel = 250.0f;
		Config->HeightScale = 8000.0f;

		const TSharedRef<IVoxelWorldMode> ZeroMode = FVoxelWorldModeFactory::Create(*Config);
		const float ZeroShading = UVoxelMapSubsystem::GetHeightmapShadingMinZ(*ZeroMode);
		TestEqual(FString::Printf(TEXT("%s at 0 m: the shading's lowest Z is the bounds' minimum"), Name),
			ZeroShading, ZeroMode->GetWorldBounds().MinZ);

		Config->UndergroundDepth = 200.0f;
		const TSharedRef<IVoxelWorldMode> DeepMode = FVoxelWorldModeFactory::Create(*Config);
		const float DeepShading = UVoxelMapSubsystem::GetHeightmapShadingMinZ(*DeepMode);
		AddInfo(FString::Printf(TEXT("%s: the shading's lowest Z %.1f at 0 m, %.1f at 200 m; the bounds' minimum at 200 m %.1f"),
			Name, ZeroShading, DeepShading, DeepMode->GetWorldBounds().MinZ));
		TestEqual(FString::Printf(TEXT("%s at 200 m: the bounds' minimum is 20,000 uu lower (non-vacuous)"), Name),
			static_cast<double>(ZeroMode->GetWorldBounds().MinZ) - DeepMode->GetWorldBounds().MinZ, 20000.0, 0.05);
		TestTrue(FString::Printf(TEXT("%s at 200 m: the shading's lowest Z is the one at 0"), Name), DeepShading == ZeroShading);
		Config->RemoveFromRoot();
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
