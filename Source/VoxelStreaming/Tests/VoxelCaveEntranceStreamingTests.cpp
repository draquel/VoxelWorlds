// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelCaveEntrances.h"
#include "VoxelChunkManager.h"
#include "VoxelWaterLevels.h"
#include "VoxelTerrainConditioning.h"
// The generation suite's requests (header only): the entrance world and its context
#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

// ---------------------------------------------------------------------------
// The chunk manager's context for a cave entrance cell (UVoxelChunkManager::MakeCaveEntranceContext).
//
// - Streaming.CaveEntrances.Context: the generation suite's entrance world under a chunk manager, with a heightmap zone
//   and a lake registered on it. Over 10 by 10 cells of 300 m, each cell computed from the manager's context is the cell
//   computed from the generation suite's context (MakeEntranceContext) holding the zone and the lake where they reach the
//   cell's gather bounds, bit for bit. Vacuous under 20 sites, or when no cell differs from the same world without the
//   zone and the lake.
// ---------------------------------------------------------------------------

namespace VoxelCaveEntranceStreamingTest
{
	using namespace VoxelGenerationTestRequests;

	/** Whether two cells are the same bit for bit: their rejects, slopes, and their sites' values and points */
	bool SameCell(const FVoxelCaveEntranceCell& A, const FVoxelCaveEntranceCell& B)
	{
		if (A.Cell != B.Cell || A.bHasSite != B.bHasSite || A.CandidateRejects != B.CandidateRejects || A.CandidateSlopes != B.CandidateSlopes)
		{
			return false;
		}
		if (!A.bHasSite)
		{
			return true;
		}
		const FVoxelCaveEntranceSite& X = A.Site;
		const FVoxelCaveEntranceSite& Y = B.Site;
		return X.Candidate == Y.Candidate && X.Mouth == Y.Mouth && X.SlopeDegrees == Y.SlopeDegrees && X.HeadingDegrees == Y.HeadingDegrees
			&& X.Arrival == Y.Arrival && X.ArrivalDepth == Y.ArrivalDepth && X.Length == Y.Length && X.Points == Y.Points;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingContextTest,
	"VoxelWorlds.Streaming.CaveEntrances.Context",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingContextTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelWorldConfiguration& Config = *Held.Config;
	// What the manager needs to start headless; none of it reaches a cell
	Config.bUseGPUGeneration = false;
	Config.bGenerateCollision = false;
	Config.bEnableScatter = false;

	VoxelTesting::FTestChunkWorld World;
	World.Create(TEXT("CaveEntranceContextTest"));
	World.Config->RemoveFromRoot();
	World.Config = &Config;
	World.StartManager();

	// A heightmap zone and a lake in the window, registered on the manager before any request
	const FVoxelCaveEntranceSettings Settings = Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize);
	const FVoxelConditioningZone Zone(FVector2D(30000.0, -20000.0), 3000.0f, 2000.0f, 0.0f, 1.0f);
	World.Manager->AddConditioningZone(Zone);
	const FVoxelWaterBody Lake = FVoxelWaterBody::MakeLake(7, -100000.0,
		FVoxelWaterLake::Make(FVector2D(-90000.0, 40000.0), 1000.0, FIntPoint(20, 8), TBitArray<>(true, 20 * 8)), FVoxelWaterFrame(), 3000.0);
	World.Manager->AddWaterBody(Lake);

	const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(Config);
	const FVoxelCaveEntranceContext Natural = MakeEntranceContext(Config, FVoxelConditioning(), Sea);
	int32 Sites = 0, Differ = 0, Moved = 0, Cells = 0;
	for (int32 CY = -5; CY < 5; ++CY)
	{
		for (int32 CX = -5; CX < 5; ++CX)
		{
			const FIntPoint Cell(CX, CY);
			++Cells;
			FVoxelCaveEntranceContext FromManager;
			World.Manager->MakeCaveEntranceContext(Cell, Config.CaveConfiguration->Entrances, FromManager);

			// The reference: the zone where its reach meets the cell's gather bounds, the lake where its bounds do
			const FBox2D Bounds = FVoxelCaveEntrances::GetCellGatherBounds(Settings, Config.VoxelSize, Cell);
			FVoxelConditioning Conditioning;
			const double Reach = Zone.InnerRadius + Zone.FalloffWidth;
			if (FBox2D(Zone.Center - FVector2D(Reach), Zone.Center + FVector2D(Reach)).Intersect(Bounds))
			{
				Conditioning.Zones.Add(Zone);
			}
			TArray<FVoxelWaterBody> Bodies;
			if (FBox2D(FVector2D(Lake.Bounds.Min), FVector2D(Lake.Bounds.Max)).Intersect(Bounds))
			{
				Bodies.Add(Lake);
			}
			const FBox Box(FVector(Bounds.Min.X, Bounds.Min.Y, -1.0e7), FVector(Bounds.Max.X, Bounds.Max.Y, 1.0e7));
			const FVoxelCaveEntranceContext Reference = MakeEntranceContext(Config, MoveTemp(Conditioning),
				FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), Box, MoveTemp(Bodies)));

			const TSharedRef<const FVoxelCaveEntranceCell> A = FVoxelCaveEntrances::ComputeCell(FromManager, Cell);
			const TSharedRef<const FVoxelCaveEntranceCell> B = FVoxelCaveEntrances::ComputeCell(Reference, Cell);
			Sites += A->bHasSite ? 1 : 0;
			if (!SameCell(*A, *B))
			{
				if (++Differ <= 10)
				{
					AddError(FString::Printf(TEXT("cell (%d, %d): the manager's context gives another cell than the reference's"), CX, CY));
				}
			}
			Moved += SameCell(*A, *FVoxelCaveEntrances::ComputeCell(Natural, Cell)) ? 0 : 1;
		}
	}
	AddInfo(FString::Printf(TEXT("Context: %d cells, %d sites; %d cells differ from the reference; %d cells moved by the zone and the lake"), Cells, Sites, Differ, Moved));
	TestTrue(TEXT("not vacuous: 20 sites or more"), Sites >= 20);
	TestTrue(TEXT("not vacuous: the zone and the lake move a cell"), Moved > 0);
	TestEqual(TEXT("cells differing from the reference"), Differ, 0);
	World.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
