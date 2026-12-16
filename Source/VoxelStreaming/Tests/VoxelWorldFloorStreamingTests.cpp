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
//   FVoxelWorldBoundaryOwner builds from it in a transient game world have the bottom Z (and the count) they have at 0.
// - Streaming.Floor.EditManager: a chunk manager started on a plane at a depth of 200 m gives its edit manager a floor at
//   the world's bounds' minimum (a player's position just under it is under the floor, one at it is not); one started on
//   the same plane at 0 gives none.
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

	VoxelTesting::FTestChunkWorld World;
	World.Create(TEXT("VoxelWorldFloorWall"));
	UVoxelWorldConfiguration& Config = *World.Config;
	Config.WorldMode = EWorldMode::IslandBowl;
	Config.MeshingMode = EMeshingMode::DualContouring;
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
	TestTrue(TEXT("At 0 m the wall's bounds are the world's"), ZeroWall.MinZ == ZeroBounds.MinZ && ZeroWall.MaxZ == ZeroBounds.MaxZ
		&& ZeroWall.Shape == ZeroBounds.Shape && ZeroWall.OuterRadius == ZeroBounds.OuterRadius);

	// At 200 m: the world's bounds are lower, the wall's are the ones at 0
	Config.UndergroundDepth = 200.0f;
	const TSharedRef<IVoxelWorldMode> DeepMode = FVoxelWorldModeFactory::Create(Config);
	const FVoxelWorldBounds DeepWall = UVoxelChunkManager::GetBoundaryWallBounds(*DeepMode);
	TestEqual(TEXT("At 200 m the world's bounds are 20,000 uu lower (non-vacuous)"),
		static_cast<double>(ZeroBounds.MinZ) - DeepMode->GetWorldBounds().MinZ, 20000.0, 0.05);
	TestEqual(TEXT("At 200 m the wall's minimum is the one at 0"), DeepWall.MinZ, ZeroWall.MinZ);
	TestEqual(TEXT("At 200 m the wall's maximum is the one at 0"), DeepWall.MaxZ, ZeroWall.MaxZ);
	TestTrue(TEXT("At 200 m the wall's footprint is the one at 0"), DeepWall.Shape == ZeroWall.Shape && DeepWall.Center == ZeroWall.Center
		&& DeepWall.HalfExtent == ZeroWall.HalfExtent && DeepWall.OuterRadius == ZeroWall.OuterRadius);

	// The walls built from them, each on an actor of its own
	AActor* ZeroActor = World.World->SpawnActor<AActor>();
	AActor* DeepActor = World.World->SpawnActor<AActor>();
	if (!TestNotNull(TEXT("An actor for the walls at 0"), ZeroActor) || !TestNotNull(TEXT("An actor for the walls at 200"), DeepActor))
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
	AddInfo(FString::Printf(TEXT("Walls at 0 m: %d, bottom Z %.1f; at 200 m: %d, bottom Z %.1f; the world's bound at 200 m %.1f"),
		ZeroCount, ZeroBottom, DeepCount, DeepBottom, DeepMode->GetWorldBounds().MinZ));
	TestTrue(TEXT("The island has walls (non-vacuous)"), ZeroCount > 0);
	TestEqual(TEXT("At 200 m the same number of walls"), DeepCount, ZeroCount);
	TestEqual(TEXT("At 200 m the walls' bottom is the one at 0"), DeepBottom, ZeroBottom);
	TestEqual(TEXT("The walls' bottom is a chunk under the lowest ground"), ZeroBottom, static_cast<double>(ZeroBounds.MinZ) - ChunkWorldSize, 1.0);

	ZeroWalls.Destroy();
	DeepWalls.Destroy();
	ZeroActor->Destroy();
	DeepActor->Destroy();
	World.Stop();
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

#endif // WITH_DEV_AUTOMATION_TESTS
