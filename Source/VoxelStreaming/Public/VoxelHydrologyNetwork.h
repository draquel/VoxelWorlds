// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/Event.h"
#include "Tasks/Task.h"
#include "VoxelHydrology.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"

/**
 * How one build that waited divided its time (G312): the world's start's and the game layer's warm-ups, and regions
 * prepared together. A build traces the springs' descents first, in batches that each keep the ground heights they read,
 * then works out each tile's region; it returns when the last of either is done. Logged once a build (LogVoxelStreaming,
 * "Hydrology: a build that waited") and kept as FVoxelHydrologyStats::LastWaitedBuild.
 */
struct FVoxelHydrologyBuildRecord
{
	/** The tiles worked out, the descents traced for them (squares not kept before), the batches and the squares a batch */
	int32 Tiles = 0;
	int32 Squares = 0;
	int32 Batches = 0;
	int32 SquaresPerBatch = 0;

	/** Whether each lake, river system and valley river piece was worked out once (voxel.Water.Hydrology.WarmUpOnce), and the task workers there were (0: on the calling thread alone) */
	bool bOnce = false;
	int32 Workers = 0;

	/** Whether the tiles read the descents from a copy, without the network's lock (voxel.Water.Hydrology.WarmUpTilesUnlocked) */
	bool bTilesUnlocked = false;

	/** Threads of the build's own beside the calling thread (a dedicated server's, voxel.Water.Hydrology.WarmUpServerThreads); 0: the task workers */
	int32 OwnThreads = 0;

	/** The whole build, the descents' part and the slowest batch, wall time */
	double WallMs = 0.0;
	double DescentsMs = 0.0;
	double SlowestBatchMs = 0.0;

	/** The slowest single descent and its square: the floor of the descents' wall time whatever the batching */
	double SlowestDescentMs = 0.0;
	FIntPoint SlowestSquare = FIntPoint::ZeroValue;

	/** The descents' time summed over the threads, the ground heights they read (not kept values), and the most one set of kept heights held */
	double DescentThreadMs = 0.0;
	int64 GroundSamples = 0;
	int64 MostKeptHeights = 0;

	/** The tiles' part, wall time and summed over the threads, the slowest tile, the river systems built inside it and the ground heights it read */
	double TilesMs = 0.0;
	double TileThreadMs = 0.0;
	double SlowestTileMs = 0.0;
	int32 SystemsBuilt = 0;
	int64 TileGroundSamples = 0;

	/**
	 * Lakes, river systems and valley river pieces stored during the build, and those worked out again by a thread that
	 * found another's already stored (the waste a once-only build removes); the waits for another thread's one, and
	 * their time summed over the threads
	 */
	int64 LakesMade = 0;
	int64 LakesAgain = 0;
	int64 SystemsMade = 0;
	int64 SystemsAgain = 0;
	int64 ValleyRiversMade = 0;
	int64 ValleyRiversAgain = 0;
	int64 Waits = 0;
	double WaitMs = 0.0;

	/** Lakes stored by their hollow (G326), and the hollows whose body was made again by a thread that found another's stored */
	int64 HollowsMade = 0;
	int64 HollowsAgain = 0;

	/** What the descents' lakes cost, summed over the batches (G318; counted outside shipping builds) */
	FVoxelHydrologyLakeCost LakeCost;

	/** @return The record as one line */
	FString ToString() const;
};

/** What the hydrology network has done since it was made (voxel.Water.Stats; the gate's "no river worked out inside a gather"). */
struct FVoxelHydrologyStats
{
	/** The builds that waited (warm-ups that waited, prepared regions) and the last one's record (G312) */
	int64 WaitedBuilds = 0;
	FVoxelHydrologyBuildRecord LastWaitedBuild;

	/** Gathers by need */
	int64 CompleteGathers = 0;
	int64 ReadyGathers = 0;

	/**
	 * Tiles worked out inside a Complete gather on the game thread once the world streams (a chunk asked for bodies the
	 * network did not hold), their cost and the dearest gather. The gate: none
	 */
	int64 SyncTiles = 0;
	double SyncMs = 0.0;
	double WorstSyncMs = 0.0;

	/** The same before the world's first tick: what registers at the world's start asked for bodies past the warm-up's disc (the POI layer's survey of the placement) */
	int64 StartSyncTiles = 0;
	double StartSyncMs = 0.0;

	/** Tiles worked out inside a Complete gather on another thread (the POI layer's placement and road searches) */
	int64 OffThreadTiles = 0;
	double OffThreadMs = 0.0;

	/** Tiles worked out by the worker (around the viewers, and what a Ready gather queued) */
	int64 WorkerTiles = 0;
	double WorkerMs = 0.0;

	/** Tiles worked out by a warm-up that waited (the registration's) */
	int64 WarmTiles = 0;
	double WarmMs = 0.0;

	/** Tiles a Ready gather did not get (queued), tiles announced when they arrived with a body, Ready gathers too wide to queue anything */
	int64 ReadyMisses = 0;
	int64 Announced = 0;
	int64 ReadyTooWide = 0;

	/** Complete gathers too wide to work out (answered with what was at hand, and warned about) */
	int64 CompleteTooWide = 0;

	/** Warm-ups that did not wait and went through a disc's tiles (a viewer had moved), their cost on the caller's thread and the dearest */
	int64 WarmUpAsks = 0;
	double WarmUpMs = 0.0;
	double WorstWarmUpMs = 0.0;

	/** Tiles the worker queued for regions RequestRegion asked for (G232) */
	int64 RequestedTiles = 0;

	/** Descents, lakes, river systems and valley river pieces worked out and stored */
	int64 TracesMade = 0;
	int64 LakesMade = 0;
	int64 SystemsMade = 0;
	int64 ValleyRiversMade = 0;

	/** The same worked out again by a thread that found another's stored first (G312) */
	int64 TracesAgain = 0;
	int64 LakesAgain = 0;
	int64 SystemsAgain = 0;
	int64 ValleyRiversAgain = 0;

	/** In a build that works each out once: the waits for one another thread was working out, and their time summed over the threads (G312) */
	int64 MakeWaits = 0;
	double MakeWaitMs = 0.0;

	/** Lakes stored by their hollow, and hollows whose body a thread made again after another's was stored (G326) */
	int64 HollowsMade = 0;
	int64 HollowsAgain = 0;

	/** The cache now */
	int32 Tiles = 0;
	int32 TilesWithBodies = 0;
	int32 Queued = 0;
	int32 Squares = 0;
	int32 Springs = 0;
	int32 Rivers = 0;
	int32 Lakes = 0;
	int32 KeptLakes = 0;
	int32 Hollows = 0;
	int32 Systems = 0;
	int32 RefusedSystems = 0;
	int32 Reaches = 0;
	int32 Conflicts = 0;
};

/**
 * The hydrology of one world, kept as it is worked out (Documentation/HYDROLOGY_PLAN.md, section 5.8): the generator
 * (FVoxelHydrology) says what a region's ponds and brooks are; this holds the answers and decides who works them out
 * and when. It is the world's source of generated water bodies (IVoxelWaterBodySource) and of their beds
 * (IVoxelTerrainConditioner: lines only), the twin of the POI layer's road network.
 *
 * What is kept: a descent by its spring's lattice square, a lake by its pit, a river system by its mouth, and by
 * tile (a square of the generator's cells) the bodies and beds that reach it, so a chunk's gather is a lookup.
 *
 * A region is a world XY box on a heightmap world and a cap on a planet (FVoxelConditioningRegion), and the gathers,
 * the warm-up and the announcements come in both forms. A planet's tiles are the cells of a cube sphere
 * (FVoxelCubeSphereGrid), about as wide as a heightmap world's; a tile's region there is the cap around it.
 *
 * Three ways a tile is worked out:
 *  - by a Complete gather that finds it missing, then and there on the caller's thread: a chunk's voxels are
 *    generated once, so correctness never depends on the warm-up. Counted (FVoxelHydrologyStats::SyncTiles on the game
 *    thread, OffThreadTiles elsewhere).
 *  - by the worker, one tile at a time off the game thread: the tiles around each viewer (WarmUp), those a Ready
 *    gather did not get, and the regions a reader asked for (RequestRegion: the POI layer's roads and pads far from
 *    the viewers, G232). A Ready gather never works anything out: it takes what is kept and queues the rest, and a
 *    tile that arrives with a body after a Ready gather missed it is announced (TakeAnnouncements).
 *  - by a warm-up that waits (the world's start): in parallel on the task threads, before the first chunk asks.
 *
 * Thread-safe: the gathers run on the game thread and on the POI layer's workers while the worker stores what it
 * made. The generator is deterministic, so a tile worked out twice is the same tile; the first stored is kept.
 */
class VOXELSTREAMING_API FVoxelHydrologyNetwork
	: public IVoxelWaterBodySource
	, public IVoxelTerrainConditioner
	, public IVoxelHydrologyCache
	, public TSharedFromThis<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>
{
public:
	/**
	 * @param InGround The world's natural ground (copied; its function is shared and thread-safe)
	 * @param InSettings The hydrology configuration's settings (sanitized here)
	 * @param InViewDistance The world's view distance: what the warm-up's radii are counted in
	 */
	FVoxelHydrologyNetwork(const FVoxelHydrologyGround& InGround, const FVoxelHydrologySettings& InSettings, double InViewDistance);
	virtual ~FVoxelHydrologyNetwork() = default;

	const FVoxelHydrologySettings& GetSettings() const { return Settings; }
	const FVoxelHydrologyGround& GetGround() const { return Ground; }

	/** @return Every lake kept, by the pit it was asked for (voxel.Water.Hydrology.LakeBench: the lakes to make again, G318) */
	TArray<TSharedRef<const FVoxelHydrologyLake>> GetLakes() const;

	// ---- IVoxelWaterBodySource ----

	virtual void GatherWaterBodies(const FBox2D& Bounds, EVoxelConditioningGather Need, TArray<FVoxelWaterBody>& OutBodies) const override;
	virtual void GatherWaterBodiesOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need,
		TArray<FVoxelWaterBody>& OutBodies) const override;

	/** Whether every tile of a region is kept: a Complete gather over it then works nothing out. */
	virtual bool HoldsWaterBodies(const FBox2D& Bounds) const override;
	virtual bool HoldsWaterBodiesOnSphere(const FVector& Direction, double AngularRadius) const override;

	/**
	 * The tiles of every region that the network does not keep, worked out here together, in parallel (the descents first,
	 * then the tiles, as a gather's; the descents in batches small enough to spread over every worker), and kept: one
	 * build over all of them, not a region's few at a time (G297: the POI layer's road warm-up gathers the boxes its sites
	 * will ask for, 88 tiles on VoxelDemo's start that cost 1.8 s worked out a gather at a time on the game thread, and
	 * 1.15 s a gather at a time on tasks, each alone; 0.7 s so). Counted as a gather's tiles (before the world streams on
	 * the game thread; on another thread as off-thread tiles).
	 */
	virtual int32 PrepareWaterBodies(TConstArrayView<FBox2D> Regions) const override;

	/** The levels of the kept tiles' bodies round a cap, from each tile's own range: no body is listed or copied. */
	virtual bool GetLevelRangeAtHandOnSphere(const FVector& Direction, double AngularRadius, bool& bOutAny, double& OutMinLevel, double& OutMaxLevel) const override;

	// ---- IVoxelTerrainConditioner: the beds ----

	virtual void GatherConditioning(const FBox2D& Region, TArray<FVoxelConditioningZone>& OutZones) const override {}
	virtual void GatherConditioningLines(const FBox2D& Region, EVoxelConditioningGather Need, TArray<FVoxelConditioningLineRef>& OutLines) const override;
	virtual void GatherConditioningLinesOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need,
		TArray<FVoxelConditioningLineRef>& OutLines) const override;

	// ---- IVoxelHydrologyCache ----

	virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) override;
	virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace) override;
	virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) override;
	virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake) override;
	virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) override;
	virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System) override;
	virtual TSharedPtr<const FVoxelHydrologySystem> FindValleyRiver(const FIntPoint& Link) override;
	virtual TSharedRef<const FVoxelHydrologySystem> StoreValleyRiver(const TSharedRef<const FVoxelHydrologySystem>& River) override;

	/**
	 * A lake kept by its hollow's lowest cell (G326; voxel.Water.Hydrology.LakeByHollow, none when it is 0): a pit's lake
	 * whose floods find a hollow a lake was made for takes that lake's body. The pits' own lakes stay kept by their pits.
	 */
	virtual TSharedPtr<const FVoxelHydrologyHollow> FindHollow(const FIntPoint& LowestCell, bool bClaim) override;
	virtual void StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow) override;

	/** @param Value 1: lakes kept by their hollow as well; 0: by their pit alone (until G326); -1: the cvar voxel.Water.Hydrology.LakeByHollow */
	void SetLakeByHollowForTest(int32 Value);

	/**
	 * Tests (G326): the calling thread claims what it works out and waits for what another thread claimed, as a thread of
	 * a build that works each out once does (G312), until set back.
	 * @param bClaim True: claims, as in such a build; false: none (any other thread's way)
	 */
	static void SetClaimingThreadForTest(bool bClaim);

	// ---- The warm-up ----

	/**
	 * Work out the tiles around viewers before a chunk asks: every tile within a distance of a centre that the network
	 * does not hold.
	 * @param Places The viewers' places: world (X, Y, 0) on a heightmap world, the unit direction from the planet's
	 *               centre on a planet (GetPlaceOf)
	 * @param Radius The distance, along the surface on a planet (GetWarmUpRadius, GetFarRadius)
	 * @param bWait True: in parallel on the task threads, returning when all are kept (the world's start): each lake,
	 *              river system and valley river piece worked out once, the tiles reading the build's descents without
	 *              the lock (G312; voxel.Water.Hydrology.WarmUpOnce, WarmUpTilesUnlocked), on a dedicated server on 4
	 *              threads of the build's own beside the calling thread (WarmUpServerThreads, D203; 0: the calling thread
	 *              alone). False: queued for the worker, the nearest first
	 * @return How many tiles were worked out or queued
	 */
	int32 WarmUpAround(TConstArrayView<FVector> Places, double Radius, bool bWait);

	/** WarmUpAround on a heightmap world, by the viewers' world X and Y. */
	int32 WarmUp(TConstArrayView<FVector2D> Centres, double Radius, bool bWait);

	/**
	 * Queue for the worker the tiles of a region the network does not hold, the nearest to a place first, after what is
	 * queued: what a reader that took what was at hand is waiting for (the POI layer's roads and pads far from the
	 * viewers, G232). Nothing is worked out or walked here: the worker goes through the region's tiles (a few
	 * thousand: a millisecond or more on the caller's thread) before the tiles it has queued.
	 * @param Region A box on a heightmap world, a cap on a planet
	 * @param Place Where the nearest tiles are counted from (GetPlaceOf)
	 * @param MaxTiles Queue no more than this many
	 * @return Whether the region was taken (one of this world's kind, and the network not shut down)
	 */
	bool RequestRegion(const FVoxelConditioningRegion& Region, const FVector& Place, int32 MaxTiles);

	/**
	 * The cache's load, without walking it (GetStats walks every kept tile).
	 * @param OutKept The tiles kept
	 * @param OutQueued The tiles, the planet discs and the requested regions waiting for the worker
	 * @param OutLimit The tiles kept past which the ones used longest ago are dropped
	 */
	void GetLoad(int32& OutKept, int32& OutQueued, int32& OutLimit) const;

	/**
	 * Whether the worker has tiles to work out (the one in hand too, which GetLoad no longer counts) or has finished some
	 * whose news nobody has taken yet (TakeAnnouncements, TakeBodiesArrived).
	 * @return Whether anything is still to come from the worker
	 */
	bool HasWorkInHand() const;

	/** @return The place of a world position: its column (X, Y, 0), or on a planet the unit direction from the centre */
	FVector GetPlaceOf(const FVector& WorldPosition) const;

	/** @return The region within a distance of a place: a box on a heightmap world, a cap on a planet */
	FVoxelConditioningRegion GetRegionAround(const FVector& Place, double Radius) const;

	/** @return The radius the world's start waits for, and the chunks' gathers stay inside: the settings' view distances and a tile */
	double GetWarmUpRadius() const;

	/** @return The radius the worker keeps worked out for what draws far away */
	double GetFarRadius() const;

	/**
	 * The tiles that arrived with a body after a Ready gather had missed them: their regions (a box, or on a planet the
	 * cap around the tile). The owner hands each to the chunk manager's water and conditioning announcements.
	 * @param OutRegions Appended with the regions; the list is emptied
	 */
	void TakeAnnouncements(TArray<FVoxelConditioningRegion>& OutRegions);

	/** @return Whether a tile with a body was stored since the last call: what draws the bodies gathers them again */
	bool TakeBodiesArrived();

	/** The world streams from now on (its first tick): a tile worked out inside a gather on the game thread counts as one a frame felt. */
	void MarkStarted();

	/**
	 * The lakes and the river systems that reach a region, worked out here when they are missing (a survey, a test).
	 * @param Region A box on a heightmap world, a cap on a planet
	 * @param Out The generator's own answer for the region
	 */
	void Survey(const FVoxelConditioningRegion& Region, FVoxelHydrologyRegion& Out);
	void Survey(const FBox2D& Region, FVoxelHydrologyRegion& Out) { Survey(FVoxelConditioningRegion::OfBox(Region), Out); }

	/** @return The counters and the cache's sizes now */
	FVoxelHydrologyStats GetStats() const;

	/** What the network keeps, as a digest of every field (voxel.Water.Hydrology.Digest; G312's tests): two networks that keep the same hydrology give the same */
	struct FDigest
	{
		int32 Tiles = 0;
		int32 Traces = 0;
		int32 Lakes = 0;
		int32 Systems = 0;
		int32 ValleyRivers = 0;
		int32 Bodies = 0;
		int32 Beds = 0;

		/** Each map's own digest (its entries by key), and all of them */
		uint32 TileDigest = 0;
		uint32 TraceDigest = 0;
		uint32 LakeDigest = 0;
		uint32 SystemDigest = 0;
		uint32 ValleyRiverDigest = 0;
		uint32 All = 0;

		bool operator==(const FDigest& Other) const
		{
			return Tiles == Other.Tiles && Traces == Other.Traces && Lakes == Other.Lakes && Systems == Other.Systems && ValleyRivers == Other.ValleyRivers
				&& Bodies == Other.Bodies && Beds == Other.Beds && TileDigest == Other.TileDigest && TraceDigest == Other.TraceDigest
				&& LakeDigest == Other.LakeDigest && SystemDigest == Other.SystemDigest && ValleyRiverDigest == Other.ValleyRiverDigest && All == Other.All;
		}

		/** @return The digest as one line */
		FString ToString() const;
	};

	/**
	 * A digest of what the network keeps: every kept tile's bodies and beds, every descent, lake, river system and valley
	 * river piece, each by its key, every field that decides the water (levels, bounds, a reach's vertices, a lake's cells,
	 * a bed's vertices and parameters). Walks the whole cache under the lock: a diagnostic, not for a frame.
	 * @param OnlyTiles When not empty, the tiles digested are these alone (the rest of the cache is digested whole)
	 * @return The digest
	 */
	FDigest ComputeDigest(TConstArrayView<FIntPoint> OnlyTiles = {}) const;

	/**
	 * How this network's builds that wait work, in place of the cvars (tests: the same hydrology either way).
	 * @param Once 1: each lake, river system and valley river piece worked out once, a thread that wants one another is
	 *             working out waiting for it; 0: each thread works out what it misses (until G312); -1: the cvar
	 *             voxel.Water.Hydrology.WarmUpOnce
	 * @param SquaresPerBatch A warm-up's lattice squares a batch of descents (16 until G312); 0: spread over the workers; -1: the cvar
	 *                        voxel.Water.Hydrology.WarmUpBatchSquares
	 * @param bSingleThread The builds that wait on the calling thread alone (one worker's worth)
	 * @param TilesUnlocked 1: the tiles read the descents from a copy, without the lock; 0: under the lock (until G312); -1: the
	 *                      cvar voxel.Water.Hydrology.WarmUpTilesUnlocked
	 * @param OwnThreads Threads of the build's own beside the calling thread, in place of the task workers (any process, for the
	 *                   test); -1: the cvar voxel.Water.Hydrology.WarmUpServerThreads on a dedicated server, none elsewhere
	 */
	void SetWaitedBuildForTest(int32 Once, int32 SquaresPerBatch, bool bSingleThread, int32 TilesUnlocked = -1, int32 OwnThreads = -1);

	/** Zero the counters (the cache stays). */
	void ResetStats();

	/** Block until the worker has emptied its queue (tests). */
	void WaitForWorker();

	/** Stop the worker after the tile it is on and drop what is queued. The owner calls it before it lets go. */
	void Shutdown();

private:
	/** The bodies and the beds that reach a tile. Immutable once stored. */
	struct FTile
	{
		TArray<FVoxelWaterBody> Bodies;
		TArray<FVoxelConditioningLineRef> Beds;

		/** The lowest and highest level of the bodies (unset with none), and on a planet the tile's middle */
		double MinLevel = 0.0;
		double MaxLevel = 0.0;
		FVector Centre = FVector::ZeroVector;
	};

	struct FTileEntry
	{
		TSharedPtr<const FTile, ESPMode::ThreadSafe> Tile;
		uint64 LastUsed = 0;
	};

	/** Who works a tile out, for the counters */
	enum class EBuild : uint8 { Gather, Worker, Warm };

	/** A tile's region: its box, or on a planet the cap around it */
	FVoxelConditioningRegion RegionOfTile(const FIntPoint& Tile) const;

	/** Whether a region is one of this world's kind (a box on a heightmap world, a cap on a planet) with something in it */
	bool IsRegionOfWorld(const FVoxelConditioningRegion& Region) const;

	/**
	 * The tiles a region meets.
	 * @param Limit Stop past this many
	 * @param OutTiles The tiles (emptied first): row by row on a heightmap world
	 * @return False when there are more than the limit (OutTiles is then not the whole list)
	 */
	bool TilesOf(const FVoxelConditioningRegion& Region, int64 Limit, TArray<FIntPoint>& OutTiles) const;

	/**
	 * The tiles a region meets, one at a time: row by row on a heightmap world, in a flood's order on a planet.
	 * @param Limit Give up past this many (a planet's cap wider than that many tiles is given up before any is visited)
	 * @param Visit Called with each tile; false stops the walk
	 * @return False when Visit stopped the walk or the region meets more tiles than the limit
	 */
	bool VisitTiles(const FVoxelConditioningRegion& Region, int64 Limit, TFunctionRef<bool(const FIntPoint&)> Visit) const;

	/** @return How far a tile lies from a place (0 when the place is in the tile's region) */
	double DistanceToTile(const FIntPoint& Tile, const FVector& Place) const;

	/** The gather both interfaces share: the tiles of a region, worked out or queued by the need. */
	void Gather(const FVoxelConditioningRegion& Region, EVoxelConditioningGather Need, TArray<FVoxelWaterBody>* OutBodies, TArray<FVoxelConditioningLineRef>* OutLines);

	/** Whether every tile of a region is kept. */
	bool Holds(const FVoxelConditioningRegion& Region) const;

	/**
	 * Work tiles out here and keep them: the springs' descents first, in parallel, then each tile's region. Lock not held.
	 * @param bSpread The descents in batches small enough to spread over every worker (fewer squares a batch, down to
	 *                one; G297), rather than SquaresPerBatch a batch sharing one set of kept ground heights: a build's
	 *                wait is its slowest batch's, and a small build's few batches leave the workers idle
	 * @param OutRecord When given, how the build's time divided (G312)
	 * @param bOnce Each lake, river system and valley river piece worked out once (G312): the threads of this build claim
	 *              what they work out, and wait for what another has claimed
	 * @param WarmSquaresPerBatch Unless bSpread: the descents' squares a batch (0: SquaresPerBatch, 16)
	 * @param bTilesUnlocked The tiles read the descents the build needs from a copy taken once they are traced, without the lock (G312)
	 * @param OwnThreads With bParallel: the passes on this many threads of the build's own beside the calling thread, made for it
	 *                   (a dedicated server's, D203); 0: on the task workers
	 * @return The wall time, in milliseconds
	 */
	double BuildNow(const TArray<FIntPoint>& Tiles, EBuild Who, bool bParallel, bool bSpread = false, FVoxelHydrologyBuildRecord* OutRecord = nullptr,
		bool bOnce = false, int32 WarmSquaresPerBatch = 0, bool bTilesUnlocked = false, int32 OwnThreads = 0);

	/** Keep a waited build's record in the counters and log it (G312). Lock not held. */
	void NoteWaitedBuild(const TCHAR* What, const FVoxelHydrologyBuildRecord& Record, TConstArrayView<FIntPoint> Built);

	/** Whether a build that waits works each out once, and a warm-up's squares a batch (0: spread), now (the test's override, else the cvars) */
	bool IsWaitedOnce() const;
	bool IsWaitedTilesUnlocked() const;
	int32 WaitedTilesUnlockedForTest = -1;
	int32 GetWaitedOwnThreads() const;
	int32 WaitedOwnThreadsForTest = -1;
	int32 GetWarmSquaresPerBatch() const;
	bool bWaitedSingleThreadForTest = false;
	int32 WaitedOnceForTest = -1;
	int32 WarmSquaresPerBatchForTest = -1;

	/** Whether a lake is kept by its hollow as well (G326): the test's override, else the cvar */
	bool IsLakeByHollow() const;
	int32 LakeByHollowForTest = -1;

	/**
	 * Something a thread of a build that works each out once is working out (G312): the others that want it wait for it.
	 * Released by the store (any thread's); a thread never waits for another while it holds one.
	 */
	struct FPendingMake
	{
		FEventRef Done{ EEventMode::ManualReset };
	};
	using FPendingMap = TMap<FIntPoint, TSharedRef<FPendingMake, ESPMode::ThreadSafe>>;
	FPendingMap PendingLakes;
	FPendingMap PendingHollows;
	FPendingMap PendingSystems;
	FPendingMap PendingValleyRivers;

	/**
	 * The find of the cache's three kinds a once-only build claims: what is kept, else (on a thread of such a build) wait
	 * for the thread working it out, or claim it. Lock not held.
	 * @return The kept one, or null: the caller works it out and stores it
	 */
	template <typename RecordType>
	TSharedPtr<const RecordType> FindOrClaim(const TMap<FIntPoint, TSharedRef<const RecordType>>& Kept, FPendingMap& Pending, const FIntPoint& Key);

	/** The store of the cache's three kinds: the first stored is kept, a claim on it released. Lock not held. */
	template <typename RecordType>
	TSharedRef<const RecordType> StoreAndRelease(TMap<FIntPoint, TSharedRef<const RecordType>>& Kept, FPendingMap& Pending, const FIntPoint& Key,
		const TSharedRef<const RecordType>& Made, int64& MadeCount, int64& AgainCount);

	/** Queue a tile for the worker unless it is kept or queued, and start the worker. Lock held. @return Whether it was queued */
	bool Enqueue(const FIntPoint& Tile);

	/** The worker's loop. */
	void RunWorker();

	/** Drop the entries used longest ago when a map is over its limit. Lock held. */
	void Trim();

	FVoxelHydrologyGround Ground;
	FVoxelHydrologySettings Settings;
	double ViewDistance = 10000.0;
	double CellSize = 800.0;
	double TileSize = 51200.0;

	/** The generator's grid of the world, and a planet's tiles: the cells of a cube sphere, a tile's width about TileSize */
	FVoxelHydrologyGrid Grid;
	FVoxelCubeSphereGrid TileGrid;

	/** A planet: a tile's width at a face's middle as an angle, which bounds how far any tile's corner lies from its middle */
	double TileCapAngle = 0.0;

	mutable FCriticalSection Lock;
	uint64 UseCounter = 0;
	TMap<FIntPoint, FTileEntry> Tiles;
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>> Traces;
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologyLake>> Lakes;

	/** The lakes made, by their hollow's lowest cell (G326): each the same record as its pit's in Lakes, not a copy */
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologyHollow>> Hollows;
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologySystem>> Systems;

	/** The valley rivers' pieces, by their links' valley cells (the valleys plan's V3) */
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologySystem>> ValleyRivers;

	TArray<FIntPoint> Queue;
	TSet<FIntPoint> QueuedTiles;
	bool bWorkerRunning = false;
	bool bShutdown = false;
	UE::Tasks::FTask WorkerTask;

	/** Tiles a Ready gather did not get: announced when they arrive with a body */
	TSet<FIntPoint> ReadyMissed;
	TArray<FVoxelConditioningRegion> Announcements;
	bool bBodiesArrived = false;
	bool bWarnedTooWide = false;
	bool bStarted = false;

	/** A disc a warm-up that does not wait has gone through: asked again for a viewer that has barely moved, it is not walked again */
	struct FWarmedDisc
	{
		FVector Centre = FVector::ZeroVector;
		double Radius = 0.0;
		uint64 Epoch = 0;

		/** Every tile of the disc is kept (until tiles are dropped: Epoch): a region inside it is held */
		bool bComplete = false;
	};
	TArray<FWarmedDisc, TInlineAllocator<8>> WarmedDiscs;

	/** The discs a warm-up that waited worked out whole (the world's start, the game layer's): what Holds answers from first */
	TArray<FWarmedDisc, TInlineAllocator<8>> HeldDiscs;

	/** A planet: the discs a warm-up that does not wait asked for, which the worker has yet to go through */
	TArray<FWarmedDisc> PendingDiscs;

	/** A region RequestRegion asked for: the worker walks it (its tiles, the nearest to Place first) before the tiles queued */
	struct FRequestedRegion
	{
		FVoxelConditioningRegion Region;
		FVector Place = FVector::ZeroVector;
		int32 MaxTiles = 0;
	};
	TArray<FRequestedRegion> PendingRegions;

	/** Counts the times tiles were dropped from the cache: a disc gone through before then is gone through again */
	uint64 TrimEpoch = 0;

	FVoxelHydrologyStats Stats;
};
