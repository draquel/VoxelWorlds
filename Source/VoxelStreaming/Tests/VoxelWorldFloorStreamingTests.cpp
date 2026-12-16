// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Components/BoxComponent.h"
#include "IVoxelWorldMode.h"
#include "VoxelChunkManager.h"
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

#endif // WITH_DEV_AUTOMATION_TESTS
