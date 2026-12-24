// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelHydrology.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A reach's surface against what holds it at an edge of its footprint (G390; the river survey's edge count).
//
// - Generation.Hydrology.EdgeOverGround: FVoxelHydrology::EdgeOverGround, a surface at 100: over ground at 90 with no
//   other water it stands 10 over; over ground at 110 it stands over nothing (0); over ground at 60 with other water at
//   95 it stands 5 over that water; with other water at 120 it stands over nothing (0).
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyEdgeOverGroundTest,
	"VoxelWorlds.Generation.Hydrology.EdgeOverGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyEdgeOverGroundTest::RunTest(const FString& Parameters)
{
	// No other water: a level far under any ground.
	constexpr double None = -1.0e30;
	TestEqual(TEXT("a surface at 100 over ground at 90, no other water: 10 over"), FVoxelHydrology::EdgeOverGround(100.0, 90.0, None), 10.0, 1.0e-9);
	TestEqual(TEXT("a surface at 100 over ground at 110: 0 (the bank holds it)"), FVoxelHydrology::EdgeOverGround(100.0, 110.0, None), 0.0, 1.0e-9);
	TestEqual(TEXT("a surface at 100 over ground at 60 with other water at 95: 5 over that water"), FVoxelHydrology::EdgeOverGround(100.0, 60.0, 95.0), 5.0, 1.0e-9);
	TestEqual(TEXT("a surface at 100 over ground at 60 with other water at 120: 0 (it lies in that water)"), FVoxelHydrology::EdgeOverGround(100.0, 60.0, 120.0), 0.0, 1.0e-9);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
