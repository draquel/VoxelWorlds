// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Materials/Material.h"
#include "VoxelChunkManager.h"
#include "VoxelHydrologyConfiguration.h"
#include "VoxelHydrologyNetwork.h"
#include "VoxelStreamingBacklog.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// Streaming.Backlog: UVoxelChunkManager::GetStreamingBacklog counts work while a small plane streams in, reaches zero when
// everything is streamed, the far field too, and never reads zero on a tick on which the test world's own idle check still sees work.
// Streaming.BacklogWater: it counts the water's work too, on a plane that generates lakes and rivers: the hydrology worker's
// tiles (none left when it reads zero, and a region asked for far away is work while no chunk needs it) and the sea's tiles.

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStreamingBacklogTest, "VoxelWorlds.Streaming.Backlog",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStreamingBacklogTest::RunTest(const FString& Parameters)
{
	VoxelTesting::FTestChunkWorld World;
	World.Create(TEXT("VoxelStreamingBacklog"));
	World.ConfigureSmallPlane();
	World.StartManager();
	World.SetViewer(World.ViewerOverGround(0.0, 0.0, 200.0f));

	World.Tick();
	const FVoxelStreamingBacklog First = World.Manager->GetStreamingBacklog();
	AddInfo(FString::Printf(TEXT("After the first tick: %s"), *First.ToString()));
	TestTrue(TEXT("The first tick leaves work"), First.Total() > 0);

	// The test world's own idle check does not look at the far field, so the wait is on the backlog
	int32 QuietTicks = 0;
	int32 FalseZeros = 0;
	int32 FarFieldOnlyTicks = 0;
	const double Deadline = FPlatformTime::Seconds() + 120.0;
	while (QuietTicks < World.SettleIdleTicks && FPlatformTime::Seconds() < Deadline)
	{
		World.Tick();
		const FVoxelStreamingBacklog Now = World.Manager->GetStreamingBacklog();
		FalseZeros += (Now.Total() == 0 && !World.IsIdle()) ? 1 : 0;
		FarFieldOnlyTicks += (Now.FarField > 0 && World.IsIdle()) ? 1 : 0;
		QuietTicks = Now.Total() == 0 ? QuietTicks + 1 : 0;
	}
	const FVoxelStreamingBacklog Last = World.Manager->GetStreamingBacklog();
	AddInfo(FString::Printf(TEXT("Ticks with only the far field left: %d"), FarFieldOnlyTicks));
	TestTrue(TEXT("The backlog reaches zero and stays there"), QuietTicks >= World.SettleIdleTicks);
	TestEqual(TEXT("Ticks on which the backlog read zero with work left"), FalseZeros, 0);
	TestEqual(FString::Printf(TEXT("The settled world's backlog (%s)"), *Last.ToString()), Last.Total(), 0);

	World.Stop();
	return true;
}

namespace VoxelStreamingBacklogTest
{
	/** Ticks until the backlog has been zero for the world's idle ticks. @return Ticks on which it read zero with hydrology tiles still queued, or INDEX_NONE when it never settled */
	int32 WaitForBacklog(VoxelTesting::FTestChunkWorld& World, const FVoxelHydrologyNetwork& Network)
	{
		int32 QuietTicks = 0;
		int32 FalseZeros = 0;
		const double Deadline = FPlatformTime::Seconds() + 120.0;
		while (QuietTicks < World.SettleIdleTicks && FPlatformTime::Seconds() < Deadline)
		{
			World.Tick();
			const bool bZero = World.Manager->GetStreamingBacklog().Total() == 0;
			int32 Kept = 0, Queued = 0, Limit = 0;
			Network.GetLoad(Kept, Queued, Limit);
			FalseZeros += bZero && Queued > 0 ? 1 : 0;
			QuietTicks = bZero ? QuietTicks + 1 : 0;
		}
		return QuietTicks >= World.SettleIdleTicks ? FalseZeros : INDEX_NONE;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStreamingBacklogWaterTest, "VoxelWorlds.Streaming.BacklogWater",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStreamingBacklogWaterTest::RunTest(const FString& Parameters)
{
	VoxelTesting::FTestChunkWorld World;
	World.Create(TEXT("VoxelStreamingBacklogWater"));
	World.ConfigureSmallPlane();
	World.Config->bEnableWaterLevel = true;
	World.Config->WaterLevel = 0.0f; // the middle of the test plane's hills: sea and land in reach
	World.Config->WaterMeshMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	UVoxelHydrologyConfiguration* Hydrology = NewObject<UVoxelHydrologyConfiguration>();
	Hydrology->AddToRoot();
	World.Config->HydrologyConfiguration = Hydrology;
	World.StartManager();
	World.SetViewer(World.ViewerOverGround(0.0, 0.0, 200.0f));
	const TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = World.Manager->GetHydrologyNetwork();
	if (TestTrue(TEXT("The plane generates hydrology (the fixture)"), Network.IsValid()))
	{
		TestEqual(TEXT("The first view settles; ticks that read zero with hydrology tiles queued"),
			VoxelStreamingBacklogTest::WaitForBacklog(World, *Network), 0);

		// Far from every chunk: nothing but the hydrology worker has anything to do
		const FVector Far(4.0e6, 0.0, 0.0);
		FVoxelConditioningRegion Region;
		Region.Box = FBox2D(FVector2D(Far) - FVector2D(1.0e5), FVector2D(Far) + FVector2D(1.0e5));
		TestTrue(TEXT("The network takes a far region"), Network->RequestRegion(Region, Network->GetPlaceOf(Far), 64));
		TestTrue(TEXT("A region the hydrology worker has to work out is work"), World.Manager->GetStreamingBacklog().Total() > 0);
		TestEqual(TEXT("The far region settles; ticks that read zero with hydrology tiles queued"),
			VoxelStreamingBacklogTest::WaitForBacklog(World, *Network), 0);

		const int32 Tiles = World.Manager->ResendWaterTiles();
		AddInfo(FString::Printf(TEXT("%d water tiles sent again"), Tiles));
		if (TestTrue(TEXT("The view has water tiles (the fixture)"), Tiles > 0))
		{
			TestTrue(TEXT("Water tiles to be meshed are work"), World.Manager->GetStreamingBacklog().Total() > 0);
			TestEqual(TEXT("The water tiles settle"), VoxelStreamingBacklogTest::WaitForBacklog(World, *Network), 0);
		}
	}
	World.Stop();
	Hydrology->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
