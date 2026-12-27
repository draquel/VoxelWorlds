// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelSurfaceNavigationSubsystem.h"
#include "VoxelWorldsSettings.h"
#include "VoxelNavigation.h"

#include "DrawDebugHelpers.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "VoxelChunkManager.h"
#include "VoxelWaterLevels.h"
#include "VoxelCoordinates.h"
#include "VoxelEditManager.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWorldConfiguration.h"

#include <limits>

// ---------------------------------------------------------------------------
// CVars
// ---------------------------------------------------------------------------

static TAutoConsoleVariable<float> CVarNavCellSize(TEXT("voxel.Nav.CellSize"), 150.f,
	TEXT("Surface navigation grid cell size (world units). Changing it drops the height cache."));
static TAutoConsoleVariable<int32> CVarNavMaxNodes(TEXT("voxel.Nav.MaxNodes"), 4096,
	TEXT("Node budget per surface path search."));
static TAutoConsoleVariable<float> CVarNavMaxStepRise(TEXT("voxel.Nav.MaxStepRise"), 100.f,
	TEXT("Largest height difference between neighbouring cells a walker may take (100 at the 150 cell = ~34 deg)."));
static TAutoConsoleVariable<float> CVarNavMaxWadeDepth(TEXT("voxel.Nav.MaxWadeDepth"), 60.f,
	TEXT("Cells this far below the water surface are still walkable."));
static TAutoConsoleVariable<float> CVarNavMaxRadius(TEXT("voxel.Nav.MaxRadius"), 20000.f,
	TEXT("Cells farther than this from the start are never expanded."));
static TAutoConsoleVariable<int32> CVarNavMaxSamplesPerSearch(TEXT("voxel.Nav.MaxSamplesPerSearch"), 1024,
	TEXT("Cells one path search may sample from the chunk manager (the rest it has no height for are left out of it, and a later search samples them); 0 = no cap. Bounds a cold search's hitch (G73)."));
static TAutoConsoleVariable<float> CVarNavSearchBudgetMs(TEXT("voxel.Nav.SearchBudgetMs"), 2.f,
	TEXT("Milliseconds a frame the path searches StartPathSearch begins may take together; a search that has not ended goes on in the next frames, in the order the searches began, and ends with the route it would have had in one frame (G281). 0 = every search runs to its end in the frame it begins (before G281). The project's value is UVoxelWorldsSettings::NavSearchBudgetMs; the cvar overrides it once set."));
static TAutoConsoleVariable<float> CVarNavLogSlowSearchMs(TEXT("voxel.Nav.LogSlowSearchMs"), 0.f,
	TEXT("Log every path search that takes at least this many milliseconds, with what it was made of (nodes, cells sampled and their time, the route's end); 0 = off (G281)."));
static TAutoConsoleVariable<int32> CVarNavDebug(TEXT("voxel.Nav.Debug"), 0,
	TEXT("1 = draw the walkability grid around the debug focus and recent routes."));

/** A planet's search regions are cells of a cube-sphere grid about this wide (four 4,800 uu chunks). */
static constexpr double PlanetNavRegionSize = 19200.0;

/** A planet region's height cache is dropped after this many seconds unused. */
static constexpr double PlanetNavRegionLifetime = 60.0;

// ---------------------------------------------------------------------------
// Tile
// ---------------------------------------------------------------------------

UVoxelSurfaceNavigationSubsystem::FNavTile::FNavTile()
{
	Heights.SetNumZeroed(TileSize * TileSize);
	Sampled.Init(false, TileSize * TileSize);
	FromLoaded.Init(false, TileSize * TileSize);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

bool UVoxelSurfaceNavigationSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return World && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE);
}

void UVoxelSurfaceNavigationSubsystem::Deinitialize()
{
	if (UVoxelChunkManager* ChunkMgr = ChunkManager.Get())
	{
		if (bBound)
		{
			ChunkMgr->OnChunkLoaded.RemoveDynamic(this, &UVoxelSurfaceNavigationSubsystem::HandleChunkLoaded);
		}
		if (bEditBound && ChunkMgr->GetEditManager())
		{
			ChunkMgr->GetEditManager()->OnChunkEdited.Remove(EditHandle);
		}
	}
	PathSearches.Reset();
	PathSearchQueue.Reset();
	Regions.Reset();
	Super::Deinitialize();
}

UVoxelSurfaceNavigationSubsystem* UVoxelSurfaceNavigationSubsystem::Get(const UObject* WorldContextObject)
{
	const UWorld* World = WorldContextObject ? WorldContextObject->GetWorld() : nullptr;
	return World ? World->GetSubsystem<UVoxelSurfaceNavigationSubsystem>() : nullptr;
}

void UVoxelSurfaceNavigationSubsystem::Tick(float DeltaTime)
{
	// The path searches carried from earlier frames (G281), before anything here drops a region they search in.
	if (PathSearchQueue.Num() > 0 || PathSearches.Num() > 0)
	{
		AdvancePathSearches();
	}

	// Expire temporary blocks.
	if (TempBlocks.Num() > 0)
	{
		const double Now = GetWorld()->GetTimeSeconds();
		bool bChanged = false;
		for (int32 i = TempBlocks.Num() - 1; i >= 0; --i)
		{
			if (TempBlocks[i].ExpireTime <= Now)
			{
				TempBlocks.RemoveAtSwap(i);
				bChanged = true;
			}
		}
		if (bChanged)
		{
			TempBlockedCells.Reset();
			for (const FTempBlock& Block : TempBlocks)
			{
				TempBlockedCells.Add(Block.Cell);
			}
		}
	}

	// Planets: expire temporary blocks and regions unused for a minute (a heightmap world's one region never expires).
	if (TempSpheres.Num() > 0)
	{
		const double Now = GetWorld()->GetTimeSeconds();
		TempSpheres.RemoveAllSwap([Now](const FTempSphere& Block) { return Block.ExpireTime <= Now; });
	}
	if (Regions.Num() > 0)
	{
		const double Now = FPlatformTime::Seconds();
		for (auto It = Regions.CreateIterator(); It; ++It)
		{
			if (It.Value() && It.Value()->Frame.ExpiresUnused() && Now - It.Value()->LastUsedSeconds > PlanetNavRegionLifetime)
			{
				CachedCells -= It.Value()->Cells;
				It.RemoveCurrent();
			}
		}
	}

	if (CVarNavDebug.GetValueOnGameThread() > 0 || DebugPaths.Num() > 0)
	{
		DrawDebug();
	}
}

// ---------------------------------------------------------------------------
// Chunk manager
// ---------------------------------------------------------------------------

void UVoxelSurfaceNavigationSubsystem::SetChunkManager(UVoxelChunkManager* InChunkManager)
{
	if (InChunkManager && InChunkManager != ChunkManager.Get())
	{
		ChunkManager = InChunkManager;
		bBound = false;
		bEditBound = false;
		InvalidateAll();
		BindChunkManager(InChunkManager);
	}
}

UVoxelChunkManager* UVoxelSurfaceNavigationSubsystem::ResolveChunkManager()
{
	if (UVoxelChunkManager* Cached = ChunkManager.Get())
	{
		if (!bEditBound)
		{
			BindChunkManager(Cached); // the edit manager may have appeared since
		}
		return Cached;
	}
	UWorld* World = GetWorld();
	if (!World)
	{
		return nullptr;
	}
	if (UVoxelChunkManager* Found = UVoxelChunkManager::Find(World, /*bRequireInitialized*/ false))
	{
		SetChunkManager(Found);
		return Found;
	}
	return nullptr;
}

void UVoxelSurfaceNavigationSubsystem::BindChunkManager(UVoxelChunkManager* ChunkMgr)
{
	if (!ChunkMgr)
	{
		return;
	}
	if (!bBound)
	{
		ChunkMgr->OnChunkLoaded.AddDynamic(this, &UVoxelSurfaceNavigationSubsystem::HandleChunkLoaded);
		bBound = true;
	}
	if (!bEditBound)
	{
		if (UVoxelEditManager* Edits = ChunkMgr->GetEditManager())
		{
			EditHandle = Edits->OnChunkEdited.AddUObject(this, &UVoxelSurfaceNavigationSubsystem::HandleChunkEdited);
			bEditBound = true;
		}
	}
}

bool UVoxelSurfaceNavigationSubsystem::IsReady() const
{
	const UVoxelChunkManager* ChunkMgr = ChunkManager.Get();
	return ChunkMgr && ChunkMgr->IsInitialized() && ChunkMgr->GetConfiguration();
}

// ---------------------------------------------------------------------------
// Params / cells
// ---------------------------------------------------------------------------

void UVoxelSurfaceNavigationSubsystem::ApplyCVars()
{
	Params.CellSize = FMath::Max(VoxelSettings::Resolve(CVarNavCellSize, UVoxelWorldsSettings::Get().NavCellSize), 25.f);
	Params.MaxNodes = FMath::Max(VoxelSettings::Resolve(CVarNavMaxNodes, UVoxelWorldsSettings::Get().NavMaxNodes), 16);
	Params.MaxStepRise = FMath::Max(VoxelSettings::Resolve(CVarNavMaxStepRise, UVoxelWorldsSettings::Get().NavMaxStepRise), 0.f);
	Params.MaxWadeDepth = FMath::Max(VoxelSettings::Resolve(CVarNavMaxWadeDepth, UVoxelWorldsSettings::Get().NavMaxWadeDepth), 0.f);
	Params.MaxSearchRadius = FMath::Max(VoxelSettings::Resolve(CVarNavMaxRadius, UVoxelWorldsSettings::Get().NavMaxRadius), 0.f);
	Params.GridOrigin = FVector2D::ZeroVector;
	Params.bBlockSteps = false;
	if (const UVoxelChunkManager* ChunkMgr = ChunkManager.Get())
	{
		if (const UVoxelWorldConfiguration* Config = ChunkMgr->GetConfiguration())
		{
			// A block world (cubic, WM-C7, D29): one cell per block column on the voxel grid, heights the block tops the
			// surface queries return there (WM-C5), and a step of one block up or down; the node budget grows with the
			// cells per area, so a search still covers the ground it covers at the configured cell size.
			if (ChunkMgr->IsBlockSurface())
			{
				const float ConfiguredCellSize = Params.CellSize;
				Params.bBlockSteps = true;
				Params.CellSize = Config->VoxelSize;
				Params.GridOrigin = FVector2D(Config->WorldOrigin.X, Config->WorldOrigin.Y);
				Params.MaxStepRise = Config->VoxelSize + 1.f;
				const float CellsPerConfiguredCell = FMath::Square(ConfiguredCellSize / Params.CellSize);
				Params.MaxNodes = FMath::Max(Params.MaxNodes, FMath::RoundToInt(Params.MaxNodes * CellsPerConfiguredCell));
			}

			// The test itself goes through the world's water levels (SP-E1): the sea's plane generation floods (G19), its
			// sphere on a planet.
			Params.Water = ChunkMgr->GetWaterLevels();
			Params.bHasWater = Params.Water.HasWater();
			// With a lake or a river reach in the world a cell asks the world's point gather: the level over the cell
			// itself (the hydrology plan's section 5.5). Water deeper than the wade depth blocks a walker, as the sea does.
			Params.WaterSampler = nullptr;
			if (ChunkMgr->HasWaterBodies())
			{
				TWeakObjectPtr<const UVoxelChunkManager> WeakManager(ChunkMgr);
				Params.WaterSampler = [WeakManager](double X, double Y, float Height, FVoxelWaterSample& Out)
				{
					const UVoxelChunkManager* Manager = WeakManager.Get();
					return Manager && Manager->SampleWater(FVector(X, Y, Height), Out);
				};
				Params.bHasWater = true;
			}
			// The scalar the parameters show (and the fallback reads): the level over the whole world a search may cover,
			// as a world Z; none where levels are radii.
			Params.WaterLevel = Params.Water.IsRadial() ? 0.0f
				: static_cast<float>(Params.Water.GetRange(FVoxelWaterLevels::WholeWorld()).GetLevel());

			// A planet searches in region frames (WM-SY11).
			const bool bWasPlanet = bPlanet;
			bPlanet = Config->WorldMode == EWorldMode::SphericalPlanet;
			if (bPlanet && !bWasPlanet)
			{
				PlanetCenter = Config->WorldOrigin;
				PlanetRadius = FMath::Max(static_cast<double>(Config->WorldRadius), 1.0);
				PlanetWater = Params.Water;
				RegionGrid = FVoxelCubeSphereGrid(FVoxelCubeSphereGrid::CellsPerEdgeFor(PlanetRadius, PlanetNavRegionSize));
				Regions.Reset();
			}
		}
	}
	if (CachedCellSize != Params.CellSize || CachedGridOrigin != Params.GridOrigin)
	{
		CachedCells = 0;
		TempBlocks.Reset();
		TempBlockedCells.Reset();
		Regions.Reset();
		TempSpheres.Reset();
		CachedCellSize = Params.CellSize;
		CachedGridOrigin = Params.GridOrigin;
	}
}

FVoxelSurfaceNavParams UVoxelSurfaceNavigationSubsystem::GetParams() const
{
	return Params;
}

FIntPoint UVoxelSurfaceNavigationSubsystem::CellOf(const FVector& World) const
{
	return Params.CellOf(World.X, World.Y);
}

FVector2D UVoxelSurfaceNavigationSubsystem::CellCentre(const FIntPoint& Cell) const
{
	return Params.CellCentre(Cell);
}

static FORCEINLINE int32 FloorDiv(int32 A, int32 B)
{
	return (A >= 0) ? A / B : -((-A + B - 1) / B);
}



// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

TUniquePtr<FVoxelSurfacePathfinder> UVoxelSurfaceNavigationSubsystem::MakePathfinder(FRegionCache& Region, int32& SamplesLeft)
{
	// A cold search samples at most MaxSamplesPerSearch cells (a few microseconds to tens each); the cells past the cap get
	// no height (NaN) and are left out of this search, and the next one samples them (G73: one search to a goal out of
	// reach sampled 14,760 block columns, 200 ms). The cap counts the whole search, over however many frames it runs.
	const int32 MaxSamples = CVarNavMaxSamplesPerSearch.GetValueOnGameThread();
	SamplesLeft = MaxSamples > 0 ? MaxSamples : TNumericLimits<int32>::Max();
	FRegionCache* RegionPtr = &Region;
	int32* SamplesLeftPtr = &SamplesLeft;
	return MakeUnique<FVoxelSurfacePathfinder>(ParamsIn(Region),
		[this, RegionPtr, SamplesLeftPtr](double X, double Y)
		{
			const FIntPoint Cell = CellOf(FVector(X, Y, 0.0));
			float Height;
			if (CachedHeightForCell(*RegionPtr, Cell, Height))
			{
				return Height;
			}
			if (*SamplesLeftPtr <= 0)
			{
				return std::numeric_limits<float>::quiet_NaN();
			}
			--*SamplesLeftPtr;
			return HeightForCell(*RegionPtr, Cell);
		},
		[this, RegionPtr](const FIntPoint& Cell) { return IsCellBlocked(*RegionPtr, Cell); });
}

bool UVoxelSurfaceNavigationSubsystem::FindPathWithStats(const FVector& From, const FVector& To, TArray<FVector>& OutPoints, FVoxelSurfacePathStats& OutStats)
{
	OutPoints.Reset();
	OutStats = FVoxelSurfacePathStats();
	if (!ResolveChunkManager() || !IsReady())
	{
		return false;
	}
	// The same steps as a search StartPathSearch begins, run to their end in this frame.
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelNav_FindPath);
	const uint64 StartCycles = FPlatformTime::Cycles64();
	const double SampleSecondsBefore = Counters.SampleSeconds;
	ApplyCVars();
	FPathSearch Search;
	Search.From = From;
	Search.To = To;
	BeginPathSearch(Search);
	if (!Search.bDone)
	{
		Search.Pathfinder->AdvanceSearch([] { return false; });
		FinishPathSearch(Search);
	}
	const double Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	SpendSearchBudget(Seconds);
	Search.Seconds = Seconds;
	Search.LongestStepSeconds = Seconds;
	Search.Steps = 1;
	Search.SampleSeconds = Counters.SampleSeconds - SampleSecondsBefore;
	++Counters.Searches;
	RecordSearch(Search);
	OutPoints = MoveTemp(Search.Points);
	OutStats = Search.Stats;
	return Search.bFound;
}

FIntPoint UVoxelSurfaceNavigationSubsystem::RegionKeyOf(const FVector& World) const
{
	return bPlanet ? RegionGrid.CellOfDirection((World - PlanetCenter).GetSafeNormal()) : FIntPoint::ZeroValue;
}

void UVoxelSurfaceNavigationSubsystem::BeginPathSearch(FPathSearch& Search)
{
	// The search runs in the frame of the region its start lies in (the identity on a heightmap world; on a planet the
	// region's tangent frame, altitudes for heights and the sea as the altitude plane WaterRadius - PlanetRadius, exactly
	// the sea sphere's depth along local up).
	FRegionCache& Region = RegionFor(Search.From);
	Search.RegionKey = RegionKeyOf(Search.From);
	Search.Region = &Region;
	Search.Pathfinder.Reset();
	Search.Points.Reset();
	Search.Stats = FVoxelSurfacePathStats();
	Search.bFound = false;
	Search.bDone = false;
	FVector FrameFrom, FrameTo;
	if (!Region.Frame.ToFrame(Search.From, FrameFrom) || !Region.Frame.ToFrame(Search.To, FrameTo))
	{
		Search.bDone = true;
		return;
	}
	Search.Pathfinder = MakePathfinder(Region, Search.SamplesLeft);
	Search.Pathfinder->BeginSearch(FrameFrom, FrameTo);
}

void UVoxelSurfaceNavigationSubsystem::FinishPathSearch(FPathSearch& Search)
{
	TArray<FVector> FramePoints;
	Search.bFound = Search.Pathfinder->GetSearchResult(FramePoints, &Search.Stats);
	for (const FVector& FramePoint : FramePoints)
	{
		Search.Points.Add(Search.Region->Frame.ToWorld(FramePoint));
	}
	Search.bDone = true;
	Search.Pathfinder.Reset(); // its cells back to the pool now, not when the route is asked for
}

double UVoxelSurfaceNavigationSubsystem::SearchBudgetLeft()
{
	const float BudgetMs = VoxelSettings::Resolve(CVarNavSearchBudgetMs, UVoxelWorldsSettings::Get().NavSearchBudgetMs);
	if (BudgetMs <= 0.f)
	{
		return TNumericLimits<double>::Max();
	}
	if (SearchBudgetFrame != GFrameCounter)
	{
		SearchBudgetFrame = GFrameCounter;
		SearchBudgetSpent = 0.0;
	}
	return BudgetMs * 0.001 - SearchBudgetSpent;
}

void UVoxelSurfaceNavigationSubsystem::SpendSearchBudget(double Seconds)
{
	if (SearchBudgetFrame != GFrameCounter)
	{
		SearchBudgetFrame = GFrameCounter;
		SearchBudgetSpent = 0.0;
	}
	SearchBudgetSpent += Seconds;
}

bool UVoxelSurfaceNavigationSubsystem::StepPathSearch(FPathSearch& Search)
{
	if (Search.bDone)
	{
		return true;
	}
	const double Left = SearchBudgetLeft();
	if (Left <= 0.0)
	{
		return false;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelNav_SearchStep);
	const uint64 StartCycles = FPlatformTime::Cycles64();
	const double SampleSecondsBefore = Counters.SampleSeconds;
	// Its region's cache dropped since it began (the cell size changed, InvalidateAll, a planet region expired): the cells
	// it sampled may be stale, so it begins again with the region as it is now.
	const TUniquePtr<FRegionCache>* Current = Regions.Find(Search.RegionKey);
	if (!Current || Current->Get() != Search.Region)
	{
		BeginPathSearch(Search);
	}
	else
	{
		Search.Region->LastUsedSeconds = FPlatformTime::Seconds();
	}
	if (!Search.bDone)
	{
		const bool bEnded = Search.Pathfinder->AdvanceSearch([StartCycles, Left]
		{
			// After each node: the frame's budget is spent once this step has used what was left of it.
			return FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles) >= Left;
		});
		if (bEnded)
		{
			FinishPathSearch(Search);
		}
	}
	const double Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	SpendSearchBudget(Seconds);
	Search.Seconds += Seconds;
	Search.SampleSeconds += Counters.SampleSeconds - SampleSecondsBefore;
	Search.LongestStepSeconds = FMath::Max(Search.LongestStepSeconds, Seconds);
	++Search.Steps;
	if (Search.bDone)
	{
		Search.DoneSeconds = FPlatformTime::Seconds();
		RecordSearch(Search);
	}
	return Search.bDone;
}

void UVoxelSurfaceNavigationSubsystem::RecordSearch(const FPathSearch& Search)
{
	const FVoxelSurfacePathStats& Stats = Search.Stats;
	LastStats = Stats;
	++SearchCount;
	Counters.NodesExpanded += Stats.NodesExpanded;
	Counters.SearchSeconds += Search.Seconds;
	if (Search.Steps > 1)
	{
		++Counters.SearchesCarried;
		Counters.FramesCarried += Search.Steps - 1;
	}
	const float LogSlowMs = CVarNavLogSlowSearchMs.GetValueOnGameThread();
	if (LogSlowMs > 0.f && (Search.Seconds * 1000.0 >= LogSlowMs || Search.LongestStepSeconds * 1000.0 >= LogSlowMs))
	{
		UE_LOG(LogVoxelNavigation, Log, TEXT("[NavSlow] %.2f ms (sampling %.2f) in %d step(s), the longest %.2f: %s, %.0f uu, %d nodes, %d samples%s%s%s%s%s"),
			Search.Seconds * 1000.0, Search.SampleSeconds * 1000.0, Search.Steps, Search.LongestStepSeconds * 1000.0,
			Search.bFound ? TEXT("ok") : TEXT("failed"), FVector::Dist(Search.From, Search.To), Stats.NodesExpanded, Stats.HeightSamples,
			Stats.bPartial ? TEXT(" partial") : TEXT(""), Stats.bGoalInPocket ? TEXT(" pocket") : TEXT(""),
			Stats.bSamplesCapped ? TEXT(" capped") : TEXT(""), Stats.bGoalSnapped ? TEXT(" snapped") : TEXT(""),
			Stats.NodesExpanded >= Params.MaxNodes ? TEXT(" budget") : TEXT(""));
	}
	if (CVarNavDebug.GetValueOnGameThread() > 0)
	{
		if (Search.bFound)
		{
			TArray<FVector> Drawn = Search.Points;
			Drawn.Insert(Search.From, 0);
			DrawPath(Drawn, 6.f, Stats.bPartial ? FLinearColor::Yellow : FLinearColor::Green);
		}
		UE_LOG(LogVoxelNavigation, Verbose, TEXT("FindPath %s -> %s: %s, %d nodes, %d samples, %d raw cells -> %d points%s"),
			*Search.From.ToCompactString(), *Search.To.ToCompactString(), Search.bFound ? TEXT("ok") : TEXT("FAILED"), Stats.NodesExpanded,
			Stats.HeightSamples, Stats.RawCells, Search.Points.Num(), Stats.bPartial ? TEXT(" (partial)") : TEXT(""));
	}
}

int32 UVoxelSurfaceNavigationSubsystem::StartPathSearch(const FVector& From, const FVector& To)
{
	if (!ResolveChunkManager() || !IsReady())
	{
		return 0;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelNav_StartPathSearch);
	ApplyCVars();
	const int32 Handle = NextPathSearchHandle;
	NextPathSearchHandle = NextPathSearchHandle >= TNumericLimits<int32>::Max() ? 1 : NextPathSearchHandle + 1;
	FPathSearch& Search = *PathSearches.Add(Handle, MakeUnique<FPathSearch>());
	Search.From = From;
	Search.To = To;
	++Counters.Searches;
	const uint64 StartCycles = FPlatformTime::Cycles64();
	const double SampleSecondsBefore = Counters.SampleSeconds;
	// Its start and goal found and its open list seeded (the cells that takes are sampled now, whatever the budget).
	BeginPathSearch(Search);
	Search.Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	Search.SampleSeconds = Counters.SampleSeconds - SampleSecondsBefore;
	SpendSearchBudget(Search.Seconds);
	if (Search.bDone)
	{
		Search.Steps = 1;
		Search.LongestStepSeconds = Search.Seconds;
		Search.DoneSeconds = FPlatformTime::Seconds();
		RecordSearch(Search);
		return Handle;
	}
	// It goes on at once unless searches that began before it still wait for the budget: those go first, in the order
	// they began (the tick takes them up, then this one).
	if (PathSearchQueue.Num() == 0)
	{
		StepPathSearch(Search);
	}
	if (!Search.bDone)
	{
		PathSearchQueue.Add(Handle);
	}
	return Handle;
}

EVoxelPathSearchState UVoxelSurfaceNavigationSubsystem::PollPathSearch(int32 Handle, TArray<FVector>& OutPoints, FVoxelSurfacePathStats& OutStats,
	bool& bOutFound)
{
	OutPoints.Reset();
	bOutFound = false;
	TUniquePtr<FPathSearch>* Found = PathSearches.Find(Handle);
	if (!Found || !*Found)
	{
		return EVoxelPathSearchState::Unknown;
	}
	FPathSearch& Search = **Found;
	if (!Search.bDone)
	{
		return EVoxelPathSearchState::Running;
	}
	OutPoints = MoveTemp(Search.Points);
	OutStats = Search.Stats;
	bOutFound = Search.bFound;
	PathSearches.Remove(Handle);
	return EVoxelPathSearchState::Done;
}

void UVoxelSurfaceNavigationSubsystem::CancelPathSearch(int32 Handle)
{
	PathSearches.Remove(Handle);
	PathSearchQueue.Remove(Handle);
}

void UVoxelSurfaceNavigationSubsystem::AdvancePathSearches()
{
	// The searches carried from earlier frames, in the order they began, while the frame's budget lasts.
	int32 Index = 0;
	while (Index < PathSearchQueue.Num())
	{
		TUniquePtr<FPathSearch>* Found = PathSearches.Find(PathSearchQueue[Index]);
		if (!Found || !*Found || (*Found)->bDone)
		{
			PathSearchQueue.RemoveAt(Index);
			continue;
		}
		if (!StepPathSearch(**Found))
		{
			break; // the budget is spent: the rest wait, in their order
		}
		PathSearchQueue.RemoveAt(Index);
	}
	// Ended searches nobody asked for (their walker gone) are dropped after a while.
	if (PathSearches.Num() > PathSearchQueue.Num())
	{
		const double Now = FPlatformTime::Seconds();
		for (auto It = PathSearches.CreateIterator(); It; ++It)
		{
			if (!It.Value() || (It.Value()->bDone && Now - It.Value()->DoneSeconds > 30.0))
			{
				It.RemoveCurrent();
			}
		}
	}
}

bool UVoxelSurfaceNavigationSubsystem::FindPath(const FVector& From, const FVector& To, TArray<FVector>& OutPoints)
{
	FVoxelSurfacePathStats Stats;
	return FindPathWithStats(From, To, OutPoints, Stats);
}

bool UVoxelSurfaceNavigationSubsystem::ProjectToSurface(const FVector& Location, FVector& OutOnSurface)
{
	if (!ResolveChunkManager() || !IsReady())
	{
		OutOnSurface = Location;
		return false;
	}
	const uint64 StartCycles = FPlatformTime::Cycles64();
	ApplyCVars();
	// Along local up: the edit-merged surface when loaded, the analytic one otherwise.
	UVoxelChunkManager* ChunkMgr = ChunkManager.Get();
	FVoxelSurfaceSample Sample;
	OutOnSurface = ChunkMgr->QueryEditMergedSurfacePoint(Location, Sample) ? Sample.Position : ChunkMgr->GetGeneratedSurfacePoint(Location);
	++Counters.Queries;
	Counters.QuerySeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	return true;
}

bool UVoxelSurfaceNavigationSubsystem::IsWalkableAt(const FVector& Location)
{
	if (!ResolveChunkManager() || !IsReady())
	{
		return false;
	}
	const uint64 StartCycles = FPlatformTime::Cycles64();
	ON_SCOPE_EXIT
	{
		++Counters.Queries;
		Counters.QuerySeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	};
	ApplyCVars();
	FRegionCache& Region = RegionFor(Location);
	FVector FramePoint;
	if (!Region.Frame.ToFrame(Location, FramePoint))
	{
		return false;
	}
	const FIntPoint Cell = CellOf(FramePoint);
	if (IsCellBlocked(Region, Cell))
	{
		return false;
	}
	const float Height = HeightForCell(Region, Cell);
	const FVector2D Centre = CellCentre(Cell);
	return !IsUnderwaterIn(Region, Centre.X, Centre.Y, Height);
}

int32 UVoxelSurfaceNavigationSubsystem::AddBlockedBox(const FBox& WorldBox)
{
	FBlockedBox Entry;
	Entry.Handle = NextBlockHandle++;
	Entry.Box = FBox2D(FVector2D(WorldBox.Min.X, WorldBox.Min.Y), FVector2D(WorldBox.Max.X, WorldBox.Max.Y));
	Entry.Box3D = WorldBox;
	BlockedBoxes.Add(Entry);
	return Entry.Handle;
}

void UVoxelSurfaceNavigationSubsystem::RemoveBlockedBox(int32 Handle)
{
	BlockedBoxes.RemoveAll([Handle](const FBlockedBox& Box) { return Box.Handle == Handle; });
}

void UVoxelSurfaceNavigationSubsystem::BlockCellsTemporarily(const FVector& Location, float Radius, float Seconds)
{
	if (!GetWorld())
	{
		return;
	}
	ApplyCVars();
	const double Expire = GetWorld()->GetTimeSeconds() + FMath::Max(Seconds, 0.1f);
	if (RegionFor(Location).Frame.BlocksInSpace())
	{
		// A planet: the block is a sphere about the point, tested against each cell's surface point.
		TempSpheres.Add(FTempSphere{ Location, Radius, Expire });
		return;
	}
	const FIntPoint Centre = CellOf(Location);
	const int32 R = FMath::Max(0, FMath::CeilToInt(Radius / Params.CellSize));
	for (int32 DX = -R; DX <= R; ++DX)
	{
		for (int32 DY = -R; DY <= R; ++DY)
		{
			const FIntPoint Cell(Centre.X + DX, Centre.Y + DY);
			if (FVector2D::Distance(CellCentre(Cell), FVector2D(Location.X, Location.Y)) <= Radius + Params.CellSize * 0.5f)
			{
				TempBlocks.Add(FTempBlock{Cell, Expire});
				TempBlockedCells.Add(Cell);
			}
		}
	}
}

void UVoxelSurfaceNavigationSubsystem::InvalidateAll()
{
	Regions.Reset();
	CachedCells = 0;
}

int32 UVoxelSurfaceNavigationSubsystem::InvalidateTileCells(TMap<FIntPoint, TUniquePtr<FNavTile>>& InTiles, const FIntPoint& MinCell,
	const FIntPoint& MaxCell, bool bOnlyAnalytic)
{
	int32 Cleared = 0;
	const FIntPoint MinTile(FloorDiv(MinCell.X, TileSize), FloorDiv(MinCell.Y, TileSize));
	const FIntPoint MaxTile(FloorDiv(MaxCell.X, TileSize), FloorDiv(MaxCell.Y, TileSize));
	if (MaxTile.X < MinTile.X || MaxTile.Y < MinTile.Y)
	{
		return 0;
	}
	// The tiles to visit: the rectangle's, or the cached ones inside it when the rectangle holds more tiles than are cached
	// (a box projected across a planet's region frame spans millions of tiles; spherical Phase 6, P6.5).
	TArray<FIntPoint, TInlineAllocator<64>> Keys;
	const int64 RectTiles = (static_cast<int64>(MaxTile.X) - MinTile.X + 1) * (static_cast<int64>(MaxTile.Y) - MinTile.Y + 1);
	if (RectTiles > InTiles.Num())
	{
		for (const TPair<FIntPoint, TUniquePtr<FNavTile>>& Pair : InTiles)
		{
			if (Pair.Key.X >= MinTile.X && Pair.Key.X <= MaxTile.X && Pair.Key.Y >= MinTile.Y && Pair.Key.Y <= MaxTile.Y)
			{
				Keys.Add(Pair.Key);
			}
		}
	}
	else
	{
		for (int32 TX = MinTile.X; TX <= MaxTile.X; ++TX)
		{
			for (int32 TY = MinTile.Y; TY <= MaxTile.Y; ++TY)
			{
				Keys.Add(FIntPoint(TX, TY));
			}
		}
	}
	for (const FIntPoint& Key : Keys)
	{
		const int32 TX = Key.X, TY = Key.Y;
		TUniquePtr<FNavTile>* Tile = InTiles.Find(Key);
		if (!Tile || !*Tile)
		{
			continue;
		}
		const int32 X0 = FMath::Max(MinCell.X - TX * TileSize, 0);
		const int32 X1 = FMath::Min(MaxCell.X - TX * TileSize, TileSize - 1);
		const int32 Y0 = FMath::Max(MinCell.Y - TY * TileSize, 0);
		const int32 Y1 = FMath::Min(MaxCell.Y - TY * TileSize, TileSize - 1);
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			for (int32 X = X0; X <= X1; ++X)
			{
				const int32 Index = Y * TileSize + X;
				if ((*Tile)->Sampled[Index] && (!bOnlyAnalytic || !(*Tile)->FromLoaded[Index]))
				{
					(*Tile)->Sampled[Index] = false;
					++Cleared;
				}
			}
		}
	}
	return Cleared;
}

void UVoxelSurfaceNavigationSubsystem::InvalidateBox(const FBox& WorldBox)
{
	if (Params.CellSize <= 0.f)
	{
		return;
	}
	InvalidateBox(WorldBox, false);
}

void UVoxelSurfaceNavigationSubsystem::HandleChunkLoaded(FIntVector ChunkCoord)
{
	const UVoxelChunkManager* ChunkMgr = ChunkManager.Get();
	const UVoxelWorldConfiguration* Config = ChunkMgr ? ChunkMgr->GetConfiguration() : nullptr;
	if (!Config || Params.CellSize <= 0.f)
	{
		return;
	}
	// Cells over this chunk that were estimated analytically now have real (edit-merged) data.
	const FBox Bounds = FVoxelCoordinates::ChunkToWorldBounds(ChunkCoord, Config->ChunkSize, Config->VoxelSize).ShiftBy(Config->WorldOrigin);
	InvalidateBox(Bounds, true);
}

void UVoxelSurfaceNavigationSubsystem::HandleChunkEdited(const FIntVector& ChunkCoord, EEditSource Source, const FVector& EditCenter, float EditRadius)
{
	if (Params.CellSize <= 0.f)
	{
		return;
	}
	// System edits (stamps, region edits, a load) give no centre (zero, radius 0): the edited chunk is the area. On a planet
	// the zero vector is its centre, and a box there projected into every cached region's frame spanned the planet: a
	// dungeon stamp on the 1,000 km test planet held the game thread for minutes (spherical Phase 6, P6.5).
	if (EditRadius <= 0.f && EditCenter.IsZero())
	{
		const UVoxelChunkManager* ChunkMgr = ChunkManager.Get();
		const UVoxelWorldConfiguration* Config = ChunkMgr ? ChunkMgr->GetConfiguration() : nullptr;
		if (!Config)
		{
			return;
		}
		const FBox Bounds = FVoxelCoordinates::ChunkToWorldBounds(ChunkCoord, Config->ChunkSize, Config->VoxelSize).ShiftBy(Config->WorldOrigin).ExpandBy(Params.CellSize);
		InvalidateBox(Bounds, false);
		return;
	}
	const float Pad = EditRadius + Params.CellSize;
	InvalidateBox(FBox(EditCenter - FVector(Pad), EditCenter + FVector(Pad)), false);
}

// ---------------------------------------------------------------------------
// Planets (spherical Phase 4, WM-SY11)
// ---------------------------------------------------------------------------

FVoxelNavFrame FVoxelNavFrame::MakeIdentity()
{
	return FVoxelNavFrame();
}

FVoxelNavFrame FVoxelNavFrame::MakePlanet(const FVector& InCenter, double InRadius, const FVector& Direction, const FIntPoint& InRegion)
{
	FVoxelNavFrame Frame;
	Frame.bIdentity = false;
	Frame.Region = InRegion;
	Frame.Center = InCenter;
	Frame.Radius = FMath::Max(InRadius, 1.0);
	Frame.Up = Direction.IsNearlyZero() ? FVector::UpVector : Direction.GetSafeNormal();
	FVoxelCubeSphere::GetTangentFrame(Frame.Up, Frame.East, Frame.North);
	return Frame;
}

bool FVoxelNavFrame::ToFrame(const FVector& World, FVector& OutFramePoint) const
{
	if (bIdentity)
	{
		OutFramePoint = World;
		return true;
	}
	const FVector ToPoint = World - Center;
	const double Distance = ToPoint.Size();
	if (Distance < UE_KINDA_SMALL_NUMBER)
	{
		return false;
	}
	const FVector Direction = ToPoint / Distance;
	const double Along = FVector::DotProduct(Direction, Up);
	if (Along < 0.5)
	{
		return false;
	}
	// The direction's line meets the tangent plane at Radius / Along along it.
	const double Scale = Radius / Along;
	OutFramePoint = FVector(FVector::DotProduct(Direction, East) * Scale, FVector::DotProduct(Direction, North) * Scale, Distance - Radius);
	return true;
}

FVector FVoxelNavFrame::DirectionAt(double X, double Y) const
{
	if (bIdentity)
	{
		return FVector::UpVector;
	}
	return (Up * Radius + East * X + North * Y).GetSafeNormal();
}

FVector FVoxelNavFrame::ToWorld(const FVector& FramePoint) const
{
	if (bIdentity)
	{
		return FramePoint;
	}
	return Center + DirectionAt(FramePoint.X, FramePoint.Y) * (Radius + FramePoint.Z);
}

FVector FVoxelNavFrame::UpAt(const FVector& World) const
{
	if (bIdentity)
	{
		return FVector::UpVector;
	}
	return (World - Center).GetSafeNormal();
}

FBox2D FVoxelNavFrame::FootprintOf(const FBox& WorldBox) const
{
	if (bIdentity)
	{
		return FBox2D(FVector2D(WorldBox.Min.X, WorldBox.Min.Y), FVector2D(WorldBox.Max.X, WorldBox.Max.Y));
	}
	// The box's corners in the frame give a cell rectangle (its sides along up project inside it). Corners deep inside
	// the planet are no surface any frame shows (their directions fan out over the whole sphere).
	FBox2D Rect(ForceInit);
	for (int32 Corner = 0; Corner < 8; ++Corner)
	{
		const FVector Point((Corner & 1) ? WorldBox.Max.X : WorldBox.Min.X, (Corner & 2) ? WorldBox.Max.Y : WorldBox.Min.Y,
			(Corner & 4) ? WorldBox.Max.Z : WorldBox.Min.Z);
		FVector FramePoint;
		if (FVector::DistSquared(Point, Center) >= FMath::Square(0.5 * Radius) && ToFrame(Point, FramePoint))
		{
			Rect += FVector2D(FramePoint.X, FramePoint.Y);
		}
	}
	return Rect;
}

UVoxelSurfaceNavigationSubsystem::FRegionCache& UVoxelSurfaceNavigationSubsystem::RegionFor(const FVector& World)
{
	// The one place the kind of world is read: a heightmap world has one region, the identity frame's; a planet's are the
	// cells of its region grid, each with the tangent frame at its centre.
	const FIntPoint Region = bPlanet ? RegionGrid.CellOfDirection((World - PlanetCenter).GetSafeNormal()) : FIntPoint::ZeroValue;
	TUniquePtr<FRegionCache>& Cache = Regions.FindOrAdd(Region);
	if (!Cache)
	{
		Cache = MakeUnique<FRegionCache>();
		Cache->Frame = bPlanet
			? FVoxelNavFrame::MakePlanet(PlanetCenter, PlanetRadius, RegionGrid.CellCentreDirection(Region), Region)
			: FVoxelNavFrame::MakeIdentity();
	}
	Cache->LastUsedSeconds = FPlatformTime::Seconds();
	return *Cache;
}

FVoxelSurfaceNavParams UVoxelSurfaceNavigationSubsystem::ParamsIn(const FRegionCache& Region) const
{
	if (Region.Frame.bIdentity)
	{
		return Params;
	}
	// A planet: altitudes for heights, the water over the region the altitude plane level - PlanetRadius.
	FVoxelSurfaceNavParams FrameParams = Params;
	if (Params.WaterSampler)
	{
		// A lake or a river reach in the world: each cell asks the world at its own place, the frame's point taken back
		// to the world (in place of one level a region).
		TWeakObjectPtr<const UVoxelChunkManager> WeakManager(ChunkManager.Get());
		const FVoxelNavFrame Frame = Region.Frame;
		FrameParams.WaterSampler = [WeakManager, Frame](double X, double Y, float Height, FVoxelWaterSample& Out)
		{
			const UVoxelChunkManager* Manager = WeakManager.Get();
			return Manager && Manager->SampleWater(Frame.ToWorld(FVector(X, Y, Height)), Out);
		};
		return FrameParams;
	}
	FrameParams.bHasWater = false;
	FrameParams.Water = FVoxelWaterLevels();
	const FVoxelWaterLevelRange Range = RegionWater(Region);
	if (Range.bAny && PlanetWater.IsRadial())
	{
		FrameParams.Water = FVoxelSeaSurface::MakePlane(Range.GetLevel() - PlanetRadius);
	}
	return FrameParams;
}

FVoxelWaterLevelRange UVoxelSurfaceNavigationSubsystem::RegionWater(const FRegionCache& Region) const
{
	// The region's box: its centre on the datum sphere, a region across each way (regions are PlanetNavRegionSize wide).
	return PlanetWater.GetRange(FBox::BuildAABB(Region.Frame.Center + Region.Frame.Up * Region.Frame.Radius, FVector(PlanetNavRegionSize)));
}

bool UVoxelSurfaceNavigationSubsystem::IsUnderwaterIn(const FRegionCache& Region, double X, double Y, float Height) const
{
	if (Region.Frame.bIdentity)
	{
		return Params.IsUnderwater(X, Y, Height);
	}
	if (Params.WaterSampler)
	{
		// Per cell, at its own place in the world.
		const UVoxelChunkManager* ChunkMgr = ChunkManager.Get();
		FVoxelWaterSample Over;
		return ChunkMgr && ChunkMgr->SampleWater(Region.Frame.ToWorld(FVector(X, Y, Height)), Over) && Over.Depth > Params.MaxWadeDepth;
	}
	const FVoxelWaterLevelRange Range = RegionWater(Region);
	return Range.bAny && PlanetWater.IsRadial() && PlanetRadius + Height < Range.GetLevel() - Params.MaxWadeDepth;
}

bool UVoxelSurfaceNavigationSubsystem::CachedHeightForCell(const FRegionCache& Region, const FIntPoint& Cell, float& OutHeight) const
{
	const FIntPoint TileKey(FloorDiv(Cell.X, TileSize), FloorDiv(Cell.Y, TileSize));
	const TUniquePtr<FNavTile>* Tile = Region.Tiles.Find(TileKey);
	if (!Tile || !*Tile)
	{
		return false;
	}
	const int32 Index = (Cell.Y - TileKey.Y * TileSize) * TileSize + (Cell.X - TileKey.X * TileSize);
	if (!(*Tile)->Sampled[Index])
	{
		return false;
	}
	OutHeight = (*Tile)->Heights[Index];
	return true;
}

float UVoxelSurfaceNavigationSubsystem::HeightForCell(FRegionCache& Region, const FIntPoint& Cell)
{
	const FIntPoint TileKey(FloorDiv(Cell.X, TileSize), FloorDiv(Cell.Y, TileSize));
	TUniquePtr<FNavTile>& Tile = Region.Tiles.FindOrAdd(TileKey);
	if (!Tile)
	{
		Tile = MakeUnique<FNavTile>();
	}
	const int32 Index = (Cell.Y - TileKey.Y * TileSize) * TileSize + (Cell.X - TileKey.X * TileSize);
	if (Tile->Sampled[Index])
	{
		return Tile->Heights[Index];
	}
	// The surface on the cell centre's up-line (its direction on a planet): edit-merged when its chunk is loaded, analytic
	// otherwise. On a heightmap world the frame's height is the world Z, on a planet the altitude.
	const uint64 StartCycles = FPlatformTime::Cycles64();
	const FVector2D Centre = CellCentre(Cell);
	const FVector Probe = Region.Frame.ToWorld(FVector(Centre.X, Centre.Y, 0.0));
	// The analytic fallback reads GetGeneratedSurfacePoint, the relief's top, so a path over unloaded ground meets the ground
	// the voxels will have. Cold route medians, top against height: 13.095 ms to 13.195 over 30 routes, 14.00 to 13.92 on the
	// 17 that hit the sample cap (D233); loaded cells dominate those routes. A route over unloaded ground alone costs more: on
	// a block relief world about 1.3 us a cell on the height against 5.3 to 5.9 on the top, on VoxelDemo 2.62 against 9.78
	// and a cold route's mean 0.96 against 3.74 ms.
	float Height = 0.f;
	bool bLoaded = false;
	if (UVoxelChunkManager* ChunkMgr = ChunkManager.Get())
	{
		FVoxelSurfaceSample Sample;
		bLoaded = ChunkMgr->QueryEditMergedSurfacePoint(Probe, Sample);
		if (Region.Frame.bIdentity)
		{
			Height = bLoaded ? static_cast<float>(Sample.Position.Z) : ChunkMgr->GetGeneratedSurfacePoint(FVector(Centre.X, Centre.Y, 0.0)).Z;
		}
		else
		{
			Height = bLoaded ? Sample.Altitude : ChunkMgr->GetAltitudeAt(ChunkMgr->GetGeneratedSurfacePoint(Probe));
		}
	}
	Tile->Heights[Index] = Height;
	Tile->Sampled[Index] = true;
	Tile->FromLoaded[Index] = bLoaded;
	++Region.Cells;
	++CachedCells;
	++Counters.CellsSampled;
	Counters.SampleSeconds += FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	return Height;
}

bool UVoxelSurfaceNavigationSubsystem::IsCellBlocked(FRegionCache& Region, const FIntPoint& Cell)
{
	if (TempBlockedCells.Contains(Cell))
	{
		return true;
	}
	const FVector2D Centre = CellCentre(Cell);
	if (!Region.Frame.BlocksInSpace())
	{
		// A heightmap world's cell is its footprint. Outside the world is blocked, water on or off (WM-I2, KI9): past an
		// island's R + falloff generation writes only a flat floor, which with water off would otherwise read as walkable
		// ground.
		if (const UVoxelChunkManager* ChunkMgr = ChunkManager.Get())
		{
			if (!ChunkMgr->IsInsideWorld(Centre.X, Centre.Y))
			{
				return true;
			}
		}
		for (const FBlockedBox& Box : BlockedBoxes)
		{
			if (Box.Box.IsInside(Centre))
			{
				return true;
			}
		}
		return false;
	}
	// A planet's cell is its surface point: the temporary spheres and the boxes in space.
	if (TempSpheres.Num() == 0 && BlockedBoxes.Num() == 0)
	{
		return false;
	}
	const FVector Ground = Region.Frame.ToWorld(FVector(Centre.X, Centre.Y, HeightForCell(Region, Cell)));
	for (const FTempSphere& Block : TempSpheres)
	{
		if (FVector::Dist(Ground, Block.Center) <= Block.Radius + Params.CellSize * 0.5f)
		{
			return true;
		}
	}
	for (const FBlockedBox& Box : BlockedBoxes)
	{
		if (Box.Box3D.IsInsideOrOn(Ground))
		{
			return true;
		}
	}
	return false;
}

void UVoxelSurfaceNavigationSubsystem::InvalidateBox(const FBox& WorldBox, bool bOnlyAnalytic)
{
	for (TPair<FIntPoint, TUniquePtr<FRegionCache>>& Pair : Regions)
	{
		FRegionCache* Region = Pair.Value.Get();
		if (!Region)
		{
			continue;
		}
		const FBox2D Rect = Region->Frame.FootprintOf(WorldBox);
		if (!Rect.bIsValid)
		{
			continue;
		}
		const int32 Cleared = InvalidateTileCells(Region->Tiles, CellOf(FVector(Rect.Min, 0.0)), CellOf(FVector(Rect.Max, 0.0)), bOnlyAnalytic);
		Region->Cells -= Cleared;
		CachedCells -= Cleared;
	}
}

// ---------------------------------------------------------------------------
// Debug
// ---------------------------------------------------------------------------

void UVoxelSurfaceNavigationSubsystem::SetDebugFocus(const FVector& Location, float Radius)
{
	DebugFocus = Location;
	DebugFocusRadius = Radius;
}

void UVoxelSurfaceNavigationSubsystem::DrawPath(const TArray<FVector>& Points, float Seconds, FLinearColor Color)
{
	if (!GetWorld() || Points.Num() == 0)
	{
		return;
	}
	FDebugPath Path;
	Path.Points = Points;
	Path.ExpireTime = GetWorld()->GetTimeSeconds() + Seconds;
	Path.Color = Color;
	DebugPaths.Add(MoveTemp(Path));
}

void UVoxelSurfaceNavigationSubsystem::DrawDebug()
{
#if ENABLE_DRAW_DEBUG
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	for (int32 i = DebugPaths.Num() - 1; i >= 0; --i)
	{
		const FDebugPath& Path = DebugPaths[i];
		if (Path.ExpireTime <= Now)
		{
			DebugPaths.RemoveAtSwap(i);
			continue;
		}
		const FColor Color = Path.Color.ToFColor(true);
		// 40 uu above the ground along local up (radial on a planet).
		const FVoxelNavFrame& Frame = RegionFor(Path.Points[0]).Frame;
		auto Lift = [&Frame](const FVector& Point)
		{
			return Point + Frame.UpAt(Point) * 40.0;
		};
		for (int32 p = 0; p < Path.Points.Num(); ++p)
		{
			const FVector P = Lift(Path.Points[p]);
			DrawDebugSphere(World, P, 20.f, 8, Color, false, 0.f, 0, 2.f);
			if (p > 0)
			{
				DrawDebugLine(World, Lift(Path.Points[p - 1]), P, Color, false, 0.f, 0, 4.f);
			}
		}
	}

	if (CVarNavDebug.GetValueOnGameThread() <= 0 || DebugFocusRadius <= 0.f || !ResolveChunkManager() || !IsReady())
	{
		return;
	}
	ApplyCVars();
	// The region frame's cells around the focus, drawn on the ground in the frame's orientation (the identity's on a
	// heightmap world).
	FRegionCache& Region = RegionFor(DebugFocus);
	FVector FocusPoint;
	if (!Region.Frame.ToFrame(DebugFocus, FocusPoint))
	{
		return;
	}
	const FIntPoint FocusCell = CellOf(FocusPoint);
	const int32 R = FMath::Clamp(FMath::CeilToInt(DebugFocusRadius / Params.CellSize), 1, 24);
	for (int32 DX = -R; DX <= R; ++DX)
	{
		for (int32 DY = -R; DY <= R; ++DY)
		{
			const FIntPoint Cell(FocusCell.X + DX, FocusCell.Y + DY);
			const float H = HeightForCell(Region, Cell);
			const FVector2D C = CellCentre(Cell);
			const FVector Ground = Region.Frame.ToWorld(FVector(C.X, C.Y, H));
			const FVector Up = Region.Frame.UpAt(Ground);
			FColor Color = FColor::Yellow;
			const FIntPoint TileKey(FloorDiv(Cell.X, TileSize), FloorDiv(Cell.Y, TileSize));
			if (const TUniquePtr<FNavTile>* Tile = Region.Tiles.Find(TileKey))
			{
				const int32 Index = (Cell.Y - TileKey.Y * TileSize) * TileSize + (Cell.X - TileKey.X * TileSize);
				Color = (*Tile && (*Tile)->FromLoaded[Index]) ? FColor::Green : FColor::Yellow;
			}
			if (IsCellBlocked(Region, Cell)) // blocked boxes, repath blocks, outside the world
			{
				Color = FColor::Magenta;
			}
			else if (IsUnderwaterIn(Region, C.X, C.Y, H))
			{
				Color = FColor::Red;
			}
			const FQuat Rotation = FRotationMatrix::MakeFromXZ(Region.Frame.East, Up).ToQuat();
			DrawDebugBox(World, Ground + Up * 10.0, FVector(Params.CellSize * 0.45f, Params.CellSize * 0.45f, 2.f), Rotation, Color, false, 0.f, 0, 1.f);
		}
	}
#endif
}
