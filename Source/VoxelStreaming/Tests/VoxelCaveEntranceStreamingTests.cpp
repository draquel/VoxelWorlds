// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelCaveEntrances.h"
#include "VoxelChunkManager.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTreeInjector.h"
#include "VoxelTreeQuery.h"
#include "VoxelEditManager.h"
#include "VoxelBlockSurface.h"
#include "VoxelWaterLevels.h"
#include "VoxelTerrainConditioning.h"
#include "IVoxelWorldMode.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Algo/Reverse.h"
#include "Misc/ScopeExit.h"
// The generation suite's requests (header only): the entrance world and its context
#include "../../VoxelGeneration/Tests/VoxelGenerationTestRequests.h"

// ---------------------------------------------------------------------------
// The chunk manager's cave entrance cells: the context it makes for a cell (UVoxelChunkManager::MakeCaveEntranceContext),
// the cells computed off the game thread, a chunk's generation held until the cells in its reach are stored, the readers
// and the listing.
//
// - Streaming.CaveEntrances.Context: the generation suite's entrance world under a chunk manager, with a heightmap zone
//   and a lake registered on it. Over 10 by 10 cells of 300 m, each cell computed from the manager's context is the cell
//   computed from the generation suite's context (MakeEntranceContext) holding the zone and the lake where they reach the
//   cell's gather bounds, bit for bit. Vacuous under 20 sites, or when no cell differs from the same world without the
//   zone and the lake.
// - Streaming.CaveEntrances.ContextRelief: the same on the entrance world with the 3D relief (MakeEntranceReliefWorld) and
//   no source registered: over 10 by 10 cells, each cell from the manager's context is the cell from MakeEntranceContext
//   with the world's sea, bit for bit (its sites, its rejects and slopes). Vacuous under 20 cells or 5 sites.
// The streamed tests run the entrance world headless (CPU generation, no collision, scatter or LOD, a view of one chunk
// width, the surface slab off) and take their tunnels from the cells MakeEntranceContext gives with the world's sea.
// Wait, Order and Readers run twice, on the smooth world and on its block world twin (the same world meshed cubic).
// - Streaming.CaveEntrances.Wait: with the cell jobs held (SetCaveEntranceJobsHeldForTest), ten ticks with the viewer on
//   a tunnel's chunk build no generation request in the world (the count unchanged: with no cell stored no chunk may
//   generate), the chunk is PendingGeneration from the tick it is queued on, the put-back count rises, jobs are gathered and no cell
//   is stored. Released, the chunk generates and its voxels are, byte for byte, the CPU
//   generator's for the manager's request with a store filled directly by ComputeCell and StoreCell; the tunnel carves it.
// - Streaming.CaveEntrances.Order: the chunks along the window's first 5 tunnels that cross a chunk border, streamed in two
//   worlds, one visiting the tunnels' chunks in order and one in the reverse order, hold the same voxels byte for byte;
//   every chunk is captured in both, and at least 5 of them are carved by a tunnel.
// - Streaming.CaveEntrances.TreesOffMouths: block worlds with voxel trees (D435). At the default settings, the chunk columns
//   about every mouth of the window: with the manager's clearings (GatherTreeClearings, over the cells the chunk's own
//   request stored) no tree lies within ClearRadius of a mouth's segment, where some do without them, and every tree
//   outside the capsules is planted; at ClearRadius 0 the trees are those of a world with no store. Then the chunks a
//   mouth's refused trees reach, one of them (the far chunk) past the reach of the request's own two voxels' margin,
//   streamed one at a time from the mouth's chunk and from the far one: the same bytes, the injector's with the
//   clearings; the far chunk alone asks for the mouth's cell, and without that cell it would hold other voxels. Its request
//   stores every cell a mouth that clears one of its trees could lie in: those within the trees' source reach, ClearRadius
//   and ClearLength of it. The tree queries find no tree at a trunk block written where a refused tree would stand.
// - Streaming.CaveEntrances.SyncRequest: on a fresh world the request GetGenerationRequestForChunk gives for a chunk a
//   tunnel crosses carries the store, and its rows (FVoxelChunkEntranceSegments::Build) are the rows another world's
//   request gives after the asynchronous path stored the same cells (that request computes no cell itself).
// - Streaming.CaveEntrances.Readers: once a tunnel's chunks have generated, IsUnderGeneratedGround is false at 50 points on
//   its axis from the second step down, and true at points R + 3V beside the axis where the ground without the tunnel is
//   solid (at least 20). Not vacuous: some axis points are solid without the tunnel. On a block world the reader answers
//   for the block holding a position (the voxel at its lower corner on the grid), so "solid without the tunnel" is read
//   of that block too; the points where the block and the position itself differ are counted and logged.
// - Streaming.CaveEntrances.List: ListCaveEntrances over 2 by 2 km about the origin on a fresh world gives the sites
//   ComputeCell gives from the manager's contexts for the cells whose mouth lies there, in the store's order (cell Y,
//   then X), and computes those cells on the calling thread. Vacuous under 20 sites.
// - Streaming.CaveEntrances.Off: on MakeDemoTerrainWorld() as it is and on MakeEntranceWorld() with the entrances off,
//   GetCaveEntrances() is null, no cell job starts and no request is put back for its cells over 200 ticks (each waiting
//   for the jobs it launched), the requests built carry no store, and the two worlds build the same number of requests.
// - Streaming.CaveEntrances.Teardown: a world shut down with cell jobs held, then released after the shutdown: the jobs
//   run, store into the store they hold (not the manager's, which is gone), and the manager's counters and its store stay
//   as the shutdown left them; a second world shut down at once after its jobs were released waits for them and does not
//   crash.
// - Streaming.CaveEntrances.LateSource: a conditioning zone registered on an entrance world after cells were gathered
//   and before any generation request was built (the cell jobs held and ticked; or cells computed on the calling thread
//   by EnsureCaveEntranceCells) is warned of, with the cells named, and counted late; the same zone registered before
//   any cell is asked for, and on the world with the entrances off after the same calls, is neither.
// ---------------------------------------------------------------------------

namespace VoxelCaveEntranceStreamingTest
{
	using namespace VoxelGenerationTestRequests;

	/** The meshing modes Wait, Order and Readers run on: a smooth world, and the same world as a block world */
	const EMeshingMode BothMeshings[] = { EMeshingMode::DualContouring, EMeshingMode::Cubic };

	/** MakeEntranceWorld meshed as given */
	FHeldWorld MakeMeshedEntranceWorld(EMeshingMode Meshing)
	{
		FHeldWorld Held = MakeEntranceWorld();
		Held.Config->MeshingMode = Meshing;
		return Held;
	}

	/** The mode's name in a test's messages and in its worlds' names */
	const TCHAR* MeshingName(EMeshingMode Meshing)
	{
		return Meshing == EMeshingMode::Cubic ? TEXT("Blocks") : TEXT("Smooth");
	}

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
			&& X.Heading == Y.Heading && X.bThroughFloor == Y.bThroughFloor && X.Arrival == Y.Arrival && X.ArrivalDepth == Y.ArrivalDepth && X.Length == Y.Length && X.Points == Y.Points;
	}

	/** The cells of the tunnels' window: the generation suite's main window, 20 by 20 cells about the origin */
	const FIntPoint WindowMin(-10, -10);
	constexpr int32 WindowCells = 20;

	/**
	 * A world streamed by a chunk manager headless: CPU generation (8 jobs), no collision, scatter or LOD, a view of
	 * ViewChunks chunk widths, the surface slab off, the pipeline idle for 3 ticks to settle. The held world's objects stay
	 * rooted while it lives.
	 */
	struct FStreamWorld
	{
		FHeldWorld Held;
		VoxelTesting::FTestChunkWorld World;

		FStreamWorld(FHeldWorld&& InHeld, const TCHAR* Name, float ViewChunks = 1.0f)
			: Held(MoveTemp(InHeld))
		{
			UVoxelWorldConfiguration& Config = *Held.Config;
			Config.bUseGPUGeneration = false;
			Config.bGenerateCollision = false;
			Config.bEnableScatter = false;
			Config.bEnableLOD = false;
			Config.bSurfaceSlabCulling = false;
			Config.MaxAsyncGenerationTasks = 8;
			Config.ViewDistance = ViewChunks * Config.GetChunkWorldSize();
			Config.LODBands = { FLODBand(0.0f, Config.ViewDistance, 0, 1, Config.ChunkSize) };
			World.Create(Name);
			World.Config->RemoveFromRoot();
			World.Config = &Config;
			World.SettleIdleTicks = 3;
			World.StartManager();
		}

		UVoxelChunkManager& Manager() const { return *World.Manager; }
		const UVoxelWorldConfiguration& Config() const { return *Held.Config; }
		double ChunkWorldSize() const { return Held.Config->GetChunkWorldSize(); }

		/** The chunk holding a world position */
		FIntVector ChunkAt(const FVector& P) const
		{
			const FVector C = (P - Held.Config->WorldOrigin) / ChunkWorldSize();
			return FIntVector(FMath::FloorToInt32(C.X), FMath::FloorToInt32(C.Y), FMath::FloorToInt32(C.Z));
		}

		/** A chunk's world box */
		FBox ChunkBox(const FIntVector& Chunk) const
		{
			const FVector Origin = Held.Config->WorldOrigin + FVector(Chunk) * ChunkWorldSize();
			return FBox(Origin, Origin + FVector(ChunkWorldSize()));
		}

		/** The viewer at a chunk's centre */
		void ViewChunk(const FIntVector& Chunk)
		{
			World.SetViewer(ChunkBox(Chunk).GetCenter());
		}
	};

	/** The context the tunnels are taken from: MakeEntranceContext with no conditioning and the world's sea */
	FVoxelCaveEntranceContext SeaContext(const UVoxelWorldConfiguration& Config)
	{
		return MakeEntranceContext(Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(Config));
	}

	/** The sites of the cells of a window (the main one) with at least MinPoints points, in Y then X order */
	TArray<FVoxelCaveEntranceSite> WindowSites(const FVoxelCaveEntranceContext& Context, int32 MinPoints = 6, const FIntPoint& Min = WindowMin, int32 Cells = WindowCells)
	{
		TArray<FVoxelCaveEntranceSite> Sites;
		for (int32 Y = Min.Y; Y < Min.Y + Cells; ++Y)
		{
			for (int32 X = Min.X; X < Min.X + Cells; ++X)
			{
				const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(X, Y));
				if (Cell->bHasSite && Cell->Site.Points.Num() >= MinPoints)
				{
					Sites.Add(Cell->Site);
				}
			}
		}
		return Sites;
	}

	/** The chunks a site's tube reaches, grown by the radius and two voxels: its axis sampled every half voxel */
	TArray<FIntVector> ChunksAlong(const FStreamWorld& S, const FVoxelCaveEntranceSite& Site)
	{
		const double V = S.Config().VoxelSize;
		const double Margin = 0.5 * S.Config().CaveConfiguration->Entrances.Sanitized(V).Width + 2.0 * V;
		TSet<FIntVector> Set;
		for (int32 Index = 0; Index + 1 < Site.Points.Num(); ++Index)
		{
			const FVector A = Site.Points[Index];
			const FVector B = Site.Points[Index + 1];
			const int32 Steps = FMath::Max(1, FMath::CeilToInt32((B - A).Size() / (0.5 * V)));
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const FVector Q = FMath::Lerp(A, B, static_cast<double>(Step) / Steps);
				const FIntVector Low = S.ChunkAt(Q - FVector(Margin));
				const FIntVector High = S.ChunkAt(Q + FVector(Margin));
				for (int32 Z = Low.Z; Z <= High.Z; ++Z)
				{
					for (int32 Y = Low.Y; Y <= High.Y; ++Y)
					{
						for (int32 X = Low.X; X <= High.X; ++X)
						{
							Set.Add(FIntVector(X, Y, Z));
						}
					}
				}
			}
		}
		TArray<FIntVector> Out = Set.Array();
		Out.Sort([](const FIntVector& A, const FIntVector& B)
		{
			return A.Z != B.Z ? A.Z < B.Z : (A.Y != B.Y ? A.Y < B.Y : A.X < B.X);
		});
		return Out;
	}

	/** A store holding every cell in a box's reach, each computed by ComputeCell from a context and stored */
	void FillStore(const FVoxelCaveEntrances& Store, const FVoxelCaveEntranceContext& Context, const FBox& Box)
	{
		TArray<FIntPoint> Cells;
		Store.GetCellsInReach(Box, Cells);
		for (const FIntPoint& Cell : Cells)
		{
			if (!Store.FindCell(Cell).IsValid())
			{
				Store.StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Cell));
			}
		}
	}

	/** The tunnel's chunk a test stands on: a chunk along the site whose rows from a store filled directly carve it */
	bool FindCarvedChunk(const FStreamWorld& S, const FVoxelCaveEntranceSite& Site, FIntVector& OutChunk)
	{
		const FVoxelCaveEntranceContext Context = SeaContext(S.Config());
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(S.Config());
		if (!Store.IsValid())
		{
			return false;
		}
		// The chunk at the middle of the walk: the tunnel runs through it
		OutChunk = S.ChunkAt(Site.Points[Site.Points.Num() / 2]);
		FillStore(*Store, Context, S.ChunkBox(OutChunk));
		FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), OutChunk);
		Request.CaveEntrances = Store;
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::Build(Request, Rows);
		return Rows.Num() > 0;
	}

	/** Each captured chunk's voxels by chunk */
	using FCaptured = TMap<FIntVector, TArray<FVoxelData>>;

	/** Copies the voxels of the wanted chunks the manager holds and the capture does not have yet */
	void Capture(FStreamWorld& S, const TArray<FIntVector>& Wanted, FCaptured& Out)
	{
		for (const FIntVector& Chunk : Wanted)
		{
			if (Out.Contains(Chunk) || !S.Manager().HasChunkVoxelData(Chunk))
			{
				continue;
			}
			const TSharedPtr<const TArray<FVoxelData>> Snapshot = S.Manager().GetVoxelSnapshot(Chunk);
			if (Snapshot.IsValid())
			{
				Out.Add(Chunk, *Snapshot);
			}
		}
	}

	/** Streams the wanted chunks in a given order of viewer stops: the viewer at each chunk not captured yet, settled, captured */
	void StreamInOrder(FStreamWorld& S, const TArray<FIntVector>& Order, FCaptured& Out)
	{
		for (const FIntVector& Chunk : Order)
		{
			if (Out.Contains(Chunk))
			{
				continue;
			}
			S.ViewChunk(Chunk);
			S.World.Settle(60.0);
			Capture(S, Order, Out);
		}
	}

	/** Whether two voxel arrays are the same bytes */
	bool SameVoxels(const TArray<FVoxelData>& A, const TArray<FVoxelData>& B)
	{
		return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) == 0;
	}

	/** One tick, then a wait (up to 30 s) for the generation and meshing it launched, so that a run of ticks does not depend on the time */
	void LockstepTick(VoxelTesting::FTestChunkWorld& World)
	{
		World.Tick();
		const double Deadline = FPlatformTime::Seconds() + 30.0;
		while ((World.Manager->GetAsyncGenerationInProgressCount() > 0 || World.Manager->GetAsyncMeshingInProgressCount() > 0)
			&& FPlatformTime::Seconds() < Deadline)
		{
			FPlatformProcess::Sleep(0.001f);
			World.Tick();
		}
	}

	/** Waits (up to 30 s) for the jobs on workers the manager counts to end */
	bool WaitForWorkerJobs(const UVoxelChunkManager& Manager)
	{
		const double Deadline = FPlatformTime::Seconds() + 30.0;
		while (Manager.GetWorkerJobs()->load() > 0 && FPlatformTime::Seconds() < Deadline)
		{
			FPlatformProcess::Sleep(0.001f);
		}
		return Manager.GetWorkerJobs()->load() == 0;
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingContextReliefTest,
	"VoxelWorlds.Streaming.CaveEntrances.ContextRelief",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingContextReliefTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	FHeldWorld Held = MakeEntranceReliefWorld();
	UVoxelWorldConfiguration& Config = *Held.Config;
	Config.bUseGPUGeneration = false;
	Config.bGenerateCollision = false;
	Config.bEnableScatter = false;

	VoxelTesting::FTestChunkWorld World;
	World.Create(TEXT("CaveEntranceContextReliefTest"));
	World.Config->RemoveFromRoot();
	World.Config = &Config;
	World.StartManager();
	if (!TestNotNull(TEXT("the relief world has its relief"), World.Manager->GetWorldMode() ? World.Manager->GetWorldMode()->GetRelief3D() : nullptr))
	{
		World.Stop();
		return false;
	}

	const FVoxelCaveEntranceContext Reference = SeaContext(Config);
	int32 Sites = 0, Differ = 0, Cells = 0;
	for (int32 CY = -5; CY < 5; ++CY)
	{
		for (int32 CX = -5; CX < 5; ++CX)
		{
			const FIntPoint Cell(CX, CY);
			++Cells;
			FVoxelCaveEntranceContext FromManager;
			World.Manager->MakeCaveEntranceContext(Cell, Config.CaveConfiguration->Entrances, FromManager);
			const TSharedRef<const FVoxelCaveEntranceCell> A = FVoxelCaveEntrances::ComputeCell(FromManager, Cell);
			const TSharedRef<const FVoxelCaveEntranceCell> B = FVoxelCaveEntrances::ComputeCell(Reference, Cell);
			Sites += A->bHasSite ? 1 : 0;
			if (!SameCell(*A, *B) && ++Differ <= 10)
			{
				AddError(FString::Printf(TEXT("cell (%d, %d): the manager's context on the relief world gives another cell than MakeEntranceContext's"), CX, CY));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("ContextRelief: %d cells, %d sites; %d cells differ"), Cells, Sites, Differ));
	TestTrue(TEXT("not vacuous: 20 cells or more"), Cells >= 20);
	TestTrue(TEXT("not vacuous: 5 sites or more"), Sites >= 5);
	TestEqual(TEXT("cells differing from MakeEntranceContext's"), Differ, 0);
	World.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingWaitTest,
	"VoxelWorlds.Streaming.CaveEntrances.Wait",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingWaitTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	for (const EMeshingMode Meshing : BothMeshings)
	{
		PushContext(MeshingName(Meshing));
		ON_SCOPE_EXIT { PopContext(); };
		FStreamWorld S(MakeMeshedEntranceWorld(Meshing), *FString::Printf(TEXT("CaveEntranceWaitTest%s"), MeshingName(Meshing)));
		UVoxelChunkManager& Manager = S.Manager();
		if (!TestTrue(TEXT("the entrance world has a store"), Manager.GetCaveEntrances().IsValid()))
		{
			continue;
		}
		const TArray<FVoxelCaveEntranceSite> Sites = WindowSites(SeaContext(S.Config()));
		FIntVector Chunk = FIntVector::ZeroValue;
		bool bFound = false;
		for (int32 Index = 0; Index < Sites.Num() && !bFound; ++Index)
		{
			bFound = FindCarvedChunk(S, Sites[Index], Chunk);
		}
		if (!TestTrue(TEXT("a tunnel carves a chunk"), bFound))
		{
			continue;
		}

		// Held: the jobs are gathered and queued, not started. No cell is stored, and every chunk's box lies in the reach of
		// its own cell, so no chunk of this world may generate: the requests built stay as they were, exactly
		Manager.SetCaveEntranceJobsHeldForTest(true);
		const int64 BuiltBefore = Manager.GetNumGenerationRequestsBuilt();
		const int64 PutBackBefore = Manager.GetCaveEntranceStats().RequestsHeld;
		S.ViewChunk(Chunk);
		// The streaming decides the chunk's load in a few ticks; from the first tick it is PendingGeneration it must stay so
		int32 FirstPending = INDEX_NONE, TicksLeftPending = 0;
		for (int32 Tick = 0; Tick < 10; ++Tick)
		{
			S.World.Tick();
			const bool bPending = Manager.GetChunkState(Chunk) == EChunkState::PendingGeneration;
			if (bPending && FirstPending == INDEX_NONE)
			{
				FirstPending = Tick;
			}
			TicksLeftPending += FirstPending != INDEX_NONE && !bPending ? 1 : 0;
		}
		const FVoxelCaveEntranceStats Held = Manager.GetCaveEntranceStats();
		const int64 BuiltWhileHeld = Manager.GetNumGenerationRequestsBuilt() - BuiltBefore;
		AddInfo(FString::Printf(TEXT("Wait: chunk %s; held for 10 ticks: %lld requests built (%lld before), the chunk PendingGeneration from tick %d (left it %d times), %lld requests put back (%lld before), %lld cell jobs started, %lld cells stored, %d in flight"),
			*Chunk.ToString(), BuiltWhileHeld, BuiltBefore, FirstPending, TicksLeftPending, Held.RequestsHeld, PutBackBefore, Held.CellJobsStarted, Held.CellsStored, Held.CellJobsInFlight));
		TestEqual(TEXT("no generation request is built while the cells are held"), BuiltWhileHeld, static_cast<int64>(0));
		TestTrue(TEXT("the tunnel's chunk is queued (PendingGeneration) within the held ticks"), FirstPending != INDEX_NONE);
		TestEqual(TEXT("once queued, the tunnel's chunk stays PendingGeneration through every held tick"), TicksLeftPending, 0);
		TestTrue(TEXT("requests are put back for their cells while held"), Held.RequestsHeld > PutBackBefore);
		TestTrue(TEXT("cell jobs are gathered"), Held.CellJobsStarted > 0);
		TestTrue(TEXT("no more cell jobs than voxel.World.CaveEntrances.MaxCellJobs's default"), Held.CellJobsInFlight <= 4 && Held.MaxCellJobsInFlight <= 4);
		TestEqual(TEXT("no cell is stored while the jobs are held"), Manager.GetCaveEntrances()->NumCells(), 0);

		// Released: the chunk generates with its tunnel
		Manager.SetCaveEntranceJobsHeldForTest(false);
		TestTrue(TEXT("the world settles"), S.World.Settle(120.0));
		const TSharedPtr<const TArray<FVoxelData>> Streamed = Manager.GetVoxelSnapshot(Chunk);
		if (!TestTrue(TEXT("the tunnel's chunk generated"), Streamed.IsValid()))
		{
			continue;
		}
		FVoxelNoiseGenerationRequest Request;
		Manager.GetGenerationRequestForChunk(Chunk, Request);
		const TSharedPtr<FVoxelCaveEntrances> Direct = FVoxelCaveEntrances::Create(S.Config());
		FillStore(*Direct, SeaContext(S.Config()), S.ChunkBox(Chunk));
		Request.CaveEntrances = Direct;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		TArray<FVoxelData> Expected;
		Generator.GenerateChunkCPU(Request, Expected);
		Request.CaveEntrances.Reset();
		TArray<FVoxelData> WithoutTunnel;
		Generator.GenerateChunkCPU(Request, WithoutTunnel);
		Generator.Shutdown();
		TestTrue(TEXT("the streamed chunk is the CPU generator's with a store filled directly, byte for byte"), SameVoxels(*Streamed, Expected));
		TestFalse(TEXT("the tunnel carves the chunk"), SameVoxels(*Streamed, WithoutTunnel));
		const FVoxelCaveEntranceStats After = Manager.GetCaveEntranceStats();
		AddInfo(FString::Printf(TEXT("Wait: released: %lld cell jobs started, %lld cells stored, most in flight %d, %lld requests put back; context ms max %.3f total %.3f"),
			After.CellJobsStarted, After.CellsStored, After.MaxCellJobsInFlight, After.RequestsHeld, After.ContextMsMax, After.ContextMsTotal));
		TestTrue(TEXT("the jobs' cells are stored"), After.CellsStored > 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingOrderTest,
	"VoxelWorlds.Streaming.CaveEntrances.Order",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingOrderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	for (const EMeshingMode Meshing : BothMeshings)
	{
		PushContext(MeshingName(Meshing));
		ON_SCOPE_EXIT { PopContext(); };
		FStreamWorld Forward(MakeMeshedEntranceWorld(Meshing), *FString::Printf(TEXT("CaveEntranceOrderForward%s"), MeshingName(Meshing)));
		FStreamWorld Backward(MakeMeshedEntranceWorld(Meshing), *FString::Printf(TEXT("CaveEntranceOrderBackward%s"), MeshingName(Meshing)));
		if (!TestTrue(TEXT("the entrance world has a store"), Forward.Manager().GetCaveEntrances().IsValid()))
		{
			continue;
		}
		// The window's first 5 tunnels that cross a chunk's border (two chunks or more along them)
		const TArray<FVoxelCaveEntranceSite> Sites = WindowSites(SeaContext(Forward.Config()));
		TArray<FIntVector> Order;
		int32 Tunnels = 0;
		for (int32 Index = 0; Index < Sites.Num() && Tunnels < 5; ++Index)
		{
			const TArray<FIntVector> Chunks = ChunksAlong(Forward, Sites[Index]);
			if (Chunks.Num() < 2)
			{
				continue;
			}
			++Tunnels;
			for (const FIntVector& Chunk : Chunks)
			{
				Order.AddUnique(Chunk);
			}
		}
		if (!TestEqual(TEXT("not vacuous: 5 tunnels across chunk borders"), Tunnels, 5))
		{
			continue;
		}
		TArray<FIntVector> Reversed = Order;
		Algo::Reverse(Reversed);

		FCaptured A, B;
		StreamInOrder(Forward, Order, A);
		StreamInOrder(Backward, Reversed, B);
		int32 Differ = 0, Missing = 0, Carved = 0;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		for (const FIntVector& Chunk : Order)
		{
			const TArray<FVoxelData>* InA = A.Find(Chunk);
			const TArray<FVoxelData>* InB = B.Find(Chunk);
			if (!InA || !InB)
			{
				if (++Missing <= 10)
				{
					AddError(FString::Printf(TEXT("chunk %s was not captured in %s"), *Chunk.ToString(), !InA ? TEXT("the forward world") : TEXT("the backward world")));
				}
				continue;
			}
			if (!SameVoxels(*InA, *InB) && ++Differ <= 10)
			{
				AddError(FString::Printf(TEXT("chunk %s differs between the two orders"), *Chunk.ToString()));
			}
			// The tunnels are in the chunks: the chunk without a store differs
			FVoxelNoiseGenerationRequest Plain = MakeWorldRequest(Forward.Config(), Chunk);
			TArray<FVoxelData> Without;
			Generator.GenerateChunkCPU(Plain, Without);
			Carved += SameVoxels(*InA, Without) ? 0 : 1;
		}
		Generator.Shutdown();
		AddInfo(FString::Printf(TEXT("Order: 5 tunnels, %d chunks; %d differ, %d missing, %d carved by a tunnel; forward %lld requests put back, backward %lld"),
			Order.Num(), Differ, Missing, Carved, Forward.Manager().GetCaveEntranceStats().RequestsHeld, Backward.Manager().GetCaveEntranceStats().RequestsHeld));
		TestEqual(TEXT("chunks differing between the two orders"), Differ, 0);
		TestEqual(TEXT("chunks not captured in both"), Missing, 0);
		TestTrue(TEXT("not vacuous: the tunnels carve the chunks"), Carved >= 5);
	}
	return true;
}

namespace VoxelCaveEntranceTreesTest
{
	using namespace VoxelCaveEntranceStreamingTest;

	/**
	 * The entrance fixture's block world with voxel trees
	 * @param Template The one tree template, planted on any slope
	 * @param Density Trees a chunk
	 */
	FHeldWorld MakeTreeWorld(FVoxelTreeTemplate Template, float Density)
	{
		FHeldWorld Held = MakeMeshedEntranceWorld(EMeshingMode::Cubic);
		Template.MaxSlopeDegrees = 90.0f;
		Held.Config->TreeMode = EVoxelTreeMode::VoxelData;
		Held.Config->TreeTemplates = { Template };
		Held.Config->TreeDensity = Density;
		return Held;
	}

	/**
	 * The world the two orders are streamed in: the widest clear radius a short tunnel allows, the widest canopy, small
	 * cells of which few have a mouth (many mouths near their cell's side, and few trees that two mouths refuse) and small
	 * chunks (many borders), so that a tree a mouth's clearing refuses reaches a chunk whose own two voxels' margin does not
	 * ask for the mouth's cell
	 */
	FHeldWorld MakeWideTreeWorld()
	{
		FVoxelTreeTemplate Wide;
		Wide.TrunkHeight = 20;
		Wide.TrunkHeightVariance = 0;
		Wide.CanopyRadius = 16;
		Wide.CanopyRadiusVariance = 4;
		FHeldWorld Held = MakeTreeWorld(Wide, 16.0f);
		Held.Config->VoxelSize = 100.0f;
		Held.Config->ChunkSize = 32;
		FVoxelCaveEntranceSettings& Settings = Held.Config->CaveConfiguration->Entrances;
		Settings.CellSize = 5000.0f;
		Settings.Probability = 0.1f;
		Settings.MaxLength = 3800.0f;
		Settings.Width = 200.0f;
		Settings.ClearRadius = 3000.0f;
		Settings.DescentAngle = 60.0f;
		return Held;
	}

	/** One column of chunks' trees, as the injector places them on a world with no conditioning and the sea alone */
	void TreesOf(const FStreamWorld& S, const FIntPoint& Column, const FVoxelTreeClearings* Clearings, TArray<FVoxelTreeInstance>& Out)
	{
		const UVoxelWorldConfiguration& Config = S.Config();
		const FVoxelWaterLevelRange Water = S.Manager().GetWaterLevels().GetRange(S.ChunkBox(FIntVector(Column.X, Column.Y, 0)));
		TArray<FIntVector> Positions;
		TArray<int32> Templates;
		TArray<uint32> Seeds;
		FVoxelTreeInjector::ComputeTreePositionsForChunk(FIntVector(Column.X, Column.Y, 0), Config.ChunkSize, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed,
			Config.GetNoiseParams(), *S.Manager().GetWorldMode(), Config.TreeDensity, Config.TreeTemplates, Config.BiomeConfiguration, Water.bAny,
			static_cast<float>(Water.GetLevel()), Positions, Templates, Seeds, nullptr, nullptr, Clearings);
		Out.Reset();
		for (int32 Index = 0; Index < Positions.Num(); ++Index)
		{
			FVoxelTreeInstance& Tree = Out.AddDefaulted_GetRef();
			Tree.BaseVoxel = Positions[Index];
			Tree.TemplateIndex = Templates[Index];
			Tree.Seed = Seeds[Index];
		}
	}

	bool SameTrees(const TArray<FVoxelTreeInstance>& A, const TArray<FVoxelTreeInstance>& B)
	{
		bool bSame = A.Num() == B.Num();
		for (int32 Index = 0; bSame && Index < A.Num(); ++Index)
		{
			bSame = A[Index].BaseVoxel == B[Index].BaseVoxel && A[Index].TemplateIndex == B[Index].TemplateIndex && A[Index].Seed == B[Index].Seed;
		}
		return bSame;
	}

	/** Where the injector judges a tree: its base block's lower corner in XY */
	FVector2D TreeAt(const UVoxelWorldConfiguration& Config, const FVoxelTreeInstance& Tree)
	{
		return FVector2D(Config.WorldOrigin.X + Tree.BaseVoxel.X * static_cast<double>(Config.VoxelSize), Config.WorldOrigin.Y + Tree.BaseVoxel.Y * static_cast<double>(Config.VoxelSize));
	}

	/** The chunk columns that meet a segment's box grown by a distance */
	TArray<FIntPoint> ColumnsAbout(const FStreamWorld& S, const FVoxelCaveEntranceClearSegment& Segment, double Distance)
	{
		FBox2D Area(ForceInit);
		Area += Segment.A;
		Area += Segment.B;
		Area = Area.ExpandBy(Distance);
		const FIntVector Low = S.ChunkAt(FVector(Area.Min.X, Area.Min.Y, 0.0));
		const FIntVector High = S.ChunkAt(FVector(Area.Max.X, Area.Max.Y, 0.0));
		TArray<FIntPoint> Out;
		for (int32 Y = Low.Y; Y <= High.Y; ++Y)
		{
			for (int32 X = Low.X; X <= High.X; ++X)
			{
				Out.Add(FIntPoint(X, Y));
			}
		}
		return Out;
	}

	/** A chunk's columns in XY */
	FBox2D ColumnBox(const FStreamWorld& S, const FIntVector& Chunk)
	{
		const FBox Box = S.ChunkBox(Chunk);
		return FBox2D(FVector2D(Box.Min.X, Box.Min.Y), FVector2D(Box.Max.X, Box.Max.Y));
	}

	/** The voxels the streaming should give a chunk: the CPU generator's for the manager's request, then its trees with a set of clearings */
	TArray<FVoxelData> GenerateWithTrees(const FStreamWorld& S, const FIntVector& Chunk, const FVoxelTreeClearings& Clearings)
	{
		const UVoxelWorldConfiguration& Config = S.Config();
		FVoxelNoiseGenerationRequest Request;
		S.Manager().GetGenerationRequestForChunk(Chunk, Request);
		TArray<FVoxelData> Voxels;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		Generator.GenerateChunkCPU(Request, Voxels);
		Generator.Shutdown();
		const FVoxelWaterLevelRange Water = S.Manager().GetWaterLevels().GetRange(S.ChunkBox(Chunk));
		FVoxelTreeInjector::InjectTrees(Chunk, Config.ChunkSize, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Config.TreeTemplates, Config.GetNoiseParams(),
			*S.Manager().GetWorldMode(), Config.TreeDensity, Config.BiomeConfiguration, Water.bAny, static_cast<float>(Water.GetLevel()), Voxels, nullptr, nullptr, &Clearings);
		return Voxels;
	}

	int32 CountDifferent(const TArray<FVoxelData>& A, const TArray<FVoxelData>& B)
	{
		int32 Count = 0;
		for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
		{
			Count += A[Index].Density != B[Index].Density || A[Index].MaterialID != B[Index].MaterialID ? 1 : 0;
		}
		return Count;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingTreesOffMouthsTest,
	"VoxelWorlds.Streaming.CaveEntrances.TreesOffMouths",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingTreesOffMouthsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTreesTest;

	// Every mouth of the window at the default settings, by the manager's gathers
	{
		constexpr float Density = 40.0f;
		FStreamWorld S(MakeTreeWorld(FVoxelTreeTemplate(), Density), TEXT("CaveEntranceTrees"));
		FHeldWorld ZeroHeld = MakeTreeWorld(FVoxelTreeTemplate(), Density);
		ZeroHeld.Config->CaveConfiguration->Entrances.ClearRadius = 0.0f;
		FStreamWorld Zero(MoveTemp(ZeroHeld), TEXT("CaveEntranceTreesZero"));
		FHeldWorld OffHeld = MakeTreeWorld(FVoxelTreeTemplate(), Density);
		OffHeld.Config->CaveConfiguration->Entrances.bEnableEntrances = false;
		FStreamWorld Off(MoveTemp(OffHeld), TEXT("CaveEntranceTreesOff"));
		TestTrue(TEXT("the worlds plant voxel trees"), S.Manager().HasVoxelTrees() && Zero.Manager().HasVoxelTrees() && Off.Manager().HasVoxelTrees());
		TestTrue(TEXT("the stores: two worlds have one, the third has none"), S.Manager().GetCaveEntrances().IsValid() && Zero.Manager().GetCaveEntrances().IsValid()
			&& !Off.Manager().GetCaveEntrances().IsValid());

		const double Radius = S.Config().CaveConfiguration->Entrances.Sanitized(S.Config().VoxelSize).ClearRadius;
		TArray<FVoxelCaveEntranceClearSegment> Segments;
		for (const FVoxelCaveEntranceSite& Site : WindowSites(SeaContext(S.Config()), 1))
		{
			Segments.Add(FVoxelCaveEntranceClearSegment::FromSite(Site));
		}
		int32 MouthsWithTrees = 0, Without = 0, With = 0, Kept = 0, Lost = 0, ZeroDiffers = 0, Columns = 0;
		TSet<FIntPoint> Seen;
		for (const FVoxelCaveEntranceClearSegment& Segment : Segments)
		{
			int32 Here = 0;
			for (const FIntPoint& Column : ColumnsAbout(S, Segment, Radius))
			{
				// The cells a chunk's generation waits for, and no more: what the manager stores before it gathers
				const FIntVector Chunk(Column.X, Column.Y, 0);
				FVoxelNoiseGenerationRequest Request;
				S.Manager().GetGenerationRequestForChunk(Chunk, Request);
				FVoxelTreeClearings Clearings;
				S.Manager().GatherTreeClearings(ColumnBox(S, Chunk), Clearings);
				TArray<FVoxelTreeInstance> Natural, Cleared;
				TreesOf(S, Column, nullptr, Natural);
				TreesOf(S, Column, &Clearings, Cleared);
				for (const FVoxelTreeInstance& Tree : Natural)
				{
					Here += Segment.DistSquaredTo(TreeAt(S.Config(), Tree)) <= Radius * Radius ? 1 : 0;
				}
				for (const FVoxelTreeInstance& Tree : Cleared)
				{
					With += Segment.DistSquaredTo(TreeAt(S.Config(), Tree)) <= Radius * Radius ? 1 : 0;
				}
				bool bSeen = false;
				Seen.Add(Column, &bSeen);
				if (bSeen)
				{
					continue;
				}
				++Columns;
				// Every tree outside every mouth's capsule is still planted
				for (const FVoxelTreeInstance& Tree : Natural)
				{
					const FVector2D P = TreeAt(S.Config(), Tree);
					if (!Segments.ContainsByPredicate([&](const FVoxelCaveEntranceClearSegment& Other) { return Other.DistSquaredTo(P) <= Radius * Radius; }))
					{
						++Kept;
						Lost += Cleared.ContainsByPredicate([&Tree](const FVoxelTreeInstance& Other) { return Other.BaseVoxel == Tree.BaseVoxel && Other.Seed == Tree.Seed; }) ? 0 : 1;
					}
				}
				// ClearRadius 0: the trees of a world without a store
				FVoxelTreeClearings ZeroClearings, OffClearings;
				Zero.Manager().GetGenerationRequestForChunk(Chunk, Request);
				Zero.Manager().GatherTreeClearings(ColumnBox(Zero, Chunk), ZeroClearings);
				Off.Manager().GatherTreeClearings(ColumnBox(Off, Chunk), OffClearings);
				TArray<FVoxelTreeInstance> ZeroTrees, OffTrees;
				TreesOf(Zero, Column, &ZeroClearings, ZeroTrees);
				TreesOf(Off, Column, &OffClearings, OffTrees);
				ZeroDiffers += ZeroClearings.IsEmpty() && OffClearings.IsEmpty() && SameTrees(ZeroTrees, OffTrees) && SameTrees(ZeroTrees, Natural) ? 0 : 1;
			}
			Without += Here;
			MouthsWithTrees += Here > 0 ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("[TreesOffMouths] %d mouths, %d chunk columns about them; trees within %.0f of a mouth's segment: %d without the clearings (at %d mouths), %d with them; %d trees outside every capsule, %d of them lost; %d columns where ClearRadius 0 differs from no store"),
			Segments.Num(), Columns, Radius, Without, MouthsWithTrees, With, Kept, Lost, ZeroDiffers));
		TestTrue(TEXT("not vacuous: without the clearings trees stand within the radius of mouths"), Without > 0);
		TestEqual(TEXT("trees within the radius of a mouth's segment with the manager's clearings"), With, 0);
		TestTrue(TEXT("not vacuous: trees stand outside the capsules"), Kept > 0);
		TestEqual(TEXT("trees outside every capsule that are not planted"), Lost, 0);
		TestEqual(TEXT("columns whose trees at ClearRadius 0 are not those of a world without a store"), ZeroDiffers, 0);
	}

	// The chunks about one mouth in two orders. The mouth: one whose clearing refuses a tree that reaches a chunk (the far
	// chunk) from which the chunk's own margin of two voxels does not ask for the mouth's cell
	FStreamWorld Fresh(MakeWideTreeWorld(), TEXT("CaveEntranceTreesFresh"));
	const UVoxelWorldConfiguration& Config = Fresh.Config();
	const double V = Config.VoxelSize;
	const double Radius = Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize).ClearRadius;
	const int32 N = Config.ChunkSize;
	const auto ChunkOfVoxel = [N](const FIntVector& Voxel)
	{
		return FIntVector(FMath::FloorToInt32(static_cast<double>(Voxel.X) / N), FMath::FloorToInt32(static_cast<double>(Voxel.Y) / N), FMath::FloorToInt32(static_cast<double>(Voxel.Z) / N));
	};
	const FVoxelCaveEntranceContext Context = SeaContext(Config);
	const TArray<FVoxelCaveEntranceSite> Sites = WindowSites(Context, 1, FIntPoint(-50, -50), 100);
	const TSharedPtr<FVoxelCaveEntrances> Reaches = FVoxelCaveEntrances::Create(Config);
	// A chunk's clearings from a store of its own that holds the cells in the reach of the chunk's box grown by a margin
	const auto ClearingsWithin = [&](const FIntVector& Chunk, double Margin)
	{
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(Config);
		FillStore(*Store, Context, Fresh.ChunkBox(Chunk).ExpandBy(Margin));
		FVoxelTreeClearings Out;
		Out.Radius = Store->GetSettings().ClearRadius;
		Store->GatherClearSegments(ColumnBox(Fresh, Chunk).ExpandBy(2.0 * Fresh.ChunkWorldSize()), Out.Segments);
		return Out;
	};
	const auto AsksForCell = [&](const FIntVector& Chunk, const FIntPoint& Cell)
	{
		TArray<FIntPoint> Cells;
		Reaches->GetCellsInReach(Fresh.ChunkBox(Chunk).ExpandBy(2.0 * V), Cells);
		return Cells.Contains(Cell);
	};
	FVoxelCaveEntranceSite Mouth;
	FIntVector MouthChunk = FIntVector::ZeroValue;
	FIntVector FarChunk = FIntVector::ZeroValue;
	int32 FarDiffers = 0;
	int32 MouthsReachingFar = 0;
	TArray<FIntVector> Order;
	TArray<FVoxelTreeInstance> Refused;
	for (const FVoxelCaveEntranceSite& Site : Sites)
	{
		const FVoxelCaveEntranceClearSegment Segment = FVoxelCaveEntranceClearSegment::FromSite(Site);
		TArray<FVoxelTreeInstance> Near;
		bool bReachesFar = false;
		for (const FIntPoint& Column : ColumnsAbout(Fresh, Segment, Radius))
		{
			TArray<FVoxelTreeInstance> Trees;
			TreesOf(Fresh, Column, nullptr, Trees);
			for (const FVoxelTreeInstance& Tree : Trees)
			{
				if (Segment.DistSquaredTo(TreeAt(Config, Tree)) > Radius * Radius)
				{
					continue;
				}
				Near.Add(Tree);
				const int32 Extent = Config.TreeTemplates[Tree.TemplateIndex].GetMaxHorizontalExtent();
				for (const FIntVector& Side : { FIntVector(Extent, 0, 0), FIntVector(-Extent, 0, 0), FIntVector(0, Extent, 0), FIntVector(0, -Extent, 0) })
				{
					bReachesFar |= !AsksForCell(ChunkOfVoxel(Tree.BaseVoxel + Side), Site.Cell);
				}
			}
		}
		if (!bReachesFar)
		{
			continue;
		}
		++MouthsReachingFar;
		// The chunks the refused trees' blocks lie in, the mouth's first
		MouthChunk = Fresh.ChunkAt(Site.Mouth);
		TSet<FIntVector> Touched;
		for (const FVoxelTreeInstance& Tree : Near)
		{
			TArray<FVoxelTreeVoxel> Stamp;
			FVoxelTreeInjector::CollectTreeVoxels(Tree.BaseVoxel, Config.TreeTemplates[Tree.TemplateIndex], Tree.Seed, Stamp);
			for (const FVoxelTreeVoxel& Block : Stamp)
			{
				Touched.Add(ChunkOfVoxel(Block.GlobalVoxel));
			}
		}
		Order = Touched.Array();
		Order.Remove(MouthChunk);
		Order.Sort([&](const FIntVector& A, const FIntVector& B)
		{
			const double DA = (Fresh.ChunkBox(A).GetCenter() - Site.Mouth).SizeSquared();
			const double DB = (Fresh.ChunkBox(B).GetCenter() - Site.Mouth).SizeSquared();
			return DA != DB ? DA < DB : (A.Z != B.Z ? A.Z < B.Z : (A.Y != B.Y ? A.Y < B.Y : A.X < B.X));
		});
		Order.Insert(MouthChunk, 0);
		// The far chunk: with the clearings of the cells its own two voxels' margin asks for it holds other voxels than with all of them
		for (int32 Index = Order.Num() - 1; Index > 0 && FarDiffers == 0; --Index)
		{
			if (AsksForCell(Order[Index], Site.Cell))
			{
				continue;
			}
			FarDiffers = CountDifferent(GenerateWithTrees(Fresh, Order[Index], ClearingsWithin(Order[Index], 3.0 * Fresh.ChunkWorldSize())),
				GenerateWithTrees(Fresh, Order[Index], ClearingsWithin(Order[Index], 2.0 * V)));
			FarChunk = Order[Index];
		}
		if (FarDiffers > 0)
		{
			Mouth = Site;
			Refused = Near;
			break;
		}
	}
	AddInfo(FString::Printf(TEXT("[TreesOffMouths] %d mouths looked for the order's, %d of them refuse a tree that reaches past a chunk's own margin"), Sites.Num(), MouthsReachingFar));
	if (!TestTrue(TEXT("not vacuous: a mouth refuses a tree that reaches a chunk whose own margin does not ask for the mouth's cell, and the chunk differs without it"), FarDiffers > 0))
	{
		return false;
	}

	// What a chunk's generation waits for holds the mouth's cell: the synchronous request computes the hold box's cells and no more
	{
		FStreamWorld Alone(MakeWideTreeWorld(), TEXT("CaveEntranceTreesAlone"));
		FVoxelNoiseGenerationRequest Request;
		Alone.Manager().GetGenerationRequestForChunk(FarChunk, Request);
		const FVoxelCaveEntrances& Store = *Alone.Manager().GetCaveEntrances();
		TestTrue(TEXT("the far chunk's request stores the mouth's cell"), Store.FindCell(Mouth.Cell).IsValid());

		// The hold itself, whatever trees this world has: a tree that reaches the chunk is planted within the source reach of
		// it, and the mouth that refuses the tree lies within ClearRadius and ClearLength of the tree
		const double SourceReach = (FVoxelTreeInjector::GetSourceChunkRadius(Config.TreeTemplates, Config.ChunkSize) + 1) * Alone.ChunkWorldSize();
		const FBox2D Region = ColumnBox(Alone, FarChunk).ExpandBy(SourceReach + Radius + VoxelCaveEntranceRules::ClearLength);
		const FIntPoint Low = FVoxelCaveEntrances::CellAt(Store.GetSettings(), Region.Min.X, Region.Min.Y);
		const FIntPoint High = FVoxelCaveEntrances::CellAt(Store.GetSettings(), Region.Max.X, Region.Max.Y);
		int32 Needed = 0, PastOwnMargin = 0, NotStored = 0;
		for (int32 Y = Low.Y; Y <= High.Y; ++Y)
		{
			for (int32 X = Low.X; X <= High.X; ++X)
			{
				++Needed;
				PastOwnMargin += AsksForCell(FarChunk, FIntPoint(X, Y)) ? 0 : 1;
				NotStored += Store.FindCell(FIntPoint(X, Y)).IsValid() ? 0 : 1;
			}
		}
		AddInfo(FString::Printf(TEXT("[TreesOffMouths] hold: %d cells within %.0f of the far chunk, %d of them past its own margin's reach, %d not stored after its request"),
			Needed, SourceReach + Radius + VoxelCaveEntranceRules::ClearLength, PastOwnMargin, NotStored));
		TestTrue(TEXT("not vacuous: some of those cells are past the reach of the chunk's own margin"), PastOwnMargin > 0);
		TestEqual(TEXT("cells a mouth clearing the far chunk's trees could lie in that its request does not store"), NotStored, 0);
	}

	// One chunk at a time (a view of under half a chunk), so that each order's first chunk generates alone
	FStreamWorld Forward(MakeWideTreeWorld(), TEXT("CaveEntranceTreesForward"), 0.4f);
	FStreamWorld Backward(MakeWideTreeWorld(), TEXT("CaveEntranceTreesBackward"), 0.4f);
	TArray<FIntVector> Reversed = Order;
	Algo::Reverse(Reversed);
	Reversed.Remove(FarChunk);
	Reversed.Insert(FarChunk, 0);
	FCaptured A, B;
	StreamInOrder(Backward, { FarChunk }, B);
	TestTrue(TEXT("the backward world generates the far chunk first, and not the mouth's"), B.Contains(FarChunk) && !Backward.Manager().HasChunkVoxelData(MouthChunk));
	const int32 FirstCells = Backward.Manager().GetCaveEntrances()->NumCells();
	StreamInOrder(Forward, { MouthChunk }, A);
	TestTrue(TEXT("the forward world generates the mouth's chunk first, and not the far one"), A.Contains(MouthChunk) && !Forward.Manager().HasChunkVoxelData(FarChunk));
	StreamInOrder(Forward, Order, A);
	StreamInOrder(Backward, Reversed, B);

	int32 Missing = 0, Differ = 0, NotExpected = 0, ChangedByClearing = 0;
	for (const FIntVector& Chunk : Order)
	{
		const TArray<FVoxelData>* InA = A.Find(Chunk);
		const TArray<FVoxelData>* InB = B.Find(Chunk);
		if (!InA || !InB)
		{
			++Missing;
			continue;
		}
		if (!SameVoxels(*InA, *InB) && ++Differ <= 10)
		{
			AddError(FString::Printf(TEXT("chunk %s differs between the two orders in %d voxels"), *Chunk.ToString(), CountDifferent(*InA, *InB)));
		}
		// Against the injector called here, with the clearings of every cell about the chunk, and with none
		NotExpected += CountDifferent(*InA, GenerateWithTrees(Fresh, Chunk, ClearingsWithin(Chunk, 3.0 * Fresh.ChunkWorldSize()))) > 0 ? 1 : 0;
		ChangedByClearing += CountDifferent(*InA, GenerateWithTrees(Fresh, Chunk, FVoxelTreeClearings())) > 0 ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("[TreesOffMouths] order: %d sites; the mouth of cell (%d, %d) in chunk %s, %d trees refused, %d chunks; the far chunk %s differs in %d voxels without the cells past its own margin (%d cells stored when it generated first); %d chunks differ between the orders, %d missing, %d not as the injector gives them, %d changed by the clearings"),
		Sites.Num(), Mouth.Cell.X, Mouth.Cell.Y, *MouthChunk.ToString(), Refused.Num(), Order.Num(), *FarChunk.ToString(), FarDiffers, FirstCells, Differ, Missing, NotExpected, ChangedByClearing));
	TestEqual(TEXT("chunks not captured in both orders"), Missing, 0);
	TestEqual(TEXT("chunks differing between the two orders"), Differ, 0);
	TestEqual(TEXT("chunks whose voxels are not the injector's with the clearings"), NotExpected, 0);
	TestTrue(TEXT("not vacuous: the clearings change the chunks"), ChangedByClearing > 0);

	// The tree queries refuse the same trees: a trunk block written by hand where a refused tree's would stand is no tree's,
	// though the query without the clearings names one
	const FVoxelTreeInstance& Gone = Refused[0];
	const FIntVector TrunkBlock = Gone.BaseVoxel + FIntVector(0, 0, 2);
	const FVector TrunkAt = Forward.Manager().GlobalVoxelToWorldCentre(TrunkBlock);
	Forward.ViewChunk(ChunkOfVoxel(TrunkBlock));
	Forward.World.Settle(60.0);
	const uint8 TrunkMaterial = Config.TreeTemplates[Gone.TemplateIndex].TrunkMaterialID;
	FVoxelTreeInstance Hit;
	TestFalse(TEXT("FindVoxelTreeAt finds no tree where one is refused"), Forward.Manager().FindVoxelTreeAt(TrunkAt, Hit));
	TestTrue(TEXT("a trunk block is written there"), Forward.Manager().GetEditManager()->ApplyEdit(TrunkAt, FVoxelData::Solid(TrunkMaterial), EEditMode::Set));
	TestTrue(TEXT("the block reads back"), Forward.Manager().GetVoxelAt(TrunkAt).MaterialID == TrunkMaterial);
	TestFalse(TEXT("FindVoxelTreeAt finds no tree at a trunk block written there"), Forward.Manager().FindVoxelTreeAt(TrunkAt, Hit));
	TestTrue(TEXT("not vacuous: the query without the clearings names the refused tree"), FVoxelTreeQuery::FindAt(Forward.Config(), *Forward.Manager().GetWorldMode(),
		Forward.Manager().GetWaterLevels(), TrunkAt, [&Forward](const FVector& P) { return Forward.Manager().GetVoxelAt(P); }, Hit) && Hit.BaseVoxel == Gone.BaseVoxel);
	TArray<FVoxelTreeInstance> Standing;
	Forward.Manager().FindVoxelTreesNear(TrunkAt, static_cast<float>(V), Standing);
	TestFalse(TEXT("FindVoxelTreesNear does not list it"), Standing.ContainsByPredicate([&Gone](const FVoxelTreeInstance& Tree) { return Tree.BaseVoxel == Gone.BaseVoxel; }));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingSyncRequestTest,
	"VoxelWorlds.Streaming.CaveEntrances.SyncRequest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingSyncRequestTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	FStreamWorld Fresh(MakeEntranceWorld(), TEXT("CaveEntranceSyncFresh"));
	FStreamWorld Streamed(MakeEntranceWorld(), TEXT("CaveEntranceSyncStreamed"));
	const TArray<FVoxelCaveEntranceSite> Sites = WindowSites(SeaContext(Fresh.Config()));
	FIntVector Chunk = FIntVector::ZeroValue;
	bool bFound = false;
	for (int32 Index = 0; Index < Sites.Num() && !bFound; ++Index)
	{
		bFound = FindCarvedChunk(Fresh, Sites[Index], Chunk);
	}
	if (!TestTrue(TEXT("a tunnel carves a chunk"), bFound))
	{
		return false;
	}

	// The synchronous request on a world that has computed nothing
	TestEqual(TEXT("the fresh world holds no cell"), Fresh.Manager().GetCaveEntrances()->NumCells(), 0);
	FVoxelNoiseGenerationRequest SyncRequest;
	Fresh.Manager().GetGenerationRequestForChunk(Chunk, SyncRequest);
	TestTrue(TEXT("the synchronous request carries the store"), SyncRequest.CaveEntrances.IsValid() && SyncRequest.CaveEntrances == Fresh.Manager().GetCaveEntrances());
	FVoxelChunkEntranceSegments SyncRows;
	FVoxelChunkEntranceSegments::Build(SyncRequest, SyncRows);
	const int64 ComputedHere = Fresh.Manager().GetCaveEntranceStats().CellsComputedHere;

	// The asynchronous path stores the same cells, then the request computes none
	Streamed.ViewChunk(Chunk);
	TestTrue(TEXT("the streamed world settles"), Streamed.World.Settle(120.0));
	TestTrue(TEXT("the streamed world's jobs stored cells"), Streamed.Manager().GetCaveEntranceStats().CellsStored > 0);
	FVoxelNoiseGenerationRequest AsyncRequest;
	Streamed.Manager().GetGenerationRequestForChunk(Chunk, AsyncRequest);
	FVoxelChunkEntranceSegments AsyncRows;
	FVoxelChunkEntranceSegments::Build(AsyncRequest, AsyncRows);
	AddInfo(FString::Printf(TEXT("SyncRequest: chunk %s; %d segments synchronously (%lld cells computed on the game thread), %d after the asynchronous path"),
		*Chunk.ToString(), SyncRows.Num(), ComputedHere, AsyncRows.Num()));
	TestTrue(TEXT("the synchronous request computed its cells"), ComputedHere > 0);
	TestEqual(TEXT("the streamed world's request computed no cell"), Streamed.Manager().GetCaveEntranceStats().CellsComputedHere, static_cast<int64>(0));
	TestTrue(TEXT("not vacuous: the tunnel's rows"), SyncRows.Num() > 0);
	TestTrue(TEXT("the rows are the same"), SyncRows.Data == AsyncRows.Data);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingReadersTest,
	"VoxelWorlds.Streaming.CaveEntrances.Readers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingReadersTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	for (const EMeshingMode Meshing : BothMeshings)
	{
		PushContext(MeshingName(Meshing));
		ON_SCOPE_EXIT { PopContext(); };
		FStreamWorld S(MakeMeshedEntranceWorld(Meshing), *FString::Printf(TEXT("CaveEntranceReadersTest%s"), MeshingName(Meshing)));
		UVoxelChunkManager& Manager = S.Manager();
		if (!TestTrue(TEXT("the entrance world has a store"), Manager.GetCaveEntrances().IsValid()))
		{
			continue;
		}
		const UVoxelWorldConfiguration& Config = S.Config();
		const TArray<FVoxelCaveEntranceSite> Sites = WindowSites(SeaContext(Config), 8);
		if (!TestTrue(TEXT("not vacuous: a tunnel of 8 points"), Sites.Num() > 0))
		{
			continue;
		}
		const FVoxelCaveEntranceSite& Site = Sites[0];
		for (const FIntVector& Chunk : ChunksAlong(S, Site))
		{
			if (!Manager.HasChunkVoxelData(Chunk))
			{
				S.ViewChunk(Chunk);
				S.World.Settle(60.0);
			}
		}

		const double V = Config.VoxelSize;
		const double R = 0.5 * Config.CaveConfiguration->Entrances.Sanitized(V).Width;
		const IVoxelWorldMode& Mode = *Manager.GetWorldMode();
		const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(Config);
		const auto SolidAt = [&](const FVector& P)
		{
			return FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, Config.VoxelSize, Config.GetNoiseParams(), nullptr, Config.CaveConfiguration.Get(), Sea,
				Config.bEnableBiomes).IsSolid();
		};
		// The ground without the tunnel where IsUnderGeneratedGround reads it: the point itself, or on a block world the
		// block holding it
		int32 BlockDiffers = 0;
		const auto SolidWithoutTunnel = [&](const FVector& P)
		{
			if (!FVoxelBlockSurface::UsesBlockSurface(Config))
			{
				return SolidAt(P);
			}
			const FVector& Origin = Config.WorldOrigin;
			const bool bBlock = SolidAt(FVector(FVoxelBlockSurface::ColumnCorner(P.X, Origin.X, Config.VoxelSize),
				FVoxelBlockSurface::ColumnCorner(P.Y, Origin.Y, Config.VoxelSize), FVoxelBlockSurface::ColumnCorner(P.Z, Origin.Z, Config.VoxelSize)));
			BlockDiffers += bBlock != SolidAt(P) ? 1 : 0;
			return bBlock;
		};

		// 50 points on the axis from the second step to the arrival, evenly by length
		TArray<double> Lengths;
		double Total = 0.0;
		for (int32 Index = 2; Index + 1 < Site.Points.Num(); ++Index)
		{
			Total += FVector::Distance(Site.Points[Index], Site.Points[Index + 1]);
			Lengths.Add(Total);
		}
		int32 AxisSolid = 0, AxisWrong = 0, Beside = 0, BesideWrong = 0;
		for (int32 Sample = 0; Sample < 50; ++Sample)
		{
			const double At = Total * Sample / 49.0;
			int32 Segment = 0;
			while (Segment + 1 < Lengths.Num() && Lengths[Segment] < At)
			{
				++Segment;
			}
			const FVector A = Site.Points[2 + Segment];
			const FVector B = Site.Points[3 + Segment];
			const double SegmentLength = FVector::Distance(A, B);
			const double Start = Lengths[Segment] - SegmentLength;
			const FVector P = FMath::Lerp(A, B, SegmentLength > 0.0 ? FMath::Clamp((At - Start) / SegmentLength, 0.0, 1.0) : 0.0);
			AxisSolid += SolidWithoutTunnel(P) ? 1 : 0;
			if (Manager.IsUnderGeneratedGround(P) && ++AxisWrong <= 10)
			{
				AddError(FString::Printf(TEXT("the axis point %s is under the generated ground"), *P.ToString()));
			}
			// Beside the axis, horizontally across the segment, R + 3V out
			const FVector Along = (B - A).GetSafeNormal2D();
			const FVector Across(-Along.Y, Along.X, 0.0);
			for (const double Side : { -1.0, 1.0 })
			{
				const FVector Q = P + Across * Side * (R + 3.0 * V);
				if (!SolidWithoutTunnel(Q))
				{
					continue;
				}
				++Beside;
				if (!Manager.IsUnderGeneratedGround(Q) && ++BesideWrong <= 10)
				{
					AddError(FString::Printf(TEXT("the point %s beside the axis, in rock, is not under the generated ground"), *Q.ToString()));
				}
			}
		}
		AddInfo(FString::Printf(TEXT("Readers: cell (%d, %d), %d points; 50 axis points, %d solid without the tunnel, %d under the ground; %d points beside in rock, %d not under the ground"),
			Site.Cell.X, Site.Cell.Y, Site.Points.Num(), AxisSolid, AxisWrong, Beside, BesideWrong));
		AddInfo(FString::Printf(TEXT("Readers: %d of the axis and beside points where the block holding the point and the point itself differ without the tunnel"),
			BlockDiffers));
		TestTrue(TEXT("not vacuous: axis points solid without the tunnel"), AxisSolid > 0);
		TestTrue(TEXT("not vacuous: 20 points beside in rock"), Beside >= 20);
		TestEqual(TEXT("axis points under the generated ground"), AxisWrong, 0);
		TestEqual(TEXT("points beside in rock not under the generated ground"), BesideWrong, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingListTest,
	"VoxelWorlds.Streaming.CaveEntrances.List",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingListTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceListTest"));
	UVoxelChunkManager& Manager = S.Manager();
	const UVoxelWorldConfiguration& Config = S.Config();
	const FBox2D Bounds(FVector2D(-100000.0, -100000.0), FVector2D(100000.0, 100000.0));
	TArray<FVoxelCaveEntranceSite> Listed;
	Manager.ListCaveEntrances(Bounds, Listed);

	// The reference: each cell meeting the bounds from the manager's context, its site kept when its mouth lies inside
	const FVoxelCaveEntranceSettings Settings = Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize);
	const FIntPoint Low = FVoxelCaveEntrances::CellAt(Settings, Bounds.Min.X, Bounds.Min.Y);
	const FIntPoint High = FVoxelCaveEntrances::CellAt(Settings, Bounds.Max.X, Bounds.Max.Y);
	TArray<FVoxelCaveEntranceSite> Expected;
	for (int32 Y = Low.Y; Y <= High.Y; ++Y)
	{
		for (int32 X = Low.X; X <= High.X; ++X)
		{
			FVoxelCaveEntranceContext Context;
			Manager.MakeCaveEntranceContext(FIntPoint(X, Y), Config.CaveConfiguration->Entrances, Context);
			const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(X, Y));
			if (Cell->bHasSite && Bounds.IsInsideOrOn(FVector2D(Cell->Site.Mouth.X, Cell->Site.Mouth.Y)))
			{
				Expected.Add(Cell->Site);
			}
		}
	}
	int32 Differ = 0;
	for (int32 Index = 0; Index < FMath::Min(Listed.Num(), Expected.Num()); ++Index)
	{
		const FVoxelCaveEntranceSite& L = Listed[Index];
		const FVoxelCaveEntranceSite& E = Expected[Index];
		if ((L.Cell != E.Cell || L.Candidate != E.Candidate || L.Mouth != E.Mouth || L.Arrival != E.Arrival || L.Points != E.Points) && ++Differ <= 10)
		{
			AddError(FString::Printf(TEXT("site %d: listed cell (%d, %d), expected cell (%d, %d)"), Index, L.Cell.X, L.Cell.Y, E.Cell.X, E.Cell.Y));
		}
	}
	const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
	AddInfo(FString::Printf(TEXT("List: %d sites listed, %d expected, %d differ; %lld cells computed on the calling thread, %d stored"),
		Listed.Num(), Expected.Num(), Differ, Stats.CellsComputedHere, Manager.GetCaveEntrances()->NumCells()));
	TestTrue(TEXT("not vacuous: 20 sites"), Expected.Num() >= 20);
	TestEqual(TEXT("sites listed"), Listed.Num(), Expected.Num());
	TestEqual(TEXT("sites differing"), Differ, 0);
	TestTrue(TEXT("the listing computed its cells on the calling thread"), Stats.CellsComputedHere > 0);
	TestEqual(TEXT("the listing started no cell job"), Stats.CellJobsStarted, static_cast<int64>(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingOffTest,
	"VoxelWorlds.Streaming.CaveEntrances.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	FHeldWorld Demo;
	{
		UVoxelBiomeConfiguration* Biomes = nullptr;
		Demo.Config = MakeDemoTerrainWorld(Biomes);
		Demo.Rooted.Add(Demo.Config);
		Demo.Rooted.Add(Biomes);
	}
	FHeldWorld Entrance = MakeEntranceWorld();
	Entrance.Config->CaveConfiguration->Entrances.bEnableEntrances = false;
	FStreamWorld DemoWorld(MoveTemp(Demo), TEXT("CaveEntranceOffDemo"));
	FStreamWorld CavesWorld(MoveTemp(Entrance), TEXT("CaveEntranceOffCaves"));
	FStreamWorld* Worlds[2] = { &DemoWorld, &CavesWorld };
	const TCHAR* Names[2] = { TEXT("the demo terrain"), TEXT("the entrance world with the entrances off") };
	int64 Built[2] = { 0, 0 };
	for (int32 W = 0; W < 2; ++W)
	{
		FStreamWorld& S = *Worlds[W];
		UVoxelChunkManager& Manager = S.Manager();
		TestFalse(FString::Printf(TEXT("%s: no store"), Names[W]), Manager.GetCaveEntrances().IsValid());
		S.World.SetViewer(FVector(0.0, 0.0, Manager.GetGeneratedSurfacePoint(FVector::ZeroVector).Z));
		for (int32 Tick = 0; Tick < 200; ++Tick)
		{
			LockstepTick(S.World);
		}
		Built[W] = Manager.GetNumGenerationRequestsBuilt();
		const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
		AddInfo(FString::Printf(TEXT("Off: %s built %lld requests over 200 ticks"), Names[W], Built[W]));
		TestEqual(FString::Printf(TEXT("%s: no cell job"), Names[W]), Stats.CellJobsStarted, static_cast<int64>(0));
		TestEqual(FString::Printf(TEXT("%s: no request put back for its cells"), Names[W]), Stats.RequestsHeld, static_cast<int64>(0));
		TestEqual(FString::Printf(TEXT("%s: no cell computed"), Names[W]), Stats.CellsComputedHere + Stats.CellsStored, static_cast<int64>(0));
		FVoxelNoiseGenerationRequest Request;
		Manager.GetGenerationRequestForChunk(FIntVector::ZeroValue, Request);
		TestFalse(FString::Printf(TEXT("%s: the request carries no store"), Names[W]), Request.CaveEntrances.IsValid());
		TestTrue(FString::Printf(TEXT("%s: requests were built"), Names[W]), Built[W] > 0);
	}
	TestEqual(TEXT("the two worlds build the same number of requests"), Built[1], Built[0]);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingTeardownTest,
	"VoxelWorlds.Streaming.CaveEntrances.Teardown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingTeardownTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	// Held at the shutdown, released after it
	{
		FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceTeardownHeld"));
		UVoxelChunkManager& Manager = S.Manager();
		const TSharedPtr<const FVoxelCaveEntrances> Store = Manager.GetCaveEntrances();
		if (!TestTrue(TEXT("the entrance world has a store"), Store.IsValid()))
		{
			return false;
		}
		Manager.SetCaveEntranceJobsHeldForTest(true);
		S.World.SetViewer(FVector(0.0, 0.0, Manager.GetGeneratedSurfacePoint(FVector::ZeroVector).Z));
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			S.World.Tick();
		}
		const FVoxelCaveEntranceStats Before = Manager.GetCaveEntranceStats();
		TestTrue(TEXT("cell jobs are held at the shutdown"), Before.CellJobsInFlight > 0);
		Manager.Shutdown();
		TestFalse(TEXT("the shut-down manager has no store"), Manager.GetCaveEntrances().IsValid());
		Manager.SetCaveEntranceJobsHeldForTest(false);
		TestTrue(TEXT("the released jobs end"), WaitForWorkerJobs(Manager));
		const FVoxelCaveEntranceStats After = Manager.GetCaveEntranceStats();
		AddInfo(FString::Printf(TEXT("Teardown: %d jobs held at the shutdown; after their release the store they hold has %d cells; the manager's counters: %lld started, %lld stored, %d in flight"),
			Before.CellJobsInFlight, Store->NumCells(), After.CellJobsStarted, After.CellsStored, After.CellJobsInFlight));
		TestEqual(TEXT("the released jobs stored into the store they hold"), Store->NumCells(), Before.CellJobsInFlight);
		TestEqual(TEXT("the manager counts no stored cell after its shutdown"), After.CellsStored, Before.CellsStored);
		TestEqual(TEXT("the manager has no job in flight after its shutdown"), After.CellJobsInFlight, 0);
		TestFalse(TEXT("the manager still has no store"), Manager.GetCaveEntrances().IsValid());
	}
	// Released, then shut down at once: the shutdown waits for the jobs on the workers
	{
		FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceTeardownRunning"));
		UVoxelChunkManager& Manager = S.Manager();
		const TSharedPtr<const FVoxelCaveEntrances> Store = Manager.GetCaveEntrances();
		Manager.SetCaveEntranceJobsHeldForTest(true);
		S.World.SetViewer(FVector(0.0, 0.0, Manager.GetGeneratedSurfacePoint(FVector::ZeroVector).Z));
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			S.World.Tick();
		}
		const int32 Held = Manager.GetCaveEntranceStats().CellJobsInFlight;
		Manager.SetCaveEntranceJobsHeldForTest(false);
		Manager.Shutdown();
		TestEqual(TEXT("the shutdown waited for the jobs on the workers"), Manager.GetWorkerJobs()->load(), 0);
		TestTrue(TEXT("the jobs stored their cells before the shutdown returned"), Store.IsValid() && Store->NumCells() == Held && Held > 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceStreamingLateSourceTest,
	"VoxelWorlds.Streaming.CaveEntrances.LateSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceStreamingLateSourceTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceStreamingTest;
	// The warning's words for the cells; given exactly twice in this test (the two late cases), never by the controls
	AddExpectedMessagePlain(TEXT("the cave entrance cells gathered before it do not know it"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, 2);
	const FVoxelConditioningZone Zone(FVector2D(30000.0, -20000.0), 3000.0f, 2000.0f, 0.0f, 1.0f);
	// A box at the origin whose reach holds a few cells
	const FBox Box(FVector(-1000.0, -1000.0, -1000.0), FVector(1000.0, 1000.0, 1000.0));

	// Late, by the cell jobs: held, ticked with a viewer; no request is built (each waits for its cells), cells are gathered
	{
		FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceLateSourceJobs"));
		UVoxelChunkManager& Manager = S.Manager();
		if (!TestTrue(TEXT("jobs: the entrance world has a store"), Manager.GetCaveEntrances().IsValid()))
		{
			return false;
		}
		Manager.SetCaveEntranceJobsHeldForTest(true);
		S.World.SetViewer(FVector(0.0, 0.0, Manager.GetGeneratedSurfacePoint(FVector::ZeroVector).Z));
		for (int32 Tick = 0; Tick < 5; ++Tick)
		{
			S.World.Tick();
		}
		const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
		TestEqual(TEXT("jobs: no generation request was built"), Manager.GetNumGenerationRequestsBuilt(), static_cast<int64>(0));
		TestTrue(TEXT("jobs: cell jobs were started (their contexts gathered)"), Stats.CellJobsStarted > 0);
		Manager.AddConditioningZone(Zone);
		AddInfo(FString::Printf(TEXT("LateSource: jobs: %lld cell jobs started, %lld requests built; %d late source(s)"),
			Stats.CellJobsStarted, Manager.GetNumGenerationRequestsBuilt(), Manager.GetNumLateConditioningSources()));
		TestEqual(TEXT("jobs: the zone is counted as late"), Manager.GetNumLateConditioningSources(), 1);
		Manager.SetCaveEntranceJobsHeldForTest(false);
	}

	// Late, by cells computed on the calling thread: no tick, no request
	{
		FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceLateSourceHere"));
		UVoxelChunkManager& Manager = S.Manager();
		Manager.EnsureCaveEntranceCells(Box);
		const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
		TestEqual(TEXT("here: no generation request was built"), Manager.GetNumGenerationRequestsBuilt(), static_cast<int64>(0));
		TestTrue(TEXT("here: cells were computed on the calling thread"), Stats.CellsComputedHere > 0);
		Manager.AddConditioningZone(Zone);
		TestEqual(TEXT("here: the zone is counted as late"), Manager.GetNumLateConditioningSources(), 1);
	}

	// The control: the same zone before any cell is asked for
	{
		FStreamWorld S(MakeEntranceWorld(), TEXT("CaveEntranceLateSourceEarly"));
		UVoxelChunkManager& Manager = S.Manager();
		const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
		TestEqual(TEXT("early: no cell gathered yet"), Stats.CellJobsStarted + Stats.CellsComputedHere, static_cast<int64>(0));
		Manager.AddConditioningZone(Zone);
		Manager.EnsureCaveEntranceCells(Box);
		TestEqual(TEXT("early: the zone is not late"), Manager.GetNumLateConditioningSources(), 0);
	}

	// The entrances off: the same calls gather nothing and the zone is not late
	{
		FHeldWorld Off = MakeEntranceWorld();
		Off.Config->CaveConfiguration->Entrances.bEnableEntrances = false;
		FStreamWorld S(MoveTemp(Off), TEXT("CaveEntranceLateSourceOff"));
		UVoxelChunkManager& Manager = S.Manager();
		TestFalse(TEXT("off: no store"), Manager.GetCaveEntrances().IsValid());
		Manager.EnsureCaveEntranceCells(Box);
		TestEqual(TEXT("off: no generation request was built"), Manager.GetNumGenerationRequestsBuilt(), static_cast<int64>(0));
		Manager.AddConditioningZone(Zone);
		TestEqual(TEXT("off: the zone is not late"), Manager.GetNumLateConditioningSources(), 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
