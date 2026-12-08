// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Async/Async.h"
#include "HAL/RunnableThread.h"
#include "HAL/ThreadManager.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelChunkManager.h"
#include "VoxelHydrologyNetwork.h"
#include "VoxelPolyline.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The hydrology network and a world that generates hydrology (Documentation/HYDROLOGY_PLAN.md, section 5.8; phase H7).
//
// - Streaming.Hydrology.Network: the network on made ground. A complete gather gives the generator's own bodies for
//   the region, worked out then and there and kept (the same gather again works nothing out); a gather for a reader
//   that takes what is at hand gives nothing the first time, queues the tiles for the worker, and gets the bodies once
//   the worker is done, with the tiles that hold a body announced; a warm-up that waits leaves nothing to work out in
//   the gathers inside its disc; the beds come with the bodies, as lines whose ids lie over the roads'; the counters
//   tell a tile worked out on the game thread once the world streams from one worked out before; regions prepared
//   together (PrepareWaterBodies, G297) have their tiles worked out in one build, each once, and the gathers over them
//   then work nothing out.
// - Streaming.Hydrology.World: a streamed plane whose configuration names a hydrology configuration. The network is
//   there when the world's sources register (a complete gather inside the registration finds a generated lake), the
//   fingerprint has the term, no source registers late; the voxels of a generated lake hold flagged water under its
//   level and the world's sample there is the lake's; a river reach's voxels hold water over its bed, with the
//   reach's flow; and no tile is worked out inside a gather on the game thread while the viewer walks on, the worker
//   having been there first; no cell of the network has two ways on, though the plane's relief is as fine as the
//   generator's cells (G231). A world that names no hydrology configuration has no network and no source.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyStreamingTest
{
	FVoxelHydrologyGround MakeRollingGround()
	{
		FVoxelHydrologyGround Ground;
		Ground.Height = [](double X, double Y)
		{
			const auto Dip = [X, Y](double CentreX, double CentreY) { return 900.0 * FMath::Exp(-(FMath::Square(X - CentreX) + FMath::Square(Y - CentreY)) / (1600.0 * 1600.0)); };
			return 900.0 + 2600.0 * FMath::Sin(X / 21000.0) * FMath::Cos(Y / 17000.0) + 1300.0 * FMath::Sin((X + Y) / 9000.0) * FMath::Cos((X - Y) / 12500.0)
				+ 260.0 * FMath::Sin(X / 2900.0 + 1.7) * FMath::Sin(Y / 3300.0 + 0.3) - Dip(12000.0, -6000.0) - Dip(20000.0, 2000.0);
		};
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.VoxelSize = 100.0;
		Ground.ChunkWorldSize = 3200.0;
		Ground.Seed = 4242;
		return Ground;
	}

	FVoxelHydrologySettings MakeSettings()
	{
		FVoxelHydrologySettings Settings;
		Settings.SpringSpacingCells = 8;
		Settings.MinSpringHeight = 600.0f;
		Settings.MinRiverLength = 12000.0f;
		Settings.MaxRiverLength = 60000.0f;
		Settings.MaxMeanGrade = 0.3f;
		Settings.MinLakeArea = 2.0e5f;
		return Settings;
	}

	TSet<uint32> IdsOf(const TArray<FVoxelWaterBody>& Bodies)
	{
		TSet<uint32> Ids;
		for (const FVoxelWaterBody& Body : Bodies)
		{
			Ids.Add(Body.Id);
		}
		return Ids;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyNetworkTest,
	"VoxelWorlds.Streaming.Hydrology.Network",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyNetworkTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyStreamingTest;
	const FVoxelHydrologyGround Ground = MakeRollingGround();
	const FVoxelHydrologySettings Settings = MakeSettings();
	const FBox2D Box(FVector2D(-30000.0, -20000.0), FVector2D(30000.0, 25000.0));

	// What the generator says the region holds.
	FVoxelHydrologyRegion Expected;
	FVoxelHydrology::BuildRegion(Settings, Ground, Box, nullptr, Expected);
	TSet<uint32> ExpectedIds;
	TSet<int64> ExpectedBeds;
	for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Expected.Lakes)
	{
		ExpectedIds.Add(Lake->Body.Id);
	}
	for (const TSharedRef<const FVoxelHydrologySystem>& System : Expected.Systems)
	{
		for (const FVoxelHydrologyReach& Reach : System->Reaches)
		{
			if (Reach.Body.MeetsRegion(Box))
			{
				ExpectedIds.Add(Reach.Body.Id);
			}
			if (Reach.Bed->MeetsRegion(Box))
			{
				ExpectedBeds.Add(Reach.Bed->GetId());
			}
		}
	}
	if (!TestTrue(TEXT("the ground has lakes and river reaches in the region (the fixture)"), Expected.Lakes.Num() >= 1 && ExpectedBeds.Num() >= 4))
	{
		return true;
	}

	// ---- A complete gather: the generator's bodies, worked out then and there, and kept.
	{
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		TestFalse(TEXT("a new network holds nothing"), Network->HoldsWaterBodies(Box));
		TArray<FVoxelWaterBody> Bodies;
		Network->GatherWaterBodies(Box, EVoxelConditioningGather::Complete, Bodies);
		TestTrue(TEXT("a complete gather gives the generator's lakes and river reaches, each once"), IdsOf(Bodies).Num() == Bodies.Num() && IdsOf(Bodies).Num() == ExpectedIds.Num()
			&& IdsOf(Bodies).Includes(ExpectedIds));
		TArray<FVoxelConditioningLineRef> Beds;
		Network->GatherConditioningLines(Box, EVoxelConditioningGather::Complete, Beds);
		TSet<int64> BedIds;
		bool bOverRoads = true;
		for (const FVoxelConditioningLineRef& Bed : Beds)
		{
			BedIds.Add(Bed->GetId());
			// A road's line id lies under -2^61: a bed is applied after it.
			bOverRoads &= Bed->GetId() > -(static_cast<int64>(1) << 61) && Bed->GetId() < 0 && Bed->GetBlend() == EVoxelConditioningLineBlend::LowerOnly;
		}
		TestTrue(TEXT("... and their beds, lower-only lines, each once"), BedIds.Num() == Beds.Num() && BedIds.Num() == ExpectedBeds.Num() && BedIds.Includes(ExpectedBeds));
		TestTrue(TEXT("... applied after every road and trail between POIs and before a hand-placed line"), bOverRoads);
		TArray<FVoxelConditioningZone> Zones;
		Network->GatherConditioning(Box, Zones);
		TestEqual(TEXT("... and no zone"), Zones.Num(), 0);
		const FVoxelHydrologyStats First = Network->GetStats();
		TestTrue(TEXT("the tiles were worked out inside the gather, before the world streams: not counted as a frame's"), First.StartSyncTiles > 0 && First.SyncTiles == 0
			&& First.Tiles == First.StartSyncTiles && First.Rivers > 0 && First.Conflicts == 0);
		TestTrue(TEXT("the network now holds the region"), Network->HoldsWaterBodies(Box));
		TArray<FVoxelWaterBody> Again;
		Network->GatherWaterBodies(Box, EVoxelConditioningGather::Complete, Again);
		TestTrue(TEXT("the same gather again works nothing out and gives the same bodies"), Network->GetStats().StartSyncTiles == First.StartSyncTiles && IdsOf(Again).Num() == ExpectedIds.Num());
		// A gather over a part gives the part's bodies.
		const FBox2D Part(FVector2D(-5000.0, -5000.0), FVector2D(5000.0, 5000.0));
		TArray<FVoxelWaterBody> InPart;
		Network->GatherWaterBodies(Part, EVoxelConditioningGather::Complete, InPart);
		bool bAllMeet = true;
		for (const FVoxelWaterBody& Body : InPart)
		{
			bAllMeet &= Body.MeetsRegion(Part) && ExpectedIds.Contains(Body.Id);
		}
		TestTrue(TEXT("a gather over a part of it gives the bodies that reach the part"), bAllMeet && InPart.Num() < Bodies.Num());
		Network->MarkStarted();
		TArray<FVoxelWaterBody> Far;
		Network->GatherWaterBodies(FBox2D(FVector2D(200000.0, 200000.0), FVector2D(201000.0, 201000.0)), EVoxelConditioningGather::Complete, Far);
		TestTrue(TEXT("once the world streams, a tile worked out inside a gather on the game thread is counted"), Network->GetStats().SyncTiles > 0);
		Network->Shutdown();
	}

	// ---- A gather that takes what is at hand: nothing, then the worker's, announced.
	{
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		const FBox2D Small(FVector2D(-12000.0, -12000.0), FVector2D(12000.0, 12000.0));
		TArray<FVoxelWaterBody> Bodies;
		Network->GatherWaterBodies(Small, EVoxelConditioningGather::Ready, Bodies);
		TestTrue(TEXT("a ready gather on a new network gives nothing and works nothing out on its thread"), Bodies.Num() == 0 && Network->GetStats().SyncTiles == 0
			&& Network->GetStats().StartSyncTiles == 0 && Network->GetStats().ReadyMisses > 0);
		Network->WaitForWorker();
		const FVoxelHydrologyStats Done = Network->GetStats();
		TestTrue(TEXT("the worker works the tiles out"), Done.WorkerTiles == Done.ReadyMisses && Done.Queued == 0 && Network->HoldsWaterBodies(Small));
		TArray<FVoxelConditioningRegion> Announced;
		Network->TakeAnnouncements(Announced);
		TestTrue(TEXT("the tiles that hold a body are announced, once"), Announced.Num() > 0 && Announced.Num() == Done.Announced && Announced.Num() <= Done.TilesWithBodies);
		TestTrue(TEXT("... and what draws the bodies is told they arrived, once"), Network->TakeBodiesArrived() && !Network->TakeBodiesArrived());
		TArray<FVoxelConditioningRegion> None;
		Network->TakeAnnouncements(None);
		TestEqual(TEXT("... the list is emptied"), None.Num(), 0);
		Network->GatherWaterBodies(Small, EVoxelConditioningGather::Ready, Bodies);
		TArray<FVoxelWaterBody> Complete;
		Network->GatherWaterBodies(Small, EVoxelConditioningGather::Complete, Complete);
		TestTrue(TEXT("the next ready gather gives what a complete one does"), Bodies.Num() > 0 && IdsOf(Bodies).Num() == IdsOf(Complete).Num() && IdsOf(Bodies).Includes(IdsOf(Complete)));
		// A region too wide for a reader that takes what is at hand: what is kept, and nothing queued.
		TArray<FVoxelWaterBody> Wide;
		Network->GatherWaterBodies(FBox2D(FVector2D(-2000000.0, -2000000.0), FVector2D(2000000.0, 2000000.0)), EVoxelConditioningGather::Ready, Wide);
		TestTrue(TEXT("a ready gather over a very wide region gives the bodies kept and queues nothing"), IdsOf(Wide).Includes(IdsOf(Complete)) && Network->GetStats().Queued == 0
			&& Network->GetStats().ReadyTooWide == 1);
		Network->Shutdown();
	}

	// ---- A warm-up that waits: the gathers inside its disc work nothing out.
	{
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		const FVector2D Centre(3000.0, -2000.0);
		const TArray<FVector2D> Centres = { Centre };
		const double Radius = Network->GetWarmUpRadius();
		const int32 Warmed = Network->WarmUp(Centres, Radius, /*bWait=*/true);
		Network->MarkStarted();
		TestTrue(TEXT("a warm-up that waits works the disc's tiles out"), Warmed > 0 && Network->GetStats().WarmTiles == Warmed && Radius > 10000.0);
		TestEqual(TEXT("the same warm-up again finds them kept"), Network->WarmUp(Centres, Radius, /*bWait=*/true), 0);
		TArray<FVoxelWaterBody> Bodies;
		FRandomStream Random(77);
		for (int32 Index = 0; Index < 200; ++Index)
		{
			const FVector2D At = Centre + FVector2D(Random.FRandRange(-1.0, 1.0), Random.FRandRange(-1.0, 1.0)) * (Radius * 0.65);
			Network->GatherWaterBodies(FBox2D(At - FVector2D(1600.0, 1600.0), At + FVector2D(1600.0, 1600.0)), EVoxelConditioningGather::Complete, Bodies);
		}
		TestTrue(TEXT("complete gathers over chunks inside the disc work nothing out"), Network->GetStats().SyncTiles == 0 && Network->GetStats().StartSyncTiles == 0 && Bodies.Num() > 0);
		// The worker's warm-up: queued, the nearest first, worked out off this thread.
		const int32 Queued = Network->WarmUp(Centres, 1.6 * Radius, /*bWait=*/false);
		Network->WaitForWorker();
		TestTrue(TEXT("a warm-up that does not wait queues the rest for the worker"), Queued > 0 && Network->GetStats().WorkerTiles == Queued && Network->GetStats().SyncTiles == 0);
		Network->Shutdown();
	}

	// ---- A region asked for (G232): the worker walks it and works out its tiles, the nearest to the place first, up to a
	// limit per ask; nothing is worked out on the asking thread.
	{
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		Network->MarkStarted();
		const FBox2D Region(FVector2D(40000.0, -60000.0), FVector2D(160000.0, 60000.0));
		// The place off any tile's edge, so the tile it lies in is the nearest; the far corner's tile is not among two.
		const FVector Place(41234.5, 1234.5, 0.0);
		const FBox2D Near(FVector2D(Place.X - 10.0, Place.Y - 10.0), FVector2D(Place.X + 10.0, Place.Y + 10.0));
		const FBox2D Far(FVector2D(159980.0, 59980.0), FVector2D(160000.0, 60000.0));
		int32 Kept = 0, Waiting = 0, Limit = 0;
		TestTrue(TEXT("a region of this world is taken"), Network->RequestRegion(FVoxelConditioningRegion::OfBox(Region), Place, 2));
		TestFalse(TEXT("... a cap on a heightmap world is not"), Network->RequestRegion(FVoxelConditioningRegion::OfCap(FVector::UpVector, 0.1), Place, 2));
		Network->WaitForWorker();
		Network->GetLoad(Kept, Waiting, Limit);
		const FVoxelHydrologyStats Limited = Network->GetStats();
		TestTrue(TEXT("an ask queues no more tiles than its limit, worked out by the worker"), Limited.RequestedTiles == 2 && Limited.WorkerTiles == 2 && Kept == 2 && Waiting == 0
			&& Limit > Kept && Limited.SyncTiles == 0);
		TestTrue(TEXT("... the tiles nearest the place first"), Network->HoldsWaterBodies(Near) && !Network->HoldsWaterBodies(Far));
		Network->RequestRegion(FVoxelConditioningRegion::OfBox(Region), Place, TNumericLimits<int32>::Max());
		Network->WaitForWorker();
		const FVoxelHydrologyStats Whole = Network->GetStats();
		TestTrue(TEXT("asked for whole, the region is held, each tile worked out once"), Network->HoldsWaterBodies(Region) && Whole.WorkerTiles == Whole.RequestedTiles
			&& Whole.RequestedTiles > 2 && Whole.SyncTiles == 0);
		Network->Shutdown();
		TestFalse(TEXT("a network shut down takes no ask"), Network->RequestRegion(FVoxelConditioningRegion::OfBox(Region), Place, 2));
	}

	// ---- Regions prepared together (G297): the tiles of several regions worked out in one build, each tile once; the
	// gathers over them then work nothing out and give what a complete gather on a fresh network gives. On the game thread
	// before the world streams they count as a gather's there, on a task as a gather's off the game thread.
	{
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		// The region of the gathers above (it holds lakes and river reaches) in two halves, a box inside the first (its
		// tiles once), a box far away, and one too wide for a complete gather (skipped).
		const TArray<FBox2D> Regions = {
			FBox2D(Box.Min, FVector2D(Box.GetCenter().X, Box.Max.Y)),
			FBox2D(FVector2D(Box.GetCenter().X, Box.Min.Y), Box.Max),
			FBox2D(Box.Min + FVector2D(1000.0, 1000.0), Box.Min + FVector2D(3000.0, 3000.0)),
			FBox2D(FVector2D(160000.0, 160000.0), FVector2D(161000.0, 161000.0)),
			FBox2D(FVector2D(-4000000.0, -4000000.0), FVector2D(4000000.0, 4000000.0)) };
		const int32 Prepared = Network->PrepareWaterBodies(Regions);
		const FVoxelHydrologyStats After = Network->GetStats();
		AddInfo(FString::Printf(TEXT("prepared: %d tile(s) of %d region(s) in %.1f ms"), Prepared, Regions.Num(), After.StartSyncMs));
		TestTrue(TEXT("the regions' tiles are worked out together, each once, counted as a gather's before the world streams"), Prepared > 2
			&& After.StartSyncTiles == Prepared && After.Tiles == Prepared && After.SyncTiles == 0 && After.OffThreadTiles == 0);
		bool bHeld = true;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			bHeld &= Network->HoldsWaterBodies(Regions[Index]);
		}
		TestTrue(TEXT("... and kept: each region is held"), bHeld);
		TestFalse(TEXT("... but not the region too wide to work out"), Network->HoldsWaterBodies(Regions[4]));
		TestEqual(TEXT("prepared again, nothing is left to work out"), Network->PrepareWaterBodies(Regions), 0);
		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Fresh = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		bool bSame = true;
		int32 Bodies = 0;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			TArray<FVoxelWaterBody> Here, There;
			Network->GatherWaterBodies(Regions[Index], EVoxelConditioningGather::Complete, Here);
			Fresh->GatherWaterBodies(Regions[Index], EVoxelConditioningGather::Complete, There);
			bSame &= IdsOf(Here).Num() == IdsOf(There).Num() && IdsOf(Here).Includes(IdsOf(There));
			Bodies += Here.Num();
		}
		TestTrue(TEXT("the regions have bodies (non-vacuous)"), Bodies > 0);
		TestTrue(TEXT("gathers over the regions work nothing out and give a fresh network's bodies"), bSame && Network->GetStats().StartSyncTiles == Prepared);
		Network->Shutdown();
		Fresh->Shutdown();

		const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> OnTask = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Settings, 10000.0);
		int32 PreparedOnTask = 0;
		// A thread of its own: a task waited for may run on the waiting thread.
		Async(EAsyncExecution::Thread, [&OnTask, &Regions, &PreparedOnTask]() { PreparedOnTask = OnTask->PrepareWaterBodies(Regions); }).Wait();
		TestTrue(TEXT("on another thread: the same tiles, counted as a gather's off the game thread"), PreparedOnTask == Prepared && OnTask->GetStats().OffThreadTiles == Prepared
			&& OnTask->GetStats().StartSyncTiles == 0);
		OnTask->Shutdown();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyWorldTest,
	"VoxelWorlds.Streaming.Hydrology.World",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyWorldTest::RunTest(const FString& Parameters)
{
	// ---- A world that names no hydrology configuration: no network, no source, the sea alone.
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelHydrologyOffWorld"));
		W.ConfigureSmallPlane();
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -300.0f;
		W.StartManager();
		TestTrue(TEXT("a world that names no hydrology configuration has no network, no source of bodies and no conditioner"),
			!W.Manager->GetHydrologyNetwork().IsValid() && !W.Manager->GetThreadSafeWaterBodySource().IsValid() && !W.Manager->HasWaterBodies()
			&& !W.Manager->HasTerrainConditioner());
		W.Stop();
	}

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelHydrologyWorld"));
	W.ConfigureSmallPlane();
	W.Config->bEnableWaterLevel = true;
	W.Config->WaterLevel = -300.0f;
	UVoxelHydrologyConfiguration* Hydrology = NewObject<UVoxelHydrologyConfiguration>();
	Hydrology->AddToRoot();
	// The test plane's hills are a few hundred units high and a kilometre or two across: springs close together, short
	// rivers, small lakes.
	Hydrology->Settings.SpringSpacingCells = 6;
	Hydrology->Settings.MinSpringHeight = 150.0f;
	Hydrology->Settings.MinRiverLength = 2500.0f;
	Hydrology->Settings.MaxRiverLength = 20000.0f;
	Hydrology->Settings.MaxMeanGrade = 0.6f;
	Hydrology->Settings.MinLakeDepthVoxels = 1.5f;
	Hydrology->Settings.MinLakeArea = 2.0e5f;
	Hydrology->Settings.HeadLength = 400.0f;
	W.Config->HydrologyConfiguration = Hydrology;

	// What registers on the world's start finds the network there: a complete gather inside the registration.
	int32 BodiesAtRegistration = INDEX_NONE;
	bool bNetworkAtRegistration = false;
	const FDelegateHandle Handle = UVoxelChunkManager::OnInitialized.AddLambda([&](UVoxelChunkManager& Manager)
	{
		bNetworkAtRegistration = Manager.GetHydrologyNetwork().IsValid() && Manager.GetThreadSafeWaterBodySource().IsValid();
		const FVoxelWaterLevels Levels = Manager.GatherWaterLevels(FBox(FVector(-60000.0, -60000.0, -1.0e6), FVector(60000.0, 60000.0, 1.0e6)), EVoxelConditioningGather::Complete);
		BodiesAtRegistration = Levels.GetBodies().Num();
	});
	W.StartManager();
	UVoxelChunkManager::OnInitialized.Remove(Handle);
	UVoxelChunkManager* Manager = W.Manager;
	const TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = Manager->GetHydrologyNetwork();
	if (!TestTrue(TEXT("a plane that names a hydrology configuration has a network"), Network.IsValid()))
	{
		W.Stop();
		Hydrology->RemoveFromRoot();
		return true;
	}
	TestTrue(TEXT("... there when the world's sources register, and a complete gather then finds generated bodies"), bNetworkAtRegistration && BodiesAtRegistration > 1);
	TestTrue(TEXT("... registered as a source of bodies and of beds"), Manager->HasWaterBodies() && Manager->HasTerrainConditioner() && Manager->GetNumWaterBodies() == 0);
	TestTrue(TEXT("the world's fingerprint has the hydrology's term"), Manager->GetWorldFingerprint().Shape.Contains(FString::Printf(TEXT("Hydrology=%d:"), FVoxelHydrology::Version)));

	// The bodies round the start: a lake and a river reach to stream to.
	FVoxelHydrologyRegion Region;
	Network->Survey(FBox2D(FVector2D(-60000.0, -60000.0), FVector2D(60000.0, 60000.0)), Region);
	const FVoxelHydrologyLake* Lake = nullptr;
	for (const TSharedRef<const FVoxelHydrologyLake>& Candidate : Region.Lakes)
	{
		if (!Lake || Candidate->Depth > Lake->Depth)
		{
			Lake = &Candidate.Get();
		}
	}
	const FVoxelHydrologyReach* Reach = nullptr;
	int32 NumReaches = 0;
	for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
	{
		for (const FVoxelHydrologyReach& Candidate : System->Reaches)
		{
			++NumReaches;
			if (!Reach || Candidate.Length > Reach->Length)
			{
				Reach = &Candidate;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("the test plane within 600 m of its origin: %d lakes, %d river systems with %d reaches (%d refused); the longest reach %.0f uu, %d vertices"),
		Region.Lakes.Num(), Region.Systems.Num(), NumReaches, Region.NumRefused, Reach ? Reach->Length : 0.0, Reach ? Reach->Body.Reach->GetVertices().Num() : 0));
	for (const TArray<TSharedRef<const FVoxelHydrologySystem>>* List : { &Region.Systems, &Region.Refused })
	{
		for (const TSharedRef<const FVoxelHydrologySystem>& System : *List)
		{
			if (!System->ConflictNote.IsEmpty())
			{
				AddInfo(FString::Printf(TEXT("two ways on (%s): %s"), System->Refused.IsEmpty() ? TEXT("a system made") : *System->Refused, *System->ConflictNote));
				break;
			}
		}
	}
	if (!TestTrue(TEXT("the test plane has a generated lake and a river reach (the fixture)"), Lake != nullptr && Reach != nullptr))
	{
		W.Stop();
		Hydrology->RemoveFromRoot();
		return true;
	}

	// ---- The lake: its voxels hold flagged water, and the world's sample is the lake's.
	const double CellSize = Network->GetSettings().CellVoxels * W.Config->VoxelSize;
	const FVector2D Pit(Lake->LowestCell.X * CellSize, Lake->LowestCell.Y * CellSize);
	const FVector InLake(Pit.X, Pit.Y, Lake->WaterLevel - FMath::Min(0.5 * Lake->Depth, 60.0));
	W.SetViewer(FVector(Pit.X, Pit.Y, Lake->WaterLevel + 300.0));
	if (TestTrue(TEXT("the world settles round the lake"), W.Settle()))
	{
		FVoxelWaterSample Sample;
		TestTrue(TEXT("a voxel of the generated lake holds flagged water"), Manager->GetVoxelAt(InLake).HasWaterFlag());
		TestTrue(TEXT("the world's sample in it is the lake's"), Manager->SampleWater(InLake, Sample) && Sample.bWater && Sample.Kind == EVoxelWaterBodyKind::Lake
			&& Sample.BodyId == Lake->Body.Id && Sample.Depth > 0.0 && FMath::IsNearlyEqual(Sample.SurfaceLevel, Lake->WaterLevel, 0.01));
		TestFalse(TEXT("a voxel over it holds none"), Manager->GetVoxelAt(FVector(Pit.X, Pit.Y, Lake->WaterLevel + 150.0)).HasWaterFlag());
		TestEqual(TEXT("no source registered late"), Manager->GetNumLateConditioningSources(), 0);
	}

	// ---- The river reach: its bed is cut and holds the reach's water, which runs.
	const TArray<FVoxelWaterReachVertex>& Vertices = Reach->Body.Reach->GetVertices();
	int32 At = INDEX_NONE;
	for (int32 Index = 4; Index < Vertices.Num() - 4 && At == INDEX_NONE; ++Index)
	{
		if (Vertices[Index].SurfaceLevel - Vertices[Index].BedLevel > 0.9 * Network->GetSettings().DepthVoxels * W.Config->VoxelSize
			&& Vertices[Index].SurfaceLevel > W.Config->WaterLevel + 30.0)
		{
			At = Index;
		}
	}
	if (TestTrue(TEXT("the river reach has a vertex at its full depth on land (the fixture)"), At != INDEX_NONE))
	{
		const FVoxelWaterReachVertex& Vertex = Vertices[At];
		const FVector InRiver(Vertex.Position.X, Vertex.Position.Y, 0.5 * (Vertex.SurfaceLevel + Vertex.BedLevel));
		W.SetViewer(InRiver + FVector(0.0, 0.0, 300.0));
		if (TestTrue(TEXT("the world settles round the river reach"), W.Settle()))
		{
			FVoxelWaterSample Sample;
			TestTrue(TEXT("a voxel of the generated river reach holds flagged water: the bed is cut and the reach fills it"), Manager->GetVoxelAt(InRiver).HasWaterFlag());
			TestTrue(TEXT("the generated ground on the reach's line lies under the natural ground: the bed"),
				Manager->GetGeneratedSurfacePoint(FVector(Vertex.Position.X, Vertex.Position.Y, 0.0)).Z < Manager->GetSurfacePointAt(FVector(Vertex.Position.X, Vertex.Position.Y, 0.0)).Position.Z - 20.0);
			const bool bSampled = Manager->SampleWater(InRiver, Sample);
			TestTrue(TEXT("the world's sample there is the river reach's, with its flow"), bSampled && Sample.Kind == EVoxelWaterBodyKind::Reach && Sample.Depth > 0.0
				&& FMath::IsNearlyEqual(Sample.Flow.Size(), static_cast<double>(Network->GetSettings().FlowSpeed), 0.01));
		}
	}

	// ---- No tile worked out inside a gather while the viewer walks on: the worker is there first.
	Network->WaitForWorker();
	Network->ResetStats();
	FVector Viewer(Pit.X, Pit.Y, Lake->WaterLevel + 300.0);
	W.SetViewer(Viewer);
	W.Settle();
	Network->WaitForWorker();
	Network->ResetStats();
	bool bSettled = true;
	for (int32 Step = 0; Step < 6 && bSettled; ++Step)
	{
		Viewer += FVector(2.0 * W.Config->GetChunkWorldSize(), 1.0 * W.Config->GetChunkWorldSize(), 0.0);
		W.SetViewer(Viewer);
		bSettled = W.Settle();
		// A walker gives the worker the time a settle takes; the test waits for it outright.
		Network->WaitForWorker();
	}
	const FVoxelHydrologyStats Stats = Network->GetStats();
	AddInfo(FString::Printf(TEXT("the walk: %lld complete gathers, %lld tiles by the worker, %lld inside a gather on the game thread, %lld on another thread"),
		Stats.CompleteGathers, Stats.WorkerTiles, Stats.SyncTiles, Stats.OffThreadTiles));
	TestTrue(TEXT("the world settles at each step of a walk of twelve chunks"), bSettled);
	TestTrue(TEXT("the chunks along the walk asked for their bodies (non-vacuous)"), Stats.CompleteGathers > 100);
	TestEqual(TEXT("no tile is worked out inside a gather on the game thread along the walk"), Stats.SyncTiles, static_cast<int64>(0));
	// The test plane's relief is as fine as the generator's cells (hollows a cell or two across, some under the sea's
	// level), far finer than a world's: two hollows there meet in one saddle at one level, the first's outlet the
	// second's cell, and a descent from the first goes on from the saddle by the second's outlet (G231).
	AddInfo(FString::Printf(TEXT("cells with two ways on in the network: %d of %d systems' cells"), Stats.Conflicts, Stats.Systems));
	TestTrue(TEXT("the network's systems along the walk (non-vacuous)"), Stats.Systems > 1000);
	TestEqual(TEXT("no cell of the network has two ways on"), Stats.Conflicts, 0);

	W.Stop();
	Hydrology->RemoveFromRoot();
	return true;
}

// ---------------------------------------------------------------------------
// Streaming.Hydrology.BuildOnce (G312): a build that waits makes the same hydrology however it is run. A world's start
// warms its disc in one parallel build; until G312 every thread worked out the lakes, river systems and valley river
// pieces it missed, and the first stored was kept. With voxel.Water.Hydrology.WarmUpOnce each is worked out once (a
// thread that wants one another is working out waits for it), with voxel.Water.Hydrology.WarmUpTilesUnlocked the tiles
// read the descents from a copy without the network's lock, and voxel.Water.Hydrology.WarmUpBatchSquares sets the
// descents' squares a batch (0: spread over the workers); voxel.Water.Hydrology.WarmUpServerThreads runs a dedicated
// server's on threads of their own (D203: 4 by default). The network warmed every way (today's, once-only, unlocked, spread, a square
// a batch, on threads of its own, on one thread) keeps the same tiles, descents, lakes, systems and valley river pieces, field for
// field (FVoxelHydrologyNetwork::ComputeDigest), on a plane, on a plane with valleys and on a planet; regions prepared
// together (PrepareWaterBodies) the same with and without once-only and on a server's 4 threads of their own; once-only
// works nothing out twice; and a build on threads of its own leaves none of them running once it returns.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyBuildOnceTest
{
	/** One way of running a build that waits */
	struct FWay
	{
		const TCHAR* Name;
		int32 Once;
		int32 SquaresPerBatch; // 0: spread over the workers
		bool bSingleThread;
		int32 TilesUnlocked;
		int32 OwnThreads; // threads of the build's own (a dedicated server's, D203); 0: the task workers
	};

	const FWay Ways[] = {
		{ TEXT("16 a batch, each thread its own, the tiles under the lock (until G312)"), 0, 16, false, 0, 0 },
		{ TEXT("once-only, 16 a batch"), 1, 16, false, 0, 0 },
		{ TEXT("the tiles unlocked"), 0, 16, false, 1, 0 },
		{ TEXT("once-only, the tiles unlocked"), 1, 16, false, 1, 0 },
		{ TEXT("once-only, spread, the tiles unlocked"), 1, 0, false, 1, 0 },
		{ TEXT("once-only, a square a batch"), 1, 1, false, 0, 0 },
		{ TEXT("once-only, the tiles unlocked, on 3 threads of its own"), 1, 16, false, 1, 3 },
		{ TEXT("once-only, the tiles unlocked, on 4 threads of its own (a dedicated server's default, D203)"), 1, 16, false, 1, 4 },
		{ TEXT("once-only, the tiles unlocked, on 24 threads of its own"), 1, 16, false, 1, 24 },
		{ TEXT("each its own on 24 threads of its own"), 0, 16, false, 0, 24 },
		{ TEXT("once-only and the tiles unlocked on one thread"), 1, 16, true, 1, 0 },
		{ TEXT("each its own on one thread"), 0, 16, true, 0, 0 },
	};

	FVoxelHydrologySettings MakeSettings()
	{
		FVoxelHydrologySettings Settings;
		Settings.SpringSpacingCells = 8;
		Settings.MinSpringHeight = 300.0f;
		Settings.MinRiverLength = 6000.0f;
		Settings.MaxRiverLength = 24000.0f;
		Settings.MaxMeanGrade = 0.3f;
		Settings.MinLakeArea = 2.0e5f;
		return Settings;
	}

	double Hills(double X, double Y)
	{
		return 6000.0 - 0.01 * FMath::Abs(X) + 3000.0 * FMath::Sin(X / 80000.0) * FMath::Cos(Y / 65000.0) + 1500.0 * FMath::Sin((X - Y) / 31000.0)
			+ 260.0 * FMath::Sin(X / 2900.0 + 1.7) * FMath::Sin(Y / 3300.0 + 0.3);
	}

	/** Hills with valleys carved in them, as a world with valleys reads its natural ground */
	FVoxelHydrologyGround MakeValleyGround()
	{
		FVoxelValleyGround ValleyGround;
		ValleyGround.Height = &Hills;
		ValleyGround.bSea = true;
		ValleyGround.SeaLevel = 0.0;
		ValleyGround.Seed = 1234;
		const TSharedPtr<FVoxelValleyNetwork> Valleys = MakeShared<FVoxelValleyNetwork>(FVoxelValleySettings(), ValleyGround);
		FVoxelHydrologyGround Ground;
		Ground.Height = [Valleys](double X, double Y) { return Valleys->ApplyToHeight(X, Y, Hills(X, Y)); };
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.VoxelSize = 75.0;
		Ground.ChunkWorldSize = 2400.0;
		Ground.Seed = 1234;
		Ground.Valleys = Valleys;
		return Ground;
	}

	/** The threads Async(EAsyncExecution::Thread) made that are still running (a build's threads of its own are named so) */
	int32 CountAsyncThreads()
	{
		int32 Count = 0;
		FThreadManager::Get().ForEachThread([&Count](uint32, FRunnableThread* Thread)
		{
			Count += Thread && Thread->GetThreadName().StartsWith(TEXT("TAsync ")) ? 1 : 0;
		});
		return Count;
	}

	/**
	 * Whether the threads a build made for itself are gone: an Async thread sets its future and then has its deletion
	 * queued on the task graph, so it ends a moment after the build returns
	 * @param Before The count before the build
	 * @return True when the count is back to at most Before within a few seconds
	 */
	bool AsyncThreadsEnded(int32 Before)
	{
		const double Until = FPlatformTime::Seconds() + 5.0;
		while (CountAsyncThreads() > Before && FPlatformTime::Seconds() < Until)
		{
			FPlatformProcess::Sleep(0.01f);
		}
		return CountAsyncThreads() <= Before;
	}

	constexpr double PlanetRadius = 60000.0;

	/** The planet's hollow: inside a face, in a stretch of high ground of its own */
	FVector Hollow() { return FVector(0.45, 1.0, -0.2).GetSafeNormal(); }

	/** A small planet (Generation.Hydrology.Planet's): hills over a sea at the datum, and a hollow on a plateau */
	FVoxelHydrologyGround MakePlanet()
	{
		FVoxelHydrologyGround Ground;
		Ground.bRadial = true;
		Ground.PlanetCenter = FVector(1000.0, -2000.0, 500.0);
		Ground.PlanetRadius = PlanetRadius;
		Ground.Altitude = [](const FVector& Direction)
		{
			const FVector P = Direction * PlanetRadius;
			const double Arc = PlanetRadius * FVoxelPolylineBounds::AngleBetween(Direction, Hollow());
			const double Hills = 500.0 + 1500.0 * FMath::Sin(P.X / 9000.0) * FMath::Cos(P.Y / 7300.0) + 800.0 * FMath::Sin((P.X + P.Z) / 5100.0) * FMath::Cos((P.Y - P.Z) / 6100.0)
				+ 160.0 * FMath::Sin(P.Z / 2100.0 + 1.7) * FMath::Sin(P.X / 2300.0 + 0.3);
			return FMath::Lerp(Hills, 1400.0, FMath::Exp(-(Arc * Arc) / (7000.0 * 7000.0))) - 900.0 * FMath::Exp(-(Arc * Arc) / (2200.0 * 2200.0));
		};
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.VoxelSize = 100.0;
		Ground.ChunkWorldSize = 3200.0;
		Ground.Seed = 4242;
		return Ground;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyBuildOnceTest,
	"VoxelWorlds.Streaming.Hydrology.BuildOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyBuildOnceTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyBuildOnceTest;
	const FVoxelHydrologySettings Settings = MakeSettings();

	struct FWorld
	{
		const TCHAR* Name;
		FVoxelHydrologyGround Ground;
		FVector Place;
		double Radius;
		bool bValleys;
	};
	const FWorld Worlds[] = {
		{ TEXT("a plane"), VoxelHydrologyStreamingTest::MakeRollingGround(), FVector(6000.0, -3000.0, 0.0), 40000.0, false },
		{ TEXT("a plane with valleys"), MakeValleyGround(), FVector(0.0, 0.0, 0.0), 30000.0, true },
		{ TEXT("a planet"), MakePlanet(), Hollow(), 25000.0, false },
	};

	for (const FWorld& World : Worlds)
	{
		FVoxelHydrologyNetwork::FDigest First;
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Ways); ++Index)
		{
			const FWay& Way = Ways[Index];
			const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(World.Ground, Settings, 10000.0);
			Network->SetWaitedBuildForTest(Way.Once, Way.SquaresPerBatch, Way.bSingleThread, Way.TilesUnlocked, Way.OwnThreads);
			const FVector Places[] = { World.Place };
			const int32 ThreadsBefore = CountAsyncThreads();
			const double Start = FPlatformTime::Seconds();
			const int32 Warmed = Network->WarmUpAround(Places, World.Radius, /*bWait=*/true);
			const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
			if (Way.OwnThreads > 0)
			{
				TestTrue(FString::Printf(TEXT("%s, %s: the build's threads of its own end with it"), World.Name, Way.Name), AsyncThreadsEnded(ThreadsBefore));
			}
			const FVoxelHydrologyNetwork::FDigest Digest = Network->ComputeDigest();
			const FVoxelHydrologyStats Stats = Network->GetStats();
			AddInfo(FString::Printf(TEXT("%s, %s: %d tile(s) in %.0f ms; %s"), World.Name, Way.Name, Warmed, Ms, *Digest.ToString()));
			if (Index == 0)
			{
				First = Digest;
				TestTrue(FString::Printf(TEXT("%s: the warm-up makes hollows, river systems with reaches and bodies in its tiles (the fixture)"), World.Name),
					Warmed > 0 && Digest.Lakes > 0 && Digest.Systems > 0 && Digest.Bodies > 0 && Digest.Beds > 0 && Stats.Reaches > 0);
				if (World.bValleys)
				{
					TestTrue(FString::Printf(TEXT("%s: ... and valley river pieces"), World.Name), Digest.ValleyRivers > 0);
				}
				else
				{
					TestTrue(FString::Printf(TEXT("%s: ... and lakes kept as bodies"), World.Name), Stats.KeptLakes > 0);
				}
				continue;
			}
			TestTrue(FString::Printf(TEXT("%s, %s: the same hydrology as %s, field for field (%s against %s)"), World.Name, Way.Name, Ways[0].Name, *Digest.ToString(), *First.ToString()),
				Digest == First);
			if (Way.Once != 0)
			{
				TestTrue(FString::Printf(TEXT("%s, %s: nothing worked out twice"), World.Name, Way.Name),
					Stats.LakesAgain == 0 && Stats.SystemsAgain == 0 && Stats.ValleyRiversAgain == 0 && Stats.TracesAgain == 0 && Stats.LastWaitedBuild.bOnce);
			}
		}

		// Regions prepared together (the road warm-up's, G297) on a heightmap world: the same with and without once-only and the
		// tiles unlocked, and on 4 threads of their own (a dedicated server's road warm-up, D203).
		if (!World.Ground.bRadial)
		{
			TArray<FBox2D> Boxes;
			for (int32 Box = 0; Box < 6; ++Box)
			{
				const FVector2D At = FVector2D(World.Place) + FVector2D(9000.0 * (Box - 3), 7000.0 * ((Box % 3) - 1));
				Boxes.Add(FBox2D(At - FVector2D(2000.0), At + FVector2D(2000.0)));
			}
			FVoxelHydrologyNetwork::FDigest Prepared[3];
			for (int32 Run = 0; Run < 3; ++Run)
			{
				const int32 Once = Run > 0 ? 1 : 0;
				const int32 OwnThreads = Run == 2 ? 4 : 0;
				const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(World.Ground, Settings, 10000.0);
				Network->SetWaitedBuildForTest(Once, 0, false, Once, OwnThreads);
				const int32 ThreadsBefore = CountAsyncThreads();
				TestTrue(FString::Printf(TEXT("%s: regions prepared together work their tiles out"), World.Name), Network->PrepareWaterBodies(Boxes) > 0);
				Prepared[Run] = Network->ComputeDigest();
				if (OwnThreads > 0)
				{
					TestTrue(FString::Printf(TEXT("%s: regions prepared on 4 threads of their own, the threads end with the build"), World.Name), AsyncThreadsEnded(ThreadsBefore));
				}
				if (Once == 1)
				{
					const FVoxelHydrologyStats Stats = Network->GetStats();
					TestTrue(FString::Printf(TEXT("%s: prepared once-only, nothing worked out twice"), World.Name), Stats.LakesAgain == 0 && Stats.SystemsAgain == 0 && Stats.ValleyRiversAgain == 0);
				}
			}
			TestTrue(FString::Printf(TEXT("%s: regions prepared once-only keep the same hydrology (%s against %s)"), World.Name, *Prepared[1].ToString(), *Prepared[0].ToString()),
				Prepared[1] == Prepared[0]);
			TestTrue(FString::Printf(TEXT("%s: regions prepared on 4 threads of their own keep the same hydrology (%s against %s)"), World.Name, *Prepared[2].ToString(), *Prepared[0].ToString()),
				Prepared[2] == Prepared[0]);
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// A lake kept by its hollow in the network (G326; voxel.Water.Hydrology.LakeByHollow).
//
// - Streaming.Hydrology.HollowThreads: two threads ask for the two pits of one hollow at the same moment, each run its
//   own network, 200 runs a hollow (an open one and one closed for its depth, Generation.Hydrology.HollowSecondPit's):
//   with the claims of a build that works each out once, the hollow's body is made once (one fine flood between the
//   two threads, the second lake's shape the first's record) and no hollow is made again; without them both may make
//   it and the first stored is kept. Either way each thread's lake is field for field the one made from its pit alone,
//   and neither thread holds a lake without its body.
// - Streaming.Hydrology.HollowNetwork: the network warmed with lakes kept by their hollow and by their pit alone (as
//   until G326), on a plane, a plane with valleys and a planet: the same digest, every lake field for field
//   (FVoxelHydrology::FindLakeDifference over GetLakes), no more fine floods kept by the hollow and none made twice.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyHollowNetworkTest
{
	double Dip(double X, double Y, double CentreX, double CentreY, double Depth, double Width)
	{
		return Depth * FMath::Exp(-(FMath::Square(X - CentreX) + FMath::Square(Y - CentreY)) / (Width * Width));
	}

	/** One wide hollow on a slope with two pits in it (Generation.Hydrology.HollowSecondPit's) */
	FVoxelHydrologyGround MakeTwoPits()
	{
		FVoxelHydrologyGround Ground;
		Ground.Height = [](double X, double Y)
		{
			return 4000.0 - 0.02 * X - Dip(X, Y, 0.0, 0.0, 900.0, 5000.0) - Dip(X, Y, -1800.0, 0.0, 300.0, 1100.0) - Dip(X, Y, 1800.0, 400.0, 420.0, 1100.0);
		};
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.VoxelSize = 100.0;
		Ground.ChunkWorldSize = 3200.0;
		Ground.Seed = 4242;
		return Ground;
	}

	FIntPoint PitUnder(FVoxelHydrologyHeights& Heights, double X, double Y)
	{
		FIntPoint Cell(FMath::RoundToInt32(X / Heights.GetCellSize()), FMath::RoundToInt32(Y / Heights.GetCellSize()));
		FIntPoint Next;
		for (int32 Guard = 0; Guard < 4096 && Heights.GetDownhill(Cell, Next); ++Guard)
		{
			Cell = Next;
		}
		return Cell;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyHollowThreadsTest,
	"VoxelWorlds.Streaming.Hydrology.HollowThreads",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyHollowThreadsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyHollowNetworkTest;
	const FVoxelHydrologyGround Ground = MakeTwoPits();
	constexpr int32 Runs = 200;
	for (const bool bClosed : { false, true })
	{
		FVoxelHydrologySettings Asked;
		Asked.MinLakeArea = 2.0e5f;
		Asked.MaxLakeDepth = bClosed ? 600.0f : Asked.MaxLakeDepth;
		const FVoxelHydrologySettings Settings = FVoxelHydrology::Sanitize(Asked, Ground);
		const TCHAR* Kind = bClosed ? TEXT("a closed hollow") : TEXT("an open hollow");
		FVoxelHydrologyHeights Heights(Ground, Settings);
		const FIntPoint Pits[2] = { PitUnder(Heights, -1800.0, 0.0), PitUnder(Heights, 1800.0, 400.0) };
		TSharedPtr<const FVoxelHydrologyLake> Alone[2];
		for (int32 Side = 0; Side < 2; ++Side)
		{
			FVoxelHydrologyHeights Own(Ground, Settings);
			Alone[Side] = FVoxelHydrology::MakeLake(Settings, Own, Pits[Side]).ToSharedPtr();
		}
		if (!TestTrue(FString::Printf(TEXT("%s: two pits of one hollow (the fixture)"), Kind),
			Pits[0] != Pits[1] && FVoxelHydrology::IsSameHollow(*Alone[0], *Alone[1]) && Alone[0]->bKept && Alone[0]->IsOpen() != bClosed))
		{
			continue;
		}
		for (const bool bClaim : { true, false })
		{
			const FString Way = FString::Printf(TEXT("%s, %s"), Kind, bClaim ? TEXT("with the claims of a build that works each out once") : TEXT("without claims"));
			int32 Differ = 0, TwoBodies = 0, MadeAgain = 0, FineNotOne = 0, Unfinished = 0;
			FString First;
			for (int32 Run = 0; Run < Runs; ++Run)
			{
				const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Asked, 10000.0);
				Network->SetLakeByHollowForTest(1);
				std::atomic<int32> Ready(0);
				TSharedPtr<const FVoxelHydrologyLake> Made[2];
				int64 Fine[2] = { 0, 0 };
				TFuture<void> Threads[2];
				for (int32 Side = 0; Side < 2; ++Side)
				{
					Threads[Side] = Async(EAsyncExecution::Thread, [&, Side]()
					{
						FVoxelHydrologyNetwork::SetClaimingThreadForTest(bClaim);
						FVoxelHydrologyHeights Own(Ground, Network->GetSettings());
						// Both threads leave the barrier together.
						++Ready;
						while (Ready.load() < 2)
						{
							FPlatformProcess::Yield();
						}
						Made[Side] = FVoxelHydrology::MakeLake(Network->GetSettings(), Own, Pits[(Side + Run) % 2], &Network.Get()).ToSharedPtr();
						Fine[Side] = Own.GetLakeCost().FineFloods;
						FVoxelHydrologyNetwork::SetClaimingThreadForTest(false);
					});
				}
				Threads[0].Wait();
				Threads[1].Wait();
				for (int32 Side = 0; Side < 2; ++Side)
				{
					const int32 PitIndex = (Side + Run) % 2;
					Unfinished += (!Made[Side].IsValid() || (Made[Side]->bKept && !Made[Side]->Body.Lake.IsValid())) ? 1 : 0;
					const FString Difference = Made[Side].IsValid() ? FVoxelHydrology::FindLakeDifference(*Made[Side], *Alone[PitIndex]) : FString(TEXT("none made"));
					if (!Difference.IsEmpty())
					{
						First = First.IsEmpty() ? FString::Printf(TEXT(" (the first: run %d, pit %d,%d, %s)"), Run, Pits[PitIndex].X, Pits[PitIndex].Y, *Difference) : First;
						++Differ;
					}
				}
				TwoBodies += (Made[0].IsValid() && Made[1].IsValid() && Made[0]->Body.Lake != Made[1]->Body.Lake) ? 1 : 0;
				FineNotOne += Fine[0] + Fine[1] != 1 ? 1 : 0;
				MadeAgain += Network->GetStats().HollowsAgain > 0 ? 1 : 0;
			}
			AddInfo(FString::Printf(TEXT("%s: %d runs; the body made by both threads in %d, a hollow made again in %d"), *Way, Runs, TwoBodies, MadeAgain));
			TestEqual(FString::Printf(TEXT("%s: every lake is field for field the one made from its pit alone%s"), *Way, *First), Differ, 0);
			TestEqual(FString::Printf(TEXT("%s: no thread holds a lake without its body"), *Way), Unfinished, 0);
			if (bClaim)
			{
				TestEqual(FString::Printf(TEXT("%s: the body is made once (one fine flood between the two threads, one shape)"), *Way), FineNotOne + TwoBodies, 0);
				TestEqual(FString::Printf(TEXT("%s: ... and no hollow made again"), *Way), MadeAgain, 0);
			}
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyHollowNetworkTest,
	"VoxelWorlds.Streaming.Hydrology.HollowNetwork",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyHollowNetworkTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyBuildOnceTest;
	const FVoxelHydrologySettings Settings = MakeSettings();
	struct FWorld
	{
		const TCHAR* Name;
		FVoxelHydrologyGround Ground;
		FVector Place;
		double Radius;
	};
	const FWorld Worlds[] = {
		{ TEXT("a plane"), VoxelHydrologyStreamingTest::MakeRollingGround(), FVector(6000.0, -3000.0, 0.0), 40000.0 },
		{ TEXT("a plane with valleys"), MakeValleyGround(), FVector(0.0, 0.0, 0.0), 30000.0 },
		{ TEXT("a planet"), MakePlanet(), Hollow(), 25000.0 },
	};
	int64 AllTaken = 0;
	for (const FWorld& World : Worlds)
	{
		FVoxelHydrologyNetwork::FDigest Digests[2];
		TArray<TSharedRef<const FVoxelHydrologyLake>> Lakes[2];
		FVoxelHydrologyStats Stats[2];
		for (int32 ByHollow = 0; ByHollow < 2; ++ByHollow)
		{
			const TSharedRef<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> Network = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(World.Ground, Settings, 10000.0);
			Network->SetLakeByHollowForTest(ByHollow);
			const FVector Places[] = { World.Place };
			Network->WarmUpAround(Places, World.Radius, /*bWait=*/true);
			Digests[ByHollow] = Network->ComputeDigest();
			Stats[ByHollow] = Network->GetStats();
			Lakes[ByHollow] = Network->GetLakes();
			Lakes[ByHollow].Sort([](const TSharedRef<const FVoxelHydrologyLake>& A, const TSharedRef<const FVoxelHydrologyLake>& B)
			{
				return A->Pit.X != B->Pit.X ? A->Pit.X < B->Pit.X : A->Pit.Y < B->Pit.Y;
			});
		}
		const FVoxelHydrologyLakeCost& Off = Stats[0].LastWaitedBuild.LakeCost;
		const FVoxelHydrologyLakeCost& On = Stats[1].LastWaitedBuild.LakeCost;
		AddInfo(FString::Printf(TEXT("%s: %d lake(s), %d hollow(s) kept; fine floods %lld against %lld (by the pit alone), %lld lake(s) took a body made before (%lld the whole lake); %s"),
			World.Name, Lakes[1].Num(), Stats[1].Hollows, On.FineFloods, Off.FineFloods, On.HollowBodies, On.HollowLakes, *Digests[1].ToString()));
		TestTrue(FString::Printf(TEXT("%s: the same hydrology kept by the hollow and by the pit alone (%s against %s)"), World.Name, *Digests[1].ToString(), *Digests[0].ToString()),
			Digests[1] == Digests[0]);
		int32 Differ = 0;
		FString First;
		if (TestEqual(FString::Printf(TEXT("%s: the same lakes by pit"), World.Name), Lakes[1].Num(), Lakes[0].Num()))
		{
			for (int32 Index = 0; Index < Lakes[1].Num(); ++Index)
			{
				const FString Difference = Lakes[1][Index]->Pit != Lakes[0][Index]->Pit ? FString(TEXT("Pit")) : FVoxelHydrology::FindLakeDifference(*Lakes[1][Index], *Lakes[0][Index]);
				if (!Difference.IsEmpty())
				{
					First = First.IsEmpty() ? FString::Printf(TEXT(" (the first: pit %d,%d, %s)"), Lakes[1][Index]->Pit.X, Lakes[1][Index]->Pit.Y, *Difference) : First;
					++Differ;
				}
			}
		}
		TestEqual(FString::Printf(TEXT("%s: every lake field for field%s"), World.Name, *First), Differ, 0);
		TestTrue(FString::Printf(TEXT("%s: by the pit alone, nothing kept by its hollow"), World.Name), Stats[0].Hollows == 0 && Off.HollowBodies == 0);
		TestTrue(FString::Printf(TEXT("%s: by the hollow, no more fine floods than by the pit alone, and none made twice"), World.Name),
			On.FineFloods <= Off.FineFloods && Stats[1].HollowsAgain == 0 && Stats[1].LakesAgain == 0);
		AllTaken += On.HollowBodies;
	}
	TestTrue(FString::Printf(TEXT("some lakes took a body made before (the fixture: %lld)"), AllTaken), AllTaken > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
