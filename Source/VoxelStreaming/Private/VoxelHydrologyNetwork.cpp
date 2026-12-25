// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelHydrologyNetwork.h"
#include "VoxelStreaming.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Async/TaskGraphInterfaces.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeLock.h"
#include "Templates/UnrealTemplate.h"
#include "VoxelPolyline.h"

// Who asked: a tile worked out on the game thread inside a gather is the one cost of the hydrology a frame can feel,
// and the counter (FVoxelHydrologyStats::SyncTiles) says how many, not which query.
static TAutoConsoleVariable<int32> CVarHydrologyTraceSync(
	TEXT("voxel.Water.Hydrology.TraceSync"), 0,
	TEXT("1: log every gather that works hydrology tiles out on the game thread (its region, the tiles, the call stack: who asked). Diagnostic."),
	ECVF_Default);

// G312: a build that waits (the world's start's and the game layer's warm-ups, prepared regions) works each lake, river
// system and valley river piece out once, rather than once a thread that misses it.
static TAutoConsoleVariable<int32> CVarHydrologyWarmUpOnce(
	TEXT("voxel.Water.Hydrology.WarmUpOnce"), 1,
	TEXT("1: a build that waits (the world's start's and the game layer's warm-ups, the road warm-up's prepared regions) works each lake, river system and valley river ")
	TEXT("piece out once: the thread that misses one first works it out, and the others that want it wait for it (G312). 0: each thread works out what it misses ")
	TEXT("and the first stored is kept (until G312). The same hydrology either way. A/B."),
	ECVF_Default);

// G312: a waited build's tiles read the descents it traced from a copy, without the network's lock.
static TAutoConsoleVariable<int32> CVarHydrologyWarmUpTilesUnlocked(
	TEXT("voxel.Water.Hydrology.WarmUpTilesUnlocked"), 1,
	TEXT("1: a build that waits (warm-ups, prepared regions) has its tiles find the descents they read in a copy of those the build needs, taken once the descents ")
	TEXT("are traced, without the network's lock (G312: a block world's start took 2.9 s of the threads in 2,644 tiles' lookups under one lock). ")
	TEXT("0: every lookup under the lock (until G312). The same hydrology either way. A/B."),
	ECVF_Default);

// G312, D203: a dedicated server's builds that wait on threads of their own. A dedicated server process runs ParallelFor on
// its game thread alone, so its start's builds that wait were serial while its clients waited to join (VoxelDemo's four
// 8.4 to 8.5 s); 4 threads of their own beside it, as many as the task workers the engine gives a Windows server process
// (FWindowsPlatformMisc::NumberOfWorkerThreadsToSpawn), the user's decision (D203 (b), 2026-11-30).
static TAutoConsoleVariable<int32> CVarHydrologyWarmUpServerThreads(
	TEXT("voxel.Water.Hydrology.WarmUpServerThreads"), 4,
	TEXT("On a dedicated server process: a build that waits (the start's warm-ups, prepared regions) runs on this many threads of its own beside the calling thread, ")
	TEXT("made for the build and ended with it, instead of the task workers (a dedicated server runs ParallelFor on its game thread alone, FApp::ShouldUseThreadingForPerformance). ")
	TEXT("4 by default (D203, the user's decision); 0: as the engine runs it, the server's calling thread alone (until D203); 0 to 64. ")
	TEXT("No effect in any other process. The same hydrology at any value. Set from the start with -ini:Engine:[ConsoleVariables]:voxel.Water.Hydrology.WarmUpServerThreads=<n>."),
	ECVF_Default);

// G312: a warm-up's squares a batch of descents.
static TAutoConsoleVariable<int32> CVarHydrologyWarmUpBatchSquares(
	TEXT("voxel.Water.Hydrology.WarmUpBatchSquares"), 16,
	TEXT("A warm-up that waits traces the springs' descents this many lattice squares a batch, each batch keeping the ground heights it reads (16 until G312; 1 to 64). ")
	TEXT("0: spread over the workers, as prepared regions are (a few squares a batch when there are few, 16 when there are many). The same hydrology at any value. A/B."),
	ECVF_Default);

// G326: a lake kept by its hollow as well as by its pit, so a hollow that descents reach at two pits is made once.
static TAutoConsoleVariable<int32> CVarHydrologyLakeByHollow(
	TEXT("voxel.Water.Hydrology.LakeByHollow"), 1,
	TEXT("1: a lake made is kept by its hollow's lowest cell as well as by its pit (G326): a lake whose floods find a hollow a lake was made for takes that lake's body ")
	TEXT("instead of its fine flood, and the whole lake where its next flood would start at that lake's own lowest cell; in a build that works each out once a hollow is ")
	TEXT("claimed, so two threads make its body once. 0: each pit's lake made whole (until G326). The same lakes field for field either way. Read at each lake. A/B."),
	ECVF_Default);

// G312: a digest of what each build that waited made, logged with its record.
static TAutoConsoleVariable<int32> CVarHydrologyBuildDigest(
	TEXT("voxel.Water.Hydrology.BuildDigest"), 0,
	TEXT("1: log with each build that waited a digest of the tiles it made and of the whole cache (voxel.Water.Hydrology.Digest's), so two starts compare. Diagnostic."),
	ECVF_Default);

namespace VoxelHydrologyNetworkPrivate
{
	/** A Ready gather over more tiles than this takes what is kept and queues nothing (a far-field patch or a map tile above the near levels) */
	constexpr int64 ReadyTileLimit = 64;

	/** A Complete gather over more tiles than this is not worked out (no reader of the generated voxels asks over so wide a region) */
	constexpr int64 CompleteTileLimit = 4096;

	/** The caches' limits: over them the tiles used longest ago go, and the descents, lakes and systems are dropped whole (they are worked out again as tiles need them) */
	constexpr int32 MaxTiles = 32768;
	constexpr int32 MaxSquares = 400000;

	/** Lattice squares traced with one set of kept ground heights */
	constexpr int32 SquaresPerBatch = 16;

	/** Set on a thread while it runs a piece of a build that works each lake, system and valley river piece out once (G312) */
	thread_local bool GClaimMakes = false;

	/**
	 * The cache a waited build's tiles read through (G312): the descents the build's tiles need, copied once they are all
	 * traced and read without a lock, and the network for the rest. A descent is the same record in the copy and in the
	 * network (the first stored is kept, and never replaced), so a tile finds what it would have found there.
	 */
	class FTracedCache final : public IVoxelHydrologyCache
	{
	public:
		FTracedCache(IVoxelHydrologyCache& InNetwork, const TMap<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>>& InTraced)
			: Network(InNetwork), Traced(InTraced)
		{
		}

		virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) override
		{
			const TSharedRef<const FVoxelHydrologyTrace>* Found = Traced.Find(Square);
			return Found ? Found->ToSharedPtr() : Network.FindTrace(Square);
		}
		virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace) override { return Network.StoreTrace(Trace); }
		virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) override { return Network.FindLake(Pit); }
		virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake) override { return Network.StoreLake(Lake); }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) override { return Network.FindSystem(Mouth); }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System) override { return Network.StoreSystem(System); }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindValleyRiver(const FIntPoint& Link) override { return Network.FindValleyRiver(Link); }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreValleyRiver(const TSharedRef<const FVoxelHydrologySystem>& River) override { return Network.StoreValleyRiver(River); }
		virtual TSharedPtr<const FVoxelHydrologyHollow> FindHollow(const FIntPoint& LowestCell, bool bClaim) override { return Network.FindHollow(LowestCell, bClaim); }
		virtual void StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow) override { Network.StoreHollow(Hollow); }

	private:
		IVoxelHydrologyCache& Network;
		const TMap<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>>& Traced;
	};
}

FVoxelHydrologyNetwork::FVoxelHydrologyNetwork(const FVoxelHydrologyGround& InGround, const FVoxelHydrologySettings& InSettings, double InViewDistance)
	: Ground(InGround)
	, Settings(FVoxelHydrology::Sanitize(InSettings, InGround))
	, ViewDistance(FMath::Max(InViewDistance, 1000.0))
	, Grid(Ground, Settings)
{
	CellSize = Settings.CellVoxels * FMath::Max(Ground.VoxelSize, 1.0);
	TileSize = Settings.TileCells * CellSize;
	if (Ground.bRadial)
	{
		// A planet's tiles: as many along a face's edge as bring a tile nearest the width asked for. A tile is a region
		// the bodies are kept by, so it need not be whole cells.
		const double Quarter = UE_DOUBLE_HALF_PI * FMath::Max(Ground.PlanetRadius, 1.0);
		const int32 TilesPerEdge = FMath::Max(1, FMath::RoundToInt32(Quarter / TileSize));
		TileGrid = FVoxelCubeSphereGrid(TilesPerEdge);
		TileSize = Quarter / TilesPerEdge;
		TileCapAngle = UE_DOUBLE_HALF_PI / TilesPerEdge;
	}
}

FVoxelConditioningRegion FVoxelHydrologyNetwork::RegionOfTile(const FIntPoint& Tile) const
{
	if (Ground.bRadial)
	{
		// The cap around the tile: its middle, out to a bound on its farthest corner (a cube sphere's cell is no wider
		// than at a face's middle, and a corner lies half a cell along each of the tile's two middle lines).
		return FVoxelConditioningRegion::OfCap(TileGrid.CellCentreDirection(Tile), TileCapAngle);
	}
	return FVoxelConditioningRegion::OfBox(FBox2D(FVector2D(Tile.X * TileSize, Tile.Y * TileSize), FVector2D((Tile.X + 1) * TileSize, (Tile.Y + 1) * TileSize)));
}

bool FVoxelHydrologyNetwork::IsRegionOfWorld(const FVoxelConditioningRegion& Region) const
{
	return !Region.bEverywhere && Region.bCap == Ground.bRadial && (Region.bCap || Region.Box.bIsValid);
}

bool FVoxelHydrologyNetwork::VisitTiles(const FVoxelConditioningRegion& Region, int64 Limit, TFunctionRef<bool(const FIntPoint&)> Visit) const
{
	if (Ground.bRadial)
	{
		// More tiles than the limit, without counting them: a tile is no larger than a square of its width at a face's
		// middle, so a cap holds at least its own area over that. (A reader that takes what is at hand asks over caps
		// of any size, thousands of times at a world's start: this must cost nothing for a wide one.)
		const double Angle = FMath::Clamp(Region.AngularRadius, 0.0, UE_DOUBLE_PI);
		if (UE_DOUBLE_TWO_PI * (1.0 - FMath::Cos(Angle)) > static_cast<double>(Limit) * TileCapAngle * TileCapAngle)
		{
			return false;
		}
		// The tiles whose caps meet the cap: a flood through the side neighbours from the tile the cap's middle lies in.
		// (A tile's cap holds the tile, so the tiles that meet a cap are joined through their sides.)
		const double MinDot = FMath::Cos(FMath::Min(Angle + TileCapAngle, UE_DOUBLE_PI));
		static const int32 StepX[4] = { 1, -1, 0, 0 };
		static const int32 StepY[4] = { 0, 0, 1, -1 };
		TSet<FIntPoint> Visited;
		TArray<FIntPoint, TInlineAllocator<64>> Found;
		const FIntPoint Start = TileGrid.CellOfDirection(Region.Direction);
		Visited.Add(Start);
		Found.Add(Start);
		for (int32 Head = 0; Head < Found.Num(); ++Head)
		{
			if (Found.Num() > Limit || !Visit(Found[Head]))
			{
				return false;
			}
			const FIntPoint Tile = Found[Head];
			for (int32 Step = 0; Step < 4; ++Step)
			{
				FIntPoint Next;
				if (!TileGrid.GetAdjacentCell(Tile, StepX[Step], StepY[Step], Next))
				{
					continue;
				}
				bool bAlready = false;
				Visited.Add(Next, &bAlready);
				if (!bAlready && FVector::DotProduct(TileGrid.CellCentreDirection(Next), Region.Direction) >= MinDot)
				{
					Found.Add(Next);
				}
			}
		}
		return true;
	}
	const FIntRect Rect(
		FMath::FloorToInt32(Region.Box.Min.X / TileSize), FMath::FloorToInt32(Region.Box.Min.Y / TileSize),
		FMath::FloorToInt32(Region.Box.Max.X / TileSize) + 1, FMath::FloorToInt32(Region.Box.Max.Y / TileSize) + 1);
	if (static_cast<int64>(Rect.Width()) * Rect.Height() > Limit)
	{
		return false;
	}
	for (int32 Y = Rect.Min.Y; Y < Rect.Max.Y; ++Y)
	{
		for (int32 X = Rect.Min.X; X < Rect.Max.X; ++X)
		{
			if (!Visit(FIntPoint(X, Y)))
			{
				return false;
			}
		}
	}
	return true;
}

bool FVoxelHydrologyNetwork::TilesOf(const FVoxelConditioningRegion& Region, int64 Limit, TArray<FIntPoint>& OutTiles) const
{
	OutTiles.Reset();
	return VisitTiles(Region, Limit, [&OutTiles](const FIntPoint& Tile)
	{
		OutTiles.Add(Tile);
		return true;
	});
}

double FVoxelHydrologyNetwork::DistanceToTile(const FIntPoint& Tile, const FVector& Place) const
{
	const FVoxelConditioningRegion Region = RegionOfTile(Tile);
	if (Region.bCap)
	{
		return Ground.PlanetRadius * FMath::Max(0.0, FVoxelPolylineBounds::AngleBetween(Region.Direction, Place) - Region.AngularRadius);
	}
	return FMath::Sqrt(Region.Box.ComputeSquaredDistanceToPoint(FVector2D(Place.X, Place.Y)));
}

FVector FVoxelHydrologyNetwork::GetPlaceOf(const FVector& WorldPosition) const
{
	return Ground.bRadial
		? (WorldPosition - Ground.PlanetCenter).GetSafeNormal(UE_DOUBLE_SMALL_NUMBER, FVector::UpVector)
		: FVector(WorldPosition.X, WorldPosition.Y, 0.0);
}

FVoxelConditioningRegion FVoxelHydrologyNetwork::GetRegionAround(const FVector& Place, double Radius) const
{
	if (Ground.bRadial)
	{
		return FVoxelConditioningRegion::OfCap(Place, FMath::Min(Radius / FMath::Max(Ground.PlanetRadius, 1.0), UE_DOUBLE_PI));
	}
	const FVector2D Centre(Place.X, Place.Y);
	return FVoxelConditioningRegion::OfBox(FBox2D(Centre - FVector2D(Radius, Radius), Centre + FVector2D(Radius, Radius)));
}

double FVoxelHydrologyNetwork::GetWarmUpRadius() const
{
	return Settings.WarmUpViewDistances * ViewDistance + TileSize;
}

double FVoxelHydrologyNetwork::GetFarRadius() const
{
	// What draws far away: the far field's beds, the lakes out to where they are drawn, and in a world with valleys the
	// valley rivers out to theirs.
	const double Far = FMath::Max3(static_cast<double>(Settings.FarViewDistances) * ViewDistance, GetWarmUpRadius(), static_cast<double>(Settings.LakeDrawDistance));
	return Ground.Valleys.IsValid() ? FMath::Max(Far, static_cast<double>(Settings.ValleyRiverDrawDistance)) : Far;
}

// ==================== The generator's cache ====================

TSharedPtr<const FVoxelHydrologyTrace> FVoxelHydrologyNetwork::FindTrace(const FIntPoint& Square)
{
	FScopeLock Scope(&Lock);
	const TSharedRef<const FVoxelHydrologyTrace>* Found = Traces.Find(Square);
	return Found ? Found->ToSharedPtr() : nullptr;
}

TSharedRef<const FVoxelHydrologyTrace> FVoxelHydrologyNetwork::StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace)
{
	FScopeLock Scope(&Lock);
	if (const TSharedRef<const FVoxelHydrologyTrace>* Found = Traces.Find(Trace->Square))
	{
		++Stats.TracesAgain;
		return *Found;
	}
	++Stats.TracesMade;
	return Traces.Add(Trace->Square, Trace);
}

template <typename RecordType>
TSharedPtr<const RecordType> FVoxelHydrologyNetwork::FindOrClaim(const TMap<FIntPoint, TSharedRef<const RecordType>>& Kept, FPendingMap& Pending, const FIntPoint& Key)
{
	TSharedPtr<FPendingMake, ESPMode::ThreadSafe> WaitFor;
	{
		FScopeLock Scope(&Lock);
		if (const TSharedRef<const RecordType>* Found = Kept.Find(Key))
		{
			return Found->ToSharedPtr();
		}
		if (!VoxelHydrologyNetworkPrivate::GClaimMakes)
		{
			return nullptr; // as until G312: the caller works it out, and the first stored is kept
		}
		if (const TSharedRef<FPendingMake, ESPMode::ThreadSafe>* Claimed = Pending.Find(Key))
		{
			WaitFor = Claimed->ToSharedPtr();
		}
		else
		{
			// Ours to work out: the others that want it wait for its store. Working a system or a valley river piece out
			// reads nothing kept here, nor does a lake's body: a thread holding a claim on one of those never waits. A
			// lake's floods may wait for a hollow's claim (G326, MakeLake) while its pit's claim is held, and the hollow's
			// holder is making a body, which waits for nothing: no thread waits on a thread that waits.
			Pending.Add(Key, MakeShared<FPendingMake, ESPMode::ThreadSafe>());
			return nullptr;
		}
	}
	const double Start = FPlatformTime::Seconds();
	WaitFor->Done->Wait();
	FScopeLock Scope(&Lock);
	++Stats.MakeWaits;
	Stats.MakeWaitMs += (FPlatformTime::Seconds() - Start) * 1000.0;
	const TSharedRef<const RecordType>* Found = Kept.Find(Key);
	return Found ? Found->ToSharedPtr() : nullptr; // dropped by a trim meanwhile: the caller works it out again
}

template <typename RecordType>
TSharedRef<const RecordType> FVoxelHydrologyNetwork::StoreAndRelease(TMap<FIntPoint, TSharedRef<const RecordType>>& Kept, FPendingMap& Pending, const FIntPoint& Key,
	const TSharedRef<const RecordType>& Made, int64& MadeCount, int64& AgainCount)
{
	FScopeLock Scope(&Lock);
	if (TSharedRef<FPendingMake, ESPMode::ThreadSafe>* Claimed = Pending.Find(Key))
	{
		(*Claimed)->Done->Trigger();
		Pending.Remove(Key);
	}
	if (const TSharedRef<const RecordType>* Found = Kept.Find(Key))
	{
		// Worked out twice (two threads, or a gather and the worker): the same record, the first stored is the one kept.
		++AgainCount;
		return *Found;
	}
	++MadeCount;
	return Kept.Add(Key, Made);
}

TArray<TSharedRef<const FVoxelHydrologyLake>> FVoxelHydrologyNetwork::GetLakes() const
{
	TArray<TSharedRef<const FVoxelHydrologyLake>> Out;
	FScopeLock Scope(&Lock);
	Out.Reserve(Lakes.Num());
	for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologyLake>>& Entry : Lakes)
	{
		Out.Add(Entry.Value);
	}
	return Out;
}

TSharedPtr<const FVoxelHydrologyLake> FVoxelHydrologyNetwork::FindLake(const FIntPoint& Pit)
{
	return FindOrClaim(Lakes, PendingLakes, Pit);
}

TSharedRef<const FVoxelHydrologyLake> FVoxelHydrologyNetwork::StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake)
{
	return StoreAndRelease(Lakes, PendingLakes, Lake->Pit, Lake, Stats.LakesMade, Stats.LakesAgain);
}

bool FVoxelHydrologyNetwork::IsLakeByHollow() const
{
	return LakeByHollowForTest >= 0 ? LakeByHollowForTest != 0 : CVarHydrologyLakeByHollow.GetValueOnAnyThread() != 0;
}

void FVoxelHydrologyNetwork::SetLakeByHollowForTest(int32 Value)
{
	LakeByHollowForTest = Value;
}

void FVoxelHydrologyNetwork::SetClaimingThreadForTest(bool bClaim)
{
	VoxelHydrologyNetworkPrivate::GClaimMakes = bClaim;
}

TSharedPtr<const FVoxelHydrologyHollow> FVoxelHydrologyNetwork::FindHollow(const FIntPoint& LowestCell, bool bClaim)
{
	if (!IsLakeByHollow())
	{
		return nullptr; // as until G326: each pit's lake made whole
	}
	if (bClaim)
	{
		// Claimed as a lake is by its pit (G312's claims): the body is made once in a build that works each out once.
		return FindOrClaim(Hollows, PendingHollows, LowestCell);
	}
	FScopeLock Scope(&Lock);
	const TSharedRef<const FVoxelHydrologyHollow>* Found = Hollows.Find(LowestCell);
	return Found ? Found->ToSharedPtr() : nullptr;
}

void FVoxelHydrologyNetwork::StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow)
{
	if (!Hollow->Lake.IsValid())
	{
		return;
	}
	const FIntPoint Key = Hollow->Lake->LowestCell;
	FScopeLock Scope(&Lock);
	if (TSharedRef<FPendingMake, ESPMode::ThreadSafe>* Claimed = PendingHollows.Find(Key))
	{
		(*Claimed)->Done->Trigger();
		PendingHollows.Remove(Key);
	}
	if (!IsLakeByHollow())
	{
		return;
	}
	if (const TSharedRef<const FVoxelHydrologyHollow>* Found = Hollows.Find(Key))
	{
		// Made twice (two threads outside a build that works each out once, or a gather and the worker): the first kept.
		// A different hollow with the same lowest cell is not counted: its lake is its own.
		Stats.HollowsAgain += FVoxelHydrology::IsSameHollow(*(*Found)->Lake, *Hollow->Lake) ? 1 : 0;
		return;
	}
	++Stats.HollowsMade;
	Hollows.Add(Key, Hollow);
}

TSharedPtr<const FVoxelHydrologySystem> FVoxelHydrologyNetwork::FindSystem(const FIntPoint& Mouth)
{
	return FindOrClaim(Systems, PendingSystems, Mouth);
}

TSharedRef<const FVoxelHydrologySystem> FVoxelHydrologyNetwork::StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System)
{
	return StoreAndRelease(Systems, PendingSystems, System->Mouth, System, Stats.SystemsMade, Stats.SystemsAgain);
}

TSharedPtr<const FVoxelHydrologySystem> FVoxelHydrologyNetwork::FindValleyRiver(const FIntPoint& Link)
{
	return FindOrClaim(ValleyRivers, PendingValleyRivers, Link);
}

TSharedRef<const FVoxelHydrologySystem> FVoxelHydrologyNetwork::StoreValleyRiver(const TSharedRef<const FVoxelHydrologySystem>& River)
{
	// A valley river piece is kept by its link, which is its Mouth (BuildValleyRiver).
	return StoreAndRelease(ValleyRivers, PendingValleyRivers, River->Mouth, River, Stats.ValleyRiversMade, Stats.ValleyRiversAgain);
}

// ==================== Working tiles out ====================

double FVoxelHydrologyNetwork::BuildNow(const TArray<FIntPoint>& InTiles, EBuild Who, bool bParallel, bool bSpread, FVoxelHydrologyBuildRecord* OutRecord,
	bool bOnce, int32 WarmSquaresPerBatch, bool bTilesUnlocked, int32 OwnThreads)
{
	using namespace VoxelHydrologyNetworkPrivate;
	if (InTiles.Num() == 0)
	{
		return 0.0;
	}
	const double Start = FPlatformTime::Seconds();
	const EParallelForFlags Flags = bParallel ? EParallelForFlags::None : EParallelForFlags::ForceSingleThread;
	// The two passes run on the task workers (ParallelFor), or on threads of the build's own (a dedicated server's, D203):
	// each thread takes the next index until none is left, the calling thread among them.
	const int32 ExtraThreads = bParallel ? FMath::Max(OwnThreads, 0) : 0;
	const auto RunAll = [ExtraThreads](int32 Num, TFunctionRef<void(int32)> Body, EParallelForFlags RunFlags)
	{
		if (ExtraThreads == 0 || Num <= 1)
		{
			ParallelFor(Num, Body, RunFlags);
			return;
		}
		std::atomic<int32> Next{ 0 };
		const auto Loop = [&Next, Num, &Body]()
		{
			for (int32 Index = Next.fetch_add(1); Index < Num; Index = Next.fetch_add(1))
			{
				Body(Index);
			}
		};
		TArray<TFuture<void>> Threads;
		for (int32 Thread = 0; Thread < FMath::Min(ExtraThreads, Num - 1); ++Thread)
		{
			Threads.Add(Async(EAsyncExecution::Thread, [&Loop]() { Loop(); }));
		}
		Loop();
		for (TFuture<void>& Thread : Threads)
		{
			Thread.Wait();
		}
	};
	// The counters before the build: the record's lakes, systems and waits are what moved during it.
	FVoxelHydrologyStats Before;
	if (OutRecord)
	{
		FScopeLock Scope(&Lock);
		Before = Stats;
	}

	// The descents first: every lattice square the tiles depend on that is not kept, each traced once, in batches that
	// share the ground heights they read. The tiles' regions then find them all kept.
	TArray<FIntPoint> Squares;
	TSet<FIntPoint> Seen;
	{
		TArray<FIntPoint> OfTile;
		for (const FIntPoint& Tile : InTiles)
		{
			FVoxelHydrology::GetSquaresFor(Settings, Ground, RegionOfTile(Tile), OfTile);
			FScopeLock Scope(&Lock);
			for (const FIntPoint& Square : OfTile)
			{
				bool bAlready = false;
				Seen.Add(Square, &bAlready);
				if (!bAlready && !Traces.Contains(Square))
				{
					Squares.Add(Square);
				}
			}
		}
	}
	const int32 Workers = FMath::Max(FTaskGraphInterface::Get().GetNumWorkerThreads(), 1);
	const int32 PerBatch = bSpread && bParallel
		? FMath::Clamp(Squares.Num() / (4 * Workers), 1, static_cast<int32>(SquaresPerBatch))
		: (WarmSquaresPerBatch > 0 ? WarmSquaresPerBatch : SquaresPerBatch);
	const int32 NumBatches = FMath::DivideAndRoundUp(Squares.Num(), PerBatch);

	// What each batch cost, for the record (G312): its wall time, its slowest descent, the ground heights it read.
	struct FBatchCost
	{
		double Ms = 0.0;
		double SlowestMs = 0.0;
		FIntPoint SlowestSquare = FIntPoint::ZeroValue;
		int64 Samples = 0;
		FVoxelHydrologyLakeCost Lakes;
	};
	TArray<FBatchCost> BatchCosts;
	BatchCosts.SetNum(NumBatches);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_BuildDescents);
		RunAll(NumBatches, [this, &Squares, PerBatch, &BatchCosts, bOnce](int32 Batch)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_DescentBatch);
			TGuardValue<bool> Claim(GClaimMakes, bOnce);
			FBatchCost& Cost = BatchCosts[Batch];
			const double BatchStart = FPlatformTime::Seconds();
			FVoxelHydrologyHeights Heights(Ground, Settings);
			const int32 End = FMath::Min((Batch + 1) * PerBatch, Squares.Num());
			for (int32 Index = Batch * PerBatch; Index < End; ++Index)
			{
				const double SquareStart = FPlatformTime::Seconds();
				StoreTrace(FVoxelHydrology::TraceSpring(Settings, Heights, Squares[Index], this));
				const double SquareMs = (FPlatformTime::Seconds() - SquareStart) * 1000.0;
				if (SquareMs > Cost.SlowestMs)
				{
					Cost.SlowestMs = SquareMs;
					Cost.SlowestSquare = Squares[Index];
				}
			}
			Cost.Samples = Heights.GetNumSamples();
			Cost.Lakes = Heights.GetLakeCost();
			Cost.Ms = (FPlatformTime::Seconds() - BatchStart) * 1000.0;
		}, Flags);
	}
	const double DescentsEnd = FPlatformTime::Seconds();

	// The descents every tile reads, copied once they are traced: the tiles then find them without the lock.
	TMap<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>> Traced;
	if (bTilesUnlocked)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_CopyTraced);
		Traced.Reserve(Seen.Num());
		FScopeLock Scope(&Lock);
		for (const FIntPoint& Square : Seen)
		{
			if (const TSharedRef<const FVoxelHydrologyTrace>* Found = Traces.Find(Square))
			{
				Traced.Add(Square, *Found);
			}
		}
	}
	FTracedCache TracedCache(*this, Traced);
	IVoxelHydrologyCache* TileCache = bTilesUnlocked ? static_cast<IVoxelHydrologyCache*>(&TracedCache) : static_cast<IVoxelHydrologyCache*>(this);

	TArray<TSharedPtr<FTile, ESPMode::ThreadSafe>> Made;
	Made.SetNum(InTiles.Num());
	struct FTileCost
	{
		double Ms = 0.0;
		int32 SystemsBuilt = 0;
		int64 Samples = 0;
	};
	TArray<FTileCost> TileCosts;
	TileCosts.SetNum(InTiles.Num());
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_BuildTiles);
	RunAll(InTiles.Num(), [this, &InTiles, &Made, &TileCosts, bOnce, TileCache](int32 Index)
	{
		TGuardValue<bool> Claim(GClaimMakes, bOnce);
		const double TileStart = FPlatformTime::Seconds();
		const FVoxelConditioningRegion Box = RegionOfTile(InTiles[Index]);
		FVoxelHydrologyRegion Region;
		FVoxelHydrology::BuildRegion(Settings, Ground, Box, TileCache, Region);
		TileCosts[Index].SystemsBuilt = Region.NumSystemsBuilt;
		TileCosts[Index].Samples = Region.NumSamples;
		TSharedPtr<FTile, ESPMode::ThreadSafe> Tile = MakeShared<FTile, ESPMode::ThreadSafe>();
		for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
		{
			Tile->Bodies.Add(Lake->Body);
		}
		for (const TSharedRef<const FVoxelHydrologySystem>& System : Region.Systems)
		{
			for (const FVoxelHydrologyReach& Reach : System->Reaches)
			{
				if (FVoxelHydrology::MeetsRegion(Reach.Body, Box, Ground))
				{
					Tile->Bodies.Add(Reach.Body);
				}
				if (Reach.Bed.IsValid() && FVoxelHydrology::MeetsRegion(*Reach.Bed, Box, Ground))
				{
					Tile->Beds.Add(Reach.Bed.ToSharedRef());
				}
			}
		}
		// The bodies' levels as one range, and the tile's middle: what a reader of the range alone takes (GetLevelRangeAtHandOnSphere).
		for (int32 Body = 0; Body < Tile->Bodies.Num(); ++Body)
		{
			const FVoxelWaterBody& Record = Tile->Bodies[Body];
			const double Low = Record.Reach.IsValid() ? Record.Reach->GetMinLevel() : Record.Level;
			const double High = Record.Reach.IsValid() ? Record.Reach->GetMaxLevel() : Record.Level;
			Tile->MinLevel = Body == 0 ? Low : FMath::Min(Tile->MinLevel, Low);
			Tile->MaxLevel = Body == 0 ? High : FMath::Max(Tile->MaxLevel, High);
		}
		if (Box.bCap)
		{
			Tile->Centre = Box.Direction;
		}
		Made[Index] = MoveTemp(Tile);
		TileCosts[Index].Ms = (FPlatformTime::Seconds() - TileStart) * 1000.0;
	}, (bParallel && InTiles.Num() > 1) ? EParallelForFlags::None : EParallelForFlags::ForceSingleThread);
	const double End = FPlatformTime::Seconds();
	const double Ms = (End - Start) * 1000.0;

	if (OutRecord)
	{
		FVoxelHydrologyBuildRecord& Record = *OutRecord;
		Record = FVoxelHydrologyBuildRecord();
		Record.Tiles = InTiles.Num();
		Record.Squares = Squares.Num();
		Record.Batches = NumBatches;
		Record.SquaresPerBatch = PerBatch;
		Record.bOnce = bOnce;
		Record.bTilesUnlocked = bTilesUnlocked;
		// The threads the passes ran on: ParallelFor runs on the calling thread alone where the engine does not thread for
		// performance (a dedicated server process: FApp::ShouldUseThreadingForPerformance), whatever the workers.
		Record.Workers = !bParallel ? 0 : (ExtraThreads > 0 ? ExtraThreads + 1 : (FApp::ShouldUseThreadingForPerformance() ? Workers : 0));
		Record.OwnThreads = ExtraThreads;
		Record.WallMs = Ms;
		Record.DescentsMs = (DescentsEnd - Start) * 1000.0;
		for (const FBatchCost& Cost : BatchCosts)
		{
			Record.SlowestBatchMs = FMath::Max(Record.SlowestBatchMs, Cost.Ms);
			if (Cost.SlowestMs > Record.SlowestDescentMs)
			{
				Record.SlowestDescentMs = Cost.SlowestMs;
				Record.SlowestSquare = Cost.SlowestSquare;
			}
			Record.DescentThreadMs += Cost.Ms;
			Record.GroundSamples += Cost.Samples;
			Record.MostKeptHeights = FMath::Max(Record.MostKeptHeights, Cost.Samples);
			Record.LakeCost.Add(Cost.Lakes);
		}
		Record.TilesMs = (End - DescentsEnd) * 1000.0;
		for (const FTileCost& Cost : TileCosts)
		{
			Record.TileThreadMs += Cost.Ms;
			Record.SlowestTileMs = FMath::Max(Record.SlowestTileMs, Cost.Ms);
			Record.SystemsBuilt += Cost.SystemsBuilt;
			Record.TileGroundSamples += Cost.Samples;
		}
		FScopeLock Scope(&Lock);
		Record.LakesMade = Stats.LakesMade - Before.LakesMade;
		Record.LakesAgain = Stats.LakesAgain - Before.LakesAgain;
		Record.SystemsMade = Stats.SystemsMade - Before.SystemsMade;
		Record.SystemsAgain = Stats.SystemsAgain - Before.SystemsAgain;
		Record.ValleyRiversMade = Stats.ValleyRiversMade - Before.ValleyRiversMade;
		Record.ValleyRiversAgain = Stats.ValleyRiversAgain - Before.ValleyRiversAgain;
		Record.HollowsMade = Stats.HollowsMade - Before.HollowsMade;
		Record.HollowsAgain = Stats.HollowsAgain - Before.HollowsAgain;
		Record.Waits = Stats.MakeWaits - Before.MakeWaits;
		Record.WaitMs = Stats.MakeWaitMs - Before.MakeWaitMs;
	}

	FScopeLock Scope(&Lock);
	const bool bGameThread = IsInGameThread();
	switch (Who)
	{
	case EBuild::Gather:
		if (bGameThread && bStarted)
		{
			Stats.SyncTiles += InTiles.Num();
			Stats.SyncMs += Ms;
			Stats.WorstSyncMs = FMath::Max(Stats.WorstSyncMs, Ms);
		}
		else if (bGameThread)
		{
			Stats.StartSyncTiles += InTiles.Num();
			Stats.StartSyncMs += Ms;
		}
		else
		{
			Stats.OffThreadTiles += InTiles.Num();
			Stats.OffThreadMs += Ms;
		}
		break;
	case EBuild::Worker:
		Stats.WorkerTiles += InTiles.Num();
		Stats.WorkerMs += Ms;
		break;
	case EBuild::Warm:
		Stats.WarmTiles += InTiles.Num();
		Stats.WarmMs += Ms;
		break;
	}
	for (int32 Index = 0; Index < InTiles.Num(); ++Index)
	{
		const FIntPoint& Key = InTiles[Index];
		const bool bMissed = ReadyMissed.Remove(Key) > 0;
		if (FTileEntry* Existing = Tiles.Find(Key))
		{
			// Worked out twice (the worker and a gather at once): the same tile, the first is the one kept.
			Existing->LastUsed = ++UseCounter;
			continue;
		}
		const bool bHasBody = Made[Index]->Bodies.Num() > 0 || Made[Index]->Beds.Num() > 0;
		FTileEntry Entry;
		Entry.Tile = Made[Index];
		Entry.LastUsed = ++UseCounter;
		Tiles.Add(Key, MoveTemp(Entry));
		if (bHasBody)
		{
			bBodiesArrived = true;
			if (bMissed)
			{
				Announcements.Add(RegionOfTile(Key));
				++Stats.Announced;
			}
		}
	}
	Trim();
	return Ms;
}

void FVoxelHydrologyNetwork::Trim()
{
	using namespace VoxelHydrologyNetworkPrivate;
	if (Tiles.Num() > MaxTiles)
	{
		TArray<uint64> Used;
		Used.Reserve(Tiles.Num());
		for (const TPair<FIntPoint, FTileEntry>& Entry : Tiles)
		{
			Used.Add(Entry.Value.LastUsed);
		}
		Used.Sort();
		const uint64 Median = Used[Used.Num() / 2];
		for (auto It = Tiles.CreateIterator(); It; ++It)
		{
			if (It->Value.LastUsed < Median)
			{
				It.RemoveCurrent();
			}
		}
		++TrimEpoch;
	}
	if (Traces.Num() > MaxSquares)
	{
		// What a tile is worked out from, not what a gather reads: dropped whole, and worked out again around the next
		// tile that needs it (the same descents, the same bodies).
		Traces.Reset();
		Lakes.Reset();
		Hollows.Reset();
		Systems.Reset();
		ValleyRivers.Reset();
	}
}

bool FVoxelHydrologyNetwork::Enqueue(const FIntPoint& Tile)
{
	if (bShutdown || Tiles.Contains(Tile) || QueuedTiles.Contains(Tile))
	{
		return false;
	}
	Queue.Add(Tile);
	QueuedTiles.Add(Tile);
	if (!bWorkerRunning)
	{
		bWorkerRunning = true;
		WorkerTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self = AsShared()]() { Self->RunWorker(); }, UE::Tasks::ETaskPriority::BackgroundNormal);
	}
	return true;
}

void FVoxelHydrologyNetwork::RunWorker()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_Hydrology);
	for (;;)
	{
		TArray<FIntPoint> One;
		FWarmedDisc Disc;
		bool bDisc = false;
		{
			FScopeLock Scope(&Lock);
			if (!bShutdown && PendingDiscs.Num() > 0)
			{
				Disc = PendingDiscs[0];
				PendingDiscs.RemoveAt(0, EAllowShrinking::No);
				bDisc = true;
			}
		}
		if (bDisc)
		{
			// A planet's disc a warm-up asked for: its tiles that are neither kept nor queued, the nearest first, after
			// what is queued already.
			TArray<TPair<double, FIntPoint>> Near;
			VisitTiles(GetRegionAround(Disc.Centre, Disc.Radius), TNumericLimits<int32>::Max(), [&](const FIntPoint& Key)
			{
				const double Distance = DistanceToTile(Key, Disc.Centre);
				if (Distance <= Disc.Radius)
				{
					Near.Emplace(Distance, Key);
				}
				return true;
			});
			Near.Sort([](const TPair<double, FIntPoint>& A, const TPair<double, FIntPoint>& B)
			{
				return A.Key != B.Key ? A.Key < B.Key : (A.Value.X != B.Value.X ? A.Value.X < B.Value.X : A.Value.Y < B.Value.Y);
			});
			FScopeLock Scope(&Lock);
			for (const TPair<double, FIntPoint>& Entry : Near)
			{
				if (FTileEntry* Kept = Tiles.Find(Entry.Value))
				{
					Kept->LastUsed = ++UseCounter; // a tile near a viewer is not the one to drop
				}
				else if (!bShutdown && !QueuedTiles.Contains(Entry.Value))
				{
					Queue.Add(Entry.Value);
					QueuedTiles.Add(Entry.Value);
				}
			}
			continue;
		}
		FRequestedRegion Requested;
		bool bRequested = false;
		{
			FScopeLock Scope(&Lock);
			if (!bShutdown && PendingRegions.Num() > 0)
			{
				Requested = PendingRegions[0];
				PendingRegions.RemoveAt(0, EAllowShrinking::No);
				bRequested = true;
			}
		}
		if (bRequested)
		{
			// A region RequestRegion asked for (G232): its tiles that are neither kept nor queued, the nearest to its place
			// first, after what is queued already.
			TArray<TPair<double, FIntPoint>> Near;
			VisitTiles(Requested.Region, TNumericLimits<int32>::Max(), [&](const FIntPoint& Key)
			{
				Near.Emplace(DistanceToTile(Key, Requested.Place), Key);
				return true;
			});
			Near.Sort([](const TPair<double, FIntPoint>& A, const TPair<double, FIntPoint>& B)
			{
				return A.Key != B.Key ? A.Key < B.Key : (A.Value.X != B.Value.X ? A.Value.X < B.Value.X : A.Value.Y < B.Value.Y);
			});
			FScopeLock Scope(&Lock);
			int32 Count = 0;
			for (const TPair<double, FIntPoint>& Entry : Near)
			{
				if (Count >= Requested.MaxTiles)
				{
					break;
				}
				Count += Enqueue(Entry.Value) ? 1 : 0;
			}
			Stats.RequestedTiles += Count;
			continue;
		}
		{
			FScopeLock Scope(&Lock);
			if ((PendingDiscs.Num() > 0 || PendingRegions.Num() > 0) && !bShutdown)
			{
				continue; // a disc or a region was asked for meanwhile
			}
			if (bShutdown || Queue.Num() == 0)
			{
				bWorkerRunning = false;
				// Nothing waits: every disc a warm-up went through is whole.
				for (FWarmedDisc& Warmed : WarmedDiscs)
				{
					Warmed.bComplete = true;
				}
				return;
			}
			const FIntPoint Tile = Queue[0];
			Queue.RemoveAt(0, EAllowShrinking::No);
			QueuedTiles.Remove(Tile);
			if (Tiles.Contains(Tile))
			{
				continue; // a gather worked it out while it waited
			}
			One.Add(Tile);
		}
		BuildNow(One, EBuild::Worker, /*bParallel=*/false);
	}
}

// ==================== The gathers ====================

void FVoxelHydrologyNetwork::Gather(const FVoxelConditioningRegion& Region, EVoxelConditioningGather Need, TArray<FVoxelWaterBody>* OutBodies, TArray<FVoxelConditioningLineRef>* OutLines)
{
	using namespace VoxelHydrologyNetworkPrivate;
	if (!IsRegionOfWorld(Region))
	{
		return;
	}
	const bool bReady = Need == EVoxelConditioningGather::Ready;
	TArray<FIntPoint> Keys;
	const bool bTooWide = !TilesOf(Region, bReady ? ReadyTileLimit : CompleteTileLimit, Keys);
	TArray<TSharedPtr<const FTile, ESPMode::ThreadSafe>, TInlineAllocator<4>> Found;
	TArray<FIntPoint> Missing;
	const auto Collect = [&]()
	{
		// Lock held: the kept tiles of the region, and the ones that are not kept.
		Found.Reset();
		Missing.Reset();
		for (const FIntPoint& Key : Keys)
		{
			if (FTileEntry* Entry = Tiles.Find(Key))
			{
				Entry->LastUsed = ++UseCounter;
				Found.Add(Entry->Tile);
			}
			else
			{
				Missing.Add(Key);
			}
		}
	};
	bool bWarn = false;
	{
		FScopeLock Scope(&Lock);
		++(bReady ? Stats.ReadyGathers : Stats.CompleteGathers);
		if (bTooWide)
		{
			// What is at hand over the region, and nothing queued or worked out. The bodies are told from the region's
			// below, each by its own footprint.
			++(bReady ? Stats.ReadyTooWide : Stats.CompleteTooWide);
			bWarn = !bReady && !bWarnedTooWide;
			bWarnedTooWide |= bWarn;
			if (Region.bCap)
			{
				// The kept tiles whose caps meet the cap, each by its middle.
				const double MinDot = FMath::Cos(FMath::Min(Region.AngularRadius + TileCapAngle, UE_DOUBLE_PI));
				for (TPair<FIntPoint, FTileEntry>& Entry : Tiles)
				{
					if (FVector::DotProduct(Entry.Value.Tile->Centre, Region.Direction) >= MinDot)
					{
						Found.Add(Entry.Value.Tile);
					}
				}
			}
			else
			{
				const FIntRect Rect(
					FMath::FloorToInt32(Region.Box.Min.X / TileSize), FMath::FloorToInt32(Region.Box.Min.Y / TileSize),
					FMath::FloorToInt32(Region.Box.Max.X / TileSize) + 1, FMath::FloorToInt32(Region.Box.Max.Y / TileSize) + 1);
				for (TPair<FIntPoint, FTileEntry>& Entry : Tiles)
				{
					if (Entry.Key.X >= Rect.Min.X && Entry.Key.X < Rect.Max.X && Entry.Key.Y >= Rect.Min.Y && Entry.Key.Y < Rect.Max.Y)
					{
						Found.Add(Entry.Value.Tile);
					}
				}
			}
		}
		else
		{
			Collect();
			if (bReady)
			{
				for (const FIntPoint& Key : Missing)
				{
					bool bAlready = false;
					ReadyMissed.Add(Key, &bAlready);
					Stats.ReadyMisses += bAlready ? 0 : 1;
					Enqueue(Key);
				}
				Missing.Reset();
			}
		}
	}
	if (bWarn && Region.bCap)
	{
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("Hydrology: a complete gather over a cap of %.2f degrees, more than %lld tiles, is too wide to work out: it gets the bodies at hand. A reader of the generated voxels gathers over a chunk or a few; ask with Ready over a region this wide."),
			FMath::RadiansToDegrees(Region.AngularRadius), CompleteTileLimit);
	}
	else if (bWarn)
	{
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("Hydrology: a complete gather over (%.0f, %.0f)-(%.0f, %.0f), more than %lld tiles, is too wide to work out: it gets the bodies at hand. A reader of the generated voxels gathers over a chunk or a few; ask with Ready over a region this wide."),
			Region.Box.Min.X, Region.Box.Min.Y, Region.Box.Max.X, Region.Box.Max.Y, CompleteTileLimit);
	}

	// A chunk's voxels are generated once: a tile the network does not hold is worked out then and there.
	if (Missing.Num() > 0)
	{
		const TArray<FIntPoint> ToBuild = Missing;
		// On the game thread in parallel, since the frame waits; a worker's gather (the POI layer's placement and road
		// searches) takes its own time and leaves the task threads to the world's streaming.
		const double Ms = BuildNow(ToBuild, EBuild::Gather, /*bParallel=*/IsInGameThread());
		if (IsInGameThread() && bStarted && CVarHydrologyTraceSync.GetValueOnAnyThread() != 0)
		{
			const FString Where = Region.bCap
				? FString::Printf(TEXT("a cap of %.3f degrees round (%.4f, %.4f, %.4f)"), FMath::RadiansToDegrees(Region.AngularRadius), Region.Direction.X, Region.Direction.Y, Region.Direction.Z)
				: FString::Printf(TEXT("(%.0f, %.0f)-(%.0f, %.0f)"), Region.Box.Min.X, Region.Box.Min.Y, Region.Box.Max.X, Region.Box.Max.Y);
			UE_LOG(LogVoxelStreaming, Display, TEXT("voxel.Water.Hydrology.TraceSync: a gather over %s worked out %d tile(s) in %.1f ms; the first is (%d, %d). Who asked:"),
				*Where, ToBuild.Num(), Ms, ToBuild[0].X, ToBuild[0].Y);
			FDebug::DumpStackTraceToLog(ELogVerbosity::Display);
		}
		FScopeLock Scope(&Lock);
		Collect();
	}

	// A body or a bed that reaches several of the tiles is kept by each: once.
	const bool bSeveral = Found.Num() > 1;
	TSet<uint32> SeenBodies;
	TSet<int64> SeenBeds;
	for (const TSharedPtr<const FTile, ESPMode::ThreadSafe>& Tile : Found)
	{
		if (OutBodies)
		{
			for (const FVoxelWaterBody& Body : Tile->Bodies)
			{
				if (!FVoxelHydrology::MeetsRegion(Body, Region, Ground))
				{
					continue;
				}
				if (bSeveral)
				{
					bool bAlready = false;
					SeenBodies.Add(Body.Id, &bAlready);
					if (bAlready)
					{
						continue;
					}
				}
				OutBodies->Add(Body);
			}
		}
		if (OutLines)
		{
			for (const FVoxelConditioningLineRef& Bed : Tile->Beds)
			{
				if (!FVoxelHydrology::MeetsRegion(*Bed, Region, Ground))
				{
					continue;
				}
				if (bSeveral)
				{
					bool bAlready = false;
					SeenBeds.Add(Bed->GetId(), &bAlready);
					if (bAlready)
					{
						continue;
					}
				}
				OutLines->Add(Bed);
			}
		}
	}
}

void FVoxelHydrologyNetwork::GatherWaterBodies(const FBox2D& Bounds, EVoxelConditioningGather Need, TArray<FVoxelWaterBody>& OutBodies) const
{
	const_cast<FVoxelHydrologyNetwork*>(this)->Gather(FVoxelConditioningRegion::OfBox(Bounds), Need, &OutBodies, nullptr);
}

void FVoxelHydrologyNetwork::GatherWaterBodiesOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need,
	TArray<FVoxelWaterBody>& OutBodies) const
{
	const_cast<FVoxelHydrologyNetwork*>(this)->Gather(FVoxelConditioningRegion::OfCap(Direction, AngularRadius), Need, &OutBodies, nullptr);
}

int32 FVoxelHydrologyNetwork::PrepareWaterBodies(TConstArrayView<FBox2D> Regions) const
{
	using namespace VoxelHydrologyNetworkPrivate;
	FVoxelHydrologyNetwork& Self = const_cast<FVoxelHydrologyNetwork&>(*this);
	// Every region's tiles, each once, in the order met (the tiles are the same whatever the order: each is its own).
	TArray<FIntPoint> Missing;
	{
		TSet<FIntPoint> Seen;
		TArray<FIntPoint> Keys;
		for (const FBox2D& Box : Regions)
		{
			const FVoxelConditioningRegion Region = FVoxelConditioningRegion::OfBox(Box);
			Keys.Reset();
			if (!Box.bIsValid || !IsRegionOfWorld(Region) || !TilesOf(Region, CompleteTileLimit, Keys))
			{
				continue;
			}
			for (const FIntPoint& Key : Keys)
			{
				bool bAlready = false;
				Seen.Add(Key, &bAlready);
				if (!bAlready)
				{
					Missing.Add(Key);
				}
			}
		}
		FScopeLock Scope(&Lock);
		Self.Stats.CompleteGathers += Regions.Num();
		Missing.RemoveAll([this](const FIntPoint& Key) { return Tiles.Contains(Key); });
	}
	if (Missing.Num() > 0)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelHydrology_PrepareRegions);
		// A few dozen tiles, whose descents are a few hundred squares: traced 16 a batch they made a handful of batches,
		// and the build waited for the slowest (VoxelDemo's start: 107 and 384 squares in 7 and 24 batches, 250 and 610 ms
		// of descents). A few squares a batch spreads them over the workers (160 and 420 ms; the slowest square alone is
		// about 380); a descent is the same whichever batch traces it.
		FVoxelHydrologyBuildRecord Record;
		Self.BuildNow(Missing, EBuild::Gather, /*bParallel=*/!bWaitedSingleThreadForTest, /*bSpread=*/true, &Record, Self.IsWaitedOnce(), 0, Self.IsWaitedTilesUnlocked(),
			Self.GetWaitedOwnThreads());
		Self.NoteWaitedBuild(TEXT("prepared regions"), Record, Missing);
	}
	return Missing.Num();
}

bool FVoxelHydrologyNetwork::Holds(const FVoxelConditioningRegion& Region) const
{
	if (!IsRegionOfWorld(Region))
	{
		return true;
	}
	FScopeLock Scope(&Lock);
	if (Region.bCap)
	{
		// A cap inside a disc a warm-up has gone through whole: every tile it meets is kept.
		const auto Inside = [this, &Region](const FWarmedDisc& Disc)
		{
			return Disc.bComplete && Disc.Epoch == TrimEpoch && Grid.GetDistance(Disc.Centre, Region.Direction) + Region.AngularRadius * Ground.PlanetRadius <= Disc.Radius;
		};
		for (const FWarmedDisc& Disc : HeldDiscs)
		{
			if (Inside(Disc))
			{
				return true;
			}
		}
		for (const FWarmedDisc& Disc : WarmedDiscs)
		{
			if (Inside(Disc))
			{
				return true;
			}
		}
	}
	// Else tile by tile, as far as the first that is not kept.
	return VisitTiles(Region, VoxelHydrologyNetworkPrivate::CompleteTileLimit, [this](const FIntPoint& Key) { return Tiles.Contains(Key); });
}

bool FVoxelHydrologyNetwork::GetLevelRangeAtHandOnSphere(const FVector& Direction, double AngularRadius, bool& bOutAny, double& OutMinLevel, double& OutMaxLevel) const
{
	bOutAny = false;
	OutMinLevel = 0.0;
	OutMaxLevel = 0.0;
	if (!Ground.bRadial)
	{
		return true;
	}
	// Every kept tile with a body whose cap meets the cap: a tile holds the bodies that may reach it, so its range is
	// at least the range of the bodies over the cap.
	const double MinDot = FMath::Cos(FMath::Min(FMath::Max(AngularRadius, 0.0) + TileCapAngle, UE_DOUBLE_PI));
	FScopeLock Scope(&Lock);
	for (const TPair<FIntPoint, FTileEntry>& Entry : Tiles)
	{
		const FTile& Tile = *Entry.Value.Tile;
		if (Tile.Bodies.Num() == 0 || FVector::DotProduct(Tile.Centre, Direction) < MinDot)
		{
			continue;
		}
		OutMinLevel = bOutAny ? FMath::Min(OutMinLevel, Tile.MinLevel) : Tile.MinLevel;
		OutMaxLevel = bOutAny ? FMath::Max(OutMaxLevel, Tile.MaxLevel) : Tile.MaxLevel;
		bOutAny = true;
	}
	return true;
}

bool FVoxelHydrologyNetwork::HoldsWaterBodies(const FBox2D& Bounds) const
{
	return Holds(FVoxelConditioningRegion::OfBox(Bounds));
}

bool FVoxelHydrologyNetwork::HoldsWaterBodiesOnSphere(const FVector& Direction, double AngularRadius) const
{
	return Holds(FVoxelConditioningRegion::OfCap(Direction, AngularRadius));
}

void FVoxelHydrologyNetwork::GatherConditioningLines(const FBox2D& Region, EVoxelConditioningGather Need, TArray<FVoxelConditioningLineRef>& OutLines) const
{
	const_cast<FVoxelHydrologyNetwork*>(this)->Gather(FVoxelConditioningRegion::OfBox(Region), Need, nullptr, &OutLines);
}

void FVoxelHydrologyNetwork::GatherConditioningLinesOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need,
	TArray<FVoxelConditioningLineRef>& OutLines) const
{
	const_cast<FVoxelHydrologyNetwork*>(this)->Gather(FVoxelConditioningRegion::OfCap(Direction, AngularRadius), Need, nullptr, &OutLines);
}

int32 FVoxelHydrologyNetwork::WarmUp(TConstArrayView<FVector2D> Centres, double Radius, bool bWait)
{
	TArray<FVector, TInlineAllocator<4>> Places;
	for (const FVector2D& Centre : Centres)
	{
		Places.Add(FVector(Centre.X, Centre.Y, 0.0));
	}
	return WarmUpAround(Places, Radius, bWait);
}

int32 FVoxelHydrologyNetwork::WarmUpAround(TConstArrayView<FVector> Centres, double Radius, bool bWait)
{
	if (Radius <= 0.0 || Centres.Num() == 0)
	{
		return 0;
	}
	const double StartTime = FPlatformTime::Seconds();
	// The centres whose discs are to be gone through. A warm-up that does not wait skips a viewer that has moved less
	// than a quarter of a tile since a disc at least this wide was gone through: its tiles are kept or queued already.
	TArray<FVector, TInlineAllocator<4>> Asked;
	{
		FScopeLock Scope(&Lock);
		for (const FVector& Centre : Centres)
		{
			bool bGoneThrough = false;
			for (const FWarmedDisc& Disc : WarmedDiscs)
			{
				bGoneThrough |= !bWait && Disc.Epoch == TrimEpoch && Disc.Radius >= Radius && Grid.GetDistance(Disc.Centre, Centre) < 0.25 * TileSize;
			}
			if (!bGoneThrough)
			{
				Asked.Add(Centre);
			}
		}
	}
	if (Asked.Num() == 0)
	{
		return 0;
	}
	if (!bWait && Ground.bRadial)
	{
		// A planet's disc is found by a flood over its tiles (thousands of them round a viewer of a large planet): the
		// worker goes through it, before the tiles it has queued. The disc is whole when the worker has nothing left.
		FScopeLock Scope(&Lock);
		if (bShutdown)
		{
			return 0;
		}
		for (const FVector& Centre : Asked)
		{
			if (WarmedDiscs.Num() >= 8)
			{
				WarmedDiscs.RemoveAt(0);
			}
			WarmedDiscs.Add(FWarmedDisc{ Centre, Radius, TrimEpoch, false });
			PendingDiscs.Add(FWarmedDisc{ Centre, Radius, TrimEpoch, false });
		}
		if (!bWorkerRunning)
		{
			bWorkerRunning = true;
			WorkerTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self = AsShared()]() { Self->RunWorker(); }, UE::Tasks::ETaskPriority::BackgroundNormal);
		}
		const double Ms = (FPlatformTime::Seconds() - StartTime) * 1000.0;
		++Stats.WarmUpAsks;
		Stats.WarmUpMs += Ms;
		Stats.WorstWarmUpMs = FMath::Max(Stats.WorstWarmUpMs, Ms);
		return 0;
	}
	// The tiles within the distance of a centre, with how far each lies: found without the lock (on a planet by a flood).
	TArray<TPair<double, FIntPoint>> Near;
	{
		TSet<FIntPoint> Seen;
		for (const FVector& Centre : Asked)
		{
			VisitTiles(GetRegionAround(Centre, Radius), TNumericLimits<int32>::Max(), [&](const FIntPoint& Key)
			{
				const double Distance = DistanceToTile(Key, Centre);
				bool bAlready = false;
				if (Distance <= Radius)
				{
					Seen.Add(Key, &bAlready);
					if (!bAlready)
					{
						Near.Emplace(Distance, Key);
					}
				}
				return true;
			});
		}
	}
	// The ones that are not kept, the nearest first.
	TArray<TPair<double, FIntPoint>> Wanted;
	{
		FScopeLock Scope(&Lock);
		for (const TPair<double, FIntPoint>& Entry : Near)
		{
			if (FTileEntry* Kept = Tiles.Find(Entry.Value))
			{
				Kept->LastUsed = ++UseCounter; // a tile near a viewer is not the one to drop
				continue;
			}
			Wanted.Add(Entry);
		}
		Wanted.Sort([](const TPair<double, FIntPoint>& A, const TPair<double, FIntPoint>& B)
		{
			return A.Key != B.Key ? A.Key < B.Key : (A.Value.X != B.Value.X ? A.Value.X < B.Value.X : A.Value.Y < B.Value.Y);
		});
		if (!bWait)
		{
			int32 Count = 0;
			for (const TPair<double, FIntPoint>& Entry : Wanted)
			{
				Count += Enqueue(Entry.Value) ? 1 : 0;
			}
			// The discs gone through: whole once the worker has emptied its queue (at once, when nothing waits).
			const bool bIdle = Queue.Num() == 0 && !bWorkerRunning;
			for (const FVector& Centre : Asked)
			{
				if (WarmedDiscs.Num() >= 8)
				{
					WarmedDiscs.RemoveAt(0);
				}
				WarmedDiscs.Add(FWarmedDisc{ Centre, Radius, TrimEpoch, bIdle });
			}
			const double Ms = (FPlatformTime::Seconds() - StartTime) * 1000.0;
			++Stats.WarmUpAsks;
			Stats.WarmUpMs += Ms;
			Stats.WorstWarmUpMs = FMath::Max(Stats.WorstWarmUpMs, Ms);
			return Count;
		}
	}
	TArray<FIntPoint> Missing;
	Missing.Reserve(Wanted.Num());
	for (const TPair<double, FIntPoint>& Entry : Wanted)
	{
		Missing.Add(Entry.Value);
	}
	FVoxelHydrologyBuildRecord Record;
	// The descents a few squares a batch when there are few of them (the start's small disc: 16 batches of 16 for 19
	// workers), else 16 (0, spread), or as many as the cvar says.
	const int32 WarmBatch = GetWarmSquaresPerBatch();
	BuildNow(Missing, EBuild::Warm, /*bParallel=*/!bWaitedSingleThreadForTest, /*bSpread=*/WarmBatch == 0, &Record, IsWaitedOnce(), WarmBatch, IsWaitedTilesUnlocked(),
		GetWaitedOwnThreads());
	NoteWaitedBuild(TEXT("a warm-up"), Record, Missing);
	{
		// Every tile of these discs is kept now: a region inside one is answered at once (Holds).
		FScopeLock Scope(&Lock);
		for (const FVector& Centre : Asked)
		{
			if (HeldDiscs.Num() >= 8)
			{
				HeldDiscs.RemoveAt(0);
			}
			HeldDiscs.Add(FWarmedDisc{ Centre, Radius, TrimEpoch, true });
		}
	}
	return Missing.Num();
}

bool FVoxelHydrologyNetwork::RequestRegion(const FVoxelConditioningRegion& Region, const FVector& Place, int32 MaxTiles)
{
	if (MaxTiles <= 0 || !IsRegionOfWorld(Region))
	{
		return false;
	}
	FScopeLock Scope(&Lock);
	if (bShutdown)
	{
		return false;
	}
	PendingRegions.Add(FRequestedRegion{ Region, Place, MaxTiles });
	if (!bWorkerRunning)
	{
		bWorkerRunning = true;
		WorkerTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Self = AsShared()]() { Self->RunWorker(); }, UE::Tasks::ETaskPriority::BackgroundNormal);
	}
	return true;
}

void FVoxelHydrologyNetwork::GetLoad(int32& OutKept, int32& OutQueued, int32& OutLimit) const
{
	FScopeLock Scope(&Lock);
	OutKept = Tiles.Num();
	OutQueued = Queue.Num() + PendingDiscs.Num() + PendingRegions.Num();
	OutLimit = VoxelHydrologyNetworkPrivate::MaxTiles;
}

bool FVoxelHydrologyNetwork::HasWorkInHand() const
{
	FScopeLock Scope(&Lock);
	return !bShutdown && (bWorkerRunning || Queue.Num() + PendingDiscs.Num() + PendingRegions.Num() > 0 || Announcements.Num() > 0 || bBodiesArrived);
}

void FVoxelHydrologyNetwork::TakeAnnouncements(TArray<FVoxelConditioningRegion>& OutRegions)
{
	FScopeLock Scope(&Lock);
	OutRegions.Append(Announcements);
	Announcements.Reset();
}

bool FVoxelHydrologyNetwork::TakeBodiesArrived()
{
	FScopeLock Scope(&Lock);
	const bool bArrived = bBodiesArrived;
	bBodiesArrived = false;
	return bArrived;
}

void FVoxelHydrologyNetwork::MarkStarted()
{
	FScopeLock Scope(&Lock);
	bStarted = true;
}

void FVoxelHydrologyNetwork::Survey(const FVoxelConditioningRegion& Region, FVoxelHydrologyRegion& Out)
{
	FVoxelHydrology::BuildRegion(Settings, Ground, Region, this, Out);
}

FVoxelHydrologyStats FVoxelHydrologyNetwork::GetStats() const
{
	FScopeLock Scope(&Lock);
	FVoxelHydrologyStats Out = Stats;
	Out.Tiles = Tiles.Num();
	Out.Queued = Queue.Num() + PendingDiscs.Num() + PendingRegions.Num();
	for (const TPair<FIntPoint, FTileEntry>& Entry : Tiles)
	{
		Out.TilesWithBodies += (Entry.Value.Tile->Bodies.Num() > 0 || Entry.Value.Tile->Beds.Num() > 0) ? 1 : 0;
	}
	Out.Squares = Traces.Num();
	for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologyTrace>>& Entry : Traces)
	{
		Out.Springs += Entry.Value->End != EVoxelHydrologyEnd::NoSpring ? 1 : 0;
		Out.Rivers += Entry.Value->bKept ? 1 : 0;
	}
	Out.Lakes = Lakes.Num();
	for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologyLake>>& Entry : Lakes)
	{
		Out.KeptLakes += Entry.Value->bKept ? 1 : 0;
	}
	Out.Hollows = Hollows.Num();
	Out.Systems = Systems.Num();
	for (const TPair<FIntPoint, TSharedRef<const FVoxelHydrologySystem>>& Entry : Systems)
	{
		Out.RefusedSystems += Entry.Value->Refused.IsEmpty() ? 0 : 1;
		Out.Reaches += Entry.Value->Reaches.Num();
		Out.Conflicts += Entry.Value->NumConflicts;
	}
	return Out;
}

FString FVoxelHydrologyBuildRecord::ToString() const
{
	return FString::Printf(TEXT("%d tile(s) in %.1f ms: %d descent(s) in %d batch(es) of %d (once %d, unlocked tiles %d, %d worker(s), %d own thread(s)) %.1f ms, the slowest batch %.1f ms, the slowest descent %.1f ms (square %d,%d), %.0f ms on the threads, %lld ground height(s) read (the most one batch kept %lld); the tiles %.1f ms, %.0f ms on the threads, the slowest %.1f ms, %d system(s) built, %lld ground height(s) read; lakes %lld stored %lld again, systems %lld stored %lld again, valley river pieces %lld stored %lld again, %lld wait(s) %.0f ms; hollows %lld stored %lld again"),
		Tiles, WallMs, Squares, Batches, SquaresPerBatch, bOnce ? 1 : 0, bTilesUnlocked ? 1 : 0, Workers, OwnThreads, DescentsMs, SlowestBatchMs, SlowestDescentMs, SlowestSquare.X, SlowestSquare.Y,
		DescentThreadMs, GroundSamples, MostKeptHeights, TilesMs, TileThreadMs, SlowestTileMs, SystemsBuilt, TileGroundSamples,
		LakesMade, LakesAgain, SystemsMade, SystemsAgain, ValleyRiversMade, ValleyRiversAgain, Waits, WaitMs, HollowsMade, HollowsAgain);
}

void FVoxelHydrologyNetwork::NoteWaitedBuild(const TCHAR* What, const FVoxelHydrologyBuildRecord& Record, TConstArrayView<FIntPoint> Built)
{
	if (Record.Tiles == 0)
	{
		return;
	}
	{
		FScopeLock Scope(&Lock);
		++Stats.WaitedBuilds;
		Stats.LastWaitedBuild = Record;
	}
	UE_LOG(LogVoxelStreaming, Log, TEXT("Hydrology: a build that waited (%s): %s"), What, *Record.ToString());
#if !UE_BUILD_SHIPPING
	// What its descents' lakes cost (G318): the floods, the fine floods and their ground reads, summed over the threads.
	UE_LOG(LogVoxelStreaming, Log, TEXT("Hydrology: a build that waited (%s): its lakes: %s"), What, *Record.LakeCost.ToString());
#endif
	if (CVarHydrologyBuildDigest.GetValueOnAnyThread() != 0)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Hydrology: a build that waited (%s): its tiles: %s; the cache: %s"), What, *ComputeDigest(Built).ToString(), *ComputeDigest().ToString());
	}
}

bool FVoxelHydrologyNetwork::IsWaitedOnce() const
{
	return (WaitedOnceForTest >= 0 ? WaitedOnceForTest : CVarHydrologyWarmUpOnce.GetValueOnAnyThread()) != 0;
}

int32 FVoxelHydrologyNetwork::GetWaitedOwnThreads() const
{
	if (WaitedOwnThreadsForTest >= 0)
	{
		return FMath::Min(WaitedOwnThreadsForTest, 64);
	}
	return IsRunningDedicatedServer() ? FMath::Clamp(CVarHydrologyWarmUpServerThreads.GetValueOnAnyThread(), 0, 64) : 0;
}

bool FVoxelHydrologyNetwork::IsWaitedTilesUnlocked() const
{
	return (WaitedTilesUnlockedForTest >= 0 ? WaitedTilesUnlockedForTest : CVarHydrologyWarmUpTilesUnlocked.GetValueOnAnyThread()) != 0;
}

int32 FVoxelHydrologyNetwork::GetWarmSquaresPerBatch() const
{
	return FMath::Clamp(WarmSquaresPerBatchForTest >= 0 ? WarmSquaresPerBatchForTest : CVarHydrologyWarmUpBatchSquares.GetValueOnAnyThread(), 0, 64);
}

void FVoxelHydrologyNetwork::SetWaitedBuildForTest(int32 Once, int32 InSquaresPerBatch, bool bSingleThread, int32 TilesUnlocked, int32 OwnThreads)
{
	WaitedOwnThreadsForTest = OwnThreads;
	WaitedTilesUnlockedForTest = TilesUnlocked;
	WaitedOnceForTest = Once;
	WarmSquaresPerBatchForTest = InSquaresPerBatch;
	bWaitedSingleThreadForTest = bSingleThread;
}

namespace VoxelHydrologyNetworkPrivate
{
	/** A running CRC over fields, each hashed alone (no struct padding is read) */
	struct FDigester
	{
		uint32 Crc = 0;

		template <typename T>
		void Add(const T& Value)
		{
			static_assert(TIsArithmetic<T>::Value || TIsEnum<T>::Value, "a field of its own");
			Crc = FCrc::MemCrc32(&Value, sizeof(T), Crc);
		}
		void Add(const FIntPoint& Value) { Add(Value.X); Add(Value.Y); }
		void Add(const FVector& Value) { Add(Value.X); Add(Value.Y); Add(Value.Z); }
		void Add(const FVector2D& Value) { Add(Value.X); Add(Value.Y); }
		void Add(const FBox& Value) { Add(Value.Min); Add(Value.Max); Add(Value.IsValid); }
		void Add(const FBox2D& Value) { Add(Value.Min); Add(Value.Max); Add(Value.bIsValid); }
		void Add(const FString& Value) { Add(Value.Len()); Crc = FCrc::StrCrc32(*Value, Crc); }

		void AddBody(const FVoxelWaterBody& Body)
		{
			Add(Body.Id);
			Add(Body.Kind);
			Add(Body.Level);
			Add(Body.DrawDistance);
			Add(Body.Bounds);
			Add(Body.MinCaveDepth);
			Add(Body.Reach.IsValid());
			if (Body.Reach.IsValid())
			{
				Add(Body.Reach->IsRadial());
				Add(Body.Reach->GetVertices().Num());
				for (const FVoxelWaterReachVertex& Vertex : Body.Reach->GetVertices())
				{
					Add(Vertex.Position);
					Add(Vertex.BedLevel);
					Add(Vertex.SurfaceLevel);
					Add(Vertex.HalfWidth);
				}
			}
			Add(Body.Lake.IsValid());
			if (Body.Lake.IsValid())
			{
				const FVoxelWaterLake& Lake = *Body.Lake;
				Add(Lake.IsRadial());
				Add(Lake.GetCellSize());
				Add(Lake.GetSize());
				Add(Lake.NumCells());
				Add(Lake.GetBounds2D());
				for (int32 Y = 0; Y < Lake.GetSize().Y; ++Y)
				{
					for (int32 X = 0; X < Lake.GetSize().X; ++X)
					{
						Add(Lake.HasCell(X, Y));
					}
				}
			}
		}

		void AddLine(const FVoxelConditioningLine& Line)
		{
			Add(Line.GetId());
			Add(Line.GetBlend());
			Add(Line.GetFalloffWidth());
			Add(Line.GetStrength());
			Add(Line.GetReach());
			Add(Line.GetHeightReach());
			Add(Line.GetBandHalfWidthLimit());
			Add(Line.GetVertices().Num());
			for (const FVoxelConditioningLineVertex& Vertex : Line.GetVertices())
			{
				Add(Vertex.Position);
				Add(Vertex.TargetHeight);
				Add(Vertex.HalfWidth);
			}
		}

		void AddSystem(const FVoxelHydrologySystem& System)
		{
			Add(System.Mouth);
			Add(System.NumSprings);
			Add(System.Reaches.Num());
			for (const FVoxelHydrologyReach& Reach : System.Reaches)
			{
				Add(Reach.StartCell);
				Add(Reach.Flow);
				AddBody(Reach.Body);
				Add(Reach.Bed.IsValid());
				if (Reach.Bed.IsValid())
				{
					AddLine(*Reach.Bed);
				}
				Add(Reach.Length);
				Add(Reach.bEndsAtJoin);
			}
			Add(System.Refused);
			Add(System.DeepestCut);
			Add(System.LongestRiver);
			Add(System.NumConflicts);
			Add(System.NumAttempts);
			Add(System.ConflictNote);
			Add(System.bValleyRiver);
		}
	};

	template <typename ValueType>
	TArray<FIntPoint> SortedKeys(const TMap<FIntPoint, ValueType>& Map)
	{
		TArray<FIntPoint> Keys;
		Map.GenerateKeyArray(Keys);
		Keys.Sort([](const FIntPoint& A, const FIntPoint& B) { return A.X != B.X ? A.X < B.X : A.Y < B.Y; });
		return Keys;
	}
}

FString FVoxelHydrologyNetwork::FDigest::ToString() const
{
	return FString::Printf(TEXT("%d tile(s) (%d bodies, %d beds) %08X, %d descent(s) %08X, %d lake(s) %08X, %d system(s) %08X, %d valley river piece(s) %08X: digest=%08X"),
		Tiles, Bodies, Beds, TileDigest, Traces, TraceDigest, Lakes, LakeDigest, Systems, SystemDigest, ValleyRivers, ValleyRiverDigest, All);
}

FVoxelHydrologyNetwork::FDigest FVoxelHydrologyNetwork::ComputeDigest(TConstArrayView<FIntPoint> OnlyTiles) const
{
	using namespace VoxelHydrologyNetworkPrivate;
	FDigest Out;
	FScopeLock Scope(&Lock);

	// The tiles: the ones asked for in their order, else every kept tile by its key. A tile not kept counts as one with nothing.
	{
		FDigester Digester;
		const TArray<FIntPoint> Keys = OnlyTiles.Num() > 0 ? TArray<FIntPoint>(OnlyTiles) : SortedKeys(Tiles);
		for (const FIntPoint& Key : Keys)
		{
			Digester.Add(Key);
			const FTileEntry* Entry = Tiles.Find(Key);
			Digester.Add(Entry != nullptr);
			if (!Entry)
			{
				continue;
			}
			const FTile& Tile = *Entry->Tile;
			++Out.Tiles;
			Out.Bodies += Tile.Bodies.Num();
			Out.Beds += Tile.Beds.Num();
			Digester.Add(Tile.Bodies.Num());
			for (const FVoxelWaterBody& Body : Tile.Bodies)
			{
				Digester.AddBody(Body);
			}
			Digester.Add(Tile.Beds.Num());
			for (const FVoxelConditioningLineRef& Bed : Tile.Beds)
			{
				Digester.AddLine(*Bed);
			}
			Digester.Add(Tile.MinLevel);
			Digester.Add(Tile.MaxLevel);
			Digester.Add(Tile.Centre);
		}
		Out.TileDigest = Digester.Crc;
	}
	// The descents by their squares.
	{
		FDigester Digester;
		for (const FIntPoint& Key : SortedKeys(Traces))
		{
			const FVoxelHydrologyTrace& Trace = *Traces[Key];
			++Out.Traces;
			Digester.Add(Trace.Square);
			Digester.Add(Trace.Spring);
			Digester.Add(Trace.End);
			Digester.Add(Trace.Cells.Num());
			for (int32 Index = 0; Index < Trace.Cells.Num(); ++Index)
			{
				Digester.Add(Trace.Cells[Index]);
				Digester.Add(Trace.LakeOf.IsValidIndex(Index) ? Trace.LakeOf[Index] : -2);
			}
			Digester.Add(Trace.Lakes.Num());
			for (const TSharedPtr<const FVoxelHydrologyLake>& Lake : Trace.Lakes)
			{
				Digester.Add(Lake.IsValid() ? Lake->Pit : FIntPoint(INT32_MIN, INT32_MIN));
				Digester.Add(Lake.IsValid() ? Lake->Body.Id : 0u);
			}
			Digester.Add(Trace.Length);
			Digester.Add(Trace.Fall);
			Digester.Add(Trace.bKept);
			Digester.Add(Trace.Mouth);
		}
		Out.TraceDigest = Digester.Crc;
	}
	// The lakes by their pits.
	{
		FDigester Digester;
		for (const FIntPoint& Key : SortedKeys(Lakes))
		{
			const FVoxelHydrologyLake& Lake = *Lakes[Key];
			++Out.Lakes;
			Digester.Add(Lake.Pit);
			Digester.Add(Lake.LowestCell);
			Digester.Add(Lake.LowestGround);
			Digester.Add(Lake.RimLevel);
			Digester.Add(Lake.WaterLevel);
			Digester.Add(Lake.Closed);
			Digester.Add(Lake.Saddle);
			Digester.Add(Lake.Outlet);
			Digester.Add(Lake.PreSaddle);
			TArray<FIntPoint> Cells = Lake.Cells.Array();
			Cells.Sort([](const FIntPoint& A, const FIntPoint& B) { return A.X != B.X ? A.X < B.X : A.Y < B.Y; });
			Digester.Add(Cells.Num());
			for (const FIntPoint& Cell : Cells)
			{
				Digester.Add(Cell);
			}
			Digester.Add(Lake.bKept);
			Digester.AddBody(Lake.Body);
			Digester.Add(Lake.NumWetCells);
			Digester.Add(Lake.Area);
			Digester.Add(Lake.Depth);
			Digester.Add(Lake.LoweredForEdge);
			Digester.Add(Lake.NumFlooded);
		}
		Out.LakeDigest = Digester.Crc;
	}
	// The river systems by their mouths, the valley rivers' pieces by their links.
	{
		FDigester Digester;
		for (const FIntPoint& Key : SortedKeys(Systems))
		{
			++Out.Systems;
			Digester.Add(Key);
			Digester.AddSystem(*Systems[Key]);
		}
		Out.SystemDigest = Digester.Crc;
	}
	{
		FDigester Digester;
		for (const FIntPoint& Key : SortedKeys(ValleyRivers))
		{
			++Out.ValleyRivers;
			Digester.Add(Key);
			Digester.AddSystem(*ValleyRivers[Key]);
		}
		Out.ValleyRiverDigest = Digester.Crc;
	}
	FDigester All;
	for (const uint32 Part : { Out.TileDigest, Out.TraceDigest, Out.LakeDigest, Out.SystemDigest, Out.ValleyRiverDigest })
	{
		All.Add(Part);
	}
	Out.All = All.Crc;
	return Out;
}

void FVoxelHydrologyNetwork::ResetStats()
{
	FScopeLock Scope(&Lock);
	Stats = FVoxelHydrologyStats();
}

void FVoxelHydrologyNetwork::WaitForWorker()
{
	for (;;)
	{
		UE::Tasks::FTask Task;
		{
			FScopeLock Scope(&Lock);
			if (!bWorkerRunning)
			{
				return;
			}
			Task = WorkerTask;
		}
		Task.Wait();
	}
}

void FVoxelHydrologyNetwork::Shutdown()
{
	FScopeLock Scope(&Lock);
	bShutdown = true;
	Queue.Reset();
	QueuedTiles.Reset();
	PendingDiscs.Reset();
	PendingRegions.Reset();
}
