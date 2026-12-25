// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelChunkManager.h"
#include "VoxelStreamingBacklog.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// Streaming.Backlog: UVoxelChunkManager::GetStreamingBacklog counts work while a small plane streams in, reaches zero when
// everything is streamed, the far field too, and never reads zero on a tick on which the test world's own idle check still sees work.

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

#endif // WITH_DEV_AUTOMATION_TESTS
