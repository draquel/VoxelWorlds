// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/IConsoleManager.h"
#include "VoxelChunkManager.h"
#include "VoxelWorldConfiguration.h"
#include "Testing/VoxelTestChunkWorld.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The generation times' census (voxel.Stream.GenTimes, UVoxelChunkManager::GetGenerationTimeCensus).
//
// - Streaming.GenTimes: a small plane streamed about a viewer at the ground with the variable at 1 holds, once settled, a
//   record for every chunk it generated (the census's count equals GetTotalChunksGenerated), each with a time over 0, in
//   the CPU's buckets, more than one depth class among them; the same world streamed with the variable at 0 generates
//   chunks and records none. The variable is put back to what it was, whatever the outcome.
// ---------------------------------------------------------------------------

namespace VoxelGenTimesTests
{
	/** Sets voxel.Stream.GenTimes for a scope and puts back the value it had. */
	struct FScopedGenTimes
	{
		IConsoleVariable* Variable = nullptr;
		int32 Previous = 0;

		explicit FScopedGenTimes(int32 Value)
		{
			Variable = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Stream.GenTimes"));
			if (Variable)
			{
				Previous = Variable->GetInt();
				Variable->Set(Value, ECVF_SetByCode);
			}
		}

		~FScopedGenTimes()
		{
			if (Variable)
			{
				Variable->Set(Previous, ECVF_SetByCode);
			}
		}
	};

	/** What one streamed world gave: the chunks it generated and its census. */
	struct FRun
	{
		int64 Generated = 0;
		UVoxelChunkManager::FGenerationTimeCensus Census;
		bool bSettled = false;
	};

	/**
	 * Stream a small plane about a viewer 200 uu over its ground at the origin, settle, and take the census.
	 * @param Name The transient world's name
	 * @param Value voxel.Stream.GenTimes for the run
	 * @return The run's numbers
	 */
	FRun StreamSmallPlane(const TCHAR* Name, int32 Value)
	{
		FScopedGenTimes Scoped(Value);
		FRun Run;
		VoxelTesting::FTestChunkWorld World;
		World.Create(Name);
		World.ConfigureSmallPlane();
		World.StartManager();
		World.SetViewer(World.ViewerOverGround(0.0, 0.0, 200.0f));
		Run.bSettled = World.Settle(120.0);
		Run.Generated = World.Manager->GetTotalChunksGenerated();
		Run.Census = World.Manager->GetGenerationTimeCensus();
		World.Stop();
		return Run;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelGenTimesTest, "VoxelWorlds.Streaming.GenTimes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelGenTimesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelGenTimesTests;
	using FCensus = UVoxelChunkManager::FGenerationTimeCensus;

	if (!TestNotNull(TEXT("The console variable voxel.Stream.GenTimes exists"),
		IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Stream.GenTimes"))))
	{
		return false;
	}

	// At 1: a record for every chunk generated
	const FRun On = StreamSmallPlane(TEXT("VoxelGenTimesOn"), 1);
	TestTrue(TEXT("At 1 the world settles"), On.bSettled);
	TestTrue(TEXT("At 1 the world generates chunks (non-vacuous)"), On.Generated > 0);
	TestEqual(TEXT("At 1 the census holds a record for every chunk generated"), On.Census.GetTotalCount(), On.Generated);
	int32 ClassesSeen = 0;
	FString Classes;
	for (int32 Generator = 0; Generator < FCensus::NumGenerators; ++Generator)
	{
		for (int32 DepthClass = 0; DepthClass < FCensus::NumDepthClasses; ++DepthClass)
		{
			const FCensus::FBucket& Bucket = On.Census.Buckets[Generator][DepthClass];
			if (Bucket.Count == 0)
			{
				continue;
			}
			++ClassesSeen;
			Classes += FString::Printf(TEXT(" %s/%s:%lld"), FCensus::GetGeneratorName(Generator), FCensus::GetDepthClassName(DepthClass), Bucket.Count);
			TestTrue(FString::Printf(TEXT("Every time in %s/%s is over 0"), FCensus::GetGeneratorName(Generator), FCensus::GetDepthClassName(DepthClass)),
				Bucket.MinMs > 0.0);
			TestEqual(FString::Printf(TEXT("%s/%s keeps a time for each record under the cap"), FCensus::GetGeneratorName(Generator),
				FCensus::GetDepthClassName(DepthClass)), static_cast<int64>(Bucket.Samples.Num()), FMath::Min<int64>(Bucket.Count, FCensus::SampleCap));
			for (const float Sample : Bucket.Samples)
			{
				if (Sample <= 0.0f)
				{
					AddError(FString::Printf(TEXT("A kept time in %s/%s is not over 0"), FCensus::GetGeneratorName(Generator), FCensus::GetDepthClassName(DepthClass)));
					break;
				}
			}
			TestEqual(TEXT("The CPU world records nothing as the GPU's"), Generator, 0);
		}
	}
	AddInfo(FString::Printf(TEXT("At 1: %lld chunks generated, %lld records:%s"), On.Generated, On.Census.GetTotalCount(), *Classes));
	TestTrue(TEXT("At 1 the records fall in more than one depth class (the ground's chunks and those above it)"), ClassesSeen > 1);

	// At 0: nothing recorded
	const FRun Off = StreamSmallPlane(TEXT("VoxelGenTimesOff"), 0);
	TestTrue(TEXT("At 0 the world settles"), Off.bSettled);
	TestTrue(TEXT("At 0 the world generates chunks (non-vacuous)"), Off.Generated > 0);
	TestEqual(TEXT("At 0 the census stays empty"), Off.Census.GetTotalCount(), static_cast<int64>(0));
	AddInfo(FString::Printf(TEXT("At 0: %lld chunks generated, %lld records"), Off.Generated, Off.Census.GetTotalCount()));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
