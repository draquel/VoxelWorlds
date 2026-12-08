// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCollisionManager.h"
#include "VoxelWorldsSettings.h"
#include "VoxelBoundedDrain.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelChunkManager.h"
#include "VoxelEditManager.h"
#include "VoxelWorkerJobGuard.h"
#include "VoxelCoordinates.h"
#include "ChunkRenderData.h"
#include "IVoxelMesher.h"
#include "VoxelMeshingTypes.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "Misc/ScopeExit.h"
#include "VoxelNeighborSliceExtraction.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Engine/CollisionProfile.h"
#include "DrawDebugHelpers.h"
#include "Algo/BinarySearch.h"
#include "Serialization/ArchiveCountMem.h"
#include "Async/Async.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/IConsoleManager.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectGlobals.h"
#include "ProfilingDebugging/CsvProfiler.h"

// Chaos physics includes (UE5 always uses Chaos)
#include "Chaos/TriangleMeshImplicitObject.h"
#include "VoxelResidencyStats.h"
#include "VoxelTickBudget.h"
#include "VoxelMaterialRegistry.h"
#include "Hash/CityHash.h"

DEFINE_LOG_CATEGORY_STATIC(LogVoxelCollision, Log, All);

// A CSV profile's columns of a frame's collision component creations (G320): their time, and those made over an object of their name.
CSV_DEFINE_CATEGORY(VoxelCollision, true);

// ==================== Tier 0 pawn-centred, speed-aware collision cvars (see UVoxelCollisionManager::Update) ====================

static TAutoConsoleVariable<float> CVarCollisionBaseRadius(
	TEXT("voxel.Collision.BaseRadius"),
	0.0f,
	TEXT("Base collision radius (uu). <= 0 uses the configured radius (ViewDistance * 0.5)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionLeadSeconds(
	TEXT("voxel.Collision.LeadSeconds"),
	0.75f,
	TEXT("Seconds of focus velocity added to the collision radius as forward lead ")
	TEXT("(effective radius = base + speed * LeadSeconds)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionResweepSeconds(
	TEXT("voxel.Collision.ResweepSeconds"),
	1.0f,
	TEXT("Re-run the collision decision sweep at least this often (seconds) even when the focus is stationary, so ")
	TEXT("chunks that finish loading around a pawn that stopped after a teleport still get collision. 0 = movement only."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionJumpIsCut(
	TEXT("voxel.Collision.JumpIsCut"),
	1,
	TEXT("G282: 1 = a focus that moves more than a chunk in one tick has jumped (a teleport, a respawn): the shell takes no speed ")
	TEXT("from it, so its radius does not reach back over the place left; 0 = the jump counts as speed, as before. The project's ")
	TEXT("value is UVoxelWorldsSettings::bCollisionJumpIsCut; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionMoveUpdateThreshold(
	TEXT("voxel.Collision.MoveUpdateThreshold"),
	200.0f,
	TEXT("Min focus movement (uu) between collision decision sweeps."),
	ECVF_Default);

// ---- Tier 1: cook throughput + path/descent coverage ----

static TAutoConsoleVariable<int32> CVarCollisionMaxApplies(
	TEXT("voxel.Collision.MaxAppliesPerFrame"),
	4,
	TEXT("Max collision cooks physics-registered per frame. Higher keeps collision up during sustained traversal, "
	     "at some game-thread cost. Clamped [1,16]."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionMaxAsyncTasks(
	TEXT("voxel.Collision.MaxAsyncTasks"),
	0,
	TEXT("Override max concurrent async collision cook tasks. 0 = use the configured value. Clamped [1,8]."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionLookAheadChunks(
	TEXT("voxel.Collision.LookAheadChunks"),
	2,
	TEXT("Force-cook this many chunks ahead along the pawn's horizontal velocity — plus the "
	     "chunk it is descending into — at top priority, so ground under imminent (incl. downhill) footfalls is "
	     "cooked before entry. 0 disables path coverage."),
	ECVF_Default);

// ---- G283: the cooks a teleport repeats ----

static TAutoConsoleVariable<int32> CVarCollisionSkipNoSurface(
	TEXT("voxel.Collision.SkipNoSurface"),
	1,
	TEXT("G283: 1 = a chunk whose cook would read no surface (its voxels and the planes it reads of its 26 neighbours all air or ")
	TEXT("all solid) is ready-empty without the mesher: on the game thread when it and its neighbours are held uniform, else on ")
	TEXT("the cook's worker before the copy; 0 = every such chunk is meshed, as before. The project's value is ")
	TEXT("UVoxelWorldsSettings::bCollisionSkipNoSurface; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionArrivalShortcuts(
	TEXT("voxel.Collision.ArrivalShortcuts"),
	1,
	TEXT("G310 (A/B): 1 = when a chunk's voxels arrive, the check of each cooked neighbour that read it as air takes a uniform ")
	TEXT("chunk's slab from its value, and the slabs it must read (and a far-compressed neighbour's decode) are read on a worker ")
	TEXT("while the tick goes on; the outcomes are applied at the top of the collision manager's update in the same tick: the ")
	TEXT("same arrivals skipped and the same re-cooks requested. 0 = every slab read and every decode waited for in the ")
	TEXT("generation's apply, as before."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionCookAudit(
	TEXT("voxel.Collision.CookAudit"),
	0,
	TEXT("G283 diagnostic: 1 = every cook works out whether it would find no surface and meshes anyway, counting where the ")
	TEXT("prediction and the mesh disagree, and hashes its triangle mesh so a re-cook that builds the same one is counted ")
	TEXT("(voxel.Collision.CookStats). Costs a hash a cook; 0 = off."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionNeighborWait(
	TEXT("voxel.Collision.NeighborWait"),
	0,
	TEXT("G283, D196 (decided by the user on 2026-11-25: off; an A/B switch): 1 = a chunk's first cook away from every focus waits while one of ")
	TEXT("its 26 neighbours is still being generated, so it reads them instead of air and needs no re-cook when they arrive; ")
	TEXT("the chunks near a focus and the path coverage never wait. The project's value is ")
	TEXT("UVoxelWorldsSettings::bCollisionNeighborWait; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionRecookNearChunks(
	TEXT("voxel.Collision.RecookNearChunks"),
	2.0f,
	TEXT("G299, D201 (decided by the user on 2026-11-28: (b), on for every process at 2): N > 0 = a neighbour re-cook of a chunk whose\n")
	TEXT("centre is within N chunk widths of a focus queues as a first cook at its distance would; 0 = below every first cook (G32),\n")
	TEXT("as before D201 (the A/B switch). A machine whose cooks lag (a dedicated server process: four workers, the CPU generating\n")
	TEXT("its window) launches first cooks without end, so a re-cook below them was never launched and the server kept a cook that\n")
	TEXT("read a neighbour as air under a walking player, a few uu off the client's re-cooked collision at every chunk face. The\n")
	TEXT("project's value is UVoxelWorldsSettings::CollisionRecookNearChunks; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionNeighborWaitChunks(
	TEXT("voxel.Collision.NeighborWaitChunks"),
	2.0f,
	TEXT("G283, D196: with voxel.Collision.NeighborWait 1, a chunk whose centre is within this many chunk widths of a focus never ")
	TEXT("waits for its neighbours. The project's value is UVoxelWorldsSettings::CollisionNeighborWaitChunks."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarCollisionNeighborWaitMaxSeconds(
	TEXT("voxel.Collision.NeighborWaitMaxSeconds"),
	3.0f,
	TEXT("G283, D196: with voxel.Collision.NeighborWait 1, the longest a chunk's first cook waits for its neighbours, from when it ")
	TEXT("was queued, in seconds. The project's value is UVoxelWorldsSettings::CollisionNeighborWaitMaxSeconds."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCollisionFreeNames(
	TEXT("voxel.Collision.FreeNames"),
	1,
	TEXT("G320 (A/B): 1 = before a chunk's collision component or body setup is made under its chunk's name (VoxelCollision_X_Y_Z),\n")
	TEXT("an object still holding that name (the component a re-cook replaces, destroyed but not yet collected) is renamed out of\n")
	TEXT("the way, so the new one is made in fresh memory and the old one is collected like any destroyed component; 0 = the new one\n")
	TEXT("is made over the old object, as before: the engine destroys it in place, and for a component the game thread waits for\n")
	TEXT("the render thread to pass the old component's detach fence (8 to 20 ms a re-cook on a -game client). voxel.Collision.NameStats\n")
	TEXT("counts both."),
	ECVF_Default);

namespace VoxelCollisionNoSurface
{
	/** The path coverage's boost (ForcePathCoverage): a request at or above half of it is a footfall's and never waits. */
	constexpr float PathBoost = 1.0e6f;
}

// ==================== UVoxelCollisionComponent ====================

UVoxelCollisionComponent::UVoxelCollisionComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, LocalBounds(ForceInit)
{
	// Invisible, collision-only
	SetVisibility(false);
	SetHiddenInGame(true);
	bCastStaticShadow = false;
	bCastDynamicShadow = false;
	SetCanEverAffectNavigation(false);

	// Static: a chunk's collision is placed once, before it is registered, and replaced (never moved) when its chunk is
	// re-cooked. To the engine a Movable component is a dynamic movement base (MovementBaseUtility::IsDynamicBase): a
	// character standing on one sends and receives its position relative to that base, and this component is made on
	// each machine on its own (the container actor is not replicated), so neither side can resolve the other's. A client
	// then dropped every server correction and a dedicated server corrected every move of a client on terrain (G215).
	// With a static base both send world positions and a correction needs no base.
	Mobility = EComponentMobility::Static;

	// Use the standard "BlockAll" collision profile (WorldStatic, blocks all channels).
	// This ensures proper physics filter data for character movement sweeps (ECC_Pawn),
	// line traces (ECC_WorldStatic, ECC_Visibility), and camera collision (ECC_Camera).
	// Using individual SetCollisionResponse calls with no named profile can leave the
	// BodyInstance's filter data in an ambiguous state that sweeps don't detect.
	SetCollisionProfileName(UCollisionProfile::BlockAll_ProfileName);
}

void UVoxelCollisionComponent::SetCollisionBodySetup(UBodySetup* InBodySetup, const FBox& InLocalBounds)
{
	CollisionBodySetup = InBodySetup;
	LocalBounds = InLocalBounds;

	// Mark bounds dirty so broadphase picks up the new geometry
	UpdateBounds();
}

FBoxSphereBounds UVoxelCollisionComponent::CalcBounds(const FTransform& LocalToWorld) const
{
	if (LocalBounds.IsValid)
	{
		return FBoxSphereBounds(LocalBounds).TransformBy(LocalToWorld);
	}
	return FBoxSphereBounds(LocalToWorld.GetLocation(), FVector::ZeroVector, 0.f);
}

UVoxelCollisionManager::UVoxelCollisionManager()
{
}

// ==================== Lifecycle ====================

void UVoxelCollisionManager::Initialize(UVoxelWorldConfiguration* Config, UVoxelChunkManager* ChunkMgr)
{
	if (bIsInitialized)
	{
		UE_LOG(LogVoxelCollision, Warning, TEXT("VoxelCollisionManager::Initialize called when already initialized"));
		Shutdown();
	}

	if (!Config)
	{
		UE_LOG(LogVoxelCollision, Error, TEXT("VoxelCollisionManager::Initialize called with null configuration"));
		return;
	}

	if (!ChunkMgr)
	{
		UE_LOG(LogVoxelCollision, Error, TEXT("VoxelCollisionManager::Initialize called with null chunk manager"));
		return;
	}

	Configuration = Config;
	ChunkManager = ChunkMgr;

	// Get world from chunk manager's owner
	if (AActor* Owner = ChunkMgr->GetOwner())
	{
		CachedWorld = Owner->GetWorld();
	}

	if (!CachedWorld)
	{
		UE_LOG(LogVoxelCollision, Error, TEXT("VoxelCollisionManager::Initialize - Could not get world reference"));
		return;
	}

	// Create container actor for collision components
	FActorSpawnParameters SpawnParams;
	SpawnParams.Name = TEXT("VoxelCollisionContainer");
	SpawnParams.ObjectFlags |= RF_Transient;
	CollisionContainerActor = CachedWorld->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);

	if (!CollisionContainerActor)
	{
		UE_LOG(LogVoxelCollision, Error, TEXT("VoxelCollisionManager::Initialize - Failed to create collision container actor"));
		return;
	}

	// Add a root component to the container. Static, as the chunk components under it are: the engine refuses to attach a
	// static component to a parent that is not (the container stays at the world's zero for its whole life).
	USceneComponent* RootComponent = NewObject<USceneComponent>(CollisionContainerActor, TEXT("RootComponent"));
	RootComponent->SetMobility(EComponentMobility::Static);
	CollisionContainerActor->SetRootComponent(RootComponent);
	RootComponent->RegisterComponent();

	// Apply configuration
	CollisionLODLevel = Config->CollisionLODLevel;
	MaxAsyncCollisionTasks = FMath::Clamp(Config->MaxAsyncCollisionTasks, 1, 4);

	// Clear any existing state
	CollisionData.Empty();
	CookingQueue.Empty();
	CookingQueueSet.Empty();
	AsyncCollisionInProgress.Empty();

	// Drain any stale results from the MPSC queue
	{
		FAsyncCollisionResult Stale;
		while (CompletedCollisionQueue.Dequeue(Stale)) {}
	}

	// Reset cached state
	LastViewerPosition = FVector(FLT_MAX);
	bPendingInitialUpdate = true;
	FurtherFoci.Reset();
	LastSweepFurtherFoci.Reset();

	// Reset statistics
	TotalCollisionsGenerated = 0;
	TotalCollisionsRemoved = 0;
	TotalNeighborRecooks = 0;
	TotalNeighborArrivalsSkipped = 0;
	TotalNeighborArrivalsSkippedSolid = 0;
	TotalSkippedAtLaunch = 0;
	TotalArrivalUniformSlabs = 0;
	TotalArrivalChecksOnWorkers = 0;
	TotalArrivalWaits = 0;
	PendingNeighborRecooks.Empty();
	PendingArrivalChecks.Empty();
	ResetCookStats();
	ResetCreationStats();

#if !UE_BUILD_SHIPPING
	// What each garbage collection finds of this manager's destroyed objects (G320, G277's ground): a diagnostic count.
	PreGarbageCollectHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddUObject(this, &UVoxelCollisionManager::OnPreGarbageCollect);
#endif

	bIsInitialized = true;

	UE_LOG(LogVoxelCollision, Log, TEXT("VoxelCollisionManager initialized (Radius=%.0f, LOD=%d, MaxAsyncTasks=%d)"),
		CollisionRadius, CollisionLODLevel, MaxAsyncCollisionTasks);
}

void UVoxelCollisionManager::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Cancel all pending cooking
	CookingQueue.Empty();
	CookingQueueSet.Empty();
	AsyncCollisionInProgress.Empty();
	PendingNeighborRecooks.Empty();
	PendingArrivalChecks.Empty(); // their tasks hold only the snapshots they read
	FurtherFoci.Reset();
	LastSweepFurtherFoci.Reset();

	// Drain completed queue (results may still be arriving)
	{
		FAsyncCollisionResult Stale;
		while (CompletedCollisionQueue.Dequeue(Stale)) {}
	}

	// Release all collision data and components (those waiting to be destroyed too, G282)
	DestroyPendingComponents(nullptr);
	for (auto& Pair : CollisionData)
	{
		if (Pair.Value.CollisionComponent)
		{
			Pair.Value.CollisionComponent->DestroyComponent();
			Pair.Value.CollisionComponent = nullptr;
		}
		if (Pair.Value.BodySetup)
		{
			Pair.Value.BodySetup->MarkAsGarbage();
			Pair.Value.BodySetup = nullptr;
		}
	}
	CollisionData.Empty();

	// Destroy container actor
	if (CollisionContainerActor)
	{
		CollisionContainerActor->Destroy();
		CollisionContainerActor = nullptr;
	}

	CachedWorld = nullptr;
	Configuration = nullptr;
	ChunkManager = nullptr;
	bIsInitialized = false;

	UE_LOG(LogVoxelCollision, Log, TEXT("VoxelCollisionManager shutdown. Stats: Generated=%lld, Removed=%lld, NeighborRecooks=%lld"),
		TotalCollisionsGenerated, TotalCollisionsRemoved, TotalNeighborRecooks);

#if !UE_BUILD_SHIPPING
	FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(PreGarbageCollectHandle);
	PreGarbageCollectHandle.Reset();
	UE_LOG(LogVoxelCollision, Log, TEXT("VoxelCollisionManager shutdown. Names (G320): %s"), *DescribeCreationStats());
#endif
}

// ==================== The names of a chunk's objects (G320) ====================

bool UVoxelCollisionManager::ShouldFreeNames()
{
	return CVarCollisionFreeNames.GetValueOnGameThread() != 0;
}

bool UVoxelCollisionManager::MakeRoomForName(UObject* Outer, FName Name, FVoxelCollisionCreationKindStats& Stats)
{
	// The lookup NewObject's StaticAllocateObject makes: an object of the name in the outer, in any state. A destroyed
	// component and a body setup marked as garbage stay in the hash until a collection takes them.
	UObject* Holder = Outer ? StaticFindObjectFastInternal(nullptr, Outer, Name, EFindObjectFlags::ExactClass) : nullptr;
	if (!Holder)
	{
		return false;
	}
	if (!ShouldFreeNames())
	{
		return true; // made over it, as before
	}

#if !UE_BUILD_SHIPPING
	const double T0 = FPlatformTime::Seconds();
#endif
	// Renamed within its outer (its owner, attachment and registration are untouched): it keeps what it was and goes as
	// it would have, at the next collection. Not transactional and dirtying nothing: these are transient runtime objects.
	const FName Freed = MakeUniqueObjectName(Outer, Holder->GetClass(), FName(*(Name.ToString() + TEXT("_Replaced"))));
	Holder->Rename(*Freed.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
#if !UE_BUILD_SHIPPING
	const double Ms = (FPlatformTime::Seconds() - T0) * 1000.0;
	++Stats.NamesFreed;
	Stats.FreeMs += Ms;
	Stats.FreeMaxMs = FMath::Max(Stats.FreeMaxMs, Ms);
#endif
	return false;
}

void UVoxelCollisionManager::NoteCreation(FVoxelCollisionCreationKindStats& Stats, bool bOverOld, double Ms)
{
	++Stats.Made;
	if (bOverOld)
	{
		++Stats.MadeOverOld;
		Stats.OverOldMs += Ms;
		Stats.OverOldMaxMs = FMath::Max(Stats.OverOldMaxMs, Ms);
		if (Stats.OverOldSamples.Num() < FVoxelCollisionCreationKindStats::MaxSamples)
		{
			Stats.OverOldSamples.Add(static_cast<float>(Ms));
		}
	}
	else
	{
		Stats.FreshMs += Ms;
		Stats.FreshMaxMs = FMath::Max(Stats.FreshMaxMs, Ms);
	}
}

void UVoxelCollisionManager::OnPreGarbageCollect()
{
	if (!bIsInitialized)
	{
		return;
	}
	int64 WaitingComponents = 0;
	int64 LiveComponents = 0;
	if (CollisionContainerActor)
	{
		ForEachObjectWithOuter(CollisionContainerActor, [&WaitingComponents, &LiveComponents](UObject* Object)
		{
			if (Object->IsA<UVoxelCollisionComponent>())
			{
				(IsValid(Object) ? LiveComponents : WaitingComponents) += 1;
			}
		}, EGetObjectsFlags::None);
	}
	int64 WaitingBodySetups = 0;
	ForEachObjectWithOuter(this, [&WaitingBodySetups](UObject* Object)
	{
		WaitingBodySetups += (Object->IsA<UBodySetup>() && !IsValid(Object)) ? 1 : 0;
	}, EGetObjectsFlags::None);

	++CreationStats.Collections;
	CreationStats.WaitingComponentsSum += WaitingComponents;
	CreationStats.WaitingComponentsMax = FMath::Max(CreationStats.WaitingComponentsMax, WaitingComponents);
	CreationStats.WaitingBodySetupsSum += WaitingBodySetups;
	CreationStats.WaitingBodySetupsMax = FMath::Max(CreationStats.WaitingBodySetupsMax, WaitingBodySetups);
	CreationStats.LiveComponentsLast = LiveComponents;
}

FString UVoxelCollisionManager::DescribeCreationStats() const
{
	auto Kind = [](const TCHAR* Label, const FVoxelCollisionCreationKindStats& S)
	{
		TArray<float> Sorted = S.OverOldSamples;
		Sorted.Sort();
		auto At = [&Sorted](double Fraction)
		{
			return Sorted.Num() > 0 ? Sorted[FMath::Clamp(FMath::FloorToInt32(Fraction * (Sorted.Num() - 1) + 0.5), 0, Sorted.Num() - 1)] : 0.0f;
		};
		const int64 Fresh = S.Made - S.MadeOverOld;
		return FString::Printf(TEXT("%s %lld made, %lld over an object of their name (%.2f ms median, %.2f P90, %.2f most, %.1f in all), %lld names freed first (%.3f ms each, %.2f most), %lld fresh (%.3f ms each, %.2f most)"),
			Label, S.Made, S.MadeOverOld, At(0.5), At(0.9), S.OverOldMaxMs, S.OverOldMs, S.NamesFreed,
			S.NamesFreed > 0 ? S.FreeMs / static_cast<double>(S.NamesFreed) : 0.0, S.FreeMaxMs, Fresh,
			Fresh > 0 ? S.FreshMs / static_cast<double>(Fresh) : 0.0, S.FreshMaxMs);
	};
	const FVoxelCollisionCreationStats& C = CreationStats;
	const double PerCollection = C.Collections > 0 ? 1.0 / static_cast<double>(C.Collections) : 0.0;
	return FString::Printf(TEXT("free names %d; %s; %s; %lld collections found waiting %.1f components (%lld most) and %.1f body setups (%lld most), %lld components live at the last"),
		ShouldFreeNames() ? 1 : 0, *Kind(TEXT("components"), C.Components), *Kind(TEXT("body setups"), C.BodySetups), C.Collections,
		C.WaitingComponentsSum * PerCollection, C.WaitingComponentsMax, C.WaitingBodySetupsSum * PerCollection, C.WaitingBodySetupsMax,
		C.LiveComponentsLast);
}

// ==================== Per-Frame Update ====================

void UVoxelCollisionManager::Update(const FVector& ViewerPosition, float DeltaTime, const FVoxelTickBudget* Budget)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision);
	if (!bIsInitialized)
	{
		return;
	}

	// The arrival checks read on workers since the last update (G310), first: their outcomes land in the tick their arrivals
	// did, before anything below reads the neighbours' masks.
	ApplyArrivalChecks();

	// Reset per-tick sub-phase attribution (accumulated by cook launches + result applies below).
	LastPrepMs = 0.0f;
	LastApplyMs = 0.0f;
	// With a tick budget the sweep leaves the components of chunks that left the shell to DestroyPendingComponents (G282).
	bDeferSweepDestroys = Budget && Budget->IsLimited();

	// 1. Always drain completed async results first (lightweight game-thread work)
	ProcessCompletedCollisionCooks();

	// Tier 0 fall-through fix: center collision on the PAWN, not the passed viewer position. In 3rd
	// person the camera trails the pawn, which shifts the collision shell behind it and shrinks the
	// forward lead — the fall-through signature. Falls back to the passed viewer position when no
	// pawn is resolvable.
	const FVector FocusPosition = ResolveFocusPosition(ViewerPosition);

	// Focus velocity for the speed-aware radius + path coverage. Use HORIZONTAL speed for the lead:
	// vertical velocity (walking downhill or falling) must NOT inflate the radius, or it floods the
	// cook queue with far chunks and starves the pawn's own next chunk — the sustained-traversal
	// fall-through we saw on descents (effRadius ballooned to ~11k while dropping). Lightly smoothed
	// so a teleport spike doesn't blow the radius out for a frame.
	FVector FocusVelocity = FVector::ZeroVector;
	float FocusSpeed = 0.0f;
	// A jump of more than a chunk in one tick (a teleport, a respawn) is a cut, not speed (G282): taken as speed it grew
	// the radius to the whole world for a second (877,518 uu after a teleport of 90 km on VoxelDemo), so the sweep queued
	// every chunk still loaded at the place left and dropped them again a second later.
	const bool bJumpIsCut = VoxelSettings::Resolve(CVarCollisionJumpIsCut, UVoxelWorldsSettings::Get().bCollisionJumpIsCut ? 1 : 0) != 0;
	const bool bJumped = bJumpIsCut && Configuration && LastFocusPosition.X != FLT_MAX
		&& FVector::DistSquared(FocusPosition, LastFocusPosition) > FMath::Square(Configuration->GetChunkWorldSize());
	if (bJumped)
	{
		SmoothedFocusSpeed = 0.0f;
		++TotalFocusJumps;
	}
	else if (DeltaTime > SMALL_NUMBER && LastFocusPosition.X != FLT_MAX)
	{
		FocusVelocity = (FocusPosition - LastFocusPosition) / DeltaTime;
		const float InstHorizSpeed = FVector2D(FocusVelocity.X, FocusVelocity.Y).Size();
		SmoothedFocusSpeed = FMath::FInterpTo(SmoothedFocusSpeed, InstHorizSpeed, DeltaTime, 5.0f);
		FocusSpeed = SmoothedFocusSpeed;
	}

	// Effective radius = base + forward lead proportional to speed, never smaller than the
	// configured CollisionRadius.
	const float ConfiguredBase = CVarCollisionBaseRadius.GetValueOnGameThread();
	const float Base = ConfiguredBase > 0.0f ? ConfiguredBase : CollisionRadius;
	const float EffectiveRadius = Base + FocusSpeed * VoxelSettings::Resolve(CVarCollisionLeadSeconds, UVoxelWorldsSettings::Get().CollisionLeadSeconds);
	CurrentEffectiveRadius = FMath::Max(EffectiveRadius, CollisionRadius);

	// 2. Re-run collision decisions when the focus moved enough: a small deadband, and an immediate
	// re-decision on a stop->start transition, so the first steps after standing still don't outrun it.
	const float MoveThreshold = FMath::Max(VoxelSettings::Resolve(CVarCollisionMoveUpdateThreshold, UVoxelWorldsSettings::Get().CollisionMoveUpdateThreshold), 1.0f);
	const bool bStartedMoving = bWasStationary && FocusSpeed > StationarySpeedThreshold;
	const float DistanceMoved = FVector::Dist(FocusPosition, LastViewerPosition);
	SecondsSinceDecisions += DeltaTime;
	const float ResweepSeconds = VoxelSettings::Resolve(CVarCollisionResweepSeconds, UVoxelWorldsSettings::Get().CollisionResweepSeconds);
	const bool bPeriodicResweep = ResweepSeconds > 0.0f && SecondsSinceDecisions >= ResweepSeconds;
	// The further foci (G217: a server's other players): one that came, left or moved past the threshold since the last
	// sweep sweeps again, as the first focus's move does.
	bool bFurtherFociChanged = FurtherFoci.Num() != LastSweepFurtherFoci.Num();
	for (int32 Index = 0; Index < FurtherFoci.Num() && !bFurtherFociChanged; ++Index)
	{
		bFurtherFociChanged = FVector::Dist(FurtherFoci[Index].Position, LastSweepFurtherFoci[Index]) > MoveThreshold;
	}
	if (DistanceMoved > MoveThreshold || LastViewerPosition.X == FLT_MAX || bPendingInitialUpdate || bStartedMoving || bPeriodicResweep
		|| bFurtherFociChanged)
	{
		UpdateCollisionDecisions(FocusPosition);
		LastViewerPosition = FocusPosition;
		SecondsSinceDecisions = 0.0f;
		LastSweepFurtherFoci.Reset(FurtherFoci.Num());
		for (const FVoxelCollisionFocus& Focus : FurtherFoci)
		{
			LastSweepFurtherFoci.Add(Focus.Position);
		}

		// Once we've queued or generated any collision, initial load is complete
		if (bPendingInitialUpdate && (CookingQueue.Num() > 0 || AsyncCollisionInProgress.Num() > 0 || CollisionData.Num() > 0))
		{
			bPendingInitialUpdate = false;
			UE_LOG(LogVoxelCollision, Log, TEXT("Initial collision load complete (queued=%d, async=%d, ready=%d)"),
				CookingQueue.Num(), AsyncCollisionInProgress.Num(), CollisionData.Num());
		}
	}

	bWasStationary = FocusSpeed <= StationarySpeedThreshold;
	LastFocusPosition = FocusPosition;
	LastUpdateFocus = FocusPosition;

	// Tier 1: guarantee the ground under the pawn and the chunks it is about to enter — including the
	// one it is descending into — are cooked FIRST, overriding their center-distance priority (a
	// descending chunk's center is far below, so distance-priority deprioritizes it until the pawn is
	// already dropping in). This closes the residual sustained-traversal / downhill fall-through.
	ForcePathCoverage(FocusPosition, FocusVelocity);
	// ... and under every further focus (G217), whose velocity is its pawn's.
	for (const FVoxelCollisionFocus& Focus : FurtherFoci)
	{
		ForcePathCoverage(Focus.Position, Focus.Velocity);
	}

	// 3. Process dirty chunks (from edits, and neighbours that arrived after a cook: G32) — just queues requests, lightweight.
	ProcessNeighborRecooks();
	ProcessDirtyChunks(FocusPosition);

	// 4. Launch async tasks from queue (no mesh gen here, just dispatch)
	ProcessCookingQueue();

	// 5. The components of chunks that left the shell, within what is left of the tick (G282)
	DestroyPendingComponents(Budget);
}

int32 UVoxelCollisionManager::DestroyPendingComponents(const FVoxelTickBudget* Budget)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_DestroyPendingComponents);
	int32 Destroyed = 0;
	for (auto It = PendingDestroys.CreateIterator(); It; ++It)
	{
		if (Budget && !Budget->MayContinue(Destroyed))
		{
			break;
		}
		if (UPrimitiveComponent* Component = It.Value().Component.Get())
		{
			Component->DestroyComponent();
		}
		if (UBodySetup* BodySetup = It.Value().BodySetup.Get())
		{
			BodySetup->MarkAsGarbage();
		}
		It.RemoveCurrent();
		++Destroyed;
	}
	return Destroyed;
}

void UVoxelCollisionManager::DestroyPendingComponent(const FIntVector& ChunkCoord)
{
	FPendingDestroy Pending;
	if (PendingDestroys.RemoveAndCopyValue(ChunkCoord, Pending))
	{
		if (UPrimitiveComponent* Component = Pending.Component.Get())
		{
			Component->DestroyComponent();
		}
		if (UBodySetup* BodySetup = Pending.BodySetup.Get())
		{
			BodySetup->MarkAsGarbage();
		}
	}
}

FVector UVoxelCollisionManager::ResolveFocusPosition(const FVector& FallbackViewerPosition) const
{
	if (CachedWorld)
	{
		if (const APlayerController* PC = CachedWorld->GetFirstPlayerController())
		{
			if (const APawn* Pawn = PC->GetPawn())
			{
				return Pawn->GetActorLocation();
			}
		}
	}
	return FallbackViewerPosition;
}

float UVoxelCollisionManager::GetFocusRadius(const FVector& Velocity) const
{
	// The first focus's rule (Update): the base plus the lead of the horizontal speed, never under the configured radius.
	const float ConfiguredBase = CVarCollisionBaseRadius.GetValueOnGameThread();
	const float Base = ConfiguredBase > 0.0f ? ConfiguredBase : CollisionRadius;
	const float Speed = static_cast<float>(FVector2D(Velocity.X, Velocity.Y).Size());
	return FMath::Max(Base + Speed * VoxelSettings::Resolve(CVarCollisionLeadSeconds, UVoxelWorldsSettings::Get().CollisionLeadSeconds), CollisionRadius);
}

float UVoxelCollisionManager::GetNearestFocusDistance(const FVector& Point, const FVector& FirstFocus) const
{
	float Distance = FVector::Dist(Point, FirstFocus);
	for (const FVoxelCollisionFocus& Focus : FurtherFoci)
	{
		Distance = FMath::Min(Distance, static_cast<float>(FVector::Dist(Point, Focus.Position)));
	}
	return Distance;
}

void UVoxelCollisionManager::ForcePathCoverage(const FVector& FocusPosition, const FVector& FocusVelocity)
{
	if (!Configuration || !ChunkManager)
	{
		return;
	}

	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	if (ChunkWorldSize <= 0.f)
	{
		return;
	}
	const int32 LookAhead = FMath::Clamp(VoxelSettings::Resolve(CVarCollisionLookAheadChunks, UVoxelWorldsSettings::Get().CollisionLookAheadChunks), 0, 8);

	// Boost path priorities far above the distance-based ones (which max at ~CurrentEffectiveRadius),
	// so imminent-footfall chunks cook first. RequestCollision re-prioritizes an already-queued chunk.
	constexpr float PathBoost = VoxelCollisionNoSurface::PathBoost;

	// Local down and the heading across it come from the world mode: world -Z and the horizontal velocity in heightmap
	// modes, the radius and the tangent on a planet (SP-C4).
	TArray<FVoxelCollisionCoverSample> Samples;
	ComputePathCoverageSamples(FocusPosition, FocusVelocity, ChunkManager->GetUpVectorAt(FocusPosition), ChunkWorldSize, LookAhead, Samples);
	for (const FVoxelCollisionCoverSample& Sample : Samples)
	{
		const FIntVector Chunk = ChunkManager->WorldToChunkCoord(Sample.Position);
		if (ChunkManager->IsChunkLoaded(Chunk) && !HasCollision(Chunk))
		{
			RequestCollision(Chunk, PathBoost + Sample.Bias);
		}
	}
}

void UVoxelCollisionManager::ComputePathCoverageSamples(const FVector& Focus, const FVector& Velocity, const FVector& Up,
	float ChunkWorldSize, int32 LookAhead, TArray<FVoxelCollisionCoverSample>& OutSamples)
{
	OutSamples.Reset();

	// The pawn's own chunk + a sample below its feet (covers standing atop a chunk seam).
	OutSamples.Add({ Focus, 1000.f });
	OutSamples.Add({ Focus - Up * (ChunkWorldSize * 0.5f), 950.f });

	if (LookAhead <= 0)
	{
		return;
	}

	// The velocity across local up (with Up = +Z: (X, Y, 0) exactly, the dot product being Z).
	const double AlongUp = FVector::DotProduct(Velocity, Up);
	FVector Heading = Velocity - Up * AlongUp;
	if (Heading.IsNearlyZero())
	{
		return; // stationary — nothing ahead to pre-cover
	}
	Heading = Heading.GetSafeNormal();
	const bool bDescending = AlongUp < -1.0f;

	for (int32 i = 1; i <= LookAhead; ++i)
	{
		const FVector Ahead = Focus + Heading * (ChunkWorldSize * i);
		OutSamples.Add({ Ahead, 800.f - i });
		// Descending: also cover the chunk one below the look-ahead point — terrain (and the pawn's
		// feet) drop as it advances, so the chunk it will actually land in is lower than straight ahead.
		if (bDescending)
		{
			OutSamples.Add({ Ahead - Up * ChunkWorldSize, 780.f - i });
		}
	}
}

float UVoxelCollisionManager::GetDirtyPriority(const FChunkCollisionData& Data, float Distance) const
{
	// A first cook's priority is CollisionRadius - Distance with Distance within the effective radius.
	const float FirstCook = CollisionRadius - Distance;
	if (Data.bNeighborRecookOnly)
	{
		// Near a focus (D201, 2 chunk widths by default): as a first cook at this distance, so a machine whose first cooks never
		// run out still re-cooks the ground its players walk on (G299). Read on the game thread, where the queue is ordered.
		const float NearChunks = VoxelSettings::Resolve(CVarCollisionRecookNearChunks, UVoxelWorldsSettings::Get().CollisionRecookNearChunks);
		if (NearChunks > 0.0f && Configuration && Distance <= NearChunks * Configuration->GetChunkWorldSize())
		{
			return FirstCook;
		}
		// Below every first cook: the old body is live and only its boundary cells facing the new neighbour are off, while a
		// chunk without collision has nothing. Waiting in the queue also folds the neighbours still arriving into one re-cook.
		return FirstCook - 2.0f * FMath::Max(CurrentEffectiveRadius, CollisionRadius) - 1000.0f;
	}
	return FirstCook + 500.0f; // Edits get a priority boost
}

void UVoxelCollisionManager::ProcessDirtyChunks(const FVector& ViewerPosition)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_ProcessDirtyChunks);
	if (!Configuration)
	{
		return;
	}

	const float ChunkWorldSize = Configuration->ChunkSize * Configuration->VoxelSize;

	// Check all collision data for dirty chunks that need regeneration
	for (auto& Pair : CollisionData)
	{
		FChunkCollisionData& Data = Pair.Value;

		if (Data.bNeedsUpdate && !Data.bIsCooking)
		{
			// Calculate priority based on distance
			const FVector ChunkCenter = Configuration->WorldOrigin
				+ FVector(Data.ChunkCoord) * ChunkWorldSize
				+ FVector(ChunkWorldSize * 0.5f);
			const float Distance = GetNearestFocusDistance(ChunkCenter, ViewerPosition);
			const float Priority = GetDirtyPriority(Data, Distance);

			// Request regeneration
			RequestCollision(Data.ChunkCoord, Priority);

			// Requested again every tick the chunk waits, with its priority now: at VeryVerbose. The chunk's turning dirty is
			// logged once, with why, where it is marked (G313: at Log here a dedicated server process whose cooks lag its
			// window wrote tens of thousands of these lines a session).
			UE_LOG(LogVoxelCollision, VeryVerbose, TEXT("Chunk (%d,%d,%d) dirty collision requested (priority=%.1f)"),
				Data.ChunkCoord.X, Data.ChunkCoord.Y, Data.ChunkCoord.Z, Priority);
		}
	}
}

// ==================== Dirty Marking ====================

void UVoxelCollisionManager::MarkChunkDirty(const FIntVector& ChunkCoord)
{
	if (FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		// Logged once when the chunk turns dirty for an edit (G313); marked again before its re-cook launches, at Verbose.
		const bool bTurnsDirty = !Data->bNeedsUpdate || Data->bNeighborRecookOnly;
		Data->bNeedsUpdate = true;
		// An edit's re-cook keeps the edit priority, even when a neighbour's arrival marked the chunk first.
		Data->bNeighborRecookOnly = false;

		if (bTurnsDirty)
		{
			UE_LOG(LogVoxelCollision, Log, TEXT("Chunk (%d,%d,%d) dirty collision queued for regeneration (an edit)"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
		}
		else
		{
			UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) collision marked dirty"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
		}
	}
}

void UVoxelCollisionManager::RegenerateChunkCollision(const FIntVector& ChunkCoord)
{
	if (!bIsInitialized)
	{
		return;
	}

	// Remove existing collision
	RemoveCollision(ChunkCoord);

	// Request new collision with high priority
	RequestCollision(ChunkCoord, 1000.0f);
}

uint32 UVoxelCollisionManager::GetNeighborBit(const FIntVector& Offset)
{
	if (FMath::Abs(Offset.X) > 1 || FMath::Abs(Offset.Y) > 1 || FMath::Abs(Offset.Z) > 1 || Offset == FIntVector::ZeroValue)
	{
		return 0;
	}
	// The 3 x 3 x 3 neighbourhood's index; 13 is the chunk itself and never set.
	const int32 Index = (Offset.X + 1) + (Offset.Y + 1) * 3 + (Offset.Z + 1) * 9;
	return 1u << Index;
}

namespace VoxelCollisionNeighbors
{
	/** A slab's voxels: all air, all solid, or both. */
	enum class ESlab : uint8 { Air, Solid, Mixed };

	/**
	 * Classify a chunk's slab facing Side: per axis, Side +1 is the last Depth layers, -1 the first Depth, 0 the whole
	 * range (a face slab, an edge column or a corner box). Stops at the first voxel that makes it mixed.
	 */
	ESlab ClassifySlab(const TArray<FVoxelData>& Voxels, int32 ChunkSize, const FIntVector& Side, int32 Depth)
	{
		if (Voxels.Num() < ChunkSize * ChunkSize * ChunkSize)
		{
			return ESlab::Mixed;
		}
		int32 Min[3], Max[3];
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int32 S = Side[Axis];
			Min[Axis] = S > 0 ? ChunkSize - Depth : 0;
			Max[Axis] = S < 0 ? Depth - 1 : ChunkSize - 1;
		}
		bool bAir = false;
		bool bSolid = false;
		for (int32 Z = Min[2]; Z <= Max[2]; ++Z)
		for (int32 Y = Min[1]; Y <= Max[1]; ++Y)
		for (int32 X = Min[0]; X <= Max[0]; ++X)
		{
			(Voxels[X + Y * ChunkSize + Z * ChunkSize * ChunkSize].IsAir() ? bAir : bSolid) = true;
			if (bAir && bSolid)
			{
				return ESlab::Mixed;
			}
		}
		return bSolid ? ESlab::Solid : ESlab::Air;
	}

	/**
	 * Call Visit for each voxel position of the region a cook reads of a neighbour (G283), in the neighbour's own
	 * coordinates: across each axis Offset is not zero on, the Depth planes next to the shared face (Offset +1: the
	 * neighbour's low planes; -1: its high ones), the whole range along the others. Stops when Visit returns false.
	 *
	 * @return False if Visit stopped it
	 */
	template <typename TVisit>
	bool ForEachNeighborRegionVoxel(const FIntVector& Offset, int32 ChunkSize, int32 Depth, TVisit&& Visit)
	{
		const int32 D = FMath::Clamp(Depth, 1, ChunkSize);
		int32 Min[3], Max[3];
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int32 O = Offset[Axis];
			Min[Axis] = O < 0 ? ChunkSize - D : 0;
			Max[Axis] = O > 0 ? D - 1 : ChunkSize - 1;
		}
		for (int32 Z = Min[2]; Z <= Max[2]; ++Z)
		for (int32 Y = Min[1]; Y <= Max[1]; ++Y)
		for (int32 X = Min[0]; X <= Max[0]; ++X)
		{
			if (!Visit(X, Y, Z))
			{
				return false;
			}
		}
		return true;
	}
}

namespace VoxelCollisionNeighbors
{
	/**
	 * What an arrival means for one cooked neighbour that read the arrived chunk as air (G32): skipped with air on both sides
	 * of the boundary (0), skipped with solid on both sides (1), or a re-cook (2). A slab given as known (0 air, 1 solid,
	 * 2 mixed; -1 not known) is not read; the cooked chunk's slab is read only when the arrived one is not mixed.
	 * Any thread: the snapshots are immutable (G310: the arrival checks' worker).
	 */
	uint8 DecideArrival(const UVoxelCollisionManager::FArrivalChecks& Checks, const UVoxelCollisionManager::FArrivalChecks::FPair& Pair)
	{
		const ESlab Other = Pair.Other >= 0 ? static_cast<ESlab>(Pair.Other)
			: Checks.Arrived.IsValid() ? ClassifySlab(*Checks.Arrived, Checks.ChunkSize, FIntVector::ZeroValue - Pair.Offset, Checks.OtherDepth)
			: ESlab::Mixed;
		if (Other == ESlab::Mixed)
		{
			return 2;
		}
		const ESlab Own = Pair.Own >= 0 ? static_cast<ESlab>(Pair.Own)
			: Pair.OwnVoxels.IsValid() ? ClassifySlab(*Pair.OwnVoxels, Checks.ChunkSize, Pair.Offset, Checks.OwnDepth)
			: ESlab::Mixed;
		return Own == Other ? (Own == ESlab::Air ? 0 : 1) : 2;
	}
}

int32 UVoxelCollisionManager::OnChunkVoxelDataAvailable(const FIntVector& ChunkCoord)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("collision neighbour arrival"));
	if (!bIsInitialized || !ChunkManager || !Configuration)
	{
		return 0;
	}
	using VoxelCollisionNeighbors::ESlab;

	// The arriving chunk's voxels, fetched only if some cooked neighbour read it as air.
	bool bFetchedArrived = false;
	const int32 ChunkSize = Configuration->ChunkSize;
	// How deep a cook's results depend on the voxels across a face at its stride. The neighbour's planes go stride + 1
	// deep (2 * stride is taken, the larger). On the chunk's own side the boundary cells span the
	// stride, and the gradient normals at a crossing up to a stride inside it reach across the face too: with two
	// strides of air there, no crossing's normal reads the neighbour.
	const int32 Stride = 1 << FMath::Clamp(CollisionLODLevel, 0, 7);
	const int32 OwnDepth = FMath::Min(2 * Stride, ChunkSize);
	const int32 OtherDepth = FMath::Min(Stride <= 1 ? 1 : 2 * Stride, ChunkSize);

	// The checks of this arrival (G310): a uniform chunk's slab is its value, known here; the slabs to read are read on a
	// worker while the tick goes on, and the outcomes are applied at the top of this manager's Update in the same tick
	// (ApplyArrivalChecks), before anything there reads them. Off: every slab read here, as before.
	const bool bShortcuts = CVarCollisionArrivalShortcuts.GetValueOnGameThread() != 0;
	const UVoxelEditManager* Edits = ChunkManager->GetEditManager();
	TSharedRef<FArrivalChecks> Checks = MakeShared<FArrivalChecks>();
	Checks->ChunkSize = ChunkSize;
	Checks->OtherDepth = OtherDepth;
	Checks->OwnDepth = OwnDepth;
	int8 ArrivedKnown = -1;
	TArray<UE::Tasks::FTask> Decodes;

	int32 Noted = 0;
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		const FIntVector Offset(DX, DY, DZ);
		if (Offset == FIntVector::ZeroValue)
		{
			continue;
		}
		// The neighbour at -Offset sees this chunk at +Offset.
		const FIntVector NeighborCoord = ChunkCoord - Offset;
		FChunkCollisionData* Data = CollisionData.Find(NeighborCoord);
		const uint32 Bit = GetNeighborBit(Offset);
		if (!Data || (Data->MissingNeighborMask & Bit) == 0)
		{
			continue;
		}
		Data->MissingNeighborMask &= ~Bit;

		// The cook read this chunk as air. Where the voxels on both sides of the boundary are one solidity, nothing that can
		// be reached changes with the real voxels, so there is nothing to re-cook:
		// - air on both sides: no sign change across the boundary either way, the cook is already exact. Most arrivals
		//   after a cook are the air layers over the terrain that load near the viewer;
		// - solid on both sides: the cook put a wall along the boundary (solid against the air it read), now buried inside
		//   the rock where no pawn or trace from the open can reach it. The layers under the terrain arrive this way. A dig
		//   that opens the rock there re-cooks the chunk (MarkNeighborsDirtyForEdit), so a buried wall is never exposed.
		if (!bFetchedArrived)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollArrival_SnapshotArrived);
			// A uniform chunk with no edits (G310): its every slab is its value (the snapshot a reader gets is that value
			// everywhere, which ClassifySlab would read so).
			FVoxelData Uniform;
			if (bShortcuts && ChunkManager->GetUniformVoxel(ChunkCoord, Uniform))
			{
				ArrivedKnown = Uniform.IsAir() ? 0 : 1;
			}
			Checks->Arrived = ChunkManager->GetVoxelSnapshot(ChunkCoord);
			bFetchedArrived = true;
		}

		FArrivalChecks::FPair Pair;
		Pair.NeighborCoord = NeighborCoord;
		Pair.Offset = Offset;
		Pair.Bit = Bit;
		Pair.Other = Checks->Arrived.IsValid() ? ArrivedKnown : static_cast<int8>(ESlab::Mixed);
		if (Pair.Other >= 0)
		{
			TotalArrivalUniformSlabs += Pair.Other != static_cast<int8>(ESlab::Mixed) ? 1 : 0;
		}
		FVoxelData OwnUniform;
		if (bShortcuts && Pair.Other != static_cast<int8>(ESlab::Mixed) && ChunkManager->GetUniformVoxel(NeighborCoord, OwnUniform))
		{
			Pair.Own = OwnUniform.IsAir() ? 0 : 1;
			++TotalArrivalUniformSlabs;
		}

		uint8 Outcome = 2;
		if (Pair.Other == static_cast<int8>(ESlab::Mixed) || (Pair.Other >= 0 && Pair.Own >= 0))
		{
			// Known here.
			Outcome = VoxelCollisionNeighbors::DecideArrival(*Checks, Pair);
		}
		else if (bShortcuts && !(Edits && Edits->ChunkHasEdits(NeighborCoord)))
		{
			// Read on a worker. The cooked chunk's snapshot shares its array (or is decoding: the meshing queue's prefetch of
			// this arrival's neighbours launched it), so taking it here costs nothing; a chunk with edits would be merged into
			// a copy here, so it stays on the path below, where the copy is made only when the arrived slab asks for it.
			if (Pair.Own < 0)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollArrival_SnapshotOwn);
				UE::Tasks::FTask Ready;
				Pair.OwnVoxels = ChunkManager->GetVoxelSnapshotNoWait(NeighborCoord, Ready);
				if (Ready.IsValid())
				{
					Decodes.Add(Ready);
				}
			}
			Data->PendingArrivalMask |= Bit;
			Checks->Pairs.Add(MoveTemp(Pair));
			continue;
		}
		else
		{
			// As before G310: the slabs read here, the cooked chunk's snapshot taken only when the arrived slab is one solidity.
			ESlab Other;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollArrival_ClassifyArrived);
				Other = Pair.Other >= 0 ? static_cast<ESlab>(Pair.Other)
					: VoxelCollisionNeighbors::ClassifySlab(*Checks->Arrived, ChunkSize, FIntVector::ZeroValue - Offset, OtherDepth);
			}
			Pair.Other = static_cast<int8>(Other);
			if (Other != ESlab::Mixed && Pair.Own < 0)
			{
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollArrival_SnapshotOwn);
					Pair.OwnVoxels = ChunkManager->GetVoxelSnapshot(NeighborCoord);
				}
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollArrival_ClassifyOwn);
				Pair.Own = static_cast<int8>(Pair.OwnVoxels.IsValid()
					? VoxelCollisionNeighbors::ClassifySlab(*Pair.OwnVoxels, ChunkSize, Offset, OwnDepth) : ESlab::Mixed);
			}
			Outcome = VoxelCollisionNeighbors::DecideArrival(*Checks, Pair);
		}
		Noted += ApplyArrivalOutcome(*Data, NeighborCoord, Bit, Outcome) ? 1 : 0;
	}

	if (Checks->Pairs.Num() > 0)
	{
		// One task for the arrival's slabs, after the decodes it reads.
		TotalArrivalChecksOnWorkers += Checks->Pairs.Num();
		FPendingArrivalChecks& Pending = PendingArrivalChecks.AddDefaulted_GetRef();
		Pending.Checks = Checks;
		Pending.Task = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Checks]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_CollisionArrival);
			for (FArrivalChecks::FPair& Pair : Checks->Pairs)
			{
				Pair.Outcome = VoxelCollisionNeighbors::DecideArrival(*Checks, Pair);
			}
		}, Decodes, UE::Tasks::ETaskPriority::BackgroundHigh);
	}
	if (Noted > 0)
	{
		UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) voxel data arrived: %d neighbour(s) cooked without it await a re-cook"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Noted);
	}
	return Noted;
}

bool UVoxelCollisionManager::ApplyArrivalOutcome(FChunkCollisionData& Data, const FIntVector& NeighborCoord, uint32 Bit, uint8 Outcome)
{
	if (Outcome < 2)
	{
		++(Outcome == 0 ? TotalNeighborArrivalsSkipped : TotalNeighborArrivalsSkippedSolid);
		return false;
	}
	// Moved from missing to arrived; ProcessNeighborRecooks requests the re-cook once no other missing neighbour is
	// still being generated. A cook in flight read the air too: the request after it applies re-cooks it.
	Data.ArrivedNeighborMask |= Bit;
	PendingNeighborRecooks.Add(NeighborCoord);
	return true;
}

int32 UVoxelCollisionManager::GetPendingArrivalCheckCount() const
{
	int32 Count = 0;
	for (const FPendingArrivalChecks& Pending : PendingArrivalChecks)
	{
		Count += Pending.Checks.IsValid() ? Pending.Checks->Pairs.Num() : 0;
	}
	return Count;
}

void UVoxelCollisionManager::ApplyArrivalChecks()
{
	LastArrivalWaitMs = 0.0f;
	if (PendingArrivalChecks.Num() == 0)
	{
		return;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_ApplyArrivalChecks);
	// In the arrivals' order, all of them: the outcomes land in the tick the arrivals did, as when they were read in the
	// apply. A task not done yet is waited for (the tick's other sections usually gave it the time).
	for (FPendingArrivalChecks& Pending : PendingArrivalChecks)
	{
		if (!Pending.Task.IsCompleted())
		{
			const double WaitStart = FPlatformTime::Seconds();
			Pending.Task.Wait();
			LastArrivalWaitMs += static_cast<float>((FPlatformTime::Seconds() - WaitStart) * 1000.0);
			++TotalArrivalWaits;
		}
		for (const FArrivalChecks::FPair& Pair : Pending.Checks->Pairs)
		{
			FChunkCollisionData* Data = CollisionData.Find(Pair.NeighborCoord);
			if (!Data || (Data->PendingArrivalMask & Pair.Bit) == 0)
			{
				continue; // its collision left meanwhile
			}
			Data->PendingArrivalMask &= ~Pair.Bit;
			ApplyArrivalOutcome(*Data, Pair.NeighborCoord, Pair.Bit, Pair.Outcome);
		}
	}
	PendingArrivalChecks.Reset();
}

void UVoxelCollisionManager::NoteChunkMeshSubmitted(const FIntVector& ChunkCoord, int32 LODLevel)
{
	double LaunchSeconds = 0.0;
	if (LODLevel == CollisionLODLevel && CookedBeforeMesh.RemoveAndCopyValue(ChunkCoord, LaunchSeconds))
	{
		++CookStats.MeshAfterCook;
		CookStats.MeshAfterCookSumSeconds += FPlatformTime::Seconds() - LaunchSeconds;
	}
}

int32 UVoxelCollisionManager::MarkNeighborsDirtyForEdit(const FIntVector& EditedChunk, const FVector& EditCenter, float EditRadius)
{
	if (!bIsInitialized || !Configuration)
	{
		return 0;
	}
	const double ChunkWorld = Configuration->GetChunkWorldSize();
	const int32 Stride = 1 << FMath::Clamp(CollisionLODLevel, 0, 7);
	const double Reach = EditRadius + (Stride + 2) * static_cast<double>(Configuration->VoxelSize);
	int32 Marked = 0;
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		// Edge and corner neighbours only: the face neighbours are the chunk manager's.
		if ((DX != 0) + (DY != 0) + (DZ != 0) < 2)
		{
			continue;
		}
		const FIntVector NeighborCoord = EditedChunk + FIntVector(DX, DY, DZ);
		FChunkCollisionData* Data = CollisionData.Find(NeighborCoord);
		if (!Data)
		{
			continue;
		}
		if (EditRadius > 0.0f)
		{
			const FVector Min = Configuration->WorldOrigin + FVector(NeighborCoord) * ChunkWorld;
			const FBox Box(Min, Min + FVector(ChunkWorld));
			if (Box.ComputeSquaredDistanceToPoint(EditCenter) > Reach * Reach)
			{
				continue;
			}
		}
		if (!Data->bNeedsUpdate || Data->bNeighborRecookOnly)
		{
			// Once when it turns dirty for the edit (G313), as MarkChunkDirty logs the edited chunk and its face neighbours.
			UE_LOG(LogVoxelCollision, Log, TEXT("Chunk (%d,%d,%d) dirty collision queued for regeneration (an edit's edge or corner neighbour)"),
				NeighborCoord.X, NeighborCoord.Y, NeighborCoord.Z);
		}
		Data->bNeedsUpdate = true;
		Data->bNeighborRecookOnly = false;
		++Marked;
	}
	return Marked;
}

void UVoxelCollisionManager::ProcessNeighborRecooks()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_ProcessNeighborRecooks);
	if (PendingNeighborRecooks.Num() == 0 || !ChunkManager)
	{
		return;
	}
	for (auto It = PendingNeighborRecooks.CreateIterator(); It; ++It)
	{
		FChunkCollisionData* Data = CollisionData.Find(*It);
		if (!Data || Data->ArrivedNeighborMask == 0)
		{
			// Removed, or a cook launched since read every arrival.
			It.RemoveCurrent();
			continue;
		}
		// Wait while another missing neighbour is on its way, so the arrivals around the chunk fold into one re-cook. A
		// neighbour that is not tracked (outside the window) does not hold it. An arrival whose check is still on a worker
		// holds it too (G310; ApplyArrivalChecks runs first in the update, so none is).
		bool bWaiting = Data->PendingArrivalMask != 0;
		for (int32 Index = 0; Index < 27 && !bWaiting; ++Index)
		{
			if ((Data->MissingNeighborMask & (1u << Index)) != 0)
			{
				const FIntVector Offset(Index % 3 - 1, (Index / 3) % 3 - 1, Index / 9 - 1);
				const EChunkState State = ChunkManager->GetChunkState(*It + Offset);
				bWaiting = State == EChunkState::PendingGeneration || State == EChunkState::Generating;
			}
		}
		if (bWaiting)
		{
			continue;
		}
		Data->ArrivedNeighborMask = 0;
		if (!Data->bNeedsUpdate)
		{
			Data->bNeedsUpdate = true;
			Data->bNeighborRecookOnly = true;
			++TotalNeighborRecooks;
			// Once when it turns dirty (G313); ProcessDirtyChunks requests it again each tick it waits, at VeryVerbose.
			UE_LOG(LogVoxelCollision, Log, TEXT("Chunk (%d,%d,%d) dirty collision queued for regeneration (a neighbour's voxels arrived)"),
				It->X, It->Y, It->Z);
		}
		It.RemoveCurrent();
	}
}

// ==================== No surface (G283) ====================

const FVoxelMaterialTable* UVoxelCollisionManager::GetMesherMaterials(const IVoxelMesher& Mesher)
{
	// A mesher without a table of its own reads the defaults (the cubic mesher's GetMaterials), where leaves are non-occluding.
	const TSharedPtr<const FVoxelMaterialTable>& Table = Mesher.GetConfig().Materials;
	return Table.IsValid() ? Table.Get() : &FVoxelMaterialTable::Defaults();
}

EVoxelSurfaceSide UVoxelCollisionManager::GetSurfaceSide(const FVoxelData& Voxel, const FVoxelMaterialTable* Materials)
{
	// Dual Contouring and Marching Cubes put the surface at 0.5 of 255 (127.5: density 127 is air to them), the cubic
	// mesher at VOXEL_SURFACE_THRESHOLD (127 is solid to it). Below 127 both read air, from 128 both read solid.
	static_assert(VOXEL_SURFACE_THRESHOLD == 127, "the meshers' shared air and solid ranges assume the threshold 127");
	if (Voxel.Density < VOXEL_SURFACE_THRESHOLD)
	{
		return EVoxelSurfaceSide::Air;
	}
	if (Voxel.Density == VOXEL_SURFACE_THRESHOLD)
	{
		return EVoxelSurfaceSide::Mixed;
	}
	// The cubic mesher draws a face between two solid voxels when either is non-occluding (leaves, glass).
	if (Materials && Materials->IsNonOccluding(Voxel.MaterialID))
	{
		return EVoxelSurfaceSide::Mixed;
	}
	return EVoxelSurfaceSide::Solid;
}

EVoxelSurfaceSide UVoxelCollisionManager::GetVolumeSide(const TArray<FVoxelData>& Voxels, int32 ChunkSize, const FVoxelMaterialTable* Materials)
{
	const int32 Total = ChunkSize * ChunkSize * ChunkSize;
	if (ChunkSize <= 0 || Voxels.Num() < Total)
	{
		return EVoxelSurfaceSide::Mixed;
	}
	const EVoxelSurfaceSide Side = GetSurfaceSide(Voxels[0], Materials);
	if (Side == EVoxelSurfaceSide::Mixed)
	{
		return Side;
	}
	// The other corners and the centre first: a chunk the surface crosses almost always differs between them, so it costs
	// a few reads instead of a scan.
	const int32 L = ChunkSize - 1;
	const int32 H = ChunkSize / 2;
	const FIntVector Probes[] = { {L, 0, 0}, {0, L, 0}, {L, L, 0}, {0, 0, L}, {L, 0, L}, {0, L, L}, {L, L, L}, {H, H, H} };
	for (const FIntVector& P : Probes)
	{
		if (GetSurfaceSide(Voxels[P.X + P.Y * ChunkSize + P.Z * ChunkSize * ChunkSize], Materials) != Side)
		{
			return EVoxelSurfaceSide::Mixed;
		}
	}
	const FVoxelData* Data = Voxels.GetData();
	for (int32 Index = 1; Index < Total; ++Index)
	{
		if (GetSurfaceSide(Data[Index], Materials) != Side)
		{
			return EVoxelSurfaceSide::Mixed;
		}
	}
	return Side;
}

bool UVoxelCollisionManager::IsNeighborRegionOnSide(const FIntVector& Offset, int32 ChunkSize, int32 Depth, EVoxelSurfaceSide Side,
	const FVoxelCollisionNeighborView& Neighbor, const FVoxelMaterialTable* Materials)
{
	if (Side == EVoxelSurfaceSide::Mixed)
	{
		return false;
	}
	if (Neighbor.IsMissing())
	{
		// Read as air (Dual Contouring and the cubic mesher; Marching Cubes reads the chunk's own voxel, which is on Side
		// whenever the chunk is, so taking it as air is the safe reading for it too).
		return Side == EVoxelSurfaceSide::Air;
	}
	if (Neighbor.Full && Neighbor.Full->Num() < ChunkSize * ChunkSize * ChunkSize)
	{
		return false;
	}
	return VoxelCollisionNeighbors::ForEachNeighborRegionVoxel(Offset, ChunkSize, Depth,
		[&Neighbor, ChunkSize, Side, Materials](int32 X, int32 Y, int32 Z)
		{
			return GetSurfaceSide(Neighbor.Get(X, Y, Z, ChunkSize), Materials) == Side;
		});
}

bool UVoxelCollisionManager::PredictNoSurface(EVoxelSurfaceSide OwnSide, int32 ChunkSize, int32 Depth,
	TFunctionRef<FVoxelCollisionNeighborView(const FIntVector&)> GetNeighbor, const FVoxelMaterialTable* Materials)
{
	if (OwnSide == EVoxelSurfaceSide::Mixed)
	{
		return false;
	}
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		const FIntVector Offset(DX, DY, DZ);
		if (Offset == FIntVector::ZeroValue)
		{
			continue;
		}
		if (!IsNeighborRegionOnSide(Offset, ChunkSize, Depth, OwnSide, GetNeighbor(Offset), Materials))
		{
			return false;
		}
	}
	return true;
}

bool UVoxelCollisionManager::TrySkipCookAtLaunch(const FIntVector& ChunkCoord)
{
	if (!ChunkManager)
	{
		return false;
	}
	const IVoxelMesher* MesherPtr = ChunkManager->GetMesherPtr();
	const FVoxelMaterialTable* Materials = MesherPtr ? GetMesherMaterials(*MesherPtr) : nullptr;
	FVoxelData Own;
	if (!ChunkManager->GetUniformVoxel(ChunkCoord, Own))
	{
		return false;
	}
	const EVoxelSurfaceSide Side = GetSurfaceSide(Own, Materials);
	if (Side == EVoxelSurfaceSide::Mixed)
	{
		return false;
	}
	uint32 MissingMask = 0;
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		const FIntVector Offset(DX, DY, DZ);
		if (Offset == FIntVector::ZeroValue)
		{
			continue;
		}
		const FIntVector NeighborCoord = ChunkCoord + Offset;
		FVoxelData Value;
		if (ChunkManager->GetUniformVoxel(NeighborCoord, Value))
		{
			if (GetSurfaceSide(Value, Materials) != Side)
			{
				return false;
			}
			continue;
		}
		if (ChunkManager->HasChunkVoxelData(NeighborCoord))
		{
			return false; // not uniform: the cook's worker reads its planes (PredictNoSurface)
		}
		// Missing: the cook would read it as air, so only an air chunk is still without a surface.
		if (Side != EVoxelSurfaceSide::Air)
		{
			return false;
		}
		MissingMask |= GetNeighborBit(Offset);
	}

	FChunkCollisionData& Data = CollisionData.FindOrAdd(ChunkCoord);
	Data.ChunkCoord = ChunkCoord;
	Data.CollisionLODLevel = CollisionLODLevel;
	Data.bNeedsUpdate = false;
	Data.bNeighborRecookOnly = false;
	Data.ArrivedNeighborMask = 0;
	// As for a cook: a neighbour that arrives later re-cooks the chunk (OnChunkVoxelDataAvailable) unless air on both sides.
	Data.MissingNeighborMask = MissingMask;
	++TotalSkippedAtLaunch;
	++CookStats.SkippedAtLaunch;
	ApplyEmptyCollisionResult(ChunkCoord);
	return true;
}

void UVoxelCollisionManager::NoteFirstReady(const FIntVector& ChunkCoord)
{
	if (!Configuration)
	{
		return;
	}
	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	if (ChunkWorldSize <= 0.0f)
	{
		return;
	}
	const FVector ChunkCenter = Configuration->WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
	const float Chunks = GetNearestFocusDistance(ChunkCenter, LastUpdateFocus) / ChunkWorldSize;
	const int32 Band = Chunks < 1.0f ? 0 : (Chunks < 2.0f ? 1 : (Chunks < 3.0f ? 2 : (Chunks < 5.0f ? 3 : 4)));
	const double Seconds = FPlatformTime::Seconds() - CookStats.ResetSeconds;
	++CookStats.BandFirstReady[Band];
	CookStats.BandFirstReadySumSeconds[Band] += Seconds;
	CookStats.BandFirstReadyLastSeconds[Band] = FMath::Max(CookStats.BandFirstReadyLastSeconds[Band], Seconds);
}

bool UVoxelCollisionManager::ShouldWaitForNeighbors(const FCollisionCookRequest& Request, const FVector& FirstFocus, double Now) const
{
	if (!ChunkManager || !Configuration || Request.Priority >= VoxelCollisionNoSurface::PathBoost * 0.5f)
	{
		return false; // the path coverage's footfalls never wait
	}
	const FChunkCollisionData* Data = CollisionData.Find(Request.ChunkCoord);
	if (Data && Data->HasLiveCollision())
	{
		return false; // a re-cook: the old body stands meanwhile, and re-cooks already queue below every first cook
	}
	const UVoxelWorldsSettings& Settings = UVoxelWorldsSettings::Get();
	if (Now - Request.QueuedSeconds > VoxelSettings::Resolve(CVarCollisionNeighborWaitMaxSeconds, Settings.CollisionNeighborWaitMaxSeconds))
	{
		return false;
	}
	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	const FVector ChunkCenter = Configuration->WorldOrigin + FVector(Request.ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
	const float NearChunks = FMath::Max(0.0f, VoxelSettings::Resolve(CVarCollisionNeighborWaitChunks, Settings.CollisionNeighborWaitChunks));
	if (GetNearestFocusDistance(ChunkCenter, FirstFocus) <= NearChunks * ChunkWorldSize)
	{
		return false;
	}
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		if (DX == 0 && DY == 0 && DZ == 0)
		{
			continue;
		}
		const EChunkState State = ChunkManager->GetChunkState(Request.ChunkCoord + FIntVector(DX, DY, DZ));
		if (State == EChunkState::PendingGeneration || State == EChunkState::Generating)
		{
			return true;
		}
	}
	return false;
}

void UVoxelCollisionManager::AuditNeighborCooks(int32& OutCooked, int32& OutWithMissing, int32& OutStale, int32& OutAwaiting,
	TArray<FIntVector>* OutStaleChunks) const
{
	OutCooked = OutWithMissing = OutStale = OutAwaiting = 0;
	if (!ChunkManager)
	{
		return;
	}
	for (const auto& Pair : CollisionData)
	{
		const FChunkCollisionData& Data = Pair.Value;
		if (!Data.HasLiveCollision())
		{
			continue;
		}
		++OutCooked;
		const bool bAwaiting = (Data.bNeedsUpdate && !Data.bIsCooking) || Data.ArrivedNeighborMask != 0 || Data.PendingArrivalMask != 0;
		if (bAwaiting)
		{
			++OutAwaiting;
		}
		if (Data.MissingNeighborMask == 0 && Data.ArrivedNeighborMask == 0 && Data.PendingArrivalMask == 0)
		{
			continue;
		}
		++OutWithMissing;
		if (bAwaiting || Data.bIsCooking || Data.MissingNeighborMask == 0)
		{
			continue;
		}
		bool bStale = false;
		for (int32 Index = 0; Index < 27 && !bStale; ++Index)
		{
			if ((Data.MissingNeighborMask & (1u << Index)) != 0)
			{
				const FIntVector Offset(Index % 3 - 1, (Index / 3) % 3 - 1, Index / 9 - 1);
				bStale = ChunkManager->HasChunkVoxelData(Pair.Key + Offset);
			}
		}
		if (bStale)
		{
			++OutStale;
			if (OutStaleChunks)
			{
				OutStaleChunks->Add(Pair.Key);
			}
		}
	}
}

// ==================== Queries ====================

bool UVoxelCollisionManager::HasCollision(const FIntVector& ChunkCoord) const
{
	if (const FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		return Data->HasLiveCollision();
	}
	return false;
}

bool UVoxelCollisionManager::IsCollisionUpToDate(const FIntVector& ChunkCoord) const
{
	if (const FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		return Data->IsReady();
	}
	return false;
}

UBodySetup* UVoxelCollisionManager::GetChunkBodySetup(const FIntVector& ChunkCoord) const
{
	if (const FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		return Data->BodySetup;
	}
	return nullptr;
}

// ==================== Configuration ====================

void UVoxelCollisionManager::SetCollisionRadius(float Radius)
{
	CollisionRadius = FMath::Max(Radius, 1000.0f);

	// Force update on next tick
	LastViewerPosition = FVector(FLT_MAX);

	UE_LOG(LogVoxelCollision, Log, TEXT("Collision radius set to %.0f"), CollisionRadius);
}

void UVoxelCollisionManager::SetCollisionLODLevel(int32 LODLevel)
{
	CollisionLODLevel = FMath::Clamp(LODLevel, 0, VOXEL_MAX_LOD_LEVELS - 1);

	UE_LOG(LogVoxelCollision, Log, TEXT("Collision LOD level set to %d"), CollisionLODLevel);
}

void UVoxelCollisionManager::SetMaxAsyncCollisionTasks(int32 MaxTasks)
{
	MaxAsyncCollisionTasks = FMath::Clamp(MaxTasks, 1, 4);
}

// ==================== Debug ====================

FString UVoxelCollisionManager::GetDebugStats() const
{
	FString Stats = TEXT("=== VoxelCollisionManager ===\n");
	Stats += FString::Printf(TEXT("Initialized: %s\n"), bIsInitialized ? TEXT("Yes") : TEXT("No"));
	Stats += FString::Printf(TEXT("Collision Radius: %.0f\n"), CollisionRadius);
	Stats += FString::Printf(TEXT("Collision LOD: %d\n"), CollisionLODLevel);
	Stats += FString::Printf(TEXT("Chunks with Collision: %d\n"), CollisionData.Num());
	Stats += FString::Printf(TEXT("Cook Queue: %d\n"), CookingQueue.Num());
	Stats += FString::Printf(TEXT("Async In-Progress: %d\n"), AsyncCollisionInProgress.Num());
	Stats += FString::Printf(TEXT("Total Generated: %lld\n"), TotalCollisionsGenerated);
	Stats += FString::Printf(TEXT("Total Removed: %lld\n"), TotalCollisionsRemoved);
	Stats += FString::Printf(TEXT("Neighbour Re-cooks: %lld (arrivals with no re-cook: %lld air on both sides, %lld solid on both sides)\n"),
		TotalNeighborRecooks, TotalNeighborArrivalsSkipped, TotalNeighborArrivalsSkippedSolid);
	Stats += FString::Printf(TEXT("Arrival checks (G310): %lld slabs taken from a uniform value, %lld read on a worker (waited for %lld times), %d pending\n"),
		TotalArrivalUniformSlabs, TotalArrivalChecksOnWorkers, TotalArrivalWaits, GetPendingArrivalCheckCount());

	return Stats;
}

int64 UVoxelCollisionManager::GetTotalMemoryUsage() const
{
	int64 Total = sizeof(UVoxelCollisionManager);

	// Collision data map overhead
	Total += CollisionData.GetAllocatedSize();

	// Per-chunk: cooked-trimesh estimate captured at apply time. Do NOT call
	// BodySetup->GetResourceSizeEx here — it walks the Chaos triangle-mesh geometry
	// (~1ms per body), and this getter is called per frame by the debug HUD; with a
	// settled collision shell that walk alone was 80-100ms/frame (6 fps in standalone).
	for (const auto& Pair : CollisionData)
	{
		Total += sizeof(FChunkCollisionData) + Pair.Value.EstimatedBytes;
	}

	// Cooking queue (lightweight — no mesh data stored in requests)
	Total += CookingQueue.GetAllocatedSize();
	Total += CookingQueueSet.GetAllocatedSize();
	Total += AsyncCollisionInProgress.GetAllocatedSize();

	return Total;
}

void UVoxelCollisionManager::DrawDebugVisualization(UWorld* World, const FVector& ViewerPosition) const
{
#if ENABLE_DRAW_DEBUG
	if (!World || !Configuration)
	{
		return;
	}

	// Draw collision radius
	DrawDebugSphere(World, ViewerPosition, CollisionRadius, 32, FColor::Cyan, false, -1.0f, 0, 2.0f);

	// Draw collision chunk bounds
	for (const auto& Pair : CollisionData)
	{
		const FIntVector& ChunkCoord = Pair.Key;
		const FChunkCollisionData& Data = Pair.Value;

		FColor Color;
		if (Data.bIsCooking)
		{
			Color = FColor::Yellow; // Cooking
		}
		else if (Data.bNeedsUpdate)
		{
			Color = FColor::Orange; // Needs update
		}
		else if (Data.IsReady())
		{
			Color = FColor::Green; // Ready
		}
		else
		{
			Color = FColor::Red; // Error
		}

		const FBox Bounds = FVoxelCoordinates::ChunkToWorldBounds(
			ChunkCoord,
			Configuration->ChunkSize,
			Configuration->VoxelSize
		);
		// Add WorldOrigin
		const FBox WorldBounds(
			Bounds.Min + Configuration->WorldOrigin,
			Bounds.Max + Configuration->WorldOrigin
		);

		DrawDebugBox(World, WorldBounds.GetCenter(), WorldBounds.GetExtent() * 0.9f, Color, false, -1.0f, 0, 1.0f);
	}
#endif
}

// ==================== Internal Methods ====================

void UVoxelCollisionManager::UpdateCollisionDecisions(const FVector& ViewerPosition)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_UpdateCollisionDecisions);
	if (!Configuration || !ChunkManager)
	{
		return;
	}
	const double SweepStart = FPlatformTime::Seconds();

	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	// Tier 0: use the speed-expanded effective radius (CurrentEffectiveRadius is refreshed each
	// frame in Update()); never below CollisionRadius.
	const float EffectiveRadius = FMath::Max(CurrentEffectiveRadius, CollisionRadius);
	const float CollisionRadiusSq = EffectiveRadius * EffectiveRadius;

	// The further foci's shells (G217): each its own radius, by its own speed.
	TArray<float, TInlineAllocator<8>> FurtherRadiusSq;
	for (const FVoxelCollisionFocus& Focus : FurtherFoci)
	{
		FurtherRadiusSq.Add(FMath::Square(GetFocusRadius(Focus.Velocity)));
	}

	// Find chunks that need collision loaded
	TSet<FIntVector> ChunksNeedingCollision;

	// Get all loaded chunks from chunk manager
	TArray<FIntVector> LoadedChunks;
	ChunkManager->GetLoadedChunks(LoadedChunks);

	for (const FIntVector& ChunkCoord : LoadedChunks)
	{
		// Calculate chunk center in world space
		const FVector ChunkCenter = Configuration->WorldOrigin
			+ FVector(ChunkCoord) * ChunkWorldSize
			+ FVector(ChunkWorldSize * 0.5f);

		const float DistanceSq = FVector::DistSquared(ChunkCenter, ViewerPosition);

		if (DistanceSq <= CollisionRadiusSq)
		{
			ChunksNeedingCollision.Add(ChunkCoord);
			continue;
		}
		// Within a further focus's shell (G217).
		for (int32 Index = 0; Index < FurtherFoci.Num(); ++Index)
		{
			if (FVector::DistSquared(ChunkCenter, FurtherFoci[Index].Position) <= FurtherRadiusSq[Index])
			{
				ChunksNeedingCollision.Add(ChunkCoord);
				break;
			}
		}
	}

	// Request collision for chunks that need it but don't have it
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelCollision_SweepRequests);
	for (const FIntVector& ChunkCoord : ChunksNeedingCollision)
	{
		FChunkCollisionData* Data = CollisionData.Find(ChunkCoord);

		if (!Data)
		{
			// No collision data - request it
			const FVector ChunkCenter = Configuration->WorldOrigin
				+ FVector(ChunkCoord) * ChunkWorldSize
				+ FVector(ChunkWorldSize * 0.5f);
			const float Distance = GetNearestFocusDistance(ChunkCenter, ViewerPosition);
			const float Priority = CollisionRadius - Distance; // Closer (to the nearest focus) = higher priority

			RequestCollision(ChunkCoord, Priority);
		}
		else if (Data->bNeedsUpdate && !Data->bIsCooking)
		{
			// Needs update - re-request
			const FVector ChunkCenter = Configuration->WorldOrigin
				+ FVector(ChunkCoord) * ChunkWorldSize
				+ FVector(ChunkWorldSize * 0.5f);
			const float Distance = GetNearestFocusDistance(ChunkCenter, ViewerPosition);
			const float Priority = GetDirtyPriority(*Data, Distance);

			RequestCollision(ChunkCoord, Priority);
		}
	}

	// Remove collision for chunks that are now too far
	TArray<FIntVector> ChunksToRemove;
	for (const auto& Pair : CollisionData)
	{
		if (!ChunksNeedingCollision.Contains(Pair.Key))
		{
			ChunksToRemove.Add(Pair.Key);
		}
	}

	// Out of every focus's shell: with a tick budget the components go within it, a few a tick (G282); the data at once.
	for (const FIntVector& ChunkCoord : ChunksToRemove)
	{
		RemoveCollision(ChunkCoord, bDeferSweepDestroys);
	}
	// A sweep over 2 ms says what it swept (G282: a teleport taken as speed swept 1,014 chunks in 24 ms).
	const double SweepMs = (FPlatformTime::Seconds() - SweepStart) * 1000.0;
	if (SweepMs > 2.0)
	{
		UE_LOG(LogVoxelCollision, Log, TEXT("Slow collision sweep: %.2f ms, radius %.0f (speed %.0f), %d loaded, %d need collision, %d removed, queue %d, cooking %d"),
			SweepMs, EffectiveRadius, SmoothedFocusSpeed, LoadedChunks.Num(), ChunksNeedingCollision.Num(), ChunksToRemove.Num(),
			CookingQueue.Num(), AsyncCollisionInProgress.Num());
	}
}

void UVoxelCollisionManager::ProcessCookingQueue()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_ProcessCookingQueue);
	// Launch async tasks from the queue up to the concurrency limit (cvar override for Tier 1 headroom).
	const int32 AsyncOverride = CVarCollisionMaxAsyncTasks.GetValueOnGameThread();
	const int32 MaxAsync = AsyncOverride > 0 ? FMath::Clamp(AsyncOverride, 1, 8) : MaxAsyncCollisionTasks;
	// A chunk ready-empty at its launch (TrySkipCookAtLaunch, G283) takes no slot: at most this many a tick, so a queue of
	// them is not all worked in one.
	constexpr int32 MaxLaunchesPerTick = 64;
	const bool bNeighborWait = VoxelSettings::Resolve(CVarCollisionNeighborWait, UVoxelWorldsSettings::Get().bCollisionNeighborWait ? 1 : 0) != 0;
	const double Now = FPlatformTime::Seconds();
	int32 Launches = 0;
	int32 Held = 0;
	for (int32 Index = CookingQueue.Num() - 1; Index >= 0 && AsyncCollisionInProgress.Num() < MaxAsync && Launches < MaxLaunchesPerTick; --Index)
	{
		// A chunk ready-empty at its launch broadcasts OnCollisionReady at once, and a listener may queue or drop requests:
		// the index stays within the queue (a request it moves past waits for the next tick).
		Index = FMath::Min(Index, CookingQueue.Num() - 1);
		if (Index < 0)
		{
			break;
		}
		// The neighbour wait (G283, D196): a first cook away from every focus waits while a neighbour is being generated.
		// Held ones stay where they are; at most MaxLaunchesPerTick of them are looked at a tick.
		if (bNeighborWait && ShouldWaitForNeighbors(CookingQueue[Index], LastUpdateFocus, Now))
		{
			++CookStats.NeighborWaitHolds;
			bool bAlreadyHeld = false;
			NeighborWaitHeld.Add(CookingQueue[Index].ChunkCoord, &bAlreadyHeld);
			CookStats.NeighborWaitChunks += bAlreadyHeld ? 0 : 1;
			if (++Held >= MaxLaunchesPerTick)
			{
				break;
			}
			continue;
		}

		// The highest priority left, from the back (the queue is sorted ascending)
		FCollisionCookRequest Request = MoveTemp(CookingQueue[Index]);
		CookingQueue.RemoveAt(Index, EAllowShrinking::No);
		CookingQueueSet.Remove(Request.ChunkCoord);
		++Launches;

		// Launch async mesh generation + trimesh construction
		LaunchAsyncCollisionCook(Request);
	}
}

void UVoxelCollisionManager::LaunchAsyncCollisionCook(const FCollisionCookRequest& Request)
{
	if (!ChunkManager || !Configuration)
	{
		return;
	}

	const UVoxelWorldsSettings& Settings = UVoxelWorldsSettings::Get();
	const bool bSkipNoSurface = VoxelSettings::Resolve(CVarCollisionSkipNoSurface, Settings.bCollisionSkipNoSurface ? 1 : 0) != 0;
	const bool bAudit = CVarCollisionCookAudit.GetValueOnGameThread() != 0;

	// What this cook is, for the stats (G283): a chunk's first, a neighbour's re-cook or another (an edit's).
	EVoxelCollisionCookKind Kind = EVoxelCollisionCookKind::First;
	if (const FChunkCollisionData* Existing = CollisionData.Find(Request.ChunkCoord))
	{
		if (Existing->HasLiveCollision())
		{
			Kind = Existing->bNeighborRecookOnly ? EVoxelCollisionCookKind::NeighborRecook : EVoxelCollisionCookKind::OtherRecook;
		}
	}

	// A chunk and neighbours held uniform on one side have no surface: ready-empty with no cook (G283). Not under the audit,
	// which meshes every chunk to check the prediction.
	if (bSkipNoSurface && !bAudit && TrySkipCookAtLaunch(Request.ChunkCoord))
	{
		return;
	}

	// Mark as in-progress (both in collision data and async tracking)
	FChunkCollisionData& Data = CollisionData.FindOrAdd(Request.ChunkCoord);
	Data.ChunkCoord = Request.ChunkCoord;
	Data.CollisionLODLevel = Request.LODLevel;
	Data.bIsCooking = true;
	Data.bNeedsUpdate = false;
	Data.bNeighborRecookOnly = false;
	// This cook reads every neighbour that has arrived; ProcessNeighborRecooks drops the chunk. The arrivals whose checks are
	// on a worker too (G310; applied before any launch in the update, so there are none).
	Data.ArrivedNeighborMask = 0;
	Data.PendingArrivalMask = 0;

	AsyncCollisionInProgress.Add(Request.ChunkCoord);

	// Prepare meshing request on the game thread (reads ChunkStates, EditManager — game thread
	// only). Voxel data comes back as SHARED snapshots (edit-merged, cached per content version
	// by the seam pipeline): the chunk's own volume AND the 26-neighborhood. The worker below
	// materializes the volume and runs the full slice extraction off the game thread — the
	// per-cook game-thread cost is snapshot map lookups plus request metadata.
	const double PrepT0 = FPlatformTime::Seconds();
	FVoxelMeshingRequest MeshRequest;
	TSharedPtr<const TArray<FVoxelData>> SharedVoxels;
	TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>> NeighborSnapshots;
	// The neighbours' boundary shells when the cook's depth takes them (G69); NeighborSnapshots is then empty.
	TMap<FIntVector, TSharedPtr<const FVoxelFaceSlabs>> NeighborShells;
	uint32 MissingNeighborMask = 0;
	// Far-compressed chunks' snapshots may still be decoding on workers (G65): the cook's worker waits for them.
	TArray<UE::Tasks::FTask> SnapshotDecodes;
	if (!ChunkManager->PrepareCollisionMeshRequest(Request.ChunkCoord, CollisionLODLevel, MeshRequest, SharedVoxels, NeighborSnapshots,
		&MissingNeighborMask, &SnapshotDecodes, &NeighborShells))
	{
		// Chunk may not be loaded yet or has no geometry — remove the CollisionData
		// entry so UpdateCollisionDecisions() can re-request on a future sweep.
		CollisionData.Remove(Request.ChunkCoord);
		AsyncCollisionInProgress.Remove(Request.ChunkCoord);

		UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) collision mesh request preparation failed (not loaded)"),
			Request.ChunkCoord.X, Request.ChunkCoord.Y, Request.ChunkCoord.Z);
		return;
	}
	// The neighbours this cook reads as air; OnChunkVoxelDataAvailable re-cooks the chunk when one of them arrives (G32).
	Data.MissingNeighborMask = MissingNeighborMask;

	// Capture mesher pointer (stateless, thread-safe — same pattern as LaunchAsyncMeshGeneration). The chunk manager frees
	// it in Shutdown: the cook counts itself in the chunk manager's worker jobs, which Shutdown waits for first (G104).
	IVoxelMesher* MesherPtr = ChunkManager->GetMesherPtr();
	if (!MesherPtr)
	{
		Data.bIsCooking = false;
		AsyncCollisionInProgress.Remove(Request.ChunkCoord);
		return;
	}

	// Where the chunk's drawn mesh and its neighbours' stand now (G296's measure: voxel.Collision.CookStats' reach line).
	const FVoxelCollisionMeshReach Reach = ChunkManager->GetCollisionMeshReach(Request.ChunkCoord, CollisionLODLevel);
	const double LaunchSeconds = FPlatformTime::Seconds();
	if (Reach.Own == EVoxelCollisionOwnMesh::ComingAtLOD)
	{
		CookedBeforeMesh.Add(Request.ChunkCoord, LaunchSeconds);
	}
	const uint8 ReachOwn = static_cast<uint8>(Reach.Own);
	const uint8 ReachNeighborsDrawn = static_cast<uint8>(Reach.NeighborsDrawnAtLOD);
	const uint8 ReachNeighborsTarget = static_cast<uint8>(Reach.NeighborsTargetLOD);
	const uint8 ReachNeighborsWithVoxels = static_cast<uint8>(Reach.NeighborsWithVoxels);
	const float ReachOwnMeshAgeSeconds = static_cast<float>(Reach.OwnMeshAgeSeconds);
	const float QueueWaitSeconds = Request.QueuedSeconds > 0.0 ? static_cast<float>(LaunchSeconds - Request.QueuedSeconds) : 0.0f;

	// Capture data for async task
	const FIntVector ChunkCoord = Request.ChunkCoord;
	const int32 LODLevel = Request.LODLevel;
	TWeakObjectPtr<UVoxelCollisionManager> WeakThis(this);
	const int32 ChunkSizeCapture = Configuration->ChunkSize;

	LastPrepMs += static_cast<float>((FPlatformTime::Seconds() - PrepT0) * 1000.0);

	// Launch async task: mesh generation + Chaos trimesh construction on thread pool
	Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(ChunkManager->GetWorkerJobs()), WeakThis, MesherPtr, MeshRequest = MoveTemp(MeshRequest), SharedVoxels = MoveTemp(SharedVoxels), NeighborSnapshots = MoveTemp(NeighborSnapshots), NeighborShells = MoveTemp(NeighborShells), ChunkCoord, LODLevel, ChunkSizeCapture, SnapshotDecodes = MoveTemp(SnapshotDecodes), Kind, bSkipNoSurface, bAudit, ReachOwn, ReachNeighborsDrawn, ReachNeighborsTarget, ReachNeighborsWithVoxels, ReachOwnMeshAgeSeconds, QueueWaitSeconds]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_Collision);
		const double CookStart = FPlatformTime::Seconds();
		double StageStart = CookStart;
		// A stage's milliseconds, from the last stage's end.
		auto EndStage = [&StageStart]() -> float
		{
			const double Now = FPlatformTime::Seconds();
			const float Ms = static_cast<float>((Now - StageStart) * 1000.0);
			StageStart = Now;
			return Ms;
		};
		for (UE::Tasks::FTask& Decode : SnapshotDecodes)
		{
			Decode.Wait();
		}
		FAsyncCollisionResult Result;
		Result.ChunkCoord = ChunkCoord;
		Result.LODLevel = LODLevel;
		Result.WaitMs = EndStage();
		Result.Kind = static_cast<uint8>(Kind);
		Result.ReachOwn = ReachOwn;
		Result.ReachNeighborsDrawn = ReachNeighborsDrawn;
		Result.ReachNeighborsTarget = ReachNeighborsTarget;
		Result.ReachNeighborsWithVoxels = ReachNeighborsWithVoxels;
		Result.ReachOwnMeshAgeSeconds = ReachOwnMeshAgeSeconds;
		Result.QueueWaitSeconds = QueueWaitSeconds;

		// No surface (G283): the chunk's voxels and every plane it reads of its neighbours on one side make no triangle in
		// any mesher. Worked out before the copy, so a skipped cook costs a scan of the snapshot it already holds.
		if ((bSkipNoSurface || bAudit) && SharedVoxels.IsValid())
		{
			const FVoxelMaterialTable* Materials = UVoxelCollisionManager::GetMesherMaterials(*MesherPtr);
			const EVoxelSurfaceSide OwnSide = UVoxelCollisionManager::GetVolumeSide(*SharedVoxels, ChunkSizeCapture, Materials);
			const int32 Depth = VoxelNeighborSlices::GetNeighborDepth(LODLevel, ChunkSizeCapture);
			Result.bPredictedEmpty = UVoxelCollisionManager::PredictNoSurface(OwnSide, ChunkSizeCapture, Depth,
				[&NeighborShells, &NeighborSnapshots, &ChunkCoord](const FIntVector& Offset)
				{
					FVoxelCollisionNeighborView View;
					const FIntVector NeighborCoord = ChunkCoord + Offset;
					if (const TSharedPtr<const FVoxelFaceSlabs>* Shell = NeighborShells.Find(NeighborCoord))
					{
						View.Shell = Shell->Get();
					}
					else if (const TSharedPtr<const TArray<FVoxelData>>* Snapshot = NeighborSnapshots.Find(NeighborCoord))
					{
						View.Full = Snapshot->Get();
					}
					return View;
				}, Materials);
			Result.bPredictionComputed = true;
			if (Result.bPredictedEmpty && bSkipNoSurface && !bAudit)
			{
				Result.bSuccess = true;
				Result.bEmpty = true;
				Result.bSkippedMesh = true;
				Result.MeshMs = EndStage();
				Result.TotalMs = static_cast<float>((FPlatformTime::Seconds() - CookStart) * 1000.0);
				if (UVoxelCollisionManager* This = WeakThis.Get())
				{
					This->CompletedCollisionQueue.Enqueue(MoveTemp(Result));
				}
				return;
			}
		}

		// Materialize the shared voxel snapshot into the request off the game thread (the
		// snapshot outlives cache eviction via this ref; see PrepareCollisionMeshRequest).
		if (SharedVoxels.IsValid())
		{
			MeshRequest.VoxelData = *SharedVoxels;
			SharedVoxels.Reset();
		}
		Result.CopyMs = EndStage();

		// Extract the 26-neighborhood slices from the shared snapshots off the game thread.
		// Snapshots are already edit-merged; a missing map entry means that neighbor had no
		// data at launch time (same semantics as the game-thread extraction path).
		{
			const int32 CS = ChunkSizeCapture;
			auto HasNeighborData = [&NeighborSnapshots, &NeighborShells](const FIntVector& NCoord) -> bool
			{
				return NeighborShells.Contains(NCoord) || NeighborSnapshots.Contains(NCoord);
			};
			// Memoize the last-resolved snapshot: each extraction loop reads one neighbor at
			// a time, so this avoids a TMap find per voxel (mirrors the game-thread path).
			FIntVector MemoCoord(INT32_MAX, INT32_MAX, INT32_MAX);
			const TArray<FVoxelData>* MemoArr = nullptr;
			const FVoxelFaceSlabs* MemoShell = nullptr;
			auto GetNeighborVoxel = [CS, &NeighborSnapshots, &NeighborShells, &MemoCoord, &MemoArr, &MemoShell](const FIntVector& NCoord,
				int32 X, int32 Y, int32 Z) -> FVoxelData
			{
				if (NCoord != MemoCoord)
				{
					const TSharedPtr<const FVoxelFaceSlabs>* FoundShell = NeighborShells.Find(NCoord);
					MemoShell = FoundShell ? FoundShell->Get() : nullptr;
					const TSharedPtr<const TArray<FVoxelData>>* Found = MemoShell ? nullptr : NeighborSnapshots.Find(NCoord);
					MemoArr = Found ? Found->Get() : nullptr;
					MemoCoord = NCoord;
				}
				if (MemoShell)
				{
					// The extraction reads only within GetNeighborDepth of the shared faces, which the shell holds (G69).
					ensureMsgf(MemoShell->Contains(X, Y, Z), TEXT("Collision neighbour read (%d,%d,%d) outside its depth-%d shell"),
						X, Y, Z, MemoShell->Depth);
					return MemoShell->Get(X, Y, Z);
				}
				if (!MemoArr)
				{
					return FVoxelData::Air();
				}
				const int32 Index = X + Y * CS + Z * CS * CS;
				return MemoArr->IsValidIndex(Index) ? (*MemoArr)[Index] : FVoxelData::Air();
			};
			VoxelNeighborSlices::Extract(CS, ChunkCoord, HasNeighborData, GetNeighborVoxel, MeshRequest);
			NeighborSnapshots.Empty();
			NeighborShells.Empty();
		}
		Result.SlicesMs = EndStage();

		// Step 1: Generate mesh on background thread (the expensive part, ~2-4ms)
		FChunkMeshData MeshData;
		const bool bMeshSuccess = MesherPtr->GenerateMeshCPU(MeshRequest, MeshData);
		Result.MeshMs = EndStage();

		if (bMeshSuccess && !MeshData.IsValid())
		{
			// An entirely solid or entirely air chunk has no surface: nothing to collide with. That is a
			// result, not a failure -- reporting it as a failure left the chunk never ready, and the path
			// look-ahead re-requested it every frame at top priority (one chunk under a dungeon was
			// re-cooked 11,340 times in a single session, holding a cook slot the whole time).
			Result.bSuccess = true;
			Result.bEmpty = true;
			Result.bHasHash = bAudit; // the empty mesh's hash is 0
		}
		else if (bMeshSuccess && MeshData.IsValid())
		{
			const TArray<FVector3f>& Vertices = MeshData.Positions;
			const TArray<uint32>& Indices = MeshData.Indices;

			Result.NumVertices = Vertices.Num();
			Result.NumTriangles = Indices.Num() / 3;

			// Step 2: Build Chaos trimesh (~1-2ms)
			TArray<Chaos::TVec3<Chaos::FRealSingle>> ChaosVertices;
			TArray<Chaos::TVector<int32, 3>> ChaosTriangles;

			ChaosVertices.Reserve(Vertices.Num());
			for (const FVector3f& V : Vertices)
			{
				ChaosVertices.Add(Chaos::TVec3<Chaos::FRealSingle>(V.X, V.Y, V.Z));
			}

			// Render winding -> physics winding, without the triangles of no area (see BuildPhysicsTriangles).
			BuildPhysicsTriangles(Indices, Vertices, ChaosTriangles);

			// The audit's hash of the triangle mesh: a re-cook that builds the same one is counted (G283).
			if (bAudit)
			{
				const uint64 VertexHash = CityHash64(reinterpret_cast<const char*>(ChaosVertices.GetData()),
					static_cast<uint32>(ChaosVertices.Num() * sizeof(Chaos::TVec3<Chaos::FRealSingle>)));
				Result.Hash = CityHash64WithSeed(reinterpret_cast<const char*>(ChaosTriangles.GetData()),
					static_cast<uint32>(ChaosTriangles.Num() * sizeof(Chaos::TVector<int32, 3>)), VertexHash);
				Result.bHasHash = true;
			}

			// Create the Chaos trimesh implicit object (thread-safe — pure data construction)
			TRefCountPtr<Chaos::FTriangleMeshImplicitObject> TriMesh = new Chaos::FTriangleMeshImplicitObject(
				MoveTemp(ChaosVertices),
				MoveTemp(ChaosTriangles),
				TArray<uint16>() // Empty materials array
			);

			if (TriMesh.IsValid())
			{
				Result.TriMesh = MoveTemp(TriMesh);
				Result.bSuccess = true;
			}
		}

		Result.TriMeshMs = EndStage();
		Result.TotalMs = static_cast<float>((FPlatformTime::Seconds() - CookStart) * 1000.0);

		// Enqueue result for game thread (thread-safe MPSC queue)
		if (UVoxelCollisionManager* This = WeakThis.Get())
		{
			This->CompletedCollisionQueue.Enqueue(MoveTemp(Result));
		}
	});
}

void UVoxelCollisionManager::ProcessCompletedCollisionCooks()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_Collision_ProcessCompletedCollisionCooks);
	// Tier 1: cvar-tunable applies-per-frame (was a hardcoded 2 — a throughput bottleneck during
	// sustained traversal). Clamped so a bad value can't stall the game thread.
	const int32 MaxApplies = FMath::Clamp(VoxelSettings::Resolve(CVarCollisionMaxApplies, UVoxelWorldsSettings::Get().CollisionMaxAppliesPerFrame), 1, 16);

	// Bounded drain: the budget is checked before each dequeue, so a cook beyond it stays queued for
	// the next tick. The old `while (Dequeue(Result) && Applied < Max)` popped one extra result per
	// capped tick and dropped it, leaving that chunk marked as cooking with no result coming (R23b).
	VoxelDrainBounded(CompletedCollisionQueue, MaxApplies, [this](FAsyncCollisionResult& Result) -> bool
	{
		// Remove from in-progress tracking
		AsyncCollisionInProgress.Remove(Result.ChunkCoord);

		++CookStats.Cooks;
		const bool bResultEmpty = Result.bSuccess && Result.bEmpty;
		CookStats.EmptyCooks += bResultEmpty ? 1 : 0;
		const EVoxelCollisionCookKind Kind = static_cast<EVoxelCollisionCookKind>(Result.Kind);
		CookStats.FirstCooks += Kind == EVoxelCollisionCookKind::First ? 1 : 0;
		CookStats.FirstEmpty += (Kind == EVoxelCollisionCookKind::First && bResultEmpty) ? 1 : 0;
		CookStats.NeighborRecooks += Kind == EVoxelCollisionCookKind::NeighborRecook ? 1 : 0;
		CookStats.OtherRecooks += Kind == EVoxelCollisionCookKind::OtherRecook ? 1 : 0;
		CookStats.PredictedEmpty += Result.bPredictedEmpty ? 1 : 0;
		CookStats.SkippedOnWorker += Result.bSkippedMesh ? 1 : 0;
		CookStats.PredictedEmptyWrong += (Result.bPredictedEmpty && Result.bSuccess && !Result.bEmpty) ? 1 : 0;
		CookStats.EmptyNotPredicted += (Result.bPredictionComputed && bResultEmpty && !Result.bPredictedEmpty) ? 1 : 0;
		if (Result.bPredictedEmpty && Result.bSuccess && !Result.bEmpty)
		{
			UE_LOG(LogVoxelCollision, Warning, TEXT("Chunk (%d,%d,%d): its cook was predicted to find no surface and made %d triangles (voxel.Collision.CookAudit)"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z, Result.NumTriangles);
		}
		CookStats.Triangles += Result.NumTriangles;
		CookStats.WaitMs += Result.WaitMs;
		CookStats.CopyMs += Result.CopyMs;
		CookStats.SlicesMs += Result.SlicesMs;
		CookStats.MeshMs += Result.MeshMs;
		CookStats.TriMeshMs += Result.TriMeshMs;
		CookStats.TotalMs += Result.TotalMs;
		CookStats.MaxTotalMs = FMath::Max<double>(CookStats.MaxTotalMs, Result.TotalMs);
		// G296's measure: where the drawn meshes stood for the cooks that found a surface.
		if (Result.bSuccess && !Result.bEmpty)
		{
			const int32 K = Kind == EVoxelCollisionCookKind::First ? 0 : 1;
			const int32 Own = FMath::Min<int32>(Result.ReachOwn, FVoxelCollisionCookStats::NumReachOwn - 1);
			const bool bOwnDrawn = Own == static_cast<int32>(EVoxelCollisionOwnMesh::DrawnAtLOD);
			const bool bOwnComing = Own == static_cast<int32>(EVoxelCollisionOwnMesh::ComingAtLOD);
			++CookStats.ReachCooks[K];
			++CookStats.ReachOwn[K][Own];
			CookStats.ReachAllDrawn[K] += (bOwnDrawn && Result.ReachNeighborsDrawn == Result.ReachNeighborsWithVoxels) ? 1 : 0;
			CookStats.ReachAllTarget[K] += ((bOwnDrawn || bOwnComing) && Result.ReachNeighborsTarget == Result.ReachNeighborsWithVoxels) ? 1 : 0;
			if (bOwnDrawn)
			{
				CookStats.ReachOwnAgeSumSeconds[K] += Result.ReachOwnMeshAgeSeconds;
				CookStats.ReachOwnAgeMaxSeconds[K] = FMath::Max<double>(CookStats.ReachOwnAgeMaxSeconds[K], Result.ReachOwnMeshAgeSeconds);
			}
			CookStats.QueueWaitSumSeconds[K] += Result.QueueWaitSeconds;
			CookStats.QueueWaitMaxSeconds[K] = FMath::Max<double>(CookStats.QueueWaitMaxSeconds[K], Result.QueueWaitSeconds);
		}

		// Check if chunk is still relevant (may have been removed while cooking)
		FChunkCollisionData* Data = CollisionData.Find(Result.ChunkCoord);
		if (!Data)
		{
			// Chunk was unloaded while we were cooking — discard result
			UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) async collision discarded - chunk removed"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
			return false;
		}

		// The audit: a re-cook that built the same triangle mesh as the one it replaces was not needed (G283).
		if (Result.bSuccess && Result.bHasHash)
		{
			if (Data->bHasCookHash && Data->LastCookHash == Result.Hash)
			{
				CookStats.NeighborRecooksSame += Kind == EVoxelCollisionCookKind::NeighborRecook ? 1 : 0;
				CookStats.OtherRecooksSame += Kind == EVoxelCollisionCookKind::OtherRecook ? 1 : 0;
			}
			Data->LastCookHash = Result.Hash;
			Data->bHasCookHash = true;
		}
		else
		{
			Data->bHasCookHash = false;
		}

		if (Result.bSuccess && Result.bEmpty)
		{
			// Cheap (no physics registration): does not count against the per-frame apply budget.
			ApplyEmptyCollisionResult(Result.ChunkCoord);
			return false;
		}
		if (Result.bSuccess)
		{
			ApplyCollisionResult(Result);
			return true;
		}

		UE_LOG(LogVoxelCollision, Warning, TEXT("Chunk (%d,%d,%d) async collision cooking failed"),
			Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
		Data->bIsCooking = false;
		return false;
	});
}

void UVoxelCollisionManager::BuildPhysicsTriangles(const TArray<uint32>& RenderIndices, TArray<Chaos::TVector<int32, 3>>& OutTriangles)
{
	// Physics expects the opposite winding to rendering. The engine cooker swaps the first two indices of
	// every render-derived triangle (ChaosCooking.cpp; bFlipNormals = true for static, skeletal, dynamic and
	// MR meshes). The voxel trimesh is built directly as an implicit object and skips the cooker, so it does
	// the same swap here. Without it every face points into the terrain: queries only hit thanks to
	// bDoubleSidedGeometry (and report downward normals), and rigid bodies such as ragdolls fall through,
	// because Chaos treats mesh triangles as one-sided for contacts (p.Chaos.Collision.OneSidedTriangleMesh).
	const int32 NumTriangles = RenderIndices.Num() / 3;
	OutTriangles.Reset(NumTriangles);
	for (int32 i = 0; i < NumTriangles; ++i)
	{
		OutTriangles.Add(Chaos::TVector<int32, 3>(
			static_cast<int32>(RenderIndices[i * 3 + 1]),
			static_cast<int32>(RenderIndices[i * 3 + 0]),
			static_cast<int32>(RenderIndices[i * 3 + 2])));
	}
}

int32 UVoxelCollisionManager::BuildPhysicsTriangles(const TArray<uint32>& RenderIndices, const TArray<FVector3f>& Positions,
	TArray<Chaos::TVector<int32, 3>>& OutTriangles)
{
	BuildPhysicsTriangles(RenderIndices, OutTriangles);

	// A triangle with no area has no normal: the engine's cooker cleans such triangles out (the voxel trimesh skips the
	// cooker), and a query that hits one reports a normal of no length, which the engine's hit check ensures on (G230).
	// The meshers can emit one where two of a quad's vertices meet. Dropping it leaves no hole: it covers no ground.
	const int32 Before = OutTriangles.Num();
	OutTriangles.RemoveAllSwap([&Positions](const Chaos::TVector<int32, 3>& Tri)
	{
		if (!Positions.IsValidIndex(Tri[0]) || !Positions.IsValidIndex(Tri[1]) || !Positions.IsValidIndex(Tri[2]))
		{
			return true;
		}
		const FVector3f& A = Positions[Tri[0]];
		return FVector3f::CrossProduct(Positions[Tri[1]] - A, Positions[Tri[2]] - A).SizeSquared() <= UE_SMALL_NUMBER;
	}, EAllowShrinking::No);
	return Before - OutTriangles.Num();
}

void UVoxelCollisionManager::ApplyEmptyCollisionResult(const FIntVector& ChunkCoord)
{
	DestroyPendingComponent(ChunkCoord); // an old component of this chunk waiting to go (G282) goes now

	FChunkCollisionData* Data = CollisionData.Find(ChunkCoord);
	if (!Data)
	{
		return;
	}
	const bool bFirstReady = !Data->HasLiveCollision();

	// An edit can hollow a chunk out completely: drop the body that described the old surface.
	if (Data->CollisionComponent)
	{
		Data->CollisionComponent->DestroyComponent();
		Data->CollisionComponent = nullptr;
	}
	if (Data->BodySetup)
	{
		Data->BodySetup->MarkAsGarbage();
		Data->BodySetup = nullptr;
	}

	Data->bIsCooking = false;
	Data->bEmpty = true;
	Data->EstimatedBytes = 0;
	if (bFirstReady)
	{
		NoteFirstReady(ChunkCoord);
	}

	// Waiters (spawn settle, NPC ground checks) treat "nothing to collide with" as ready too.
	OnCollisionReady.Broadcast(ChunkCoord);

	UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) cooked empty (no surface)"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
}

void UVoxelCollisionManager::ApplyCollisionResult(FAsyncCollisionResult& Result)
{
	const double ApplyT0 = FPlatformTime::Seconds();
	ON_SCOPE_EXIT { LastApplyMs += static_cast<float>((FPlatformTime::Seconds() - ApplyT0) * 1000.0); };

	FChunkCollisionData* Data = CollisionData.Find(Result.ChunkCoord);
	if (!Data)
	{
		return;
	}

	const bool bFirstReady = !Data->HasLiveCollision();

	// Create or reuse BodySetup
	if (!Data->BodySetup)
	{
		Data->BodySetup = CreateBodySetup(Result.ChunkCoord);
	}

	if (!Data->BodySetup)
	{
		UE_LOG(LogVoxelCollision, Error, TEXT("Failed to create BodySetup for chunk (%d,%d,%d)"),
			Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
		Data->bIsCooking = false;
		return;
	}

	UBodySetup* BS = Data->BodySetup;

	// Reset physics mesh state — clears old AggGeom, TriMeshGeometries,
	// bCreatedPhysicsMeshes so the BodySetup accepts our pre-built trimesh
	BS->InvalidatePhysicsData();

	// Set up for complex collision using trimesh
	BS->bMeshCollideAll = true;
	BS->CollisionTraceFlag = CTF_UseComplexAsSimple;

	// Set the trimesh from the async result
	BS->TriMeshGeometries.Empty();
	BS->TriMeshGeometries.Add(Result.TriMesh);

	// Mark as cooked so InitBody uses our TriMeshGeometries directly
	BS->bCreatedPhysicsMeshes = true;
	BS->bHasCookedCollisionData = true;

	// Estimated cooked-trimesh footprint: positions (12B/vert) + indices (12B/tri) + Chaos
	// BVH/metadata (~16B/tri). Cheap arithmetic stand-in for GetResourceSizeEx, which walks
	// the Chaos geometry and is far too slow to call per frame (see GetTotalMemoryUsage).
	Data->EstimatedBytes = static_cast<int64>(Result.NumVertices) * 12
		+ static_cast<int64>(Result.NumTriangles) * 28;

	// Mark cooking complete
	Data->bIsCooking = false;
	Data->bEmpty = false;

	// Destroy old collision component if it exists (from previous cook/edit)
	if (Data->CollisionComponent)
	{
		Data->CollisionComponent->DestroyComponent();
		Data->CollisionComponent = nullptr;
	}

	// A component of this chunk still waiting to be destroyed (it left the shell and came back, G282) goes first.
	DestroyPendingComponent(Result.ChunkCoord);

	// Create collision component to register with physics (game thread only, ~0.5ms)
	Data->CollisionComponent = CreateCollisionComponent(Result.ChunkCoord, BS);

	if (Data->CollisionComponent)
	{
		++TotalCollisionsGenerated;
		if (bFirstReady)
		{
			NoteFirstReady(Result.ChunkCoord);
		}
		OnCollisionReady.Broadcast(Result.ChunkCoord);

		// One line a cook at Verbose (G327: 760 to 1,255 a play session at Log); stream_probe.py raises the category for its
		// session to time a teleport's cooks, and voxel.Collision.CookStats counts them at every verbosity.
		UE_LOG(LogVoxelCollision, Verbose, TEXT("Created collision for chunk (%d,%d,%d) (%d verts, %d tris)"),
			Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z,
			Result.NumVertices, Result.NumTriangles);
	}
	else
	{
		UE_LOG(LogVoxelCollision, Warning, TEXT("Failed to create collision component for chunk (%d,%d,%d)"),
			Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
	}
}

void UVoxelCollisionManager::RequestCollision(const FIntVector& ChunkCoord, float Priority)
{
	// Wanted again before its old component went (G282): that one goes now, the chunk is cooked afresh as before.
	DestroyPendingComponent(ChunkCoord);

	// Already cooking — can't reprioritize an in-flight task.
	if (AsyncCollisionInProgress.Contains(ChunkCoord))
	{
		return;
	}

	// Already queued — bump its priority if this request is higher, then re-sort. Lets ForcePathCoverage
	// promote a chunk that UpdateCollisionDecisions queued at a low center-distance priority.
	if (CookingQueueSet.Contains(ChunkCoord))
	{
		for (int32 i = 0; i < CookingQueue.Num(); ++i)
		{
			if (CookingQueue[i].ChunkCoord == ChunkCoord)
			{
				if (Priority > CookingQueue[i].Priority)
				{
					const double QueuedSeconds = CookingQueue[i].QueuedSeconds;
					CookingQueue.RemoveAt(i);
					FCollisionCookRequest Bumped;
					Bumped.ChunkCoord = ChunkCoord;
					Bumped.LODLevel = CollisionLODLevel;
					Bumped.Priority = Priority;
					Bumped.QueuedSeconds = QueuedSeconds;
					const int32 BumpIdx = Algo::LowerBound(CookingQueue, Bumped);
					CookingQueue.Insert(Bumped, BumpIdx);
				}
				return;
			}
		}
		return;
	}

	// Create request
	FCollisionCookRequest Request;
	Request.ChunkCoord = ChunkCoord;
	Request.LODLevel = CollisionLODLevel;
	Request.Priority = Priority;
	Request.QueuedSeconds = FPlatformTime::Seconds();

	// Add to tracking set
	CookingQueueSet.Add(ChunkCoord);

	// The cook reads the chunk and its 26 neighbours: start the far-compressed neighbours' boundary shells decoding on
	// workers while it waits in the queue (G65, G69); the chunk's own snapshot is decoded when the cook starts.
	if (ChunkManager)
	{
		ChunkManager->PrefetchCollisionInputs(ChunkCoord, CollisionLODLevel);
	}

	// Sorted insertion (lowest priority first, highest at back for O(1) Pop)
	int32 InsertIndex = Algo::LowerBound(CookingQueue, Request);
	CookingQueue.Insert(Request, InsertIndex);

	UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) collision requested (priority=%.1f, queue=%d)"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Priority, CookingQueue.Num());
}

void UVoxelCollisionManager::RemoveCollision(const FIntVector& ChunkCoord, bool bDeferDestroy)
{
	// Remove from queue if pending
	if (CookingQueueSet.Remove(ChunkCoord))
	{
		for (int32 i = 0; i < CookingQueue.Num(); ++i)
		{
			if (CookingQueue[i].ChunkCoord == ChunkCoord)
			{
				CookingQueue.RemoveAt(i);
				break;
			}
		}
	}

	// Note: if async is in-progress, the result will be discarded when it completes
	// (ProcessCompletedCollisionCooks checks if chunk is still in CollisionData)
	AsyncCollisionInProgress.Remove(ChunkCoord);

	// Remove collision data and component
	if (FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		// Destroy collision component first (or leave it to DestroyPendingComponents, G282)
		if (bDeferDestroy && (Data->CollisionComponent || Data->BodySetup))
		{
			DestroyPendingComponent(ChunkCoord);
			PendingDestroys.Add(ChunkCoord, { Data->CollisionComponent.Get(), Data->BodySetup.Get() });
			Data->CollisionComponent = nullptr;
		}
		else
		{
			if (Data->CollisionComponent)
			{
				Data->CollisionComponent->DestroyComponent();
				Data->CollisionComponent = nullptr;
			}
			if (Data->BodySetup)
			{
				Data->BodySetup->MarkAsGarbage();
			}
		}
		CollisionData.Remove(ChunkCoord);
		++TotalCollisionsRemoved;

		OnCollisionRemoved.Broadcast(ChunkCoord);

		UE_LOG(LogVoxelCollision, Verbose, TEXT("Chunk (%d,%d,%d) collision removed"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
	}
}

/** Shared physical material for all voxel collision geometry. Created once, reused by all chunks. */
static UPhysicalMaterial* GetSharedVoxelPhysicalMaterial()
{
	static TWeakObjectPtr<UPhysicalMaterial> WeakPhysMat;

	UPhysicalMaterial* PhysMat = WeakPhysMat.Get();
	if (!PhysMat)
	{
		PhysMat = NewObject<UPhysicalMaterial>(GetTransientPackage(), TEXT("VoxelTerrainPhysMat"));
		PhysMat->AddToRoot(); // Prevent GC — lives for the entire session
		PhysMat->Friction = 0.8f;
		PhysMat->Restitution = 0.0f;
		PhysMat->FrictionCombineMode = EFrictionCombineMode::Max;
		PhysMat->RestitutionCombineMode = EFrictionCombineMode::Min;

		WeakPhysMat = PhysMat;

		UE_LOG(LogVoxelCollision, Log, TEXT("Created shared VoxelTerrainPhysMat (Friction=%.1f, Restitution=%.1f, CombineMode=Max)"),
			PhysMat->Friction, PhysMat->Restitution);
	}

	return PhysMat;
}

UBodySetup* UVoxelCollisionManager::CreateBodySetup(const FIntVector& ChunkCoord)
{
	// The chunk's name. A body setup is kept across re-cooks; one is made again after the chunk was cooked empty or left the
	// shell, when the one it had may still hold the name (marked as garbage, not yet collected): freed first (G320).
	const FName BodySetupName(*FString::Printf(TEXT("VoxelCollision_%d_%d_%d"), ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z));
	const bool bOverOld = MakeRoomForName(this, BodySetupName, CreationStats.BodySetups);

#if !UE_BUILD_SHIPPING
	const double T0 = FPlatformTime::Seconds();
#endif
	UBodySetup* NewBodySetup = NewObject<UBodySetup>(this, BodySetupName);
#if !UE_BUILD_SHIPPING
	NoteCreation(CreationStats.BodySetups, bOverOld, (FPlatformTime::Seconds() - T0) * 1000.0);
#endif
	if (!NewBodySetup)
	{
		return nullptr;
	}

	// Configure for trimesh collision
	NewBodySetup->BodySetupGuid = FGuid::NewGuid();
	NewBodySetup->bGenerateMirroredCollision = false;
	NewBodySetup->bDoubleSidedGeometry = true;
	NewBodySetup->CollisionTraceFlag = CTF_UseComplexAsSimple;

	// Assign shared physical material for consistent friction/restitution
	NewBodySetup->PhysMaterial = GetSharedVoxelPhysicalMaterial();

	return NewBodySetup;
}

UPrimitiveComponent* UVoxelCollisionManager::CreateCollisionComponent(const FIntVector& ChunkCoord, UBodySetup* BodySetup)
{
	if (!CollisionContainerActor || !Configuration || !BodySetup)
	{
		return nullptr;
	}

	// Calculate chunk world position
	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	const FVector ChunkWorldPos = Configuration->WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize;

	// The chunk's name, the same for every component the chunk has had. The component a re-cook replaces was destroyed just
	// before and still holds it until a collection: made over, the engine destroys it in place and the game thread waits
	// for the render thread to pass the old component's detach fence (8 to 20 ms on a -game client). Freed first (G320).
	const FName ComponentName(*FString::Printf(TEXT("VoxelCollision_%d_%d_%d"), ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z));
	const bool bOverOld = MakeRoomForName(CollisionContainerActor, ComponentName, CreationStats.Components);

	// Create our custom collision component that properly exposes the BodySetup
#if !UE_BUILD_SHIPPING
	const double T0 = FPlatformTime::Seconds();
#endif
	UVoxelCollisionComponent* CollisionComp = NewObject<UVoxelCollisionComponent>(CollisionContainerActor, ComponentName);
#if !UE_BUILD_SHIPPING
	const double CreateMs = (FPlatformTime::Seconds() - T0) * 1000.0;
	NoteCreation(CreationStats.Components, bOverOld, CreateMs);
	CSV_CUSTOM_STAT(VoxelCollision, ComponentCreateMs, static_cast<float>(CreateMs), ECsvCustomStatOp::Accumulate);
	CSV_CUSTOM_STAT(VoxelCollision, ComponentsOverOld, bOverOld ? 1 : 0, ECsvCustomStatOp::Accumulate);
#endif

	if (!CollisionComp)
	{
		return nullptr;
	}

	// Assign the trimesh BodySetup BEFORE registration so the physics body
	// is created from our trimesh geometry, not a default shape.
	// Local bounds: mesh vertices span (0,0,0) to (ChunkWorldSize) in chunk-local space.
	const FBox ChunkLocalBounds(FVector::ZeroVector, FVector(ChunkWorldSize));
	CollisionComp->SetCollisionBodySetup(BodySetup, ChunkLocalBounds);

	// Placed before it is registered: the component is static (see its constructor) and is never moved afterwards.
	CollisionComp->SetupAttachment(CollisionContainerActor->GetRootComponent());
	CollisionComp->SetWorldLocation(ChunkWorldPos);

	// Register creates the physics body via GetBodySetup() → our trimesh
	CollisionComp->RegisterComponent();

	// Verify physics body was created — if not, force recreation
	if (!CollisionComp->BodyInstance.IsValidBodyInstance())
	{
		UE_LOG(LogVoxelCollision, Warning,
			TEXT("Chunk (%d,%d,%d) physics body not created during RegisterComponent — forcing RecreatePhysicsState"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
		CollisionComp->RecreatePhysicsState();
	}

	// At Verbose, as the cook's own line (G327); a body that was not made is the Warning above.
	UE_LOG(LogVoxelCollision, Verbose,
		TEXT("Created collision component for chunk (%d,%d,%d) at (%.0f, %.0f, %.0f) — PhysicsValid=%s, TriMeshCount=%d"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z,
		ChunkWorldPos.X, ChunkWorldPos.Y, ChunkWorldPos.Z,
		CollisionComp->BodyInstance.IsValidBodyInstance() ? TEXT("Yes") : TEXT("NO"),
		BodySetup->TriMeshGeometries.Num());

	// No trace through the new body here: the check from the collision's first days traced down the chunk's middle for
	// every component it made, and a hit with a normal of no length fired an engine ensure (G230). The collision tests
	// trace the bodies they need.
	return CollisionComp;
}

void UVoxelCollisionManager::DestroyCollisionComponent(const FIntVector& ChunkCoord)
{
	if (FChunkCollisionData* Data = CollisionData.Find(ChunkCoord))
	{
		if (Data->CollisionComponent)
		{
			Data->CollisionComponent->DestroyComponent();
			Data->CollisionComponent = nullptr;

			UE_LOG(LogVoxelCollision, Verbose, TEXT("Destroyed collision component for chunk (%d,%d,%d)"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
		}
	}
}
