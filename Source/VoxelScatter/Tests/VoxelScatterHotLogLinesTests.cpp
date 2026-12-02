// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "VoxelScatterTestFixtures.h"
#include "Misc/AutomationTest.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "VoxelScatter.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterRenderer.h"
#include "VoxelScatterTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G327: the scatter renderer logged "Created HISM component for: <type> (ID, MeshType) at <s> s, <its assets' load>" at Log
// for every component it made, one a type and render region: about 20 a type in a play session in VoxelDemo (222 lines
// for 17 types). G287 gave the line its times so a type's first use can be read in an ordinary session's log; only the
// type's first component is that, so its line stays at Log and every other region's is at Verbose (`log LogVoxelScatter
// Verbose`); a skinned component's line goes the same way.
//
// - HotLogLines.Components: two types of cubes, the render regions one chunk each. The first type's components in three
//   regions: one line at Log (the first region's), none at Verbose (the category at its default); the second type's
//   first component: its own line at Log. With LogVoxelScatter at Verbose the first type's fourth region's line arrives
//   at Verbose, not at Log.
// Headless (the engine's cube, loaded on the spot).
// ---------------------------------------------------------------------------

namespace VoxelScatterHotLogLines
{
	/** The lines of LogVoxelScatter that hold a text, by whether they arrived at Log or above or at Verbose. */
	class FLineCapture : public FOutputDevice
	{
	public:
		explicit FLineCapture(FString InText) : Text(MoveTemp(InText)) {}

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category != LogVoxelScatter.GetCategoryName() || !V || !FCString::Strstr(V, *Text))
			{
				return;
			}
			const ELogVerbosity::Type Level = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
			FScopeLock Lock(&Mutex);
			if (Level <= ELogVerbosity::Log)
			{
				++AtLogOrAbove;
			}
			else if (Level == ELogVerbosity::Verbose)
			{
				++AtVerbose;
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

		/** The lines at Log or above and at Verbose so far */
		TPair<int32, int32> Read()
		{
			FScopeLock Lock(&Mutex);
			return TPair<int32, int32>(AtLogOrAbove, AtVerbose);
		}

	private:
		FString Text;
		FCriticalSection Mutex;
		int32 AtLogOrAbove = 0;
		int32 AtVerbose = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterHotLogLinesComponentsTest, "VoxelWorlds.Scatter.HotLogLines.Components",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterHotLogLinesComponentsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterHotLogLines;
	VoxelScatterTesting::FScatterTestWorld Harness(TEXT("VoxelScatterHotLogLinesTest"));
	Harness.Config->ChunkSize = 16;
	Harness.Config->VoxelSize = 100.0f;
	Harness.StartManager(/*bSmoothDefinitions=*/true);
	UVoxelScatterManager* Manager = Harness.Manager;
	UVoxelScatterRenderer* Renderer = const_cast<UVoxelScatterRenderer*>(Manager->GetScatterRenderer());
	if (!TestNotNull(TEXT("A renderer"), Renderer))
	{
		return false;
	}

	const TSoftObjectPtr<UStaticMesh> Cube(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")));
	constexpr int32 FirstID = 50;
	constexpr int32 SecondID = 51;
	{
		FScatterDefinition First;
		First.ScatterID = FirstID;
		First.Name = TEXT("HotLogLinesCubeA");
		First.Mesh = Cube;
		Manager->AddScatterDefinition(First);
		FScatterDefinition Second = First;
		Second.ScatterID = SecondID;
		Second.Name = TEXT("HotLogLinesCubeB");
		Manager->AddScatterDefinition(Second);
	}
	// Regions of one chunk: each region has its own component per type
	FVoxelRenderRegions Regions;
	Regions.RegionChunks = 1;
	Regions.ChunkWorldSize = 1600.0;
	Renderer->SetRenderRegions(Regions);

	const ELogVerbosity::Type Default = LogVoxelScatter.GetVerbosity();
	FLineCapture CaptureA(TEXT("Created HISM component for: HotLogLinesCubeA"));
	FLineCapture CaptureB(TEXT("Created HISM component for: HotLogLinesCubeB"));
	GLog->AddOutputDevice(&CaptureA);
	GLog->AddOutputDevice(&CaptureB);

	// At the default verbosity: the first type in three regions, the second type in one
	bool bMade = true;
	for (int32 X = 0; X < 3; ++X)
	{
		bMade &= Renderer->GetOrCreateHISM(FirstID, FIntVector(X, 0, 0)) != nullptr;
	}
	bMade &= Renderer->GetOrCreateHISM(SecondID, FIntVector(0, 0, 0)) != nullptr;
	GLog->Flush();
	const TPair<int32, int32> A = CaptureA.Read();
	const TPair<int32, int32> B = CaptureB.Read();

	// At Verbose: the first type's fourth region
	LogVoxelScatter.SetVerbosity(ELogVerbosity::Verbose);
	bMade &= Renderer->GetOrCreateHISM(FirstID, FIntVector(3, 0, 0)) != nullptr;
	GLog->Flush();
	LogVoxelScatter.SetVerbosity(Default);
	GLog->RemoveOutputDevice(&CaptureA);
	GLog->RemoveOutputDevice(&CaptureB);
	const TPair<int32, int32> ARaised = CaptureA.Read();

	TestTrue(TEXT("Every component made"), bMade);
	TestEqual(TEXT("The first type's three regions: one line at Log, its first component's"), A.Key, 1);
	TestEqual(TEXT("... and none at Verbose with the category at its default"), A.Value, 0);
	TestEqual(TEXT("The second type's first component: its own line at Log"), B.Key, 1);
	TestEqual(TEXT("With LogVoxelScatter at Verbose the fourth region's line arrives at Verbose"), ARaised.Value, 1);
	TestEqual(TEXT("... and not at Log"), ARaised.Key, A.Key);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
