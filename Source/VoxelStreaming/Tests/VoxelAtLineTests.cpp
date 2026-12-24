// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Diagnostics/VoxelAtLine.h"
#include "VoxelData.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The line voxel.World.VoxelAt logs (VoxelAtConsole::BuildLine), from plain values:
// - Streaming.VoxelAt.Line: a resident voxel with each of the water, cave and underground flags set alone carries that
//   flag 1 and the other two 0, with its position, chunk, LOD, density, material and biome; a voxel with none carries all
//   three 0; a chunk that holds no voxel data gives the position, the chunk and resident=0, and nothing else.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAtLineTest, "VoxelWorlds.Streaming.VoxelAt.Line",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAtLineTest::RunTest(const FString& Parameters)
{
	const FVector Position(1250.0, -337.5, -4012.3);
	const FIntVector Chunk(2, -1, -9);
	const FString Head = TEXT("[VoxelAt] pos=(1250.0,-337.5,-4012.3) chunk=(2,-1,-9)");

	struct FCase
	{
		const TCHAR* Name;
		bool bWater;
		bool bCave;
		bool bUnderground;
	};
	const FCase Cases[] = {
		{ TEXT("water"), true, false, false },
		{ TEXT("cave"), false, true, false },
		{ TEXT("underground"), false, false, true },
		{ TEXT("none"), false, false, false },
	};
	for (const FCase& Case : Cases)
	{
		FVoxelData Voxel(7, 131, 3);
		Voxel.SetWaterFlag(Case.bWater);
		Voxel.SetCaveFlag(Case.bCave);
		Voxel.SetUndergroundFlag(Case.bUnderground);
		const FString Line = VoxelAtConsole::BuildLine(Position, Chunk, true, 2, Voxel);
		const FString Wanted = Head + FString::Printf(TEXT(" lod=2 resident=1 density=131 material=7 biome=3 water=%d cave=%d underground=%d"),
			Case.bWater ? 1 : 0, Case.bCave ? 1 : 0, Case.bUnderground ? 1 : 0);
		TestEqual(FString::Printf(TEXT("the line of a voxel with %s set alone"), Case.Name), Line, Wanted);
	}

	// A chunk with no voxel data: resident=0, and no LOD and no voxel
	TestEqual(TEXT("a chunk with no voxel data gives resident=0 and nothing else"),
		VoxelAtConsole::BuildLine(Position, Chunk, false, 2, FVoxelData::Solid(7)), Head + TEXT(" resident=0"));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
