// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Components/BoxComponent.h"
#include "IVoxelWorldMode.h"
#include "VoxelChunkManager.h"
#include "VoxelEditManager.h"
#include "VoxelWorldComponentOwners.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "Testing/VoxelTestChunkWorld.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A world's underground depth in the streaming module (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7, D228).
//
// - Streaming.Floor.Wall: the island's boundary wall keeps today's bottom. UVoxelChunkManager::GetBoundaryWallBounds of an
//   island at a depth of 200 m equals the one at 0, while its world bounds' minimum is 20,000 uu lower; the walls
//   FVoxelWorldBoundaryOwner builds from it in a transient game world have the bottom Z (and the count) they have at 0. The
//   same on a block island (cubic meshing).
// - Streaming.Floor.EditManager: a chunk manager started on a plane at a depth of 200 m gives its edit manager a floor at
//   the world's bounds' minimum (a player's position just under it is under the floor, one at it is not); one started on
//   the same plane at 0 gives none.
// - Streaming.Floor.ViewerLayers: a viewer 110 m under a small plane's depth-0 bound (three chunk heights under it
//   where 110 m is still streamed at 0), streamed and settled: at 200 m the census (GetViewerLayerCensus) has the
//   viewer's own layer loaded in its nine columns; at 0 it has none there.
// ---------------------------------------------------------------------------

namespace VoxelWorldFloorStreamingTests
{
	/**
	 * The lowest bottom of the walls an owner built on an actor.
	 * @param Owner The actor the walls were built on
	 * @param OutCount Receives the number of walls
	 * @return The lowest wall bottom's world Z (a very large value with no wall)
	 */
	double GetWallBottom(const AActor& Owner, int32& OutCount)
	{
		TArray<UBoxComponent*> Boxes;
		Owner.GetComponents<UBoxComponent>(Boxes);
		OutCount = Boxes.Num();
		double Bottom = TNumericLimits<double>::Max();
		for (const UBoxComponent* Box : Boxes)
		{
			Bottom = FMath::Min(Bottom, Box->GetComponentLocation().Z - Box->GetScaledBoxExtent().Z);
		}
		return Bottom;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWorldFloorWallTest, "VoxelWorlds.Streaming.Floor.Wall",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWorldFloorWallTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldFloorStreamingTests;

	for (const EMeshingMode Meshing : { EMeshingMode::DualContouring, EMeshingMode::Cubic })
	{
		const bool bBlocks = Meshing == EMeshingMode::Cubic;
		const FString Name = bBlocks ? TEXT("Block island: ") : TEXT("Smooth island: ");
		VoxelTesting::FTestChunkWorld World;
		World.Create(bBlocks ? TEXT("VoxelWorldFloorWallBlocks") : TEXT("VoxelWorldFloorWall"));
		UVoxelWorldConfiguration& Config = *World.Config;
		Config.WorldMode = EWorldMode::IslandBowl;
		Config.MeshingMode = Meshing;
		Config.VoxelSize = 75.0f;
		Config.ChunkSize = 64;
		Config.IslandRadius = 50000.0f;
		Config.IslandFalloffWidth = 10000.0f;
		const double ChunkWorldSize = Config.GetChunkWorldSize();

		// At 0: the wall bounds are the world's bounds
		Config.UndergroundDepth = 0.0f;
		const TSharedRef<IVoxelWorldMode> ZeroMode = FVoxelWorldModeFactory::Create(Config);
		const FVoxelWorldBounds ZeroWall = UVoxelChunkManager::GetBoundaryWallBounds(*ZeroMode);
		const FVoxelWorldBounds ZeroBounds = ZeroMode->GetWorldBounds();
		TestTrue(Name + TEXT("At 0 m the wall's bounds are the world's"), ZeroWall.MinZ == ZeroBounds.MinZ && ZeroWall.MaxZ == ZeroBounds.MaxZ
			&& ZeroWall.Shape == ZeroBounds.Shape && ZeroWall.OuterRadius == ZeroBounds.OuterRadius);

		// At 200 m: the world's bounds are lower, the wall's are the ones at 0
		Config.UndergroundDepth = 200.0f;
		const TSharedRef<IVoxelWorldMode> DeepMode = FVoxelWorldModeFactory::Create(Config);
		const FVoxelWorldBounds DeepWall = UVoxelChunkManager::GetBoundaryWallBounds(*DeepMode);
		TestEqual(Name + TEXT("At 200 m the world's bounds are 20,000 uu lower (non-vacuous)"),
			static_cast<double>(ZeroBounds.MinZ) - DeepMode->GetWorldBounds().MinZ, 20000.0, 0.05);
		TestEqual(Name + TEXT("At 200 m the wall's minimum is the one at 0"), DeepWall.MinZ, ZeroWall.MinZ);
		TestEqual(Name + TEXT("At 200 m the wall's maximum is the one at 0"), DeepWall.MaxZ, ZeroWall.MaxZ);
		TestTrue(Name + TEXT("At 200 m the wall's footprint is the one at 0"), DeepWall.Shape == ZeroWall.Shape && DeepWall.Center == ZeroWall.Center
			&& DeepWall.HalfExtent == ZeroWall.HalfExtent && DeepWall.OuterRadius == ZeroWall.OuterRadius);

		// The walls built from them, each on an actor of its own
		AActor* ZeroActor = World.World->SpawnActor<AActor>();
		AActor* DeepActor = World.World->SpawnActor<AActor>();
		if (!TestNotNull(Name + TEXT("An actor for the walls at 0"), ZeroActor) || !TestNotNull(Name + TEXT("An actor for the walls at 200"), DeepActor))
		{
			World.Stop();
			return false;
		}
		FVoxelWorldBoundaryOwner ZeroWalls;
		FVoxelWorldBoundaryOwner DeepWalls;
		ZeroWalls.Build(ZeroActor, ZeroWall, ChunkWorldSize, false);
		DeepWalls.Build(DeepActor, DeepWall, ChunkWorldSize, false);
		int32 ZeroCount = 0, DeepCount = 0;
		const double ZeroBottom = GetWallBottom(*ZeroActor, ZeroCount);
		const double DeepBottom = GetWallBottom(*DeepActor, DeepCount);
		AddInfo(Name + FString::Printf(TEXT("Walls at 0 m: %d, bottom Z %.1f; at 200 m: %d, bottom Z %.1f; the world's bound at 200 m %.1f"),
			ZeroCount, ZeroBottom, DeepCount, DeepBottom, DeepMode->GetWorldBounds().MinZ));
		TestTrue(Name + TEXT("The island has walls (non-vacuous)"), ZeroCount > 0);
		TestEqual(Name + TEXT("At 200 m the same number of walls"), DeepCount, ZeroCount);
		TestEqual(Name + TEXT("At 200 m the walls' bottom is the one at 0"), DeepBottom, ZeroBottom);
		TestEqual(Name + TEXT("The walls' bottom is a chunk under the lowest ground"), ZeroBottom, static_cast<double>(ZeroBounds.MinZ) - ChunkWorldSize, 1.0);

		ZeroWalls.Destroy();
		DeepWalls.Destroy();
		ZeroActor->Destroy();
		DeepActor->Destroy();
		World.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWorldFloorEditManagerTest, "VoxelWorlds.Streaming.Floor.EditManager",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWorldFloorEditManagerTest::RunTest(const FString& Parameters)
{
	// At 200 m: the edit manager's floor is the world's bounds' minimum
	{
		VoxelTesting::FTestChunkWorld World;
		World.Create(TEXT("VoxelWorldFloorEditManagerDeep"));
		World.ConfigureSmallPlane();
		World.Config->UndergroundDepth = 0.0f;
		const TSharedRef<IVoxelWorldMode> ZeroMode = FVoxelWorldModeFactory::Create(*World.Config);
		World.Config->UndergroundDepth = 200.0f;
		World.StartManager();
		UVoxelEditManager* EditManager = World.Manager->GetEditManager();
		if (!TestNotNull(TEXT("At 200 m the chunk manager has an edit manager"), EditManager))
		{
			World.Stop();
			return false;
		}
		const double MinZ = World.Manager->GetWorldBounds().MinZ;
		AddInfo(FString::Printf(TEXT("At 200 m the world's MinZ is %.1f (%.1f at 0)"), MinZ, ZeroMode->GetWorldBounds().MinZ));
		TestEqual(TEXT("At 200 m the bounds are 20,000 uu under the ones at 0 (non-vacuous)"),
			static_cast<double>(ZeroMode->GetWorldBounds().MinZ) - MinZ, 20000.0, 0.05);
		TestTrue(TEXT("At 200 m the edit manager has a floor"), EditManager->HasWorldFloor());
		TestTrue(TEXT("Just under the world's MinZ is under the floor"), EditManager->IsUnderWorldFloor(FVector(0.0, 0.0, MinZ - 1.0)));
		TestFalse(TEXT("At the world's MinZ is not under the floor"), EditManager->IsUnderWorldFloor(FVector(0.0, 0.0, MinZ)));
		TestFalse(TEXT("Just over the world's MinZ is not under the floor"), EditManager->IsUnderWorldFloor(FVector(0.0, 0.0, MinZ + 1.0)));
		TestFalse(TEXT("A player cannot edit just under the floor"), EditManager->CanEditAt(FVector(0.0, 0.0, MinZ - 1.0), EEditSource::Player));
		World.Stop();
	}

	// At 0: no floor
	{
		VoxelTesting::FTestChunkWorld World;
		World.Create(TEXT("VoxelWorldFloorEditManagerZero"));
		World.ConfigureSmallPlane();
		World.Config->UndergroundDepth = 0.0f;
		World.StartManager();
		UVoxelEditManager* EditManager = World.Manager->GetEditManager();
		if (!TestNotNull(TEXT("At 0 m the chunk manager has an edit manager"), EditManager))
		{
			World.Stop();
			return false;
		}
		const double MinZ = World.Manager->GetWorldBounds().MinZ;
		TestFalse(TEXT("At 0 m the edit manager has no floor"), EditManager->HasWorldFloor());
		TestFalse(TEXT("At 0 m nothing is under the floor, under the bounds included"),
			EditManager->IsUnderWorldFloor(FVector(0.0, 0.0, MinZ - 100000.0)));
		TestTrue(TEXT("At 0 m a player can edit under the bounds"), EditManager->CanEditAt(FVector(0.0, 0.0, MinZ - 100000.0), EEditSource::Player));
		World.Stop();
	}
	return true;
}

namespace VoxelWorldFloorStreamingTests
{
	/** A census taken on a small plane streamed about a fixed viewer, with the world's bounds it was taken in. */
	struct FViewerCensusRun
	{
		UVoxelChunkManager::FViewerLayerCensus Census;
		double MinZ = 0.0;
		bool bSettled = false;
	};

	/**
	 * Stream a small plane (FTestChunkWorld::ConfigureSmallPlane, the surface slab on) at an underground depth about a
	 * fixed viewer, settle, and take the viewer's census.
	 * @param Name The transient world's name
	 * @param DepthMetres The world's underground depth
	 * @param Viewer The viewer
	 * @return The census, the world's bounds' minimum and whether the streaming settled
	 */
	FViewerCensusRun RunViewerCensus(const TCHAR* Name, float DepthMetres, const FVector& Viewer)
	{
		FViewerCensusRun Run;
		VoxelTesting::FTestChunkWorld World;
		World.Create(Name);
		World.ConfigureSmallPlane();
		World.Config->UndergroundDepth = DepthMetres;
		World.StartManager();
		World.SetViewer(Viewer);
		Run.bSettled = World.Settle(120.0);
		Run.Census = World.Manager->GetViewerLayerCensus();
		Run.MinZ = World.Manager->GetWorldBounds().MinZ;
		World.Stop();
		return Run;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWorldFloorViewerLayersTest, "VoxelWorlds.Streaming.Floor.ViewerLayers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWorldFloorViewerLayersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldFloorStreamingTests;

	// The small plane's depth-0 bound and its chunk height
	double ZeroMinZ = 0.0;
	double ChunkWorldSize = 0.0;
	{
		VoxelTesting::FTestChunkWorld Probe;
		Probe.Create(TEXT("VoxelWorldFloorViewerLayersProbe"));
		Probe.ConfigureSmallPlane();
		Probe.Config->UndergroundDepth = 0.0f;
		ZeroMinZ = FVoxelWorldModeFactory::Create(*Probe.Config)->GetWorldBounds().MinZ;
		ChunkWorldSize = Probe.Config->GetChunkWorldSize();
		Probe.Stop();
	}

	// The viewer: at a chunk's centre in XY, 110 m under the depth-0 bound, or three chunk heights under it where 110 m
	// is still streamed at 0 (the rule of LOD.VerticalWindow.Floor)
	FVector Viewer(0.5 * ChunkWorldSize, 0.5 * ChunkWorldSize, ZeroMinZ - 11000.0);
	FViewerCensusRun Zero = RunViewerCensus(TEXT("VoxelWorldFloorViewerLayersZero"), 0.0f, Viewer);
	const UVoxelChunkManager::FViewerLayerCensus::FLayer* ZeroOwn = Zero.Census.FindLayer(0);
	if (ZeroOwn && ZeroOwn->Loaded > 0)
	{
		Viewer.Z = ZeroMinZ - 3.0 * ChunkWorldSize;
		Zero = RunViewerCensus(TEXT("VoxelWorldFloorViewerLayersZeroNear"), 0.0f, Viewer);
		ZeroOwn = Zero.Census.FindLayer(0);
		AddInfo(TEXT("A viewer 110 m under is streamed at 0; placed three chunk heights under instead"));
	}
	const FViewerCensusRun Deep = RunViewerCensus(TEXT("VoxelWorldFloorViewerLayersDeep"), 200.0f, Viewer);
	const UVoxelChunkManager::FViewerLayerCensus::FLayer* DeepOwn = Deep.Census.FindLayer(0);
	if (!TestNotNull(TEXT("The census at 0 has the viewer's layer"), ZeroOwn) || !TestNotNull(TEXT("The census at 200 has the viewer's layer"), DeepOwn))
	{
		return false;
	}

	auto Describe = [](const UVoxelChunkManager::FViewerLayerCensus& Census)
	{
		FString Text;
		for (const UVoxelChunkManager::FViewerLayerCensus::FLayer& Layer : Census.Layers)
		{
			Text += FString::Printf(TEXT(" %+d:%d"), Layer.Offset, Layer.Loaded);
		}
		return Text;
	};
	AddInfo(FString::Printf(TEXT("The viewer at Z %.0f (chunk %s); the depth-0 bound %.0f, the 200 m bound %.0f"),
		Viewer.Z, *Deep.Census.ViewerChunk.ToString(), ZeroMinZ, Deep.MinZ));
	AddInfo(FString::Printf(TEXT("At 0 m, loaded of 9 by layer offset:%s; total loaded %d"), *Describe(Zero.Census), Zero.Census.TotalLoaded));
	AddInfo(FString::Printf(TEXT("At 200 m, loaded of 9 by layer offset:%s; total loaded %d"), *Describe(Deep.Census), Deep.Census.TotalLoaded));

	TestTrue(TEXT("At 0 m the streaming settled"), Zero.bSettled);
	TestTrue(TEXT("At 200 m the streaming settled"), Deep.bSettled);
	TestTrue(TEXT("At 0 m the world streams something (non-vacuous)"), Zero.Census.TotalLoaded > 0);
	TestEqual(TEXT("The census is about the viewer"), Deep.Census.Viewer, Viewer);
	TestEqual(TEXT("The census has the layers -4 to +8"), Deep.Census.Layers.Num(),
		UVoxelChunkManager::FViewerLayerCensus::MaxLayerOffset - UVoxelChunkManager::FViewerLayerCensus::MinLayerOffset + 1);
	TestTrue(TEXT("At 200 m the viewer is over the floor"), Viewer.Z > Deep.MinZ);
	TestTrue(TEXT("At 0 m the viewer is under the bound"), Viewer.Z < Zero.MinZ);
	TestEqual(TEXT("At 0 m none of the viewer's own layer is loaded (the precondition)"), ZeroOwn->Loaded, 0);
	TestEqual(TEXT("At 200 m the viewer's own layer is loaded in its nine columns"), DeepOwn->Loaded, 9);
	TestTrue(TEXT("The census's total is the manager's loaded count, which holds the nine"), Deep.Census.TotalLoaded >= DeepOwn->Loaded);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
