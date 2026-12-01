// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "VoxelWorldConfiguration.h"
#include "Testing/VoxelTestChunkWorld.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G319: the chunk manager writes nothing to the default log per frame. It logged "LOD level changes: N candidates,
// queued M/K this frame" at Log on every frame that queued a LOD re-mesh (142 to 410 lines a play session in VoxelDemo)
// and "Viewer position: (X, Y, Z)" every 120th tick behind one counter every manager shared; both are now at Verbose
// (`log LogVoxelStreaming Verbose` brings them back), and the LOD counts are the benchmark's LODCand and LODQueued columns.
//
// - HotLogLines.PerFrame: a small plane with three LOD bands settles around a viewer, which then moves 2,500 uu, so
//   chunks change band and are re-meshed at their new LOD. With LogVoxelStreaming at its default neither line arrives at
//   Log or above; with the category at Verbose the viewer moves back, the manager ticks 130 more times, and both arrive at
//   Verbose (the evaluation queued re-meshes and the manager counted past 120 ticks: the paths are reached, and the
//   lines are kept for whoever asks for them).
// Headless (CPU generation and meshing, the recording renderer).
// ---------------------------------------------------------------------------

namespace VoxelStreamingHotLogLines
{
	/** Per text, the lines of LogVoxelStreaming that hold it, by whether they arrived at Log or above or at Verbose. */
	class FLineCapture : public FOutputDevice
	{
	public:
		struct FCounts
		{
			int32 AtLogOrAbove = 0;
			int32 AtVerbose = 0;
			FString First;
		};

		explicit FLineCapture(TArray<FString> InTexts) : Texts(MoveTemp(InTexts)) { Counts.SetNum(Texts.Num()); }

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category != LogVoxelStreaming.GetCategoryName() || !V)
			{
				return;
			}
			const ELogVerbosity::Type Level = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
			FScopeLock Lock(&Mutex);
			for (int32 Index = 0; Index < Texts.Num(); ++Index)
			{
				if (!FCString::Strstr(V, *Texts[Index]))
				{
					continue;
				}
				FCounts& C = Counts[Index];
				if (Level <= ELogVerbosity::Log)
				{
					++C.AtLogOrAbove;
					if (C.First.IsEmpty())
					{
						C.First = V;
					}
				}
				else if (Level == ELogVerbosity::Verbose)
				{
					++C.AtVerbose;
				}
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

		/** A copy of the counts so far, per text. */
		TArray<FCounts> Read()
		{
			FScopeLock Lock(&Mutex);
			return Counts;
		}

		TArray<FString> Texts;

	private:
		FCriticalSection Mutex;
		TArray<FCounts> Counts;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStreamingHotLogLinesPerFrameTest, "VoxelWorlds.Streaming.HotLogLines.PerFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStreamingHotLogLinesPerFrameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelStreamingHotLogLines;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("HotLogLinesPerFrame"));
	W.ConfigureSmallPlane();
	W.ConfigureThreeLODBands();
	W.StartManager();
	W.SetViewer(W.ViewerOverGround(0.0, 0.0, 300.0f));
	if (!TestTrue(TEXT("The plane settles around the viewer"), W.Settle()))
	{
		return false;
	}

	const ELogVerbosity::Type Default = LogVoxelStreaming.GetVerbosity();
	FLineCapture Capture({ TEXT("LOD level changes"), TEXT("Viewer position") });
	GLog->AddOutputDevice(&Capture);

	// At the default verbosity: the viewer moves, chunks change band, nothing at Log.
	W.SetViewer(W.ViewerOverGround(2500.0, 0.0, 300.0f));
	const bool bSettledAway = W.Settle();
	GLog->Flush();
	const TArray<FLineCapture::FCounts> Away = Capture.Read();

	// At Verbose: the viewer moves back and the lines arrive at Verbose.
	LogVoxelStreaming.SetVerbosity(ELogVerbosity::Verbose);
	W.SetViewer(W.ViewerOverGround(0.0, 0.0, 300.0f));
	const bool bSettledBack = W.Settle();
	for (int32 Tick = 0; Tick < 130; ++Tick)
	{
		W.Tick(); // the viewer's line comes every 120th tick counted at Verbose
	}
	GLog->Flush();
	LogVoxelStreaming.SetVerbosity(Default);
	GLog->RemoveOutputDevice(&Capture);
	const TArray<FLineCapture::FCounts> Back = Capture.Read();

	TestTrue(TEXT("The plane settles after each move"), bSettledAway && bSettledBack);
	for (int32 Index = 0; Index < Capture.Texts.Num(); ++Index)
	{
		const FString& Text = Capture.Texts[Index];
		TestEqual(FString::Printf(TEXT("No \"%s\" line at Log or above while the viewer moves 2,500 uu (the first: %s)"), *Text,
			Away[Index].First.IsEmpty() ? TEXT("none") : *Away[Index].First), Away[Index].AtLogOrAbove, 0);
		TestTrue(FString::Printf(TEXT("With LogVoxelStreaming at Verbose \"%s\" arrives at Verbose as the viewer moves back (%d lines)"),
			*Text, Back[Index].AtVerbose - Away[Index].AtVerbose), Back[Index].AtVerbose > Away[Index].AtVerbose);
	}
	W.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
