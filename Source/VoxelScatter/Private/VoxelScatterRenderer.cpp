// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelScatterRenderer.h"
#include "VoxelWorldsSettings.h"
#include "VoxelScatter.h"
#include "VoxelScatterManager.h"
#include "VoxelBillboardMeshGenerator.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Animation/TransformProviderData.h"
#include "Engine/World.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "PhysicsEngine/BodySetup.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshDescription.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

static TAutoConsoleVariable<float> CVarVoxelScatterHISMBatchSeconds(
	TEXT("voxel.Scatter.HISMBatchSeconds"),
	0.1f,
	TEXT("Scatter HISM writes: a HISM takes the instance changes held for it at most this often\n")
	TEXT("(seconds), and not while its cluster tree builds; releases zero-scale each instance where it stands. 0 = write every\n")
	TEXT("change to its HISM at once, releases parked at the HISM's origin."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarVoxelScatterHISMMaxHoldSeconds(
	TEXT("voxel.Scatter.HISMMaxHoldSeconds"),
	0.5f,
	TEXT("Scatter HISM writes: the longest a HISM's held changes wait for its cluster tree build (seconds)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterHISMCompactMinPooled(
	TEXT("voxel.Scatter.HISMCompactMinPooled"),
	1024,
	TEXT("Scatter HISM writes: a HISM taking a batch whose pooled (released, zero-scaled) instances are at\n")
	TEXT("least this many and outnumber its live ones is rewritten with its live instances only. 0 = never (pools only grow)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarVoxelScatterHISMWriteBudgetMs(
	TEXT("voxel.Scatter.HISMWriteBudgetMs"),
	2.0f,
	TEXT("Scatter HISM writes: milliseconds a tick the due batches may take; the batches left wait, held, for the next tick,\n")
	TEXT("the overdue (HISMMaxHoldSeconds) first, then the nearest a viewer, and the first of a tick is always written; a tick\n")
	TEXT("rewrites (compacts) one HISM at most, as its first write (G281). 0 = every due batch in the tick it is due, compactions\n")
	TEXT("as they come (before G281). The project's value is UVoxelWorldsSettings::ScatterHISMWriteBudgetMs; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterHISMWritePath(
	TEXT("voxel.Scatter.HISMWritePath"),
	1,
	TEXT("Scatter HISM writes (G292). 1 = a batch starts one tree build, after all its changes (the HISM's own call starts one\n")
	TEXT("at the first placement and each later change throws it away, which copies every instance again when it lands); the\n")
	TEXT("write budget leaves a batch whose estimated cost would overrun it for a later tick, where it is written first, so a\n")
	TEXT("tick is the budget or one HISM's write, not both. 0 = the path before G292: each change through the HISM's own call,\n")
	TEXT("the budget checked after each write."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterHISMPoolTrim(
	TEXT("voxel.Scatter.HISMPoolTrim"),
	1,
	TEXT("Scatter HISM pools (G303). 1 = a HISM left with no live instance (its chunks all released) is cleared at its next\n")
	TEXT("batch, or by a trim pass after the tick's batches if it takes none; a HISM whose pooled instances are at least\n")
	TEXT("voxel.Scatter.HISMCompactMinPooled and outnumber its live ones, and that takes no batch, is compacted by that pass once\n")
	TEXT("the viewers are beyond its type's cull distance (nothing of it drawn), the farthest first, one a tick, in what the\n")
	TEXT("write budget leaves. 0 = the pools before G303: a HISM is compacted only by a batch, as the tick's first write, and a\n")
	TEXT("HISM the viewer left keeps its pool for the session. Off with HISMCompactMinPooled 0 too (pools only grow)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterFlushAllowance(
	TEXT("voxel.Scatter.FlushAllowance"),
	1,
	TEXT("The scatter renderer's tick (G309). 1 = its queued instance adds, its HISM writes and its trim pass share one allowance,\n")
	TEXT("voxel.Scatter.HISMWriteBudgetMs from the tick's start: the adds first (nearest first, as the applies queue them), then the\n")
	TEXT("writes in what is left (the overdue, then the nearest a viewer), the writes first in the tick after one that left them all\n")
	TEXT("waiting; the tick's first piece of work is always done, so a tick is the allowance and one piece. With it,\n")
	TEXT("voxel.Scatter.HoldUnseenReleases. 0 = before G309: the\n")
	TEXT("adds bounded by their instance count alone (MaxInstanceAddsPerFrame), then the writes and the trim pass within their own\n")
	TEXT("budget, so a tick could be both. No effect with HISMWriteBudgetMs 0."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterHoldUnseenReleases(
	TEXT("voxel.Scatter.HoldUnseenReleases"),
	1,
	TEXT("Scatter HISM writes (G309, with voxel.Scatter.FlushAllowance 1). 1 = a batch of releases alone (zero scales, no\n")
	TEXT("placement, no new instance) on a HISM no viewer sees (every viewer beyond its type's cull distance from its bounds) waits:\n")
	TEXT("until its HISM's chunks have all gone (then it is cleared whole, G303), a placement joins it, a viewer comes within the\n")
	TEXT("cull distance, or the trim pass compacts the HISM; the place a teleport left takes its releases as one clear a HISM instead\n")
	TEXT("of a batch each time its chunks leave. 0 = such a batch is written when due."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarVoxelScatterLogSlowApplyMs(
	TEXT("voxel.Scatter.LogSlowApplyMs"),
	0.0f,
	TEXT("Log every frame whose held HISM writes take at least this many milliseconds to apply, with what they were made of\n")
	TEXT("(the HISMs written and compacted, the updates and new instances, the instances the written HISMs hold, the longest\n")
	TEXT("HISM's write); 0 = off (G281)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterPreloadAssets(
	TEXT("voxel.Scatter.PreloadAssets"),
	1,
	TEXT("1 = every scatter definition's assets (the mesh, the override materials, a billboard's texture and material) load in\n")
	TEXT("the background as the definitions load, a type's queued instances waiting in the add queue until they are in (G287).\n")
	TEXT("0 = a static definition's assets load synchronously on the game thread when its first HISM is made (before G287).\n")
	TEXT("A skeletal definition's always load ahead (D68)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVoxelScatterTrunkCollision(
	TEXT("voxel.Scatter.TrunkCollision"),
	1,
	TEXT("A static scatter definition with bTrunkCollision (G336). 1 = its instances meet a pawn as a capsule round the trunk:\n")
	TEXT("its HISMs ignore the Pawn channel, and a hidden capsule component per type and region blocks the Pawn channel alone,\n")
	TEXT("unwalkable (a pawn slides round it and never stands on it); every other channel meets the mesh as before. 0 = the setting\n")
	TEXT("is ignored: the HISMs block a pawn with the mesh (before G336). Read when a scatter renderer initializes (a new world or PIE)."),
	ECVF_Default);

FName UVoxelScatterRenderer::GetScatterComponentTag()
{
	static const FName Tag(TEXT("VoxelScatter"));
	return Tag;
}

UVoxelScatterRenderer::UVoxelScatterRenderer()
{
}

bool UVoxelScatterRenderer::IsPreloadingStaticAssets()
{
	return CVarVoxelScatterPreloadAssets.GetValueOnGameThread() != 0;
}

void UVoxelScatterRenderer::GatherDefinitionAssets(const FScatterDefinition& Definition, TArray<FSoftObjectPath>& OutPaths)
{
	OutPaths.Reset();
	if (Definition.IsSkeletal())
	{
		// The mesh pulls its assembly parts (the skeletal meshes on its bones) along as its references
		OutPaths.Add(Definition.SkeletalMesh.ToSoftObjectPath());
	}
	else if (Definition.MeshType == EScatterMeshType::CrossBillboard)
	{
		// The cross mesh is made at runtime; its texture and the billboard material are assets (CreateHISMComponent): the
		// material the cook recorded on the type, else the master by its path (G349)
		const TSoftObjectPtr<UTexture2D>& Texture = Definition.bUseBillboardAtlas ? Definition.BillboardAtlasTexture : Definition.BillboardTexture;
		if (!Texture.IsNull())
		{
			OutPaths.Add(Texture.ToSoftObjectPath());
		}
		OutPaths.Add(FVoxelBillboardMeshGenerator::GetBillboardMaterialPath(Definition.CookedBillboardMaterial.ToSoftObjectPath()));
	}
	else if (!Definition.Mesh.IsNull())
	{
		// The mesh's materials and their textures are its references and load with it
		OutPaths.Add(Definition.Mesh.ToSoftObjectPath());
	}
	for (const TSoftObjectPtr<UMaterialInterface>& Material : Definition.OverrideMaterials)
	{
		if (!Material.IsNull())
		{
			OutPaths.AddUnique(Material.ToSoftObjectPath());
		}
	}
}

// ==================== Lifecycle ====================

void UVoxelScatterRenderer::Initialize(UVoxelScatterManager* Manager, UWorld* World)
{
	if (bIsInitialized)
	{
		UE_LOG(LogVoxelScatter, Warning, TEXT("ScatterRenderer already initialized"));
		return;
	}

	if (!Manager || !World)
	{
		UE_LOG(LogVoxelScatter, Error, TEXT("ScatterRenderer::Initialize - Invalid Manager or World"));
		return;
	}

	ScatterManager = Manager;
	CachedWorld = World;
	Streamable = MakeShared<FStreamableManager>();

	// Create container actor for HISM components. Requested name mode: keep the recognizable
	// name when free, but auto-uniquify instead of the default fatal error when a container
	// already exists (a second scatter manager in the same world — e.g. two voxel worlds, or
	// a manager cycled before GC reclaimed the old container).
	FActorSpawnParameters SpawnParams;
	SpawnParams.Name = TEXT("VoxelScatterContainer");
	SpawnParams.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
	SpawnParams.ObjectFlags |= RF_Transient;

	ContainerActor = World->SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
	if (ContainerActor)
	{
#if WITH_EDITOR
		ContainerActor->SetActorLabel(TEXT("VoxelScatterContainer"));
#endif

		// Add a root component for the actor
		USceneComponent* RootComponent = NewObject<USceneComponent>(ContainerActor, TEXT("RootComponent"));
		ContainerActor->SetRootComponent(RootComponent);
		RootComponent->RegisterComponent();
	}
	else
	{
		UE_LOG(LogVoxelScatter, Error, TEXT("Failed to create container actor"));
		return;
	}

	// The dense types' regions (G292, D198: SetDenseTypeRegions, regions of 2 chunks by default), on the same grid as the others
	DenseRegions = Regions;
	DenseRegions.RegionChunks = FMath::Max(0, DenseRegionChunksSetting);
	DenseTypeDecisions.Reset();

	// A definition's bTrunkCollision applies for this renderer's life (G336): a HISM's response and its trunk capsules agree
	bTrunkCollisionOn = CVarVoxelScatterTrunkCollision.GetValueOnGameThread() != 0;

	bIsInitialized = true;
	UE_LOG(LogVoxelScatter, Log, TEXT("ScatterRenderer initialized (dense types' HISM regions: %d chunks, 0 = none dense; trunk collision %d)"),
		DenseRegions.RegionChunks, bTrunkCollisionOn ? 1 : 0);
}

void UVoxelScatterRenderer::Tick(const FVector& ViewerPosition, float /*DeltaTime*/)
{
	if (!bIsInitialized || !ScatterManager)
	{
		return;
	}
	LastViewerPosition = ViewerPosition;

	// When each definition's assets came in, for the log (the add queue asks the handles themselves)
	UpdateDefinitionLoads();

	LastTickStats = FTickStats();

	// One allowance for the tick's adds, writes and trim pass (G309): the write budget, from now
	Allowance = FFlushAllowance();
	const float AllowanceMs = IsUsingFlushAllowance()
		? VoxelSettings::Resolve(CVarVoxelScatterHISMWriteBudgetMs, UVoxelWorldsSettings::Get().ScatterHISMWriteBudgetMs) : 0.0f;
	if (AllowanceMs > 0.0f && IsBatchingHISMWrites())
	{
		Allowance.bActive = true;
		Allowance.StartCycles = FPlatformTime::Cycles64();
		Allowance.Ms = AllowanceMs;
	}

	// Flush deferred instance additions within the per-frame budget. Every scatter update —
	// new chunks, supplemental streaming, edits, and per-chunk regen — flows through this one
	// budgeted path. There are no deferred whole-type rebuilds, so nothing needs to be gated on
	// viewer movement or a quiet generation pipeline (which is what used to make queued rebuilds
	// all fire at once when the player stopped — the refresh flash).
	auto Adds = [this]()
	{
		const uint64 Start = FPlatformTime::Cycles64();
		FlushPendingInstanceAdds();
		LastTickStats.AddsMs += static_cast<float>(FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - Start));
	};
	// The HISMs whose batch is due take their held writes (world modes review G42); the trim pass's own time is counted
	// inside (TrimMs), the writes are the rest. Without the allowance (or with no budget) the adds by their instance count,
	// then the writes within their own budget, as before G309.
	auto Writes = [this]()
	{
		const uint64 Start = FPlatformTime::Cycles64();
		const float TrimBefore = LastTickStats.TrimMs;
		ApplyPendingHISMWrites(/*bAll=*/false);
		LastTickStats.WritesMs += FMath::Max(0.0f, static_cast<float>(FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - Start))
			- (LastTickStats.TrimMs - TrimBefore));
	};

	if (Allowance.bActive && bWritesFirstNextTick)
	{
		// The last tick's adds took the allowance and left every due batch waiting: the writes go first, so the adds and the
		// writes both move at least every other tick
		LastTickStats.bWritesFirst = true;
		Writes();
		Adds();
	}
	else
	{
		// The adds first (as before G309): the nearest chunks' instances, queued nearest first by the applies (G295), into
		// their HISMs' held writes, which the writes then make visible in the same tick (a new HISM's first batch is due at
		// once); measured against the writes first on VoxelDemo, the first instances near the player came a tick sooner
		// (0.26 to 0.27 s after a teleport against 0.29 to 0.31). Under the allowance the writes take what the adds left.
		Adds();
		Writes();
	}
	bWritesFirstNextTick = Allowance.bActive && LastTickStats.BatchesLeft > 0 && LastTickStats.Batches == 0;
	TotalAddTicksCut += LastTickStats.bAddsCut ? 1 : 0;
	Allowance = FFlushAllowance();
}

bool UVoxelScatterRenderer::IsUsingFlushAllowance()
{
	return CVarVoxelScatterFlushAllowance.GetValueOnGameThread() != 0;
}

bool UVoxelScatterRenderer::IsHoldingUnseenReleases()
{
	return IsUsingFlushAllowance() && CVarVoxelScatterHoldUnseenReleases.GetValueOnGameThread() != 0;
}

bool UVoxelScatterRenderer::IsUnseen(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM, float& OutDistance) const
{
	OutDistance = 0.0f;
	const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(Key.ScatterTypeID) : nullptr;
	if (!HISM || !Definition || Definition->CullDistance <= 0.0f || HISM->GetInstanceCount() == 0)
	{
		return false;
	}
	const FVector Point = HISM->Bounds.GetBox().GetClosestPointTo(LastViewerPosition);
	OutDistance = ScatterManager->GetViewerDistance(Point);
	return OutDistance > Definition->CullDistance;
}

int32 UVoxelScatterRenderer::GetHeldPlacementHISMCount() const
{
	int32 Count = 0;
	for (const auto& Pair : PendingHISMWrites)
	{
		Count += (Pair.Value.bPlaces || Pair.Value.Grows.Num() > 0) ? 1 : 0;
	}
	return Count;
}

int32 UVoxelScatterRenderer::GetPendingInstanceAddInstanceCount() const
{
	int32 Count = 0;
	for (const FPendingInstanceAdd& Add : PendingInstanceAdds)
	{
		Count += Add.Transforms.Num();
	}
	return Count;
}

void UVoxelScatterRenderer::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Clear all instances first
	ClearAllInstances();

	// The dynamic material instances go before their components, their users told first
	ReleaseDynamicMaterials();

	// Destroy HISM components
	for (auto& Pair : HISMComponents)
	{
		if (Pair.Value)
		{
			Pair.Value->DestroyComponent();
		}
	}
	HISMComponents.Empty();
	AllHISMComponents.Empty();
	for (auto& Pair : SkinnedComponents)
	{
		if (Pair.Value)
		{
			Pair.Value->DestroyComponent();
		}
	}
	SkinnedComponents.Empty();
	AllSkinnedComponents.Empty();
	for (auto& Pair : CollisionComponents)
	{
		if (Pair.Value)
		{
			Pair.Value->DestroyComponent();
		}
	}
	CollisionComponents.Empty();
	AllCollisionComponents.Empty();
	for (auto& Pair : TrunkComponents)
	{
		if (Pair.Value)
		{
			Pair.Value->DestroyComponent();
		}
	}
	TrunkComponents.Empty();
	AllTrunkComponents.Empty();
	TrunkWarnings.Empty();
	CollisionCapsuleMesh = nullptr;

	// The definitions' loads go with the components that wanted them: cancelled (no delegate is bound, so nothing is
	// called back), the handles released with the streamable manager
	for (auto& Pair : DefinitionLoads)
	{
		if (Pair.Value.Handle.IsValid())
		{
			Pair.Value.Handle->CancelHandle();
		}
	}
	DefinitionLoads.Empty();
	Streamable.Reset();
	bStallDefinitionLoads = false;
	DefinitionLoadsInFlight = 0;
	FirstComponentLogged.Empty();
	SkeletalWarnings.Empty();

	// Destroy container actor
	if (ContainerActor)
	{
		ContainerActor->Destroy();
		ContainerActor = nullptr;
	}

	ChunkScatterTypes.Empty();
	InstancePools.Empty();
	TrimCandidates.Empty();
	ScatterManager = nullptr;
	CachedWorld = nullptr;
	bIsInitialized = false;

	UE_LOG(LogVoxelScatter, Log, TEXT("ScatterRenderer shutdown (Added: %lld, Removed: %lld; trunk capsules added %lld, removed %lld, %.1f ms)"),
		TotalInstancesAdded, TotalInstancesRemoved, TotalTrunkCapsulesAdded, TotalTrunkCapsulesRemoved, TrunkCapsuleSeconds * 1000.0);
}

// ==================== Instance Management ====================

void UVoxelScatterRenderer::UpdateChunkInstances(const FIntVector& ChunkCoord, const FChunkScatterData& ScatterData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_UpdateChunkInstances);
	if (!bIsInitialized || !ScatterManager)
	{
		return;
	}

	// Check if this chunk already has scatter (update case vs new chunk case)
	TSet<int32>* ExistingTypes = ChunkScatterTypes.Find(ChunkCoord);
	const bool bIsNewChunk = (ExistingTypes == nullptr || ExistingTypes->Num() == 0);

	if (bIsNewChunk && ScatterData.bIsValid && ScatterData.SpawnPoints.Num() > 0)
	{
		// NEW CHUNK: Queue instances for deferred addition (budget-limited per frame)
		// This prevents frame spikes when many chunks complete scatter simultaneously

		// Group spawn points by scatter type for batch adding
		TMap<int32, TArray<FTransform>> TransformsByType;
		for (const FScatterSpawnPoint& Point : ScatterData.SpawnPoints)
		{
			const FScatterDefinition* Definition = ScatterManager->GetScatterDefinition(Point.ScatterTypeID);
			if (Definition)
			{
				FTransform Transform = Point.GetTransform(Definition->bAlignToSurfaceNormal, Definition->SurfaceOffset);
				TransformsByType.FindOrAdd(Point.ScatterTypeID).Add(Transform);
			}
		}

		// Track scatter types for this chunk and queue instance additions
		TSet<int32>& NewTypes = ChunkScatterTypes.FindOrAdd(ChunkCoord);
		for (auto& Pair : TransformsByType)
		{
			const int32 ScatterTypeID = Pair.Key;
			TArray<FTransform>& Transforms = Pair.Value;

			if (Transforms.Num() > 0)
			{
				NewTypes.Add(ScatterTypeID);

				FPendingInstanceAdd PendingAdd;
				PendingAdd.ScatterTypeID = ScatterTypeID;
				PendingAdd.ChunkCoord = ChunkCoord;
				PendingAdd.Transforms = MoveTemp(Transforms);
				PendingInstanceAdds.Add(MoveTemp(PendingAdd));
			}
		}

		UE_LOG(LogVoxelScatter, Verbose, TEXT("Chunk (%d,%d,%d): Queued %d instances for deferred addition (new chunk)"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, ScatterData.SpawnPoints.Num());
	}
	else
	{
		// EXISTING CHUNK UPDATE: replace this chunk's instances per affected type, in place.
		// This is deliberately NOT a whole-type rebuild — a rebuild releases and re-streams
		// every instance of the type across the entire world (the "refresh flash").
		// UpdateChunkTypeInstances touches only this chunk+type and flushes via the per-frame
		// add budget every tick, so a re-mesh/regen of one chunk stays local and immediate.

		// Affected types = union of what this chunk had and what it now has.
		TSet<int32> AffectedTypes;
		if (ExistingTypes)
		{
			AffectedTypes.Append(*ExistingTypes);
		}

		// Group this chunk's new spawn points by scatter type.
		TMap<int32, TArray<FTransform>> TransformsByType;
		if (ScatterData.bIsValid)
		{
			for (const FScatterSpawnPoint& Point : ScatterData.SpawnPoints)
			{
				const FScatterDefinition* Definition = ScatterManager->GetScatterDefinition(Point.ScatterTypeID);
				if (Definition)
				{
					FTransform Transform = Point.GetTransform(Definition->bAlignToSurfaceNormal, Definition->SurfaceOffset);
					TransformsByType.FindOrAdd(Point.ScatterTypeID).Add(Transform);
					AffectedTypes.Add(Point.ScatterTypeID);
				}
			}
		}

		// Replace each affected type's instances for this chunk. Empty transforms (a type the
		// chunk no longer has) releases that type's instances back to the pool.
		for (int32 ScatterTypeID : AffectedTypes)
		{
			TArray<FTransform>* Found = TransformsByType.Find(ScatterTypeID);
			UpdateChunkTypeInstances(ChunkCoord, ScatterTypeID,
				Found ? MoveTemp(*Found) : TArray<FTransform>());
		}
	}
}

void UVoxelScatterRenderer::AddSupplementalInstances(const FIntVector& ChunkCoord, const FChunkScatterData& NewScatterData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_AddSupplemental);
	if (!bIsInitialized || !ScatterManager)
	{
		return;
	}

	if (!NewScatterData.bIsValid || NewScatterData.SpawnPoints.Num() == 0)
	{
		return;
	}

	// Group new spawn points by scatter type
	TMap<int32, TArray<FTransform>> TransformsByType;
	for (const FScatterSpawnPoint& Point : NewScatterData.SpawnPoints)
	{
		const FScatterDefinition* Definition = ScatterManager->GetScatterDefinition(Point.ScatterTypeID);
		if (Definition)
		{
			FTransform Transform = Point.GetTransform(Definition->bAlignToSurfaceNormal, Definition->SurfaceOffset);
			TransformsByType.FindOrAdd(Point.ScatterTypeID).Add(Transform);
		}
	}

	// Update chunk tracking and queue deferred instance additions
	// No stale type reconciliation needed — cleanup uses ReleaseChunkScatterType
	// which zero-scales instances and returns them to the pool silently.
	TSet<int32>& ChunkTypes = ChunkScatterTypes.FindOrAdd(ChunkCoord);
	for (auto& Pair : TransformsByType)
	{
		const int32 ScatterTypeID = Pair.Key;
		TArray<FTransform>& Transforms = Pair.Value;

		if (Transforms.Num() > 0)
		{
			ChunkTypes.Add(ScatterTypeID);

			FPendingInstanceAdd PendingAdd;
			PendingAdd.ScatterTypeID = ScatterTypeID;
			PendingAdd.ChunkCoord = ChunkCoord;
			PendingAdd.Transforms = MoveTemp(Transforms);
			PendingInstanceAdds.Add(MoveTemp(PendingAdd));
		}
	}

	UE_LOG(LogVoxelScatter, Verbose, TEXT("Chunk (%d,%d,%d): Queued %d supplemental instances"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, NewScatterData.SpawnPoints.Num());
}

void UVoxelScatterRenderer::UpdateChunkTypeInstances(const FIntVector& ChunkCoord, int32 ScatterTypeID, TArray<FTransform> Transforms)
{
	if (!bIsInitialized)
	{
		return;
	}

	// Zero-scale current instances for this chunk+type and return them to the pool; this also drops the pair's queued
	// adds, so they don't stack on top of the replacement
	ReleaseChunkScatterType(ChunkCoord, ScatterTypeID);

	if (Transforms.Num() == 0)
	{
		return;
	}

	ChunkScatterTypes.FindOrAdd(ChunkCoord).Add(ScatterTypeID);

	FPendingInstanceAdd PendingAdd;
	PendingAdd.ScatterTypeID = ScatterTypeID;
	PendingAdd.ChunkCoord = ChunkCoord;
	PendingAdd.Transforms = MoveTemp(Transforms);
	PendingInstanceAdds.Add(MoveTemp(PendingAdd));
}

void UVoxelScatterRenderer::RemoveChunkInstances(const FIntVector& ChunkCoord)
{
	if (!bIsInitialized)
	{
		return;
	}

	TSet<int32>* ScatterTypes = ChunkScatterTypes.Find(ChunkCoord);
	if (!ScatterTypes || ScatterTypes->Num() == 0)
	{
		ChunkScatterTypes.Remove(ChunkCoord);
		return;
	}

	// Release all scatter types for this chunk back to the pool
	// Copy the set since ReleaseChunkScatterType modifies ChunkScatterTypes
	TArray<int32> TypesToRelease = ScatterTypes->Array();
	for (int32 ScatterTypeID : TypesToRelease)
	{
		ReleaseChunkScatterType(ChunkCoord, ScatterTypeID);
	}

	// Also discard any pending instance adds for this chunk
	PendingInstanceAdds.RemoveAll([&ChunkCoord](const FPendingInstanceAdd& Add)
	{
		return Add.ChunkCoord == ChunkCoord;
	});
}

void UVoxelScatterRenderer::ReleaseChunkScatterType(const FIntVector& ChunkCoord, int32 ScatterTypeID)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_ReleaseChunkType);
	if (!bIsInitialized)
	{
		return;
	}

	// Queued adds for the pair go too: flushed after the release they would land in the pool for a type the chunk no
	// longer tracks, which RemoveChunkInstances never releases (world modes review G30, the distance cleanup's release).
	PendingInstanceAdds.RemoveAll([&ChunkCoord, ScatterTypeID](const FPendingInstanceAdd& Add)
	{
		return Add.ChunkCoord == ChunkCoord && Add.ScatterTypeID == ScatterTypeID;
	});

	// The chunk's HISM: its type's in the chunk's region (WM-BP7; a dense type's own, G292)
	const FVoxelScatterHISMKey Key{ ScatterTypeID, GetTypeRegions(ScatterTypeID).GetRegion(ChunkCoord) };

	// The chunk's trunk capsules of the type (G336) leave at once, by id, whatever the pool and the held writes do with its
	// render instances below: an unload, the distance cleanup, an edit's or a harvest's re-add (UpdateChunkTypeInstances)
	if (TrunkCapsules.Contains(Key))
	{
		RemoveTrunkCapsules(Key, ChunkCoord);
	}

	// A skeletal definition's instances leave its skinned component by id at once: no pool, no held write (D68)
	if (SkinnedInstances.Contains(Key))
	{
		TotalInstancesRemoved += RemoveSkinnedInstances(Key, ChunkCoord);
		if (TSet<int32>* ChunkTypes = ChunkScatterTypes.Find(ChunkCoord))
		{
			ChunkTypes->Remove(ScatterTypeID);
			if (ChunkTypes->Num() == 0)
			{
				ChunkScatterTypes.Remove(ChunkCoord);
			}
		}
		return;
	}

	FHISMInstancePool* Pool = InstancePools.Find(Key);
	if (!Pool)
	{
		// No pool means no instances were ever added for this type — just update tracking
		TSet<int32>* ChunkTypes = ChunkScatterTypes.Find(ChunkCoord);
		if (ChunkTypes)
		{
			ChunkTypes->Remove(ScatterTypeID);
			if (ChunkTypes->Num() == 0)
			{
				ChunkScatterTypes.Remove(ChunkCoord);
			}
		}
		return;
	}

	TArray<int32>* Indices = Pool->ChunkInstanceIndices.Find(ChunkCoord);
	if (!Indices || Indices->Num() == 0)
	{
		Pool->ChunkInstanceIndices.Remove(ChunkCoord);
		// Update chunk tracking
		TSet<int32>* ChunkTypes = ChunkScatterTypes.Find(ChunkCoord);
		if (ChunkTypes)
		{
			ChunkTypes->Remove(ScatterTypeID);
			if (ChunkTypes->Num() == 0)
			{
				ChunkScatterTypes.Remove(ChunkCoord);
			}
		}
		return;
	}

	// Zero-scale all instances and move to free list
	UHierarchicalInstancedStaticMeshComponent* HISM = nullptr;
	if (TObjectPtr<UHierarchicalInstancedStaticMeshComponent>* Found = HISMComponents.Find(Key))
	{
		HISM = Found->Get();
	}

	if (HISM)
	{
		if (IsBatchingHISMWrites())
		{
			// Held for the HISM's next batch (world modes review G42), zero scale where each instance stands: an in-place
			// change, which the HISM takes without rebuilding its cluster tree. A placement still held for an index is
			// dropped (its location never reached the HISM), so the release stays in place against what the HISM holds.
			FPendingHISMWrites& Writes = PendingHISMWrites.FindOrAdd(Key);
			const int32 Applied = HISM->GetInstanceCount();
			for (int32 Index : *Indices)
			{
				if (Index >= Applied)
				{
					if (Writes.Grows.IsValidIndex(Index - Applied))
					{
						FTransform& Grow = Writes.Grows[Index - Applied];
						Grow = FTransform(FQuat::Identity, Grow.GetLocation(), FVector::ZeroVector);
					}
					continue;
				}
				FTransform Stored;
				if (HISM->GetInstanceTransform(Index, Stored, /*bWorldSpace=*/false))
				{
					Writes.Updates.Add(Index, FTransform(FQuat::Identity, Stored.GetLocation(), FVector::ZeroVector));
				}
			}
		}
		else
		{
			// Writes held while batching was on land first, so the indices below are all in the HISM. Parked at the HISM's
			// own origin (local space): its region's origin, the world origin on a heightmap world, so a region's bounds
			// never reach back to the world origin
			ApplyPendingHISMWrites(/*bAll=*/true);
			const FTransform ZeroTransform(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
			for (int32 Index : *Indices)
			{
				HISM->UpdateInstanceTransform(Index, ZeroTransform,
					/*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
			}
			HISM->MarkRenderStateDirty();
		}
	}

	// Move indices to free list
	Pool->FreeIndices.Append(*Indices);
	TotalInstancesRemoved += Indices->Num();

	// Clean up chunk entry from pool
	Pool->ChunkInstanceIndices.Remove(ChunkCoord);

	// The HISM's pool grew: the trim pass looks at it (G303: cleared once it has no live instance, compacted once its pool
	// outweighs its live instances, if no batch does it first)
	TrimCandidates.Add(Key);

	// Update chunk scatter type tracking
	TSet<int32>* ChunkTypes = ChunkScatterTypes.Find(ChunkCoord);
	if (ChunkTypes)
	{
		ChunkTypes->Remove(ScatterTypeID);
		if (ChunkTypes->Num() == 0)
		{
			ChunkScatterTypes.Remove(ChunkCoord);
		}
	}
}

void UVoxelScatterRenderer::ClearAllInstances()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Held writes and queued adds go with the instances (the adds of a type still waiting for its assets among them)
	PendingHISMWrites.Empty();
	PendingInstanceAdds.Empty();
	LastHISMWriteSeconds.Empty();

	// Clear all HISM components
	for (auto& Pair : HISMComponents)
	{
		if (Pair.Value)
		{
			TotalInstancesRemoved += Pair.Value->GetInstanceCount();
			Pair.Value->ClearInstances();
		}
	}
	for (auto& Pair : SkinnedComponents)
	{
		if (Pair.Value)
		{
			TotalInstancesRemoved += Pair.Value->GetInstanceCount();
			Pair.Value->ClearInstances();
		}
	}
	// The skinned instances' capsules go with them (G149), and the static ones' trunk capsules (G336)
	for (auto& Pair : CollisionComponents)
	{
		if (Pair.Value)
		{
			Pair.Value->ClearInstances();
		}
	}
	for (auto& Pair : TrunkComponents)
	{
		if (Pair.Value)
		{
			TotalTrunkCapsulesRemoved += Pair.Value->GetInstanceCount();
			Pair.Value->ClearInstances();
		}
	}
	TrunkCapsules.Empty();

	// Clear tracking and pools
	ChunkScatterTypes.Empty();
	InstancePools.Empty();
	TrimCandidates.Empty();
	SkinnedInstances.Empty();
}

// ==================== HISM Management ====================

UHierarchicalInstancedStaticMeshComponent* UVoxelScatterRenderer::GetOrCreateHISM(int32 ScatterTypeID, const FIntVector& Region)
{
	if (!bIsInitialized || !ScatterManager || !ContainerActor)
	{
		return nullptr;
	}

	// Check if already exists
	const FVoxelScatterHISMKey Key{ ScatterTypeID, Region };
	if (TObjectPtr<UHierarchicalInstancedStaticMeshComponent>* ExistingHISM = HISMComponents.Find(Key))
	{
		return ExistingHISM->Get();
	}

	// Get scatter definition
	const FScatterDefinition* Definition = ScatterManager->GetScatterDefinition(ScatterTypeID);
	if (!Definition)
	{
		return nullptr;
	}

	// A skeletal definition is drawn through skinned components, never a HISM (GetOrCreateSkinnedComponent)
	if (Definition->IsSkeletal())
	{
		return nullptr;
	}

	// CrossBillboard types use runtime-generated meshes, so Mesh soft pointer is not set
	if (Definition->MeshType != EScatterMeshType::CrossBillboard && Definition->Mesh.IsNull())
	{
		UE_LOG(LogVoxelScatter, Warning,
			TEXT("Scatter type %d (%s): Mesh soft reference is null — cannot create HISM. "
				 "Assign a static mesh in the ScatterConfiguration data asset."),
			ScatterTypeID, *Definition->Name);
		return nullptr;
	}

	// Create new HISM
	UHierarchicalInstancedStaticMeshComponent* HISM = CreateHISMComponent(*Definition, Region);
	if (HISM)
	{
		HISMComponents.Add(Key, HISM);
		AllHISMComponents.Add(HISM);
		++LastTickStats.HISMsMade;
	}

	return HISM;
}

const FVoxelRenderRegions& UVoxelScatterRenderer::GetTypeRegions(int32 ScatterTypeID) const
{
	if (DenseRegions.RegionChunks <= 0)
	{
		return Regions;
	}
	if (const bool* Decided = DenseTypeDecisions.Find(ScatterTypeID))
	{
		return *Decided ? DenseRegions : Regions;
	}
	// A static definition whose density over a chunk's surface points makes it dense; decided once (its keys depend on it)
	const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(ScatterTypeID) : nullptr;
	const double Spacing = ScatterManager ? FMath::Max(1.0, static_cast<double>(ScatterManager->GetSurfacePointSpacing())) : 100.0;
	const double PerChunk = Definition ? Definition->Density * FMath::Square(Regions.ChunkWorldSize / Spacing) : 0.0;
	const bool bDense = Definition && !Definition->IsSkeletal() && PerChunk >= DenseMinPerChunk;
	DenseTypeDecisions.Add(ScatterTypeID, bDense);
	if (Definition)
	{
		UE_LOG(LogVoxelScatter, Log, TEXT("Scatter type %d (%s): %.0f instances a chunk at most (density %.3f); HISMs in regions of %d chunks%s"),
			ScatterTypeID, *Definition->Name, PerChunk, Definition->Density, bDense ? DenseRegions.RegionChunks : Regions.RegionChunks,
			bDense ? TEXT(" (dense, G292)") : TEXT(""));
	}
	return bDense ? DenseRegions : Regions;
}

TArray<int32> UVoxelScatterRenderer::GetDenseTypes() const
{
	TArray<int32> Out;
	for (const TPair<int32, bool>& Pair : DenseTypeDecisions)
	{
		if (Pair.Value)
		{
			Out.Add(Pair.Key);
		}
	}
	Out.Sort();
	return Out;
}

void UVoxelScatterRenderer::GetTypeHISMs(int32 ScatterTypeID, TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>>& OutHISMs) const
{
	OutHISMs.Reset();
	for (const auto& Pair : HISMComponents)
	{
		if (Pair.Key.ScatterTypeID == ScatterTypeID && Pair.Value)
		{
			OutHISMs.Emplace(Pair.Key.Region, Pair.Value.Get());
		}
	}
}

int32 UVoxelScatterRenderer::GetTotalInstanceCount() const
{
	int32 Total = 0;
	for (const auto& Pair : HISMComponents)
	{
		if (Pair.Value)
		{
			Total += GetEffectiveInstanceCount(Pair.Key, Pair.Value.Get());
		}
	}
	return Total + GetSkinnedInstanceCount();
}

int32 UVoxelScatterRenderer::GetSkinnedInstanceCount() const
{
	int32 Total = 0;
	for (const auto& Pair : SkinnedInstances)
	{
		Total += Pair.Value.Num;
	}
	return Total;
}

int32 UVoxelScatterRenderer::GetSkinnedCollisionCount() const
{
	int32 Total = 0;
	for (const auto& Pair : SkinnedInstances)
	{
		Total += Pair.Value.NumCollision;
	}
	return Total;
}

bool UVoxelScatterRenderer::UsesTrunkCollision(const FScatterDefinition& Definition) const
{
	return bTrunkCollisionOn && Definition.WantsTrunkCollision();
}

void UVoxelScatterRenderer::GetTypeTrunkComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>>& OutComponents) const
{
	OutComponents.Reset();
	for (const auto& Pair : TrunkComponents)
	{
		if (Pair.Key.ScatterTypeID == ScatterTypeID && Pair.Value)
		{
			OutComponents.Emplace(Pair.Key.Region, Pair.Value.Get());
		}
	}
}

int32 UVoxelScatterRenderer::GetTrunkCapsuleCount() const
{
	int32 Total = 0;
	for (const auto& Pair : TrunkCapsules)
	{
		Total += Pair.Value.Num;
	}
	return Total;
}

int32 UVoxelScatterRenderer::GetChunkTrunkCapsuleCount(const FIntVector& ChunkCoord, int32 ScatterTypeID) const
{
	const FVoxelScatterHISMKey Key{ ScatterTypeID, GetTypeRegions(ScatterTypeID).GetRegion(ChunkCoord) };
	const FTrunkCapsuleSet* Set = TrunkCapsules.Find(Key);
	const TArray<FPrimitiveInstanceId>* Ids = Set ? Set->ChunkIds.Find(ChunkCoord) : nullptr;
	return Ids ? Ids->Num() : 0;
}

void UVoxelScatterRenderer::GetTypeCollisionComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>>& OutComponents) const
{
	OutComponents.Reset();
	for (const auto& Pair : CollisionComponents)
	{
		if (Pair.Key.ScatterTypeID == ScatterTypeID && Pair.Value)
		{
			OutComponents.Emplace(Pair.Key.Region, Pair.Value.Get());
		}
	}
}

// ==================== Batched HISM Writes (world modes review G42) ====================

bool UVoxelScatterRenderer::IsBatchingHISMWrites()
{
	return VoxelSettings::Resolve(CVarVoxelScatterHISMBatchSeconds, UVoxelWorldsSettings::Get().ScatterHISMBatchSeconds) > 0.0f;
}

bool UVoxelScatterRenderer::GetEffectiveInstanceTransform(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM,
	int32 Index, FTransform& OutLocal) const
{
	if (!HISM)
	{
		return false;
	}
	const int32 Applied = HISM->GetInstanceCount();
	if (const FPendingHISMWrites* Writes = PendingHISMWrites.Find(Key))
	{
		if (Index >= Applied)
		{
			if (!Writes->Grows.IsValidIndex(Index - Applied))
			{
				return false;
			}
			OutLocal = Writes->Grows[Index - Applied];
			return true;
		}
		if (const FTransform* Held = Writes->Updates.Find(Index))
		{
			OutLocal = *Held;
			return true;
		}
	}
	return HISM->GetInstanceTransform(Index, OutLocal, /*bWorldSpace=*/false);
}

int32 UVoxelScatterRenderer::GetEffectiveInstanceCount(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM) const
{
	const FPendingHISMWrites* Writes = PendingHISMWrites.Find(Key);
	return (HISM ? HISM->GetInstanceCount() : 0) + (Writes ? Writes->Grows.Num() : 0);
}

int32 UVoxelScatterRenderer::GetPendingHISMWriteCount() const
{
	int32 Count = 0;
	for (const auto& Pair : PendingHISMWrites)
	{
		Count += Pair.Value.Updates.Num() + Pair.Value.Grows.Num();
	}
	return Count;
}

void UVoxelScatterRenderer::CompactHISM(const FVoxelScatterHISMKey& Key, UHierarchicalInstancedStaticMeshComponent* HISM, FHISMInstancePool& Pool)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_CompactHISM);
	// Each chunk's instances as they will be once the held writes land, renumbered from 0 in that order. Read before the
	// caller drops the held writes and before the HISM is cleared.
	TArray<FTransform> Live;
	Live.Reserve(GetEffectiveInstanceCount(Key, HISM) - Pool.FreeIndices.Num());
	for (TPair<FIntVector, TArray<int32>>& ChunkPair : Pool.ChunkInstanceIndices)
	{
		for (int32& Index : ChunkPair.Value)
		{
			// An index the HISM cannot give back (none expected) stays hidden rather than drawn at the origin
			FTransform Local(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
			GetEffectiveInstanceTransform(Key, HISM, Index, Local);
			Index = Live.Add(Local);
		}
	}
	HISM->ClearInstances();
	if (Live.Num() > 0)
	{
		HISM->AddInstances(Live, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/false);
	}
	Pool.FreeIndices.Reset();
	Pool.TotalAllocated = Live.Num();
	++TotalHISMCompactions;
}

bool UVoxelScatterRenderer::IsUsingG292WritePath()
{
	return CVarVoxelScatterHISMWritePath.GetValueOnGameThread() != 0;
}

bool UVoxelScatterRenderer::IsInPlaceChange(const UHierarchicalInstancedStaticMeshComponent* HISM, int32 Index, const FTransform& Local)
{
	// The HISM's own rule (UHierarchicalInstancedStaticMeshComponent::UpdateInstanceTransform): a built instance whose
	// location stays, in a game world (an editor world rebuilds for every change)
	const UWorld* World = HISM->GetWorld();
	if (!World || !World->IsGameWorld() || !HISM->PerInstanceSMData.IsValidIndex(Index))
	{
		return false;
	}
	const int32 RenderIndex = HISM->GetRenderIndex(Index);
	return RenderIndex != INDEX_NONE && RenderIndex < HISM->NumBuiltRenderInstances
		&& Local.GetTranslation().Equals(HISM->PerInstanceSMData[Index].Transform.GetOrigin());
}

void UVoxelScatterRenderer::WriteInstanceUnbuilt(UHierarchicalInstancedStaticMeshComponent* HISM, int32 Index, const FTransform& Local)
{
	// What the HISM's UpdateInstanceTransform does for a change that is not in place, but the BuildTreeIfOutdated at its
	// end: the caller starts one build after the batch, rather than one at the first change that every later change of
	// the batch throws away (G292)
	HISM->bIsOutOfDate = true;
	HISM->bConcurrentChanges |= HISM->IsAsyncBuilding();
	const bool bWritten = HISM->UInstancedStaticMeshComponent::UpdateInstanceTransform(Index, Local, /*bWorldSpace=*/false,
		/*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
	const UStaticMesh* Mesh = HISM->GetStaticMesh();
	if (bWritten && Mesh && !Mesh->IsCompiling() && Mesh->HasValidRenderData())
	{
		const FBox Bounds = Mesh->GetBounds().GetBox().TransformBy(Local);
		HISM->UnbuiltInstanceBounds += Bounds;
		HISM->UnbuiltInstanceBoundsList.Add(Bounds);
	}
}

bool UVoxelScatterRenderer::WriteHISMBatch(UHierarchicalInstancedStaticMeshComponent* HISM, const FPendingHISMWrites& Writes)
{
	bool bUnbuilt = false;
	for (const TPair<int32, FTransform>& Update : Writes.Updates)
	{
		if (IsInPlaceChange(HISM, Update.Key, Update.Value))
		{
			// In place (a release's zero scale where the instance stands): the HISM updates its tree's bounds, builds nothing
			HISM->UpdateInstanceTransform(Update.Key, Update.Value, /*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
		}
		else
		{
			WriteInstanceUnbuilt(HISM, Update.Key, Update.Value);
			bUnbuilt = true;
		}
	}
	if (Writes.Grows.Num() > 0)
	{
		// The new instances last: AddInstances starts the batch's one tree build
		HISM->AddInstances(Writes.Grows, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/false);
		return true;
	}
	if (bUnbuilt)
	{
		HISM->BuildTreeIfOutdated(/*Async=*/true, /*ForceUpdate=*/false);
		return true;
	}
	return false;
}

void UVoxelScatterRenderer::FlushHISMWrites()
{
	ApplyPendingHISMWrites(/*bAll=*/true);
}

void UVoxelScatterRenderer::ApplyPendingHISMWrites(bool bAll)
{
	const int32 MinPooled = VoxelSettings::Resolve(CVarVoxelScatterHISMCompactMinPooled, UVoxelWorldsSettings::Get().ScatterHISMCompactMinPooled);
	// The candidates are kept while the trim is off (a HISM each at most), so turning it on finds the pools grown meanwhile
	const bool bTrim = IsTrimmingHISMPools() && MinPooled > 0;
	if (PendingHISMWrites.Num() == 0 && (bAll || !bTrim || TrimCandidates.Num() == 0))
	{
		return;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_ApplyHISMWrites);
	const double Now = FPlatformTime::Seconds();
	// What the writes of this call were made of, for voxel.Scatter.LogSlowApplyMs
	const uint64 StartCycles = FPlatformTime::Cycles64();
	int32 LogWritten = 0, LogCompacted = 0, LogUpdates = 0, LogGrows = 0, LogHeld = PendingHISMWrites.Num(), LogLeft = 0;
	int64 LogInstances = 0;
	double LogLongestMs = 0.0;
	int32 LogLongestInstances = 0, LogLongestType = -1;
	bool bLogLongestCompaction = false;
	// The writes other than an emptied HISM's clear (G303): the budget's "first write of a tick" and its one compaction a
	// tick count these, so a clear (which frees, and builds nothing) never takes a costly write's place
	int32 CostlyWritten = 0;
	int32 LogCleared = 0, LogTrimCleared = 0, LogTrimCompacted = 0;
	ON_SCOPE_EXIT
	{
		const float LogSlowMs = CVarVoxelScatterLogSlowApplyMs.GetValueOnGameThread();
		const double Ms = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartCycles);
		if (LogSlowMs > 0.f && Ms >= LogSlowMs)
		{
			UE_LOG(LogVoxelScatter, Log, TEXT("[ScatterApplySlow] %.2f ms: %d of %d held HISMs written (%d compacted, %d due left for the next tick), %d updates, %d new, %lld instances in them; longest %.2f ms (type %d, %d instances)%s; path %d, estimate %.0f ns an instance; pool trim %d: %d emptied cleared by their batch, %d by the trim pass, %d compacted by it"),
				Ms, LogWritten, LogHeld, LogCompacted, LogLeft, LogUpdates, LogGrows, LogInstances, LogLongestMs, LogLongestType, LogLongestInstances,
				bLogLongestCompaction ? TEXT(" a compaction") : TEXT(""), IsUsingG292WritePath() ? 1 : 0, EstimatedWriteNsPerInstance,
				bTrim ? 1 : 0, LogCleared, LogTrimCleared, LogTrimCompacted);
		}
	};
	const double Interval = FMath::Max(0.0f, VoxelSettings::Resolve(CVarVoxelScatterHISMBatchSeconds, UVoxelWorldsSettings::Get().ScatterHISMBatchSeconds));
	const double MaxHold = FMath::Max(Interval, static_cast<double>(CVarVoxelScatterHISMMaxHoldSeconds.GetValueOnGameThread()));
	const float BudgetMs = bAll ? 0.0f : VoxelSettings::Resolve(CVarVoxelScatterHISMWriteBudgetMs, UVoxelWorldsSettings::Get().ScatterHISMWriteBudgetMs);
	const bool bBudgeted = BudgetMs > 0.0f;
	// Under the tick's one allowance (G309) the time counts from the tick's start, and when the adds went first and did a
	// piece of work this call's first batch is no longer the tick's first: it is held to the allowance like the others
	const bool bShared = !bAll && Allowance.bActive;
	const uint64 BudgetStartCycles = bShared ? Allowance.StartCycles : StartCycles;
	const bool bPrior = bShared && Allowance.bPieceDone;
	const bool bHoldUnseen = !bAll && IsHoldingUnseenReleases();
	ON_SCOPE_EXIT { Allowance.bPieceDone |= bShared && LogWritten > 0; };

	// The HISMs whose batch is due: at most once per interval, and not while the last batch's tree builds (a change during
	// the build would throw it away and start another), unless the writes have waited too long.
	struct FDue
	{
		FVoxelScatterHISMKey Key;
		UHierarchicalInstancedStaticMeshComponent* HISM = nullptr;
		bool bOverdue = false;
		double DistanceSq = 0.0;
	};
	TArray<FDue> Due;
	for (auto It = PendingHISMWrites.CreateIterator(); It; ++It)
	{
		UHierarchicalInstancedStaticMeshComponent* HISM = nullptr;
		if (const TObjectPtr<UHierarchicalInstancedStaticMeshComponent>* Found = HISMComponents.Find(It.Key()))
		{
			HISM = Found->Get();
		}
		if (!HISM)
		{
			It.RemoveCurrent();
			continue;
		}
		const double* Last = LastHISMWriteSeconds.Find(It.Key());
		const double Since = Last ? Now - *Last : TNumericLimits<double>::Max();
		if (!bAll && (Since < Interval || (HISM->IsAsyncBuilding() && Since < MaxHold)))
		{
			continue;
		}
		if (bHoldUnseen && !It.Value().bPlaces && It.Value().Grows.Num() == 0)
		{
			// Releases alone on a HISM no viewer sees (G309): nothing they change is drawn. They wait for the HISM's last
			// chunk to go (its batch then clears it whole), a placement, a viewer within the cull distance, or the trim pass.
			const FHISMInstancePool* Pool = InstancePools.Find(It.Key());
			float Distance = 0.0f;
			if (Pool && Pool->ChunkInstanceIndices.Num() > 0 && IsUnseen(It.Key(), HISM, Distance))
			{
				++LastTickStats.UnseenReleasesHeld;
				++TotalUnseenReleasesHeld;
				continue;
			}
		}
		FDue& Entry = Due.AddDefaulted_GetRef();
		Entry.Key = It.Key();
		Entry.HISM = HISM;
		Entry.bOverdue = Since >= MaxHold;
	}
	if (bBudgeted && Due.Num() > 1)
	{
		// Within the tick's budget (G281) the batches go in this order: those that have waited MaxHold first, then the
		// nearest a viewer (the HISM's instances' bounds, its origin before it has any), so what waits a tick is far away.
		for (FDue& Entry : Due)
		{
			const FVector Point = Entry.HISM->GetInstanceCount() > 0
				? Entry.HISM->Bounds.GetBox().GetClosestPointTo(LastViewerPosition)
				: Entry.HISM->GetComponentLocation();
			const float Distance = ScatterManager ? ScatterManager->GetViewerDistance(Point) : static_cast<float>(FVector::Dist(Point, LastViewerPosition));
			Entry.DistanceSq = FMath::Square(static_cast<double>(Distance));
		}
		Due.Sort([](const FDue& A, const FDue& B)
		{
			return A.bOverdue != B.bOverdue ? A.bOverdue : A.DistanceSq < B.DistanceSq;
		});
	}

	const bool bG292 = IsUsingG292WritePath();
	// Whether a HISM is due a compaction: its pool at least MinPooled and outweighing its live instances
	auto IsDueCompaction = [this, MinPooled](const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM, const FHISMInstancePool* Pool)
	{
		const int32 Pooled = Pool ? Pool->FreeIndices.Num() : 0;
		return Pool && MinPooled > 0 && Pooled >= MinPooled && Pooled > GetEffectiveInstanceCount(Key, HISM) - Pooled;
	};
	for (int32 DueIndex = 0; DueIndex < Due.Num(); ++DueIndex)
	{
		const FDue& Entry = Due[DueIndex];
		FPendingHISMWrites* Writes = PendingHISMWrites.Find(Entry.Key);
		if (!Writes)
		{
			continue;
		}
		UHierarchicalInstancedStaticMeshComponent* HISM = Entry.HISM;
		FHISMInstancePool* Pool = InstancePools.Find(Entry.Key);
		// A HISM left with no live instance (every chunk's indices released; its held writes are releases, and placements a
		// release has since zero-scaled) is cleared instead of written (G303): what it would draw after its batch, nothing,
		// at the cost of freeing it, with no tree build. Not one a tick's costly writes count.
		const bool bEmptied = bTrim && Pool && Pool->ChunkInstanceIndices.Num() == 0;
		// A HISM whose pool outweighs its live instances is rewritten with the live ones, which lands its writes too. A
		// budgeted tick makes one at most, as its first write (G281: two in one frame took 9.6 ms); the others take their
		// batch as it is and are rewritten at a later batch.
		// Under the one allowance (G309) a compaction is the tick's first piece only: after the adds' work it waits for a
		// later batch, as a second one in a tick does
		const bool bCompact = !bEmptied && (!bBudgeted || (CostlyWritten == 0 && !bPrior)) && IsDueCompaction(Entry.Key, HISM, Pool);
		if (bBudgeted && (LogWritten > 0 || bPrior) && (bEmptied || CostlyWritten > 0 || bPrior))
		{
			// The budget spent: the batches left wait, held, for the next tick. The first batch of a tick is always written.
			const double SpentMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - BudgetStartCycles);
			if (SpentMs >= BudgetMs)
			{
				LogLeft += Due.Num() - DueIndex;
				TotalHISMBatchesLeft += Due.Num() - DueIndex;
				break;
			}
			// G292: a batch that starts a tree build costs about its HISM's instances (the build's set-up copies them all on
			// the game thread); one whose estimate would overrun the budget waits for a later tick, where it is written first
			// (the overdue first), so a tick is the budget or one HISM's write, not both. An emptied HISM's clear builds nothing.
			if (bG292 && !bEmptied)
			{
				bool bStartsBuild = Writes->Grows.Num() > 0;
				for (auto It = Writes->Updates.CreateConstIterator(); It && !bStartsBuild; ++It)
				{
					bStartsBuild = !It->Value.GetScale3D().IsNearlyZero();
				}
				const double EstimateMs = bStartsBuild ? EstimatedWriteNsPerInstance * GetEffectiveInstanceCount(Entry.Key, HISM) * 1e-6 : 0.0;
				if (SpentMs + EstimateMs > BudgetMs)
				{
					++LogLeft;
					++TotalHISMBatchesLeft;
					continue;
				}
			}
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_WriteHISM);
		const uint64 HISMStartCycles = FPlatformTime::Cycles64();
		bool bStartedBuild = false;
		ON_SCOPE_EXIT
		{
			const double HISMMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - HISMStartCycles);
			const int32 Instances = HISM->GetInstanceCount();
			++LogWritten;
			CostlyWritten += bEmptied ? 0 : 1;
			LogInstances += Instances;
			if (HISMMs > LogLongestMs)
			{
				LogLongestMs = HISMMs;
				LogLongestInstances = Instances;
				LogLongestType = Entry.Key.ScatterTypeID;
				bLogLongestCompaction = bCompact;
			}
			// The estimate the budget uses: batches that started a build on a HISM large enough that its instances, not the
			// call's fixed cost, make the time (G292; a compaction adds every instance, and is a tick's first write anyway)
			if (bStartedBuild && !bCompact && Instances >= 1000)
			{
				EstimatedWriteNsPerInstance = FMath::Lerp(EstimatedWriteNsPerInstance, HISMMs * 1e6 / Instances, 0.25);
			}
		};
		if (bEmptied)
		{
			// Its held writes dropped with the instances (G303)
			++LogCleared;
			ClearEmptiedHISM(Entry.Key, HISM, *Pool, Now);
			++TotalHISMWriteBatches;
			++LastTickStats.Batches;
			continue;
		}
		if (bCompact)
		{
			++LogCompacted;
			++LastTickStats.Batches;
			// Cleared and refilled with the live ones: one tree build on either path (G292 measured a rewrite in place, the live
			// instances moved into the free indices and the rest removed from the end, at twice to three times this: each
			// removal costs more than an add)
			CompactHISM(Entry.Key, HISM, *Pool);
			TotalHISMTreeBuilds += (bG292 && HISM->GetInstanceCount() > 0) ? 1 : 0;
			LastHISMWriteSeconds.Add(Entry.Key, Now);
			++TotalHISMWriteBatches;
			PendingHISMWrites.Remove(Entry.Key);
			continue;
		}
		LogUpdates += Writes->Updates.Num();
		LogGrows += Writes->Grows.Num();
		++LastTickStats.Batches;
		if (!Writes->bPlaces && Writes->Grows.Num() == 0)
		{
			++LastTickStats.ReleaseBatches;
		}
		else
		{
			// The nearest a viewer comes to the instances this batch places (G309): its region's box, the HISM's bounds when
			// the type has one region
			const FVoxelRenderRegions& TypeRegions = GetTypeRegions(Entry.Key.ScatterTypeID);
			FBox Box = HISM->Bounds.GetBox();
			if (TypeRegions.IsSplit() && TypeRegions.ChunkWorldSize > 0.0)
			{
				const double Edge = TypeRegions.RegionChunks * TypeRegions.ChunkWorldSize;
				const FVector Min = TypeRegions.WorldOrigin + FVector(Entry.Key.Region) * Edge;
				Box = FBox(Min, Min + FVector(Edge));
			}
			const FVector Point = Box.GetClosestPointTo(LastViewerPosition);
			const float Distance = ScatterManager ? ScatterManager->GetViewerDistance(Point) : static_cast<float>(FVector::Dist(Point, LastViewerPosition));
			LastTickStats.NearestPlacedDistance = LastTickStats.NearestPlacedDistance < 0.0f ? Distance : FMath::Min(LastTickStats.NearestPlacedDistance, Distance);
		}
		if (bG292)
		{
			bStartedBuild = WriteHISMBatch(HISM, *Writes);
			TotalHISMTreeBuilds += bStartedBuild ? 1 : 0;
		}
		else
		{
			for (const TPair<int32, FTransform>& Update : Writes->Updates)
			{
				HISM->UpdateInstanceTransform(Update.Key, Update.Value, /*bWorldSpace=*/false, /*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
			}
			if (Writes->Grows.Num() > 0)
			{
				HISM->AddInstances(Writes->Grows, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/false);
			}
		}
		// No MarkRenderStateDirty: the HISM sends the changed instances to its scene proxy itself (in-place zero scales at
		// once; placements and new instances drawn unbuilt until its tree build lands, which recreates the proxy). Marking it
		// dirty recreated the proxy, and every instance's distance-field object, a second time per batch.
		LastHISMWriteSeconds.Add(Entry.Key, Now);
		++TotalHISMWriteBatches;
		PendingHISMWrites.Remove(Entry.Key);
	}

	// The HISMs no batch came for (G303): what the tick's budget leaves trims their pools. Not on a flush (bAll), which
	// lands held writes for callers that read the HISMs, and not in a tick whose budget the batches left due already spent.
	LastTickStats.BatchesLeft += LogLeft;
	if (bTrim && !bAll && LogLeft == 0)
	{
		const bool bCompacted = LogCompacted > 0;
		const uint64 TrimStart = FPlatformTime::Cycles64();
		// Under the one allowance (G309) from the tick's start, the adds' earlier work counted as a costly write
		TrimHISMPools(BudgetStartCycles, bBudgeted ? BudgetMs : 0.0f, CostlyWritten + (bPrior ? 1 : 0), bCompacted, MinPooled, Now, Interval,
			LogTrimCleared, LogTrimCompacted);
		Allowance.bPieceDone |= bShared && LogTrimCleared + LogTrimCompacted > 0;
		LastTickStats.TrimMs += static_cast<float>(FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - TrimStart));
	}
}

bool UVoxelScatterRenderer::IsTrimmingHISMPools()
{
	return CVarVoxelScatterHISMPoolTrim.GetValueOnGameThread() != 0;
}

void UVoxelScatterRenderer::ClearEmptiedHISM(const FVoxelScatterHISMKey& Key, UHierarchicalInstancedStaticMeshComponent* HISM, FHISMInstancePool& Pool, double Now)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_ClearEmptiedHISM);
	// No chunk holds an index of it: every instance is pooled (zero-scaled, or a held release or placement of a released
	// chunk, zero-scaled by the release). Cleared, the HISM keeps no instance data, cluster tree or bodies, and with no
	// instance it has no scene proxy (UInstancedStaticMeshComponent::CreateSceneProxy), so nothing in the GPU scene or the
	// distance-field scene; the component stays, empty, for the viewer's return (its next instances are new ones, indices
	// from 0, and its first batch builds a tree of them alone).
	HISM->ClearInstances();
	PendingHISMWrites.Remove(Key);
	Pool.FreeIndices.Empty();
	Pool.ChunkInstanceIndices.Empty();
	Pool.TotalAllocated = 0;
	LastHISMWriteSeconds.Add(Key, Now);
	TrimCandidates.Remove(Key);
	++TotalHISMClears;
}

void UVoxelScatterRenderer::TrimHISMPools(uint64 StartCycles, float BudgetMs, int32 CostlyWritten, bool bCompacted, int32 MinPooled, double Now,
	double Interval, int32& OutCleared, int32& OutCompacted)
{
	if (TrimCandidates.Num() == 0 || Now - LastTrimSeconds < Interval)
	{
		return;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_TrimHISMPools);
	LastTrimSeconds = Now;
	struct FCandidate
	{
		FVoxelScatterHISMKey Key;
		UHierarchicalInstancedStaticMeshComponent* HISM = nullptr;
		int32 Live = 0;
		bool bEmptied = false;
		float Distance = 0.0f;
	};
	TArray<FCandidate> Ready;
	for (auto It = TrimCandidates.CreateIterator(); It; ++It)
	{
		const FVoxelScatterHISMKey& Key = *It;
		const TObjectPtr<UHierarchicalInstancedStaticMeshComponent>* Found = HISMComponents.Find(Key);
		UHierarchicalInstancedStaticMeshComponent* HISM = Found ? Found->Get() : nullptr;
		const FHISMInstancePool* Pool = InstancePools.Find(Key);
		if (!HISM || !Pool)
		{
			It.RemoveCurrent();
			continue;
		}
		if (const FPendingHISMWrites* Held = PendingHISMWrites.Find(Key))
		{
			// Its batch comes first, and clears or compacts it when due; but releases alone on a HISM no viewer sees wait for
			// no batch (G309, HoldUnseenReleases), so this pass may clear or compact it, its held zero scales landed by that
			if (!IsHoldingUnseenReleases() || Held->bPlaces || Held->Grows.Num() > 0)
			{
				continue;
			}
		}
		const int32 Pooled = Pool->FreeIndices.Num();
		const int32 Live = HISM->GetInstanceCount() - Pooled;
		const bool bEmptied = Pool->ChunkInstanceIndices.Num() == 0;
		if (bEmptied ? HISM->GetInstanceCount() == 0 : !(Pooled >= MinPooled && Pooled > Live))
		{
			It.RemoveCurrent(); // nothing to trim (a later release looks again)
			continue;
		}
		const double* Last = LastHISMWriteSeconds.Find(Key);
		if (HISM->IsAsyncBuilding() || (Last && Now - *Last < Interval))
		{
			continue; // a build in flight would be thrown away; the next pass looks again
		}
		// The nearest any viewer comes to the HISM's instances (their bounds include the pooled ones: never farther than the
		// live ones)
		const FVector Point = HISM->Bounds.GetBox().GetClosestPointTo(LastViewerPosition);
		const float Distance = ScatterManager ? ScatterManager->GetViewerDistance(Point) : static_cast<float>(FVector::Dist(Point, LastViewerPosition));
		if (!bEmptied)
		{
			// A compaction re-adds the live instances and rebuilds the tree: only where nothing of the HISM is drawn, every
			// viewer beyond its type's cull distance. Nearer, it waits for the viewers to leave or for its own next batch.
			const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(Key.ScatterTypeID) : nullptr;
			if (!Definition || Distance <= Definition->CullDistance)
			{
				continue;
			}
		}
		FCandidate& Candidate = Ready.AddDefaulted_GetRef();
		Candidate.Key = Key;
		Candidate.HISM = HISM;
		Candidate.Live = Live;
		Candidate.bEmptied = bEmptied;
		Candidate.Distance = Distance;
	}
	// The farthest first: what is left for later ticks is nearer, where the viewer may yet bring it a batch
	Ready.Sort([](const FCandidate& A, const FCandidate& B) { return A.Distance > B.Distance; });
	const bool bBudgeted = BudgetMs > 0.0f;
	for (const FCandidate& Candidate : Ready)
	{
		const double SpentMs = FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartCycles);
		if (bBudgeted && SpentMs >= BudgetMs)
		{
			break;
		}
		FHISMInstancePool* Pool = InstancePools.Find(Candidate.Key);
		if (!Pool)
		{
			continue;
		}
		if (Candidate.bEmptied)
		{
			ClearEmptiedHISM(Candidate.Key, Candidate.HISM, *Pool, Now);
			++OutCleared;
			continue;
		}
		// One compaction a tick, as a batch's (G281); within the budget by the write estimate (G292: about the live
		// instances it adds), or as the tick's first costly write
		const double EstimateMs = EstimatedWriteNsPerInstance * Candidate.Live * 1e-6;
		if (bCompacted || (bBudgeted && CostlyWritten > 0 && SpentMs + EstimateMs > BudgetMs))
		{
			continue;
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_TrimCompactHISM);
		CompactHISM(Candidate.Key, Candidate.HISM, *Pool);
		// A HISM's held releases (G309: held while no viewer sees it) are in what the compaction wrote
		PendingHISMWrites.Remove(Candidate.Key);
		TotalHISMTreeBuilds += (IsUsingG292WritePath() && Candidate.HISM->GetInstanceCount() > 0) ? 1 : 0;
		LastHISMWriteSeconds.Add(Candidate.Key, Now);
		TrimCandidates.Remove(Candidate.Key);
		++TotalHISMTrimCompactions;
		++OutCompacted;
		++CostlyWritten;
		bCompacted = true;
	}
}

// ==================== Debug ====================

FString UVoxelScatterRenderer::GetHISMBreakdown(int32 TopN) const
{
	struct FRow
	{
		FVoxelScatterHISMKey Key;
		int32 Instances = 0;
		int32 Pooled = 0;
	};
	TArray<FRow> Rows;
	TMap<int32, FRow> ByType;
	// Where the pooled instances are (G303): HISMs with no live instance, HISMs whose pool outnumbers their live instances,
	// the rest; and the empty HISMs (no instance at all)
	int32 EmptiedHISMs = 0, MostlyPooledHISMs = 0, EmptyHISMs = 0;
	int64 EmptiedPooled = 0, MostlyPooledPooled = 0, MostlyPooledLive = 0, OtherPooled = 0;
	for (const auto& Pair : HISMComponents)
	{
		const UHierarchicalInstancedStaticMeshComponent* HISM = Pair.Value.Get();
		if (!HISM)
		{
			continue;
		}
		FRow Row;
		Row.Key = Pair.Key;
		Row.Instances = GetEffectiveInstanceCount(Pair.Key, HISM);
		if (const FHISMInstancePool* Pool = InstancePools.Find(Pair.Key))
		{
			Row.Pooled = Pool->FreeIndices.Num();
		}
		const int32 Live = Row.Instances - Row.Pooled;
		if (Row.Instances == 0)
		{
			++EmptyHISMs;
		}
		else if (Live == 0)
		{
			++EmptiedHISMs;
			EmptiedPooled += Row.Pooled;
		}
		else if (Row.Pooled > Live)
		{
			++MostlyPooledHISMs;
			MostlyPooledPooled += Row.Pooled;
			MostlyPooledLive += Live;
		}
		else
		{
			OtherPooled += Row.Pooled;
		}
		Rows.Add(Row);
		FRow& Type = ByType.FindOrAdd(Pair.Key.ScatterTypeID);
		Type.Key.ScatterTypeID = Pair.Key.ScatterTypeID;
		Type.Key.Region.X += 1; // HISM count
		Type.Instances += Row.Instances;
		Type.Pooled += Row.Pooled;
		Type.Key.Region.Y = FMath::Max(Type.Key.Region.Y, Row.Instances); // largest HISM
	}
	FString Out = FString::Printf(TEXT("Scatter HISMs: %d in regions of %d chunks (the dense types' %d: %s)"), Rows.Num(), Regions.RegionChunks,
		DenseRegions.RegionChunks, *FString::JoinBy(GetDenseTypes(), TEXT(","), [](int32 ID) { return FString::FromInt(ID); }));
	Out += FString::Printf(TEXT("\n  pools: %d HISMs with no live instance (%lld pooled), %d with more pooled than live (%lld pooled, %lld live), %lld pooled in the rest; %d empty HISMs; pool trim %d: %lld cleared, %lld compacted by the trim pass"),
		EmptiedHISMs, EmptiedPooled, MostlyPooledHISMs, MostlyPooledPooled, MostlyPooledLive, OtherPooled, EmptyHISMs, IsTrimmingHISMPools() ? 1 : 0,
		TotalHISMClears, TotalHISMTrimCompactions);
	// The static definitions' trunk capsules (G336)
	Out += FString::Printf(TEXT("\n  trunk collision %d: %d trunk components, %d capsules (%lld added, %lld removed, %.2f ms adding and removing)"),
		bTrunkCollisionOn ? 1 : 0, TrunkComponents.Num(), GetTrunkCapsuleCount(), TotalTrunkCapsulesAdded, TotalTrunkCapsulesRemoved,
		TrunkCapsuleSeconds * 1000.0);
	if (SkinnedComponents.Num() > 0)
	{
		// The skeletal definitions' skinned components (D68): per type its components and instances (no pool)
		TMap<int32, FIntVector> SkinnedByType; // X components, Y instances, Z largest
		for (const auto& Pair : SkinnedInstances)
		{
			FIntVector& Type = SkinnedByType.FindOrAdd(Pair.Key.ScatterTypeID);
			Type.X += 1;
			Type.Y += Pair.Value.Num;
			Type.Z = FMath::Max(Type.Z, Pair.Value.Num);
		}
		Out += FString::Printf(TEXT("\n  skinned components: %d, %d instances; collision components: %d, %d capsules"), SkinnedComponents.Num(),
			GetSkinnedInstanceCount(), CollisionComponents.Num(), GetSkinnedCollisionCount());
		for (const auto& Pair : SkinnedByType)
		{
			const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(Pair.Key) : nullptr;
			Out += FString::Printf(TEXT("\n  type %d %s: %d skinned components, %d instances, largest %d"), Pair.Key,
				Definition ? *Definition->Name : TEXT("?"), Pair.Value.X, Pair.Value.Y, Pair.Value.Z);
		}
	}
	TArray<FRow> Types;
	ByType.GenerateValueArray(Types);
	Types.Sort([](const FRow& A, const FRow& B) { return A.Instances > B.Instances; });
	for (const FRow& Type : Types)
	{
		const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(Type.Key.ScatterTypeID) : nullptr;
		Out += FString::Printf(TEXT("\n  type %d %s: %d HISMs, %d instances (%d pooled), largest %d"), Type.Key.ScatterTypeID,
			Definition ? *Definition->Name : TEXT("?"), Type.Key.Region.X, Type.Instances, Type.Pooled, Type.Key.Region.Y);
	}
	Rows.Sort([](const FRow& A, const FRow& B) { return A.Instances > B.Instances; });
	for (int32 i = 0; i < FMath::Min(TopN, Rows.Num()); ++i)
	{
		Out += FString::Printf(TEXT("\n  HISM type %d region (%d,%d,%d): %d instances (%d pooled)"), Rows[i].Key.ScatterTypeID,
			Rows[i].Key.Region.X, Rows[i].Key.Region.Y, Rows[i].Key.Region.Z, Rows[i].Instances, Rows[i].Pooled);
	}
	return Out;
}

int64 UVoxelScatterRenderer::GetTotalMemoryUsage() const
{
	int64 Total = sizeof(UVoxelScatterRenderer);

	// HISM components map
	Total += HISMComponents.GetAllocatedSize();

	// Instance count × FTransform size (approximate HISM instance storage)
	for (const auto& Pair : HISMComponents)
	{
		if (Pair.Value)
		{
			Total += Pair.Value->GetInstanceCount() * static_cast<int64>(sizeof(FTransform));
		}
	}

	// Chunk-to-scatter-type tracking
	Total += ChunkScatterTypes.GetAllocatedSize();
	for (const auto& Pair : ChunkScatterTypes)
	{
		Total += Pair.Value.GetAllocatedSize();
	}

	// Instance pool tracking
	Total += InstancePools.GetAllocatedSize();
	for (const auto& PoolPair : InstancePools)
	{
		const FHISMInstancePool& Pool = PoolPair.Value;
		Total += Pool.FreeIndices.GetAllocatedSize();
		Total += Pool.ChunkInstanceIndices.GetAllocatedSize();
		for (const auto& ChunkPair : Pool.ChunkInstanceIndices)
		{
			Total += ChunkPair.Value.GetAllocatedSize();
		}
	}

	// Skinned components: their instance data (a transform and an animation index each) and the ids per chunk
	Total += SkinnedInstances.GetAllocatedSize();
	for (const auto& Pair : SkinnedInstances)
	{
		Total += Pair.Value.Num * static_cast<int64>(sizeof(FSkinnedMeshInstanceData));
		Total += Pair.Value.ChunkInstanceIds.GetAllocatedSize();
		for (const auto& ChunkPair : Pair.Value.ChunkInstanceIds)
		{
			Total += ChunkPair.Value.GetAllocatedSize();
		}
		// Their capsules (G149): an instance's matrix and its physics body each, and the ids per chunk
		Total += Pair.Value.NumCollision * static_cast<int64>(sizeof(FInstancedStaticMeshInstanceData) + sizeof(FBodyInstance));
		Total += Pair.Value.ChunkCollisionIds.GetAllocatedSize();
		for (const auto& ChunkPair : Pair.Value.ChunkCollisionIds)
		{
			Total += ChunkPair.Value.GetAllocatedSize();
		}
	}

	return Total;
}

// ==================== Queries ====================

int32 UVoxelScatterRenderer::GetChunkInstanceCount(const FIntVector& ChunkCoord, int32 ScatterTypeID) const
{
	int32 Count = 0;
	for (const auto& Pair : InstancePools)
	{
		const TArray<int32>* Indices = (ScatterTypeID == INDEX_NONE || Pair.Key.ScatterTypeID == ScatterTypeID) ? Pair.Value.ChunkInstanceIndices.Find(ChunkCoord) : nullptr;
		Count += Indices ? Indices->Num() : 0;
	}
	for (const auto& Pair : SkinnedInstances)
	{
		const TArray<FPrimitiveInstanceId>* Ids = (ScatterTypeID == INDEX_NONE || Pair.Key.ScatterTypeID == ScatterTypeID) ? Pair.Value.ChunkInstanceIds.Find(ChunkCoord) : nullptr;
		Count += Ids ? Ids->Num() : 0;
	}
	for (const FPendingInstanceAdd& Add : PendingInstanceAdds)
	{
		Count += (Add.ChunkCoord == ChunkCoord && (ScatterTypeID == INDEX_NONE || Add.ScatterTypeID == ScatterTypeID)) ? Add.Transforms.Num() : 0;
	}
	return Count;
}

bool UVoxelScatterRenderer::GetChunkInstanceTransforms(const FIntVector& ChunkCoord, int32 ScatterTypeID, TArray<FTransform>& OutTransforms) const
{
	OutTransforms.Reset();
	const FVoxelScatterHISMKey Key{ ScatterTypeID, GetTypeRegions(ScatterTypeID).GetRegion(ChunkCoord) };
	const TObjectPtr<UHierarchicalInstancedStaticMeshComponent>* Found = HISMComponents.Find(Key);
	const UHierarchicalInstancedStaticMeshComponent* HISM = Found ? Found->Get() : nullptr;
	const FHISMInstancePool* Pool = InstancePools.Find(Key);
	const TArray<int32>* Indices = Pool ? Pool->ChunkInstanceIndices.Find(ChunkCoord) : nullptr;
	if (!HISM || !Indices || Indices->Num() == 0)
	{
		return false;
	}
	const FTransform& ComponentTransform = HISM->GetComponentTransform();
	OutTransforms.Reserve(Indices->Num());
	for (const int32 Index : *Indices)
	{
		FTransform Local(FQuat::Identity, FVector::ZeroVector, FVector::ZeroVector);
		GetEffectiveInstanceTransform(Key, HISM, Index, Local);
		OutTransforms.Add(Local * ComponentTransform);
	}
	return true;
}

TArray<int32> UVoxelScatterRenderer::GetChunkScatterTypes(const FIntVector& ChunkCoord) const
{
	const TSet<int32>* Types = ChunkScatterTypes.Find(ChunkCoord);
	return Types ? Types->Array() : TArray<int32>();
}

bool UVoxelScatterRenderer::FindNearestInstance(int32 ScatterTypeID, const FVector& Location, float Radius, int32& OutIndex, FTransform& OutTransform) const
{
	OutIndex = INDEX_NONE;
	if (Radius <= 0.0f)
	{
		return false;
	}
	// Every region's HISM of the type (one at the world origin unless a planet splits them, WM-BP7); OutIndex is the
	// instance's index in its region's HISM.
	float BestDist = Radius;
	for (const auto& Pair : HISMComponents)
	{
		UHierarchicalInstancedStaticMeshComponent* HISM = Pair.Value.Get();
		if (Pair.Key.ScatterTypeID != ScatterTypeID || !HISM)
		{
			continue;
		}
		// The sphere overlap uses instance bounds; a tall tree whose base is a little outside the radius
		// still reports, so the base distance is re-checked below. Writes held for the HISM's next batch count as made
		// (world modes review G42): a held release hides its instance, a held placement or new instance is where it goes.
		const FTransform& ComponentTransform = HISM->GetComponentTransform();
		auto Consider = [&](int32 Index)
		{
			FTransform Local;
			if (!GetEffectiveInstanceTransform(Pair.Key, HISM, Index, Local) || Local.GetScale3D().IsNearlyZero())
			{
				return; // hidden (free-list) instance
			}
			const FTransform Xf = Local * ComponentTransform;
			const float Dist = FVector::Dist(Xf.GetLocation(), Location);
			if (Dist <= BestDist)
			{
				BestDist = Dist;
				OutIndex = Index;
				OutTransform = Xf;
			}
		};
		const TArray<int32> Candidates = HISM->GetInstancesOverlappingSphere(Location, BestDist, /*bSphereInWorldSpace=*/true);
		for (int32 Index : Candidates)
		{
			Consider(Index);
		}
		if (const FPendingHISMWrites* Writes = PendingHISMWrites.Find(Pair.Key))
		{
			for (const TPair<int32, FTransform>& Update : Writes->Updates)
			{
				Consider(Update.Key);
			}
			const int32 Applied = HISM->GetInstanceCount();
			for (int32 i = 0; i < Writes->Grows.Num(); ++i)
			{
				Consider(Applied + i);
			}
		}
	}
	// A skeletal definition's skinned components (D68): the instances of the chunks whose box (half a chunk's margin: a
	// spawn point lies in its chunk) reaches the sphere, read by id (OutIndex is the id)
	const double ChunkSize = Regions.ChunkWorldSize;
	for (const auto& Pair : SkinnedInstances)
	{
		const TObjectPtr<UInstancedSkinnedMeshComponent>* Found = SkinnedComponents.Find(Pair.Key);
		UInstancedSkinnedMeshComponent* Component = Found ? Found->Get() : nullptr;
		if (Pair.Key.ScatterTypeID != ScatterTypeID || !Component)
		{
			continue;
		}
		for (const TPair<FIntVector, TArray<FPrimitiveInstanceId>>& ChunkPair : Pair.Value.ChunkInstanceIds)
		{
			if (ChunkSize > 0.0)
			{
				const FVector Min = Regions.WorldOrigin + FVector(ChunkPair.Key) * ChunkSize;
				const FBox ChunkBox = FBox(Min, Min + FVector(ChunkSize)).ExpandBy(ChunkSize * 0.5);
				if (ChunkBox.ComputeSquaredDistanceToPoint(Location) > FMath::Square(static_cast<double>(BestDist)))
				{
					continue;
				}
			}
			for (const FPrimitiveInstanceId Id : ChunkPair.Value)
			{
				FTransform Xf;
				if (!Component->GetInstanceTransform(Id, Xf, /*bWorldSpace=*/true))
				{
					continue;
				}
				const float Dist = FVector::Dist(Xf.GetLocation(), Location);
				if (Dist <= BestDist)
				{
					BestDist = Dist;
					OutIndex = Id.GetAsIndex();
					OutTransform = Xf;
				}
			}
		}
	}
	return OutIndex != INDEX_NONE;
}

FString UVoxelScatterRenderer::GetDebugStats() const
{
	const int32 TotalInstances = GetTotalInstanceCount();
	const int32 ChunksWithInstances = ChunkScatterTypes.Num();

	// Calculate pool statistics
	int32 TotalPooled = 0;
	int32 TotalAllocated = 0;
	for (const auto& PoolPair : InstancePools)
	{
		const FHISMInstancePool& Pool = PoolPair.Value;
		TotalPooled += Pool.FreeIndices.Num();
		TotalAllocated += Pool.TotalAllocated;
	}
	const int32 ActiveInstances = TotalAllocated - TotalPooled;
	const float Utilization = TotalAllocated > 0 ? (static_cast<float>(ActiveInstances) / TotalAllocated * 100.0f) : 0.0f;

	return FString::Printf(TEXT("ScatterRenderer: %d HISM, %d instances (Active: %d, Pooled: %d, Util: %.0f%%), %d skinned (%d instances, %d capsules), %d chunks, Pending: %d adds; %lld HISM batches (%lld compactions, %lld left for a later tick by the write budget, %lld tree builds started, path %d, %.0f ns an instance a build); asset loads %d of %d pending (%lld add waits); pool trim %d: %lld emptied HISMs cleared, %lld compacted by the trim pass, %d candidates; flush allowance %d (unseen releases held %d): %lld ticks' adds cut short, %lld release batches held unseen (a HISM a tick)"),
		HISMComponents.Num(),
		TotalAllocated,
		ActiveInstances,
		TotalPooled,
		Utilization,
		SkinnedComponents.Num(),
		GetSkinnedInstanceCount(),
		GetSkinnedCollisionCount(),
		ChunksWithInstances,
		PendingInstanceAdds.Num(),
		TotalHISMWriteBatches,
		TotalHISMCompactions,
		TotalHISMBatchesLeft,
		TotalHISMTreeBuilds,
		IsUsingG292WritePath() ? 1 : 0,
		EstimatedWriteNsPerInstance,
		GetPendingDefinitionLoadCount(),
		DefinitionLoads.Num(),
		TotalDefinitionLoadWaits,
		IsTrimmingHISMPools() ? 1 : 0,
		TotalHISMClears,
		TotalHISMTrimCompactions,
		TrimCandidates.Num(),
		IsUsingFlushAllowance() ? 1 : 0,
		IsHoldingUnseenReleases() ? 1 : 0,
		TotalAddTicksCut,
		TotalUnseenReleasesHeld);
}

// ==================== Internal Methods ====================

UHierarchicalInstancedStaticMeshComponent* UVoxelScatterRenderer::CreateHISMComponent(const FScatterDefinition& Definition, const FIntVector& Region)
{
	if (!ContainerActor)
	{
		return nullptr;
	}

	UStaticMesh* Mesh = nullptr;

	if (Definition.MeshType == EScatterMeshType::CrossBillboard)
	{
		// Compute UV bounds: atlas tile or full [0,1]
		FVector2f UVMin(0.0f, 0.0f);
		FVector2f UVMax(1.0f, 1.0f);

		if (Definition.bUseBillboardAtlas && Definition.BillboardAtlasColumns > 0 && Definition.BillboardAtlasRows > 0)
		{
			const float TileU = 1.0f / static_cast<float>(Definition.BillboardAtlasColumns);
			const float TileV = 1.0f / static_cast<float>(Definition.BillboardAtlasRows);
			UVMin.X = Definition.BillboardAtlasColumn * TileU;
			UVMin.Y = Definition.BillboardAtlasRow * TileV;
			UVMax.X = UVMin.X + TileU;
			UVMax.Y = UVMin.Y + TileV;

			// Inset UVs by half a texel to prevent bilinear filtering from
			// sampling across atlas tile boundaries (causes visible border)
			constexpr float AtlasTexelInset = 0.001f; // ~1 texel at 1024x1024
			UVMin.X += AtlasTexelInset;
			UVMin.Y += AtlasTexelInset;
			UVMax.X -= AtlasTexelInset;
			UVMax.Y -= AtlasTexelInset;
		}

		// Generate cross-billboard mesh at runtime with atlas UVs baked in
		Mesh = FVoxelBillboardMeshGenerator::GetOrCreateBillboardMesh(
			Definition.BillboardWidth, Definition.BillboardHeight, UVMin, UVMax);
		if (!Mesh)
		{
			UE_LOG(LogVoxelScatter, Warning, TEXT("Failed to create billboard mesh for scatter type: %s"), *Definition.Name);
			return nullptr;
		}
	}
	else
	{
		// Loaded ahead with voxel.Scatter.PreloadAssets (IsDefinitionLoaded held the instances until it was in), so this
		// finds it; with 0, or for a caller of GetOrCreateHISM outside the add queue, it loads on the game thread (G287)
		Mesh = Definition.Mesh.LoadSynchronous();
		if (!Mesh)
		{
			UE_LOG(LogVoxelScatter, Warning, TEXT("Failed to load mesh for scatter type: %s"), *Definition.Name);
			return nullptr;
		}
	}

	// Create component name (one HISM per type and render region when a planet splits them, WM-BP7)
	const FVoxelRenderRegions& TypeRegions = GetTypeRegions(Definition.ScatterID);
	FName ComponentName = TypeRegions.IsSplit()
		? FName(*FString::Printf(TEXT("HISM_%s_%d_R%d_%d_%d"), *Definition.Name, Definition.ScatterID, Region.X, Region.Y, Region.Z))
		: FName(*FString::Printf(TEXT("HISM_%s_%d"), *Definition.Name, Definition.ScatterID));

	// Create HISM component
	UHierarchicalInstancedStaticMeshComponent* HISM = NewObject<UHierarchicalInstancedStaticMeshComponent>(
		ContainerActor,
		ComponentName,
		RF_Transient
	);

	if (!HISM)
	{
		UE_LOG(LogVoxelScatter, Error, TEXT("Failed to create HISM component for: %s"), *Definition.Name);
		return nullptr;
	}

	// Attach to container actor (at the world origin), located at the region's origin (WM-BP7): the world origin when the
	// world is not split, as before
	HISM->AttachToComponent(ContainerActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
	HISM->SetRelativeLocation(TypeRegions.GetRegionOrigin(Region));

	// Set mesh
	HISM->SetStaticMesh(Mesh);

	// Configure the component
	ConfigureHISMComponent(HISM, Definition);
	HISM->ComponentTags.AddUnique(GetScatterComponentTag());

	// Apply billboard-specific material override
	if (Definition.MeshType == EScatterMeshType::CrossBillboard)
	{
		UTexture2D* BillboardTex = nullptr;

		if (Definition.bUseBillboardAtlas)
		{
			// Atlas mode: use the shared atlas texture (UVs already baked into mesh)
			BillboardTex = Definition.BillboardAtlasTexture.LoadSynchronous();
		}
		else
		{
			// Standalone texture mode
			BillboardTex = Definition.BillboardTexture.LoadSynchronous();
		}

		if (BillboardTex)
		{
			UMaterialInstanceDynamic* BillboardMat = FVoxelBillboardMeshGenerator::CreateBillboardMaterial(
				BillboardTex, HISM, Definition.CookedBillboardMaterial.ToSoftObjectPath());
			if (BillboardMat)
			{
				HISM->SetMaterial(0, BillboardMat);
			}
		}
		else
		{
			UE_LOG(LogVoxelScatter, Warning, TEXT("No billboard texture assigned for scatter type: %s (ID %d). "
				"Set BillboardTexture or BillboardAtlasTexture for proper rendering."),
				*Definition.Name, Definition.ScatterID);

			// Apply a basic two-sided material so geometry is at least visible for debugging
			UMaterialInstanceDynamic* FallbackMat = FVoxelBillboardMeshGenerator::CreateBillboardMaterial(nullptr, HISM,
				Definition.CookedBillboardMaterial.ToSoftObjectPath());
			if (FallbackMat)
			{
				HISM->SetMaterial(0, FallbackMat);
			}
		}
	}

	// Register with world
	HISM->RegisterComponent();

	// When a type's first instances can show, against when its assets were asked for (G287: the world's seconds): the
	// type's first component at Log, every other region's at Verbose (G327: about 20 a type in a play session)
	if (NoteFirstComponent(Definition.ScatterID))
	{
		UE_LOG(LogVoxelScatter, Log, TEXT("Created HISM component for: %s (ID: %d, MeshType: %d) at %.2f s, %s"),
			*Definition.Name, Definition.ScatterID, static_cast<int32>(Definition.MeshType), CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0,
			*DescribeDefinitionLoad(Definition.ScatterID));
	}
	else
	{
		UE_LOG(LogVoxelScatter, Verbose, TEXT("Created HISM component for: %s (ID: %d, MeshType: %d) at %.2f s, %s"),
			*Definition.Name, Definition.ScatterID, static_cast<int32>(Definition.MeshType), CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0,
			*DescribeDefinitionLoad(Definition.ScatterID));
	}

	return HISM;
}

void UVoxelScatterRenderer::ConfigureHISMComponent(UHierarchicalInstancedStaticMeshComponent* HISM, const FScatterDefinition& Definition)
{
	if (!HISM)
	{
		return;
	}

	// ==================== LOD & Culling ====================

	// Set cull distances (start fade, end cull)
	// LODStartDistance = where instances start fading/simplifying
	// CullDistance = where instances are completely culled
	HISM->SetCullDistances(Definition.LODStartDistance, Definition.CullDistance);

	// ==================== Shadows ====================

	HISM->SetCastShadow(Definition.bCastShadows);

	// Note: Do NOT set CachedMaxDrawDistance here — it culls the entire HISM component
	// (all instances) when the camera exceeds that distance from the component bounds.
	// Per-instance culling is already handled by SetCullDistances above.

	// ==================== Collision ====================

	if (Definition.bEnableCollision)
	{
		HISM->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		HISM->SetCollisionResponseToAllChannels(ECR_Block);
		if (UsesTrunkCollision(Definition))
		{
			// A pawn meets the instances' trunk capsules instead (G336: AddTrunkCapsules), every other channel the mesh
			HISM->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
		}
	}
	else
	{
		HISM->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}

	// ==================== Visual Settings ====================

	HISM->bReceivesDecals = Definition.bReceivesDecals;

	// Override materials if specified; with bDynamicMaterials each slot's one dynamic instance, the same in every region
	ApplyOverrideMaterials(HISM, Definition);

	// ==================== Performance Settings ====================

	HISM->SetMobility(EComponentMobility::Static);
	HISM->bDisableCollision = !Definition.bEnableCollision;
	HISM->bUseDefaultCollision = false;

	// HISM-specific performance settings
	HISM->bEnableDensityScaling = false;
	HISM->SetCanEverAffectNavigation(false);

	// Screen size culling - cull instances that are very small on screen
	if (Definition.MinScreenSize > 0.0f)
	{
		HISM->MinLOD = 0;
		// Note: Screen size thresholds are typically set per-LOD in the static mesh asset
		// The MinScreenSize here affects the overall component visibility
	}

	// Use the mesh's built-in LODs if available
	// The static mesh should have LOD0, LOD1, etc. defined with screen size thresholds
	// HISM will automatically switch between them based on distance and screen size

	UE_LOG(LogVoxelScatter, Verbose, TEXT("Configured HISM for %s: LODStart=%.0f, Cull=%.0f"),
		*Definition.Name, Definition.LODStartDistance, Definition.CullDistance);
}

void UVoxelScatterRenderer::ApplyOverrideMaterials(UMeshComponent* Component, const FScatterDefinition& Definition)
{
	for (int32 i = 0; i < Definition.OverrideMaterials.Num(); ++i)
	{
		if (!Definition.OverrideMaterials[i].IsNull())
		{
			UMaterialInterface* Material = Definition.OverrideMaterials[i].LoadSynchronous();
			if (Material && Definition.bDynamicMaterials)
			{
				if (UMaterialInstanceDynamic* Dynamic = GetOrCreateDynamicMaterial(Definition, i, Material))
				{
					Material = Dynamic;
				}
			}
			if (Material)
			{
				Component->SetMaterial(i, Material);
			}
		}
	}
}

// ==================== Skeletal Definitions (the foliage and bolt plan's D68) ====================

UClass* UVoxelScatterRenderer::GetSkinnedTransformProviderClass()
{
	// The Dynamic Wind plugin's provider (an engine plugin, experimental): looked up by name, so VoxelWorlds builds and
	// runs without it and a static definition never touches it. Its runtime module loads at PostConfigInit when enabled.
	static TWeakObjectPtr<UClass> Cached;
	if (!Cached.IsValid())
	{
		UClass* Found = FindObject<UClass>(nullptr, TEXT("/Script/DynamicWind.DynamicWindData"));
		Cached = (Found && Found->IsChildOf(UTransformProviderData::StaticClass())) ? Found : nullptr;
	}
	return Cached.Get();
}

bool UVoxelScatterRenderer::IsLoadedAhead(const FScatterDefinition& Definition)
{
	return Definition.IsSkeletal() || IsPreloadingStaticAssets();
}

void UVoxelScatterRenderer::PreloadDefinition(const FScatterDefinition& Definition)
{
	if (!IsLoadedAhead(Definition) || !Streamable)
	{
		return;
	}
	TArray<FSoftObjectPath> Paths;
	GatherDefinitionAssets(Definition, Paths);
	if (const FDefinitionLoad* Existing = DefinitionLoads.Find(Definition.ScatterID); Existing && Existing->Paths == Paths)
	{
		return;
	}
	FDefinitionLoad& Load = DefinitionLoads.Add(Definition.ScatterID);
	Load.Paths = Paths;
	Load.RequestedAt = CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0;
	Load.LoadedAt = -1.0;
	Load.HeldTicks = 0;
	++DefinitionLoadsInFlight;
	if (Paths.Num() > 0)
	{
		// No delegate: the add queue asks the handle (IsDefinitionLoaded), so a load outliving the world calls nothing back;
		// Shutdown cancels the handles still loading
		Load.Handle = Streamable->RequestAsyncLoad(MoveTemp(Paths), FStreamableDelegateWithHandle(), FStreamableManager::AsyncLoadHighPriority,
			/*bManageActiveHandle=*/false, /*bStartStalled=*/bStallDefinitionLoads, FString::Printf(TEXT("VoxelScatter %s"), *Definition.Name));
	}
	if (Load.Paths.Num() == 0)
	{
		return; // no asset named (a debug-only definition): nothing to wait for
	}
	const bool bAlready = !Load.Handle.IsValid() || Load.Handle->HasLoadCompleted();
	UE_LOG(LogVoxelScatter, Log, TEXT("Scatter type %d (%s): loading its %d assets ahead (%s)%s"), Definition.ScatterID, *Definition.Name,
		Load.Paths.Num(), *Load.Paths[0].ToString(), bAlready ? TEXT(", already loaded") : TEXT(""));
}

bool UVoxelScatterRenderer::IsDefinitionLoaded(const FScatterDefinition& Definition)
{
	if (!IsLoadedAhead(Definition))
	{
		// Before G287 (voxel.Scatter.PreloadAssets 0): a static definition's HISM loads them as it is made
		return true;
	}
	// Requested when the definitions load (the manager's Initialize, and AddScatterDefinition, which asks again when a
	// replaced definition names other assets); here only when nothing has (the cvar turned on during play)
	FDefinitionLoad* Load = DefinitionLoads.Find(Definition.ScatterID);
	if (!Load)
	{
		PreloadDefinition(Definition);
		Load = DefinitionLoads.Find(Definition.ScatterID);
	}
	// No handle: nothing could be requested (no streamable manager, no asset named); the component's make reports it. A
	// handle that failed or was cancelled has completed too: the component's make finds the asset missing and reports it.
	const bool bLoaded = !Load || !Load->Handle.IsValid() || Load->Handle->HasLoadCompleted() || Load->Handle->WasCanceled();
	return bLoaded;
}

void UVoxelScatterRenderer::WaitForDefinitionLoads()
{
	for (auto& Pair : DefinitionLoads)
	{
		if (Pair.Value.Handle.IsValid() && !Pair.Value.Handle->HasLoadCompleted())
		{
			Pair.Value.Handle->WaitUntilComplete(/*Timeout=*/0.0f, /*bStartStalledHandles=*/true);
		}
	}
}

void UVoxelScatterRenderer::UpdateDefinitionLoads()
{
	if (DefinitionLoadsInFlight <= 0)
	{
		return;
	}
	const double Now = CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0;
	int32 InFlight = 0;
	for (auto& Pair : DefinitionLoads)
	{
		FDefinitionLoad& Load = Pair.Value;
		if (Load.LoadedAt >= 0.0)
		{
			continue;
		}
		if (!Load.Handle.IsValid() || Load.Handle->HasLoadCompleted() || Load.Handle->WasCanceled())
		{
			Load.LoadedAt = Now;
		}
		else
		{
			++InFlight;
		}
	}
	DefinitionLoadsInFlight = InFlight;
}

int32 UVoxelScatterRenderer::GetPendingDefinitionLoadCount() const
{
	int32 Pending = 0;
	for (const auto& Pair : DefinitionLoads)
	{
		Pending += (Pair.Value.Handle.IsValid() && !Pair.Value.Handle->HasLoadCompleted() && !Pair.Value.Handle->WasCanceled()) ? 1 : 0;
	}
	return Pending;
}

void UVoxelScatterRenderer::SetDefinitionLoadsStalled(bool bStalled)
{
	bStallDefinitionLoads = bStalled;
	if (!bStalled)
	{
		for (auto& Pair : DefinitionLoads)
		{
			if (Pair.Value.Handle.IsValid() && Pair.Value.Handle->IsStalled())
			{
				Pair.Value.Handle->StartStalledHandle();
			}
		}
	}
}

FString UVoxelScatterRenderer::DescribeDefinitionLoad(int32 ScatterTypeID) const
{
	const FDefinitionLoad* Load = DefinitionLoads.Find(ScatterTypeID);
	if (!Load)
	{
		return IsPreloadingStaticAssets() ? TEXT("not loaded ahead") : TEXT("loaded with its first HISM (voxel.Scatter.PreloadAssets 0)");
	}
	if (Load->LoadedAt < 0.0)
	{
		return FString::Printf(TEXT("assets requested at %.2f s, loading (its instances held %d ticks)"), Load->RequestedAt, Load->HeldTicks);
	}
	return FString::Printf(TEXT("assets requested at %.2f s, in at %.2f s, its instances held %d ticks"), Load->RequestedAt, Load->LoadedAt,
		Load->HeldTicks);
}

bool UVoxelScatterRenderer::NoteFirstComponent(int32 ScatterTypeID)
{
	bool bAlreadyLogged = false;
	FirstComponentLogged.Add(ScatterTypeID, &bAlreadyLogged);
	return !bAlreadyLogged;
}

UInstancedSkinnedMeshComponent* UVoxelScatterRenderer::GetOrCreateSkinnedComponent(int32 ScatterTypeID, const FIntVector& Region)
{
	if (!bIsInitialized || !ScatterManager || !ContainerActor)
	{
		return nullptr;
	}
	const FVoxelScatterHISMKey Key{ ScatterTypeID, Region };
	if (const TObjectPtr<UInstancedSkinnedMeshComponent>* Existing = SkinnedComponents.Find(Key))
	{
		return Existing->Get();
	}
	const FScatterDefinition* Definition = ScatterManager->GetScatterDefinition(ScatterTypeID);
	if (!Definition || !Definition->IsSkeletal() || !IsDefinitionLoaded(*Definition))
	{
		return nullptr;
	}
	UInstancedSkinnedMeshComponent* Component = CreateSkinnedComponent(*Definition, Region);
	if (Component)
	{
		SkinnedComponents.Add(Key, Component);
		AllSkinnedComponents.Add(Component);
	}
	return Component;
}

void UVoxelScatterRenderer::GetTypeSkinnedComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedSkinnedMeshComponent*>>& OutComponents) const
{
	OutComponents.Reset();
	for (const auto& Pair : SkinnedComponents)
	{
		if (Pair.Key.ScatterTypeID == ScatterTypeID && Pair.Value)
		{
			OutComponents.Emplace(Pair.Key.Region, Pair.Value.Get());
		}
	}
}

UInstancedSkinnedMeshComponent* UVoxelScatterRenderer::CreateSkinnedComponent(const FScatterDefinition& Definition, const FIntVector& Region)
{
	// Loaded ahead (IsDefinitionLoaded); Get, never a load here on the game thread
	USkeletalMesh* Mesh = Definition.SkeletalMesh.Get();
	if (!Mesh)
	{
		if (!SkeletalWarnings.Contains(Definition.ScatterID))
		{
			SkeletalWarnings.Add(Definition.ScatterID);
			UE_LOG(LogVoxelScatter, Warning, TEXT("Scatter type %d (%s): the skeletal mesh %s did not load; its instances are dropped."),
				Definition.ScatterID, *Definition.Name, *Definition.SkeletalMesh.ToString());
		}
		return nullptr;
	}

	const FName ComponentName = MakeUniqueObjectName(ContainerActor, UInstancedSkinnedMeshComponent::StaticClass(), Regions.IsSplit()
		? FName(*FString::Printf(TEXT("ISKM_%s_%d_R%d_%d_%d"), *Definition.Name, Definition.ScatterID, Region.X, Region.Y, Region.Z))
		: FName(*FString::Printf(TEXT("ISKM_%s_%d"), *Definition.Name, Definition.ScatterID)));
	UInstancedSkinnedMeshComponent* Component = NewObject<UInstancedSkinnedMeshComponent>(ContainerActor, ComponentName, RF_Transient);
	if (!Component)
	{
		UE_LOG(LogVoxelScatter, Error, TEXT("Failed to create the skinned component for: %s"), *Definition.Name);
		return nullptr;
	}

	// No tick: its tick (RefreshBoneTransforms) recomputes the bounds over every instance and sends the render transform
	// again every frame, which a GPU-only provider needs neither of (F2: the game thread's whole premium); the instance data
	// manager recomputes the bounds when the instances change (SendRenderInstanceData_Concurrent)
	Component->PrimaryComponentTick.bCanEverTick = false;
	Component->PrimaryComponentTick.bStartWithTickEnabled = false;

	Component->AttachToComponent(ContainerActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
	Component->SetRelativeLocation(Regions.GetRegionOrigin(Region));
	// The setter that tells the component its asset changed (SetSkinnedAsset alone trips its asset-changed check)
	Component->SetSkinnedAssetAndUpdate(Mesh);
	if (UClass* ProviderClass = GetSkinnedTransformProviderClass())
	{
		Component->SetTransformProvider(NewObject<UTransformProviderData>(Component, ProviderClass, NAME_None, RF_Transient));
	}

	// The fade and cull of a static definition's HISM (the same per-instance start and end cull distances)
	Component->SetCullDistances(Definition.LODStartDistance, Definition.CullDistance);
	Component->SetCastShadow(Definition.bCastShadows);
	Component->bReceivesDecals = Definition.bReceivesDecals;
	// No bodies of its own (the Megaplants have no physics asset): bEnableCollision's capsules are the collision component's (G149)
	Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Component->ComponentTags.AddUnique(GetScatterComponentTag());
	Component->SetCanEverAffectNavigation(false);
	ApplyOverrideMaterials(Component, Definition);

	Component->RegisterComponent();
	// As a HISM's line: the type's first component at Log, every other region's at Verbose (G327)
	if (NoteFirstComponent(Definition.ScatterID))
	{
		UE_LOG(LogVoxelScatter, Log, TEXT("Created skinned component for: %s (ID: %d, %s, %s) at %.2f s, %s"), *Definition.Name, Definition.ScatterID,
			*Mesh->GetName(), Component->GetTransformProvider() ? *Component->GetTransformProvider()->GetClass()->GetName() : TEXT("no transform provider: drawn at rest"),
			CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0, *DescribeDefinitionLoad(Definition.ScatterID));
	}
	else
	{
		UE_LOG(LogVoxelScatter, Verbose, TEXT("Created skinned component for: %s (ID: %d, %s, %s) at %.2f s, %s"), *Definition.Name, Definition.ScatterID,
			*Mesh->GetName(), Component->GetTransformProvider() ? *Component->GetTransformProvider()->GetClass()->GetName() : TEXT("no transform provider: drawn at rest"),
			CachedWorld ? CachedWorld->GetTimeSeconds() : 0.0, *DescribeDefinitionLoad(Definition.ScatterID));
	}
	return Component;
}

bool UVoxelScatterRenderer::AddSkinnedInstances(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord, TConstArrayView<FTransform> Transforms)
{
	UInstancedSkinnedMeshComponent* Component = GetOrCreateSkinnedComponent(Key.ScatterTypeID, Key.Region);
	if (!Component)
	{
		return false;
	}
	// Local to the component (at its region's origin), so a planet's instances stay small floats
	const FTransform& ComponentTransform = Component->GetComponentTransform();
	TArray<FTransform> Local;
	Local.Reserve(Transforms.Num());
	for (const FTransform& Transform : Transforms)
	{
		Local.Add(Transform.GetRelativeTransform(ComponentTransform));
	}
	TArray<int32> Animations;
	Animations.SetNumZeroed(Local.Num());
	const TArray<FPrimitiveInstanceId> Ids = Component->AddInstances(Local, Animations, /*bShouldReturnIds=*/true, /*bWorldSpace=*/false);
	FSkinnedInstanceSet& Set = SkinnedInstances.FindOrAdd(Key);
	Set.ChunkInstanceIds.FindOrAdd(ChunkCoord).Append(Ids);
	Set.Num += Ids.Num();

	// Their capsules (G149), in the same space: the collision component sits at the region's origin too
	const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(Key.ScatterTypeID) : nullptr;
	if (Definition && Definition->bEnableCollision)
	{
		const FVector2D Capsule = GetSkeletalCollisionCapsule(*Definition, Cast<USkeletalMesh>(Component->GetSkinnedAsset()));
		UInstancedStaticMeshComponent* Collision = Capsule.X > 0.0 ? GetOrCreateCollisionComponent(*Definition, Key.Region) : nullptr;
		if (Collision)
		{
			for (FTransform& Transform : Local)
			{
				Transform = MakeSkinnedCollisionTransform(Capsule, Transform);
			}
			const TArray<FPrimitiveInstanceId> CollisionIds = Collision->AddInstancesById(Local, /*bWorldSpace=*/false, /*bUpdateNavigation=*/false);
			Set.ChunkCollisionIds.FindOrAdd(ChunkCoord).Append(CollisionIds);
			Set.NumCollision += CollisionIds.Num();
		}
		else if (!SkeletalWarnings.Contains(Definition->ScatterID))
		{
			SkeletalWarnings.Add(Definition->ScatterID);
			UE_LOG(LogVoxelScatter, Warning, TEXT("Scatter type %d (%s): no collision capsule could be made (radius %.1f, height %.1f); its instances are drawn without collision."),
				Definition->ScatterID, *Definition->Name, Capsule.X, Capsule.Y);
		}
	}
	return true;
}

int32 UVoxelScatterRenderer::RemoveSkinnedInstances(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord)
{
	FSkinnedInstanceSet* Set = SkinnedInstances.Find(Key);
	TArray<FPrimitiveInstanceId> Ids;
	if (!Set || !Set->ChunkInstanceIds.RemoveAndCopyValue(ChunkCoord, Ids))
	{
		return 0;
	}
	Set->Num -= Ids.Num();
	if (const TObjectPtr<UInstancedSkinnedMeshComponent>* Found = SkinnedComponents.Find(Key); Found && *Found)
	{
		(*Found)->RemoveInstances(Ids);
	}
	// Their capsules leave with them (G149)
	TArray<FPrimitiveInstanceId> CollisionIds;
	if (Set->ChunkCollisionIds.RemoveAndCopyValue(ChunkCoord, CollisionIds))
	{
		Set->NumCollision -= CollisionIds.Num();
		if (const TObjectPtr<UInstancedStaticMeshComponent>* Found = CollisionComponents.Find(Key); Found && *Found)
		{
			(*Found)->RemoveInstancesById(CollisionIds, /*bUpdateNavigation=*/false);
		}
	}
	return Ids.Num();
}

FVector2D UVoxelScatterRenderer::GetSkeletalCollisionCapsule(const FScatterDefinition& Definition, const USkeletalMesh* Mesh)
{
	double Radius = Definition.SkeletalCollisionRadius;
	double Height = Definition.SkeletalCollisionHeight;
	if ((Radius <= 0.0 || Height <= 0.0) && Mesh)
	{
		// The mesh as imported (no bounds extensions), its pivot at the plant's base
		const FBox Box = Mesh->GetImportedBounds().GetBox();
		if (Radius <= 0.0)
		{
			Radius = 0.2 * FMath::Min(Box.GetExtent().X, Box.GetExtent().Y);
		}
		if (Height <= 0.0)
		{
			Height = Box.Max.Z;
		}
	}
	if (Radius <= 0.0 || Height <= 0.0)
	{
		return FVector2D::ZeroVector;
	}
	return FVector2D(FMath::Min(Radius, Height * 0.5), Height);
}

FTransform UVoxelScatterRenderer::MakeSkinnedCollisionTransform(const FVector2D& Capsule, const FTransform& Instance)
{
	// The unit capsule: radius 50, height 100 from its origin (GetCollisionCapsuleMesh). A capsule's radius scales with the
	// larger of X and Y and its height with Z, so a per-axis scale gives any radius and height.
	const FVector Scale(Capsule.X / 50.0, Capsule.X / 50.0, Capsule.Y / 100.0);
	return FTransform(FQuat::Identity, FVector::ZeroVector, Scale) * Instance;
}

UStaticMesh* UVoxelScatterRenderer::GetCollisionCapsuleMesh()
{
	if (CollisionCapsuleMesh)
	{
		return CollisionCapsuleMesh;
	}
	UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
	UStaticMeshDescription* MeshDesc = Mesh ? Mesh->CreateStaticMeshDescription() : nullptr;
	if (!MeshDesc)
	{
		return nullptr;
	}

	// Render data the component needs to hold instances, never drawn (the component is hidden): the capsule's box, so the
	// component's bounds are its capsules'
	FMeshDescription& MD = MeshDesc->GetMeshDescription();
	FStaticMeshAttributes Attributes(MD);
	Attributes.Register();
	const FPolygonGroupID Group = MD.CreatePolygonGroup();
	FVertexID Corners[8];
	for (int32 i = 0; i < 8; ++i)
	{
		Corners[i] = MD.CreateVertex();
		Attributes.GetVertexPositions()[Corners[i]] = FVector3f((i & 1) ? 50.0f : -50.0f, (i & 2) ? 50.0f : -50.0f, (i & 4) ? 100.0f : 0.0f);
	}
	// Each face's corners, counter-clockwise seen from outside
	static const int32 Faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
	for (const int32 (&Face)[4] : Faces)
	{
		FVertexInstanceID Instances[4];
		for (int32 i = 0; i < 4; ++i)
		{
			Instances[i] = MD.CreateVertexInstance(Corners[Face[i]]);
		}
		MD.CreatePolygon(Group, { Instances[0], Instances[1], Instances[2] });
		MD.CreatePolygon(Group, { Instances[0], Instances[2], Instances[3] });
	}
	Mesh->BuildFromStaticMeshDescriptions({ MeshDesc }, /*bBuildSimpleCollision=*/false);
	Mesh->NeverStream = true;

	// The collision: one capsule, simple used as complex (the box above never collides), nothing to cook
	UBodySetup* BodySetup = Mesh->GetBodySetup();
	if (!BodySetup)
	{
		return nullptr;
	}
	FKSphylElem Capsule(50.0f, 0.0f);
	Capsule.Center = FVector(0.0, 0.0, 50.0);
	BodySetup->AggGeom.SphylElems.Add(Capsule);
	BodySetup->CollisionTraceFlag = CTF_UseSimpleAsComplex;
	BodySetup->bNeverNeedsCookedCollisionData = true;
	BodySetup->InvalidatePhysicsData();
	BodySetup->CreatePhysicsMeshes();
	CollisionCapsuleMesh = Mesh;
	return Mesh;
}

UInstancedStaticMeshComponent* UVoxelScatterRenderer::CreateCapsuleComponent(const FName& Name, const FVector& Origin)
{
	UStaticMesh* Capsule = GetCollisionCapsuleMesh();
	if (!Capsule || !ContainerActor)
	{
		return nullptr;
	}
	const FName ComponentName = MakeUniqueObjectName(ContainerActor, UInstancedStaticMeshComponent::StaticClass(), Name);
	UInstancedStaticMeshComponent* Component = NewObject<UInstancedStaticMeshComponent>(ContainerActor, ComponentName, RF_Transient);
	if (!Component)
	{
		return nullptr;
	}
	Component->PrimaryComponentTick.bCanEverTick = false;
	Component->PrimaryComponentTick.bStartWithTickEnabled = false;
	Component->AttachToComponent(ContainerActor->GetRootComponent(), FAttachmentTransformRules::KeepRelativeTransform);
	Component->SetRelativeLocation(Origin);
	Component->SetStaticMesh(Capsule);
	Component->ComponentTags.AddUnique(GetScatterComponentTag());

	// Hidden and casting nothing: never added to the render scene (UPrimitiveComponent::ShouldComponentAddToScene), so the
	// capsules cost the physics scene alone
	Component->SetVisibility(false);
	Component->SetHiddenInGame(true);
	Component->SetCastShadow(false);
	Component->bAffectDistanceFieldLighting = false;
	Component->SetMobility(EComponentMobility::Static);
	Component->SetCanEverAffectNavigation(false);
	return Component;
}

UInstancedStaticMeshComponent* UVoxelScatterRenderer::GetOrCreateCollisionComponent(const FScatterDefinition& Definition, const FIntVector& Region)
{
	const FVoxelScatterHISMKey Key{ Definition.ScatterID, Region };
	if (const TObjectPtr<UInstancedStaticMeshComponent>* Existing = CollisionComponents.Find(Key))
	{
		return Existing->Get();
	}
	UInstancedStaticMeshComponent* Component = CreateCapsuleComponent(Regions.IsSplit()
		? FName(*FString::Printf(TEXT("ISMCol_%s_%d_R%d_%d_%d"), *Definition.Name, Definition.ScatterID, Region.X, Region.Y, Region.Z))
		: FName(*FString::Printf(TEXT("ISMCol_%s_%d"), *Definition.Name, Definition.ScatterID)), Regions.GetRegionOrigin(Region));
	if (!Component)
	{
		return nullptr;
	}

	// Blocking as a static definition's HISM (ConfigureHISMComponent)
	Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Component->SetCollisionResponseToAllChannels(ECR_Block);
	Component->RegisterComponent();

	CollisionComponents.Add(Key, Component);
	AllCollisionComponents.Add(Component);
	UE_LOG(LogVoxelScatter, Log, TEXT("Created collision component for: %s (ID: %d)"), *Definition.Name, Definition.ScatterID);
	return Component;
}

FVector2D UVoxelScatterRenderer::GetTrunkCollisionCapsule(const FScatterDefinition& Definition, const UStaticMesh* Mesh)
{
	double Radius = Definition.TrunkCollisionRadius;
	double Height = Definition.TrunkCollisionHeight;
	if ((Radius <= 0.0 || Height <= 0.0) && Mesh)
	{
		// The mesh's bounds, its pivot at the plant's base: GetSkeletalCollisionCapsule's rule. A conifer's canopy makes
		// the bounds' radius two to three times its trunk's (the spruces of VoxelDemo: 35 to 58 for a trunk of 17), so a
		// definition of one sets TrunkCollisionRadius.
		const FBox Box = Mesh->GetBoundingBox();
		if (Radius <= 0.0)
		{
			Radius = 0.2 * FMath::Min(Box.GetExtent().X, Box.GetExtent().Y);
		}
		if (Height <= 0.0)
		{
			Height = Box.Max.Z;
		}
	}
	if (Radius <= 0.0 || Height <= 0.0)
	{
		return FVector2D::ZeroVector;
	}
	return FVector2D(FMath::Min(Radius, Height * 0.5), Height);
}

UInstancedStaticMeshComponent* UVoxelScatterRenderer::GetOrCreateTrunkComponent(const FScatterDefinition& Definition, const FIntVector& Region)
{
	const FVoxelScatterHISMKey Key{ Definition.ScatterID, Region };
	if (const TObjectPtr<UInstancedStaticMeshComponent>* Existing = TrunkComponents.Find(Key))
	{
		return Existing->Get();
	}
	// At the type's region's origin, as the type's HISM (a dense type's regions are its own, G292)
	const FVoxelRenderRegions& TypeRegions = GetTypeRegions(Definition.ScatterID);
	UInstancedStaticMeshComponent* Component = CreateCapsuleComponent(TypeRegions.IsSplit()
		? FName(*FString::Printf(TEXT("ISMTrunk_%s_%d_R%d_%d_%d"), *Definition.Name, Definition.ScatterID, Region.X, Region.Y, Region.Z))
		: FName(*FString::Printf(TEXT("ISMTrunk_%s_%d"), *Definition.Name, Definition.ScatterID)), TypeRegions.GetRegionOrigin(Region));
	if (!Component)
	{
		return nullptr;
	}

	// A pawn's alone: the Pawn channel blocked (a character's capsule moving, a query on the channel), every other channel
	// meeting the HISM's mesh as before (ConfigureHISMComponent). A static object, so a pawn's floor; unwalkable, so a floor
	// a pawn never stands on (its floor search and the landing test take the slope override), and no step up onto it.
	Component->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	Component->SetCollisionObjectType(ECC_WorldStatic);
	Component->SetCollisionResponseToAllChannels(ECR_Ignore);
	Component->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block);
	Component->SetWalkableSlopeOverride(FWalkableSlopeOverride(WalkableSlope_Unwalkable, 0.0f));
	Component->CanCharacterStepUpOn = ECB_No;
	Component->RegisterComponent();

	TrunkComponents.Add(Key, Component);
	AllTrunkComponents.Add(Component);
	UE_LOG(LogVoxelScatter, Log, TEXT("Created trunk collision component for: %s (ID: %d)"), *Definition.Name, Definition.ScatterID);
	return Component;
}

void UVoxelScatterRenderer::AddTrunkCapsules(const FScatterDefinition& Definition, const FVoxelScatterHISMKey& Key, const UStaticMesh* Mesh,
	const FIntVector& ChunkCoord, TConstArrayView<FTransform> Transforms)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_AddTrunkCapsules);
	if (Transforms.Num() == 0)
	{
		return;
	}
	const double StartSeconds = FPlatformTime::Seconds();
	const FVector2D Capsule = GetTrunkCollisionCapsule(Definition, Mesh);
	UInstancedStaticMeshComponent* Trunk = Capsule.X > 0.0 ? GetOrCreateTrunkComponent(Definition, Key.Region) : nullptr;
	if (!Trunk)
	{
		if (!TrunkWarnings.Contains(Definition.ScatterID))
		{
			TrunkWarnings.Add(Definition.ScatterID);
			UE_LOG(LogVoxelScatter, Warning, TEXT("Scatter type %d (%s): no trunk capsule could be made (radius %.1f, height %.1f); a pawn passes through its instances."),
				Definition.ScatterID, *Definition.Name, Capsule.X, Capsule.Y);
		}
		return;
	}

	// Local to the component (at the type's region's origin, as its HISM), so a planet's capsules stay small floats; the
	// capsule scaled per axis and then placed as the instance (its scale, its tilt when aligned to the surface)
	const FTransform& ComponentTransform = Trunk->GetComponentTransform();
	TArray<FTransform> Local;
	Local.Reserve(Transforms.Num());
	for (const FTransform& Transform : Transforms)
	{
		Local.Add(MakeSkinnedCollisionTransform(Capsule, Transform.GetRelativeTransform(ComponentTransform)));
	}
	const TArray<FPrimitiveInstanceId> Ids = Trunk->AddInstancesById(Local, /*bWorldSpace=*/false, /*bUpdateNavigation=*/false);
	FTrunkCapsuleSet& Set = TrunkCapsules.FindOrAdd(Key);
	Set.ChunkIds.FindOrAdd(ChunkCoord).Append(Ids);
	Set.Num += Ids.Num();
	TotalTrunkCapsulesAdded += Ids.Num();
	TrunkCapsuleSeconds += FPlatformTime::Seconds() - StartSeconds;
}

int32 UVoxelScatterRenderer::RemoveTrunkCapsules(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_RemoveTrunkCapsules);
	FTrunkCapsuleSet* Set = TrunkCapsules.Find(Key);
	TArray<FPrimitiveInstanceId> Ids;
	if (!Set || !Set->ChunkIds.RemoveAndCopyValue(ChunkCoord, Ids))
	{
		return 0;
	}
	const double StartSeconds = FPlatformTime::Seconds();
	Set->Num -= Ids.Num();
	if (const TObjectPtr<UInstancedStaticMeshComponent>* Found = TrunkComponents.Find(Key); Found && *Found)
	{
		(*Found)->RemoveInstancesById(Ids, /*bUpdateNavigation=*/false);
	}
	TotalTrunkCapsulesRemoved += Ids.Num();
	TrunkCapsuleSeconds += FPlatformTime::Seconds() - StartSeconds;
	return Ids.Num();
}

void UVoxelScatterRenderer::FlushPendingInstanceAdds()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelScatter_FlushInstanceAdds);
	if (PendingInstanceAdds.Num() == 0)
	{
		return;
	}

	int32 InstanceBudget = MaxInstanceAddsPerFrame;
	// Entries done this frame: removed after the walk. A definition's entries wait in place while its assets load
	// (IsDefinitionLoaded), and the entries behind them go on.
	TArray<bool> Done;
	Done.SetNumZeroed(PendingInstanceAdds.Num());
	const bool bBatching = IsBatchingHISMWrites();
	if (!bBatching)
	{
		// Writes held while batching was on land first, so recycled indices are all in their HISMs
		ApplyPendingHISMWrites(/*bAll=*/true);
	}

	// Track which HISMs need render state marked dirty after batch updates
	TSet<UHierarchicalInstancedStaticMeshComponent*> DirtyHISMs;

	// The types whose entries waited for their assets this tick (each load's HeldTicks, for the log)
	TSet<int32, DefaultKeyFuncs<int32>, TInlineSetAllocator<8>> HeldTypes;

	for (int32 i = 0; i < PendingInstanceAdds.Num() && InstanceBudget > 0; ++i)
	{
		FPendingInstanceAdd& PendingAdd = PendingInstanceAdds[i];

		// Skip entries for chunks that were unloaded while pending
		if (!ChunkScatterTypes.Contains(PendingAdd.ChunkCoord))
		{
			Done[i] = true;
			continue;
		}

		// The chunk's region's HISM of the type (WM-BP7; a dense type's own regions, G292; a skeletal type's are the render
		// regions)
		const FIntVector Region = GetTypeRegions(PendingAdd.ScatterTypeID).GetRegion(PendingAdd.ChunkCoord);

		// A definition whose assets are still loading in the background (D68's skeletal ones; every one with
		// voxel.Scatter.PreloadAssets, G287) keeps its entries in place, its instances counted as the chunk's
		// (GetChunkInstanceCount), and the entries behind them go on
		const FScatterDefinition* Definition = ScatterManager ? ScatterManager->GetScatterDefinition(PendingAdd.ScatterTypeID) : nullptr;
		if (Definition && !IsDefinitionLoaded(*Definition))
		{
			++TotalDefinitionLoadWaits;
			HeldTypes.Add(PendingAdd.ScatterTypeID);
			continue;
		}

		// The tick's one allowance (G309): an entry that would do work waits once the tick's writes, trim pass and earlier
		// entries have spent it (the tick's first piece of work always goes); the entries behind it wait too, in order
		if (!Allowance.MayContinue())
		{
			LastTickStats.bAddsCut = true;
			break;
		}
		ON_SCOPE_EXIT { Allowance.bPieceDone |= Allowance.bActive; };

		// A skeletal definition (D68): into its region's skinned component by id, under the same budget
		if (Definition && Definition->IsSkeletal())
		{
			const int32 ToAdd = FMath::Min(PendingAdd.Transforms.Num(), InstanceBudget);
			if (!AddSkinnedInstances(FVoxelScatterHISMKey{ PendingAdd.ScatterTypeID, Region }, PendingAdd.ChunkCoord,
				MakeArrayView(PendingAdd.Transforms.GetData(), ToAdd)))
			{
				Done[i] = true; // no mesh: discarded, as a type without a HISM is
				continue;
			}
			TotalInstancesAdded += ToAdd;
			InstanceBudget -= ToAdd;
			LastTickStats.InstancesQueued += ToAdd;
			LastTickStats.AddEntries += 1;
			if (ToAdd >= PendingAdd.Transforms.Num())
			{
				Done[i] = true;
			}
			else
			{
				PendingAdd.Transforms.RemoveAt(0, ToAdd);
			}
			continue;
		}

		UHierarchicalInstancedStaticMeshComponent* HISM = GetOrCreateHISM(PendingAdd.ScatterTypeID, Region);
		if (!HISM)
		{
			// Can't create HISM for this type — discard
			Done[i] = true;
			continue;
		}

		FHISMInstancePool& Pool = InstancePools.FindOrAdd(FVoxelScatterHISMKey{ PendingAdd.ScatterTypeID, Region });
		TArray<int32>& ChunkIndices = Pool.ChunkInstanceIndices.FindOrAdd(PendingAdd.ChunkCoord);

		const int32 TotalNeeded = PendingAdd.Transforms.Num();
		const int32 ToProcess = FMath::Min(TotalNeeded, InstanceBudget);

		// Determine how many can be recycled from free list
		const int32 ToRecycle = FMath::Min(ToProcess, Pool.FreeIndices.Num());
		const int32 ToGrow = ToProcess - ToRecycle;

		if (bBatching)
		{
			// Held for the HISM's next batch (world modes review G42), local to the HISM as AddInstances and
			// UpdateInstanceTransform make world transforms. The indices are what the HISM gives them when the batch lands.
			FPendingHISMWrites& Writes = PendingHISMWrites.FindOrAdd(FVoxelScatterHISMKey{ PendingAdd.ScatterTypeID, Region });
			const FTransform& ComponentTransform = HISM->GetComponentTransform();
			const int32 Applied = HISM->GetInstanceCount();
			Writes.bPlaces |= ToProcess > 0;
			for (int32 j = 0; j < ToRecycle; ++j)
			{
				const int32 RecycledIndex = Pool.FreeIndices.Pop(EAllowShrinking::No);
				const FTransform Local = PendingAdd.Transforms[j].GetRelativeTransform(ComponentTransform);
				if (RecycledIndex >= Applied)
				{
					Writes.Grows[RecycledIndex - Applied] = Local;
				}
				else
				{
					Writes.Updates.Add(RecycledIndex, Local);
				}
				ChunkIndices.Add(RecycledIndex);
			}
			const int32 FirstNewIndex = Applied + Writes.Grows.Num();
			for (int32 j = 0; j < ToGrow; ++j)
			{
				Writes.Grows.Add(PendingAdd.Transforms[ToRecycle + j].GetRelativeTransform(ComponentTransform));
				ChunkIndices.Add(FirstNewIndex + j);
			}
			Pool.TotalAllocated += ToGrow;
		}
		else
		{
			// Recycle from free list: update transforms of zero-scaled instances
			for (int32 j = 0; j < ToRecycle; ++j)
			{
				const int32 RecycledIndex = Pool.FreeIndices.Pop(EAllowShrinking::No);
				HISM->UpdateInstanceTransform(RecycledIndex, PendingAdd.Transforms[j],
					/*bWorldSpace=*/true, /*bMarkRenderStateDirty=*/false, /*bTeleport=*/true);
				ChunkIndices.Add(RecycledIndex);
			}

			// Grow pool: add new instances for remainder
			if (ToGrow > 0)
			{
				TArrayView<FTransform> GrowTransforms = MakeArrayView(
					PendingAdd.Transforms.GetData() + ToRecycle, ToGrow);
				TArray<FTransform> GrowBatch(GrowTransforms.GetData(), GrowTransforms.Num());

				const int32 FirstNewIndex = HISM->GetInstanceCount();
				HISM->AddInstances(GrowBatch, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/true);

				for (int32 j = 0; j < ToGrow; ++j)
				{
					ChunkIndices.Add(FirstNewIndex + j);
				}
				Pool.TotalAllocated += ToGrow;
			}
			DirtyHISMs.Add(HISM);
		}

		// The instances' trunk capsules (G336), added now: a held batch draws them at its write, a pawn meets them at once
		if (Definition && UsesTrunkCollision(*Definition))
		{
			AddTrunkCapsules(*Definition, FVoxelScatterHISMKey{ PendingAdd.ScatterTypeID, Region }, HISM->GetStaticMesh(), PendingAdd.ChunkCoord,
				MakeArrayView(PendingAdd.Transforms.GetData(), ToProcess));
		}

		TotalInstancesAdded += ToProcess;
		InstanceBudget -= ToProcess;
		LastTickStats.InstancesQueued += ToProcess;
		LastTickStats.AddEntries += 1;

		if (ToProcess >= TotalNeeded)
		{
			// Entire batch processed
			Done[i] = true;
		}
		else
		{
			// Partial batch: remove processed transforms, keep rest for next frame
			PendingAdd.Transforms.RemoveAt(0, ToProcess);
		}
	}

	for (const int32 HeldType : HeldTypes)
	{
		if (FDefinitionLoad* Load = DefinitionLoads.Find(HeldType))
		{
			++Load->HeldTicks;
		}
	}

	// Batch mark dirty after all updates
	for (UHierarchicalInstancedStaticMeshComponent* HISM : DirtyHISMs)
	{
		if (HISM)
		{
			HISM->MarkRenderStateDirty();
		}
	}

	// Remove the entries done, keeping the rest in their order
	int32 Kept = 0;
	for (int32 i = 0; i < PendingInstanceAdds.Num(); ++i)
	{
		if (!Done[i])
		{
			if (Kept != i)
			{
				PendingInstanceAdds[Kept] = MoveTemp(PendingInstanceAdds[i]);
			}
			++Kept;
		}
	}
	PendingInstanceAdds.SetNum(Kept);

	if (PendingInstanceAdds.Num() > 0)
	{
		UE_LOG(LogVoxelScatter, Verbose, TEXT("Deferred instance adds: %d entries remaining (%d budget used)"),
			PendingInstanceAdds.Num(), MaxInstanceAddsPerFrame - InstanceBudget);
	}
}

// ==================== Dynamic Materials ====================

UMaterialInstanceDynamic* UVoxelScatterRenderer::GetOrCreateDynamicMaterial(const FScatterDefinition& Definition, int32 Slot, UMaterialInterface* Parent)
{
	for (const FDynamicMaterialSlot& Existing : DynamicMaterialSlots)
	{
		if (Existing.ScatterID == Definition.ScatterID && Existing.Slot == Slot)
		{
			return Existing.Material;
		}
	}
	if (!Parent)
	{
		return nullptr;
	}
	const FName InstanceName = MakeUniqueObjectName(this, UMaterialInstanceDynamic::StaticClass(),
		FName(*FString::Printf(TEXT("MID_%s_%d"), *Definition.Name, Slot)));
	UMaterialInstanceDynamic* Material = UMaterialInstanceDynamic::Create(Parent, this, InstanceName);
	if (!Material)
	{
		UE_LOG(LogVoxelScatter, Warning, TEXT("Scatter type %d (%s): could not make a dynamic instance of %s for slot %d; the override is drawn as it is."),
			Definition.ScatterID, *Definition.Name, *Parent->GetName(), Slot);
		return nullptr;
	}
	Material->SetFlags(RF_Transient);
	FDynamicMaterialSlot& Entry = DynamicMaterialSlots.AddDefaulted_GetRef();
	Entry.ScatterID = Definition.ScatterID;
	Entry.Slot = Slot;
	Entry.DefinitionName = Definition.Name;
	Entry.Material = Material;
	AllDynamicMaterials.Add(Material);
	UE_LOG(LogVoxelScatter, Log, TEXT("Scatter type %d (%s): slot %d drawn through the dynamic instance %s of %s"),
		Definition.ScatterID, *Definition.Name, Slot, *Material->GetName(), *Parent->GetName());
	if (ScatterManager)
	{
		ScatterManager->OnDynamicMaterialCreated.Broadcast(Definition.Name, Material);
	}
	return Material;
}

void UVoxelScatterRenderer::ReleaseDynamicMaterials()
{
	// Emptied before the broadcasts, so a listener reading GetDynamicMaterials sees them gone
	const TArray<FDynamicMaterialSlot> Released = MoveTemp(DynamicMaterialSlots);
	DynamicMaterialSlots.Reset();
	AllDynamicMaterials.Reset();
	if (ScatterManager)
	{
		for (const FDynamicMaterialSlot& Entry : Released)
		{
			ScatterManager->OnDynamicMaterialReleased.Broadcast(Entry.DefinitionName, Entry.Material);
		}
	}
}

void UVoxelScatterRenderer::GetDynamicMaterials(TArray<FVoxelScatterDynamicMaterial>& OutMaterials) const
{
	for (const FDynamicMaterialSlot& Entry : DynamicMaterialSlots)
	{
		FVoxelScatterDynamicMaterial& Out = OutMaterials.AddDefaulted_GetRef();
		Out.DefinitionName = Entry.DefinitionName;
		Out.ScatterID = Entry.ScatterID;
		Out.Slot = Entry.Slot;
		Out.Material = Entry.Material;
	}
}
