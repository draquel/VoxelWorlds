// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Async/TaskGraphInterfaces.h"
#include "Engine/Engine.h"
#include "Materials/Material.h"
#include "VoxelChunkManager.h"
#include "VoxelCollisionManager.h"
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
//
// G327: nor per job. The collision manager logged two lines at Log for every cook it applied, "Created collision
// component for chunk (X,Y,Z) at (...) - PhysicsValid=..., TriMeshCount=n" and "Created collision for chunk (X,Y,Z)
// (n verts, n tris)" (760 to 1,255 of each in a play session in VoxelDemo), and the water tiles one for every tile mesh
// submitted, "Water tile (X,Y): mesh submitted - n verts, n tris"; all three are now at Verbose (`log LogVoxelCollision
// Verbose`, `log LogVoxelStreaming Verbose`), and Scripts/qa/stream_probe.py raises LogVoxelCollision for its own session
// to time a teleport's cooks.
//
// - HotLogLines.CollisionCooks: a small plane with collision settles around a viewer and its cooks are applied (the
//   chunk under the viewer has collision); neither line arrives at Log or above. With LogVoxelCollision at Verbose (the
//   console's `log` command, as a person or a script raises it) the viewer moves four chunk widths, the new chunks are
//   cooked, and both lines arrive at Verbose.
// - HotLogLines.WaterTiles: the same plane with a sea and a water material (the 2D water tiles) settles: tiles are
//   submitted and no tile's line arrives at Log or above; with LogVoxelStreaming at Verbose the viewer moves 6,000 uu,
//   new tiles are submitted and their lines arrive at Verbose.
// Headless (CPU generation and meshing, the recording renderer).
// ---------------------------------------------------------------------------

namespace VoxelStreamingHotLogLines
{
	/** Per text, the lines of one log category that hold it, by whether they arrived at Log or above or at Verbose. */
	class FLineCapture : public FOutputDevice
	{
	public:
		struct FCounts
		{
			int32 AtLogOrAbove = 0;
			int32 AtVerbose = 0;
			FString First;
		};

		FLineCapture(FName InCategory, TArray<FString> InTexts) : Texts(MoveTemp(InTexts)), Category(InCategory) { Counts.SetNum(Texts.Num()); }

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& InCategory) override
		{
			if (InCategory != Category || !V)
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
		FName Category;
		FCriticalSection Mutex;
		TArray<FCounts> Counts;
	};

	/** The console's `log` command (`log <Category> <Verbosity>`), as a person or a script raises a category; true if it ran. */
	bool LogCommand(const TCHAR* Arguments)
	{
		return GEngine && GEngine->Exec(nullptr, *FString::Printf(TEXT("log %s"), Arguments), *GLog);
	}

	/** Tick until the stream and the collision pipeline have both been idle for 90 ticks; false on timeout. */
	bool WaitForCollisionIdle(VoxelTesting::FTestChunkWorld& W, double TimeoutSeconds)
	{
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		int32 IdleTicks = 0;
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (Collision && IdleTicks < 90 && FPlatformTime::Seconds() < Deadline)
		{
			W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			const bool bIdle = W.IsIdle() && Collision->GetCookQueueCount() == 0 && Collision->GetCookingCount() == 0;
			IdleTicks = bIdle ? IdleTicks + 1 : 0;
			FPlatformProcess::Sleep(0.002f);
		}
		return IdleTicks >= 90;
	}

	/** One test of lines now at Verbose: none at Log or above in the first phase, each at Verbose in the second. */
	void CheckPhases(FAutomationTestBase& Test, const TCHAR* Category, const TCHAR* FirstPhase, const TCHAR* SecondPhase,
		const FLineCapture& Capture, const TArray<FLineCapture::FCounts>& First, const TArray<FLineCapture::FCounts>& Second)
	{
		for (int32 Index = 0; Index < Capture.Texts.Num(); ++Index)
		{
			const FString& Text = Capture.Texts[Index];
			Test.TestEqual(FString::Printf(TEXT("No \"%s\" line at Log or above %s (the first: %s)"), *Text, FirstPhase,
				First[Index].First.IsEmpty() ? TEXT("none") : *First[Index].First), First[Index].AtLogOrAbove, 0);
			Test.TestEqual(FString::Printf(TEXT("... nor %s"), SecondPhase), Second[Index].AtLogOrAbove, First[Index].AtLogOrAbove);
			Test.TestTrue(FString::Printf(TEXT("With %s at Verbose \"%s\" arrives at Verbose %s (%d lines)"), Category, *Text, SecondPhase,
				Second[Index].AtVerbose - First[Index].AtVerbose), Second[Index].AtVerbose > First[Index].AtVerbose);
		}
	}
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
	FLineCapture Capture(LogVoxelStreaming.GetCategoryName(), { TEXT("LOD level changes"), TEXT("Viewer position") });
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStreamingHotLogLinesCollisionCooksTest, "VoxelWorlds.Streaming.HotLogLines.CollisionCooks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStreamingHotLogLinesCollisionCooksTest::RunTest(const FString& Parameters)
{
	using namespace VoxelStreamingHotLogLines;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("HotLogLinesCollisionCooks"));
	W.ConfigureSmallPlane();
	W.Config->bGenerateCollision = true;
	W.StartManager();
	UVoxelCollisionManager* Collision = W.Manager ? W.Manager->GetCollisionManager() : nullptr;
	if (!TestNotNull(TEXT("The chunk manager has a collision manager"), Collision))
	{
		W.Stop();
		return false;
	}
	const double Width = W.Config->GetChunkWorldSize();
	Collision->SetCollisionRadius(2.0f * Width); // a few dozen cooks about the viewer

	// The collision manager's category is its own file's: it is named here, and raised as a person raises it.
	FLineCapture Capture(TEXT("LogVoxelCollision"), { TEXT("Created collision for chunk"), TEXT("Created collision component for chunk") });
	GLog->AddOutputDevice(&Capture);

	// At the default verbosity: the first cooks about the viewer, nothing at Log.
	const FVector Here = W.ViewerOverGround(0.5 * Width, 0.5 * Width, 200.0f);
	W.SetViewer(Here);
	const bool bSettledHere = W.Settle() && WaitForCollisionIdle(W, 120.0);
	GLog->Flush();
	const TArray<FLineCapture::FCounts> First = Capture.Read();
	const bool bCookedHere = Collision->HasCollision(W.Manager->WorldToChunkCoord(Here - FVector(0.0, 0.0, 200.0)));

	// At Verbose: the viewer moves four chunk widths and the new chunks' cooks are logged at Verbose.
	const bool bRaised = LogCommand(TEXT("LogVoxelCollision Verbose"));
	const FVector There = W.ViewerOverGround(4.5 * Width, 0.5 * Width, 200.0f);
	W.SetViewer(There);
	const bool bSettledThere = W.Settle() && WaitForCollisionIdle(W, 120.0);
	GLog->Flush();
	LogCommand(TEXT("LogVoxelCollision default"));
	GLog->RemoveOutputDevice(&Capture);
	const TArray<FLineCapture::FCounts> Second = Capture.Read();
	const bool bCookedThere = Collision->HasCollision(W.Manager->WorldToChunkCoord(There - FVector(0.0, 0.0, 200.0)));

	TestTrue(TEXT("The plane and its collision settle at each place"), bSettledHere && bSettledThere);
	TestTrue(TEXT("The chunk under the viewer has collision at each place (cooks applied)"), bCookedHere && bCookedThere);
	TestTrue(TEXT("The console's log command ran"), bRaised);
	CheckPhases(*this, TEXT("LogVoxelCollision"), TEXT("while the first cooks are applied"), TEXT("after the viewer moved four chunk widths"),
		Capture, First, Second);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelStreamingHotLogLinesWaterTilesTest, "VoxelWorlds.Streaming.HotLogLines.WaterTiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelStreamingHotLogLinesWaterTilesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelStreamingHotLogLines;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("HotLogLinesWaterTiles"));
	W.ConfigureSmallPlane();
	W.Config->bEnableWaterLevel = true;
	W.Config->WaterLevel = 0.0f; // the terrain lies within +-800: half of it under the sea
	W.Config->WaterMeshMaterial = UMaterial::GetDefaultMaterial(MD_Surface); // the 2D water tiles run with a material
	W.StartManager();

	const ELogVerbosity::Type Default = LogVoxelStreaming.GetVerbosity();
	FLineCapture Capture(LogVoxelStreaming.GetCategoryName(), { TEXT("): mesh submitted") });
	GLog->AddOutputDevice(&Capture);

	// At the default verbosity: the tiles about the viewer are submitted, nothing at Log.
	W.SetViewer(W.ViewerOverGround(0.0, 0.0, 300.0f));
	const bool bSettledHere = W.Settle();
	GLog->Flush();
	const TArray<FLineCapture::FCounts> First = Capture.Read();
	const int32 TilesHere = W.Renderer.WaterTiles.Num();

	// At Verbose: the viewer moves 6,000 uu and the new tiles' lines arrive at Verbose.
	LogVoxelStreaming.SetVerbosity(ELogVerbosity::Verbose);
	W.SetViewer(W.ViewerOverGround(6000.0, 0.0, 300.0f));
	const bool bSettledThere = W.Settle();
	GLog->Flush();
	LogVoxelStreaming.SetVerbosity(Default);
	GLog->RemoveOutputDevice(&Capture);
	const TArray<FLineCapture::FCounts> Second = Capture.Read();

	TestTrue(TEXT("The plane settles at each place"), bSettledHere && bSettledThere);
	TestTrue(FString::Printf(TEXT("Water tiles were submitted about the first place (%d)"), TilesHere), TilesHere > 0);
	CheckPhases(*this, TEXT("LogVoxelStreaming"), TEXT("while the first tiles are submitted"), TEXT("after the viewer moved 6,000 uu"),
		Capture, First, Second);
	W.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
