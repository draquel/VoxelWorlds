// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelScatterTypes.h"
#include "VoxelRenderRegions.h"
#include "InstanceDataTypes.h"
#include "VoxelScatterRenderer.generated.h"

class UVoxelScatterManager;
class UHierarchicalInstancedStaticMeshComponent;
class UInstancedSkinnedMeshComponent;
class UInstancedStaticMeshComponent;
class UMeshComponent;
class USkeletalMesh;
class UStaticMesh;
struct FStreamableHandle;
struct FStreamableManager;
class UMaterialInstanceDynamic;
class UMaterialInterface;

/**
 * Per-HISM instance pool state for recycling instances without structural HISM changes.
 * A released instance is not removed from the HISM — it's hidden by setting scale to
 * FVector::ZeroVector and placed on a free list. When new instances are needed,
 * they're recycled from the free list first (via UpdateInstanceTransform). The pool goes when the HISM is compacted (its
 * live instances rewritten without it) or, with no live instance left, cleared (G303).
 */
struct FHISMInstancePool
{
	/** Free list of instance indices (zero-scaled, ready for recycling) */
	TArray<int32> FreeIndices;

	/** Which instances belong to each chunk: ChunkCoord -> array of instance indices */
	TMap<FIntVector, TArray<int32>> ChunkInstanceIndices;

	/** Total allocated instances in this HISM (active + free) */
	int32 TotalAllocated = 0;
};

/**
 * A HISM's key (spherical Phase 6, WM-BP7, D23): its scatter type and its render region. Each region's HISM sits at the
 * region's origin, so its instance transforms are stored in float relative to it; heightmap worlds have one region at the
 * world origin, so one HISM per type as before.
 */
struct FVoxelScatterHISMKey
{
	int32 ScatterTypeID = 0;
	FIntVector Region = FIntVector::ZeroValue;

	FORCEINLINE bool operator==(const FVoxelScatterHISMKey& Other) const
	{
		return ScatterTypeID == Other.ScatterTypeID && Region == Other.Region;
	}
	friend FORCEINLINE uint32 GetTypeHash(const FVoxelScatterHISMKey& Key)
	{
		return HashCombine(::GetTypeHash(Key.ScatterTypeID), GetTypeHash(Key.Region));
	}
};

/**
 * A skeletal definition's instances in one region's skinned component (the foliage and bolt plan's D68), by chunk. An
 * instanced skinned mesh keeps its instances by id in the GPU scene's instance data, updated per instance with no cluster
 * tree to rebuild, so instances are added and removed as they come: no pool, no held writes. With bEnableCollision each
 * instance has a capsule in the region's collision component, added and removed with it (G149).
 */
struct FSkinnedInstanceSet
{
	/** Which instances belong to each chunk: ChunkCoord -> their ids in the component */
	TMap<FIntVector, TArray<FPrimitiveInstanceId>> ChunkInstanceIds;

	/** Each chunk's capsules: ChunkCoord -> their ids in the collision component (absent without collision) */
	TMap<FIntVector, TArray<FPrimitiveInstanceId>> ChunkCollisionIds;

	/** Live instances in the component */
	int32 Num = 0;

	/** Live capsules in the collision component */
	int32 NumCollision = 0;
};

/**
 * A static definition's trunk capsules in one region's trunk component (G336), by chunk: added with the chunk's instances
 * as the add queue takes them and removed by id with their release, whatever the HISM's pool and held writes do with the
 * render instances (a compaction renumbers the HISM's instances, not a chunk's capsules).
 */
struct FTrunkCapsuleSet
{
	/** Each chunk's capsules: ChunkCoord -> their ids in the trunk component */
	TMap<FIntVector, TArray<FPrimitiveInstanceId>> ChunkIds;

	/** Live capsules in the trunk component */
	int32 Num = 0;
};

/**
 * Manages HISM (Hierarchical Instanced Static Mesh) components for scatter rendering.
 *
 * Creates one HISM per scatter type (per type and region on a planet, FVoxelScatterHISMKey; voxel.Scatter.RegionChunks) and
 * manages instances based on chunk lifecycle.
 * Uses an instance pool per HISM to recycle instances via UpdateInstanceTransform
 * instead of ClearInstances/AddInstances, eliminating visual flicker during
 * distance-based streaming. Writes to a HISM are held and applied at most once per voxel.Scatter.HISMBatchSeconds, and a
 * HISM whose pool outgrows its live instances is rewritten without it (world modes review G42: each change costs a UE HISM
 * all its instances, pooled ones included). A HISM the viewer left takes no batch: with no live instance left it is
 * cleared (kept, empty), and with a pool outweighing its live instances it is compacted once nothing of it is drawn, by a
 * trim pass after the tick's batches (G303, voxel.Scatter.HISMPoolTrim).
 *
 * A skeletal definition (FScatterDefinition::IsSkeletal, the foliage and bolt plan's D68) is drawn through one
 * UInstancedSkinnedMeshComponent per type and region instead, with the Dynamic Wind transform provider and its tick off,
 * its instances added and removed by id (FSkinnedInstanceSet). With
 * bEnableCollision a hidden collision-only UInstancedStaticMeshComponent per type and region holds a capsule per instance
 * (G149), added and removed with the skinned instances.
 *
 * A static definition that asks for trunk collision (FScatterDefinition::WantsTrunkCollision, G336) meets a pawn as a round
 * trunk: its HISM ignores the Pawn channel and a hidden collision-only UInstancedStaticMeshComponent per type and region
 * (its trunk component) holds a capsule per instance blocking the Pawn channel alone, unwalkable, added with the chunk's
 * instances and removed with their release (FTrunkCapsuleSet). voxel.Scatter.TrunkCollision 0 ignores the setting.
 *
 * Every definition's assets (the mesh, and for a skeletal one the assembly parts it references; the override materials; a
 * billboard's texture and material) are loaded ahead asynchronously as the definitions load (PreloadDefinition), and a
 * type's queued instances wait in the add queue until they are in (IsDefinitionLoaded): a type's first component never
 * loads them on the game thread (D68 for the skeletal definitions, G287 for the static ones; voxel.Scatter.PreloadAssets 0
 * loads a static definition's with its first HISM, as before G287).
 *
 * Key responsibilities:
 * - Create and configure HISM components per scatter type
 * - Add instances from scatter spawn points (recycling pooled instances first)
 * - Release instances back to pool when chunks unload (zero-scale, no HISM removal)
 * - Track instance indices per chunk for proper pool management
 *
 * Thread Safety: Must be accessed from game thread only.
 *
 * @see UVoxelScatterManager
 * @see UHierarchicalInstancedStaticMeshComponent
 */
UCLASS()
class VOXELSCATTER_API UVoxelScatterRenderer : public UObject
{
	GENERATED_BODY()

public:
	UVoxelScatterRenderer();

	/**
	 * The component tag every component of the scatter that a trace could meet carries (the HISMs, the collision capsules
	 * and the trunk capsules; the skinned instances' own component carries it too, though it is made with no collision, its
	 * capsules being the collision component's): a query that wants the ground alone, not what stands on it (a tree,
	 * a rock), skips a component with this tag (FVCTerrainQueryHelper::IsSpawnGround, G480). A structure's instanced
	 * floor (a dungeon's tiles, a POI's pad) does not carry it.
	 *
	 * @return The tag's name, VoxelScatter
	 */
	static FName GetScatterComponentTag();

	// ==================== Lifecycle ====================

	/**
	 * Initialize the scatter renderer.
	 *
	 * @param Manager The scatter manager that owns this renderer
	 * @param World World to spawn HISM components in
	 */
	void Initialize(UVoxelScatterManager* Manager, UWorld* World);

	/**
	 * Shutdown and cleanup all HISM components.
	 */
	void Shutdown();

	/**
	 * Check if renderer is initialized.
	 */
	bool IsInitialized() const { return bIsInitialized; }

	/**
	 * Per-frame tick to process deferred rebuilds.
	 * Call this once per frame to flush pending scatter type rebuilds.
	 * Rebuilds are deferred while the viewer is moving to prevent flicker.
	 *
	 * @param ViewerPosition Current viewer position
	 * @param DeltaTime Time since last tick
	 */
	void Tick(const FVector& ViewerPosition, float DeltaTime);

	// ==================== Instance Management ====================

	/**
	 * Update instances for a chunk.
	 *
	 * Adds instances to HISM components based on scatter spawn points.
	 * Removes any existing instances for this chunk first.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param ScatterData Scatter data with spawn points
	 */
	void UpdateChunkInstances(const FIntVector& ChunkCoord, const FChunkScatterData& ScatterData);

	/**
	 * Add supplemental scatter instances to existing chunk HISMs.
	 * Only adds instances for NEW scatter types in the data — does not
	 * clear or rebuild existing instances. Used by distance-based streaming
	 * to avoid the blink caused by full HISM rebuild.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param NewScatterData Scatter data containing only the new spawn points to add
	 */
	void AddSupplementalInstances(const FIntVector& ChunkCoord, const FChunkScatterData& NewScatterData);

	/**
	 * Replace all instances for one scatter type in one chunk with the given transforms.
	 * Releases the chunk+type's current instances back to the pool immediately (zero-scale),
	 * drops any queued adds for the pair, and queues the new transforms for budget-limited
	 * re-add via FlushPendingInstanceAdds — which runs every Tick, unlike full-type rebuilds
	 * that wait for a stationary viewer and a quiet generation pipeline.
	 * Used by edit-driven scatter clearing so removals render immediately during play.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param ScatterTypeID Scatter type to replace instances for
	 * @param Transforms Remaining instance transforms (empty = release only)
	 */
	void UpdateChunkTypeInstances(const FIntVector& ChunkCoord, int32 ScatterTypeID, TArray<FTransform> Transforms);

	/**
	 * Remove all instances for a chunk.
	 *
	 * Called when a chunk is unloaded.
	 *
	 * @param ChunkCoord Chunk coordinate
	 */
	void RemoveChunkInstances(const FIntVector& ChunkCoord);

	/**
	 * Release instances for a specific scatter type from a chunk back to the pool.
	 * Instances are zero-scaled (hidden) and added to the free list, and adds still queued for the pair are dropped
	 * (flushed later, they would belong to a type the chunk no longer tracks, which RemoveChunkInstances never releases;
	 * world modes review G30).
	 * Batched (voxel.Scatter.HISMBatchSeconds > 0), each instance is zero-scaled where it stands, an in-place change that does
	 * not rebuild the HISM's cluster tree, at the HISM's next batch; the free list and chunk tracking change at once.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param ScatterTypeID Scatter type ID to release
	 */
	void ReleaseChunkScatterType(const FIntVector& ChunkCoord, int32 ScatterTypeID);

	/**
	 * Clear all instances from all HISM components.
	 */
	void ClearAllInstances();

	/**
	 * Apply every HISM write held for a batch now (world modes review G42). Tick applies a HISM's writes at most once per
	 * voxel.Scatter.HISMBatchSeconds and not while its cluster tree builds; the instance bookkeeping (pools, chunk indices,
	 * GetChunkInstanceCount) never waits. For callers that read the HISMs' instances directly.
	 */
	void FlushHISMWrites();

	/** HISM write batches applied since Initialize (each one HISM's held writes), for tests and the bench. */
	int64 GetTotalHISMWriteBatches() const { return TotalHISMWriteBatches; }

	/** Writes held for HISMs right now (instances to place, release or add), for tests and the bench. */
	int32 GetPendingHISMWriteCount() const;

	/** @return The (chunk, type) instance adds still queued for the per-frame add budget */
	int32 GetPendingInstanceAddCount() const { return PendingInstanceAdds.Num(); }

	/** HISMs rewritten without their pooled instances since Initialize (voxel.Scatter.HISMCompactMinPooled), for tests and the bench. */
	int64 GetTotalHISMCompactions() const { return TotalHISMCompactions; }

	/**
	 * HISM batches that were due in a tick and waited for a later one, the tick's write budget spent (G281,
	 * voxel.Scatter.HISMWriteBudgetMs; a batch waiting two ticks counts twice).
	 *
	 * @return The batches left so far
	 */
	int64 GetTotalHISMBatchesLeft() const { return TotalHISMBatchesLeft; }

	/**
	 * Tree builds the HISM writes started since Initialize (G292): with voxel.Scatter.HISMWritePath 1 one for each batch that
	 * placed or added instances and each compaction that left any; with 0 none is counted (each of a batch's placements may
	 * start one, the later ones throwing it away).
	 *
	 * @return The tree builds started
	 */
	int64 GetTotalHISMTreeBuilds() const { return TotalHISMTreeBuilds; }

	/**
	 * What a write that starts a HISM's tree build costs the game thread per instance the HISM holds, as measured on the
	 * writes so far (G292: the build's set-up copies every instance); the write budget estimates a batch with it.
	 *
	 * @return Nanoseconds per instance
	 */
	double GetEstimatedWriteNsPerInstance() const { return EstimatedWriteNsPerInstance; }

	/**
	 * Set the write estimate (GetEstimatedWriteNsPerInstance), for tests; the writes measured from then on move it again
	 * (those of HISMs of 1,000 instances or more).
	 *
	 * @param Ns Nanoseconds per instance
	 */
	void SetEstimatedWriteNsPerInstance(double Ns) { EstimatedWriteNsPerInstance = Ns; }

	/** @return Whether a HISM's writes go the G292 way (voxel.Scatter.HISMWritePath 1): one tree build a batch, writes budgeted by their estimated cost */
	static bool IsUsingG292WritePath();

	/**
	 * Whether the HISMs' pools are trimmed (G303, voxel.Scatter.HISMPoolTrim 1; off with voxel.Scatter.HISMCompactMinPooled 0
	 * as well): a HISM with no live instance left is cleared, and one whose pool outweighs its live instances and takes no
	 * batch is compacted once nothing of it is drawn.
	 *
	 * @return The cvar's setting
	 */
	static bool IsTrimmingHISMPools();

	/** @return HISMs cleared since Initialize because no live instance was left in them (G303), by their batch or the trim pass */
	int64 GetTotalHISMClears() const { return TotalHISMClears; }

	/** @return HISMs the trim pass compacted since Initialize (G303; also counted in GetTotalHISMCompactions) */
	int64 GetTotalHISMTrimCompactions() const { return TotalHISMTrimCompactions; }

	/** @return HISMs whose pool grew since the trim pass last looked at them (G303), for tests and the stats */
	int32 GetTrimCandidateCount() const { return TrimCandidates.Num(); }

	/**
	 * Whether a tick's instance adds, HISM writes and trim pass share one allowance (G309, voxel.Scatter.FlushAllowance 1):
	 * voxel.Scatter.HISMWriteBudgetMs from the tick's start, the adds first and the writes in what is left (the writes first
	 * after a tick that left them all waiting), the tick's first piece of work always done, so a tick is the allowance and
	 * one piece; 0 = the adds by their instance count alone and the writes and the trim within their own budget after them
	 * (before G309).
	 *
	 * @return The cvar's setting
	 */
	static bool IsUsingFlushAllowance();

	/**
	 * Whether a batch of releases alone on a HISM no viewer sees (every viewer beyond its type's CullDistance from its
	 * bounds) waits until the HISM is emptied (then cleared whole), a placement joins it, a viewer comes within the cull
	 * distance or the trim pass compacts it (G309, voxel.Scatter.HoldUnseenReleases 1, with the flush allowance on).
	 *
	 * @return Whether held
	 */
	static bool IsHoldingUnseenReleases();

	/** @return Release batches that waited because no viewer saw their HISM, counted once a tick each (G309) */
	int64 GetTotalUnseenReleasesHeld() const { return TotalUnseenReleasesHeld; }

	/** @return Ticks whose instance adds the shared allowance cut short (G309) */
	int64 GetTotalAddTicksCut() const { return TotalAddTicksCut; }

	/** What the last Tick did and what each of its parts took (G309), for the stream probe and the tests */
	struct FTickStats
	{
		float AddsMs = 0.0f;              // FlushPendingInstanceAdds: queued instances into held writes (or skinned components)
		float WritesMs = 0.0f;            // ApplyPendingHISMWrites' batches
		float TrimMs = 0.0f;              // its trim pass (TrimHISMPools, G303)
		int32 InstancesQueued = 0;        // instances the adds took from the queue
		int32 AddEntries = 0;             // queued (chunk, type) entries the adds took instances from
		int32 HISMsMade = 0;              // HISM components the adds created
		int32 Batches = 0;                // batches written (emptied HISMs cleared and compactions included)
		int32 ReleaseBatches = 0;         // of them, batches of releases alone (zero scales, no placement, no new instance)
		int32 BatchesLeft = 0;            // due batches left for a later tick
		int32 UnseenReleasesHeld = 0;     // release batches held because no viewer sees their HISM (G309)
		bool bAddsCut = false;            // whether the shared allowance left queued adds that were ready (G309)
		bool bWritesFirst = false;        // whether the writes went before the adds (the last tick left them all waiting)
		float NearestPlacedDistance = -1.0f; // the nearest a viewer came to a HISM written with placements (-1: none this tick)
	};

	/** @return What the last Tick did (G309) */
	const FTickStats& GetLastTickStats() const { return LastTickStats; }

	/** @return HISMs whose held writes place or add an instance (G309: the scatter is drawn once none is left and no add waits) */
	int32 GetHeldPlacementHISMCount() const;

	/** @return The instances the queued adds hold (G309) */
	int32 GetPendingInstanceAddInstanceCount() const;

	// ==================== HISM Management ====================

	/**
	 * Get or create the HISM component of a scatter type in a render region (WM-BP7: located at the region's origin).
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param Region Render region (FVoxelRenderRegions; (0, 0, 0) when the world is not split)
	 * @return HISM component or nullptr if scatter type has no mesh
	 */
	UHierarchicalInstancedStaticMeshComponent* GetOrCreateHISM(int32 ScatterTypeID, const FIntVector& Region = FIntVector::ZeroValue);

	/**
	 * The render regions instances are kept in (FVoxelRenderRegions::FromConfig; the manager sets them before Initialize).
	 *
	 * @param InRegions The regions
	 */
	void SetRenderRegions(const FVoxelRenderRegions& InRegions) { Regions = InRegions; }

	/** The render regions instances are kept in. */
	const FVoxelRenderRegions& GetRenderRegions() const { return Regions; }

	/**
	 * The dense types' regions (D198; the manager sets them before Initialize from the world configuration's
	 * ScatterDenseRegionChunks and ScatterDenseMinPerChunk, voxel.Scatter.DenseRegionChunks and DenseMinPerChunk overriding
	 * them once set). Without a call no type is dense.
	 *
	 * @param InRegionChunks Chunks along the edge of a dense type's regions; 0 = no type is dense
	 * @param InMinPerChunk A type's instances a chunk at most (Density times a chunk's surface points) that make it dense
	 */
	void SetDenseTypeRegions(int32 InRegionChunks, float InMinPerChunk) { DenseRegionChunksSetting = InRegionChunks; DenseMinPerChunk = InMinPerChunk; }

	/** @return Chunks along the edge of the dense types' regions (0 = no type is dense), as Initialize took them */
	int32 GetDenseRegionChunks() const { return DenseRegions.RegionChunks; }

	/**
	 * The regions a scatter type's HISMs are kept in: the render regions (GetRenderRegions), or for a dense type regions of
	 * the dense types' chunks (SetDenseTypeRegions; G292, D198, 2 chunks by default: a dense type's HISM holds fewer
	 * instances, so each of its writes copies fewer). A type is dense when its definition is static and its density over a
	 * chunk's surface points is at least the dense threshold; decided the first time the type is asked for, then kept for
	 * the session (its HISMs' keys depend on it). Skeletal definitions keep the render regions.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @return Its regions
	 */
	const FVoxelRenderRegions& GetTypeRegions(int32 ScatterTypeID) const;

	/** @return The types decided dense so far (GetTypeRegions) */
	TArray<int32> GetDenseTypes() const;

	/**
	 * Every HISM of a scatter type, by region.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param OutHISMs Region and component pairs
	 */
	void GetTypeHISMs(int32 ScatterTypeID, TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>>& OutHISMs) const;

	/**
	 * Get number of active HISM components.
	 */
	int32 GetHISMCount() const { return HISMComponents.Num(); }

	// ==================== Assets Loaded Ahead (D68, G287) ====================

	/**
	 * Start loading a definition's assets asynchronously (GatherDefinitionAssets), so its first component never loads them
	 * on the game thread. The manager calls it for every definition as the definitions load (Initialize, and
	 * AddScatterDefinition, also when it replaces one). Left alone: a definition already requested for the same assets, and
	 * a static one with voxel.Scatter.PreloadAssets 0 (its first HISM loads them, as before G287).
	 *
	 * @param Definition The definition
	 */
	void PreloadDefinition(const FScatterDefinition& Definition);

	/**
	 * Whether a definition's assets are loaded (its queued instances wait in the add queue until they are). Requests the
	 * load when nothing has. A static definition with voxel.Scatter.PreloadAssets 0 is always loaded; a load that failed
	 * counts as done (the component's make reports the missing asset and the type's instances are dropped, as before).
	 *
	 * @param Definition The definition
	 * @return True when its components can be made now
	 */
	bool IsDefinitionLoaded(const FScatterDefinition& Definition);

	/**
	 * Whether a load was requested for a definition (PreloadDefinition), for tests.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @return True once requested
	 */
	bool IsDefinitionLoadRequested(int32 ScatterTypeID) const { return DefinitionLoads.Contains(ScatterTypeID); }

	/** Block until every requested definition load has finished, stalled ones started, for tests and tools (the scatter itself never waits). */
	void WaitForDefinitionLoads();

	/** @return The definition loads requested and not finished yet */
	int32 GetPendingDefinitionLoadCount() const;

	/** Times an add queue entry waited a tick for its definition's assets (each entry each tick), for tests and the stats. */
	int64 GetTotalDefinitionLoadWaits() const { return TotalDefinitionLoadWaits; }

	/**
	 * Start the loads requested from now on stalled, held until this is called with false (which starts them), for tests:
	 * a type whose assets are not in yet, made on demand with assets that are always resident.
	 *
	 * @param bStalled Hold the loads requested from now on
	 */
	void SetDefinitionLoadsStalled(bool bStalled);

	/**
	 * The assets a definition loads ahead: its mesh (the skeletal mesh for a skeletal one; for a billboard its texture and
	 * the billboard material instead), and its override materials. A mesh's own materials and textures, and a skeletal
	 * mesh's assembly parts, are its references and load with it.
	 *
	 * @param Definition The definition
	 * @param OutPaths The assets' paths, emptied first
	 */
	static void GatherDefinitionAssets(const FScatterDefinition& Definition, TArray<FSoftObjectPath>& OutPaths);

	/** @return Whether static definitions' assets load ahead (voxel.Scatter.PreloadAssets, G287) */
	static bool IsPreloadingStaticAssets();

	// ==================== Skeletal Definitions (the foliage and bolt plan's D68) ====================

	/**
	 * Get or create the skinned component of a skeletal definition in a render region (at the region's origin). Never loads
	 * the mesh: null until IsDefinitionLoaded.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param Region Render region
	 * @return The component, or null (not a skeletal definition, not loaded yet, no mesh)
	 */
	UInstancedSkinnedMeshComponent* GetOrCreateSkinnedComponent(int32 ScatterTypeID, const FIntVector& Region = FIntVector::ZeroValue);

	/**
	 * Every skinned component of a scatter type, by region.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param OutComponents Region and component pairs
	 */
	void GetTypeSkinnedComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedSkinnedMeshComponent*>>& OutComponents) const;

	/** Skinned components made (skeletal definitions, one per type and region). */
	int32 GetSkinnedComponentCount() const { return SkinnedComponents.Num(); }

	/** Instances in skinned components. */
	int32 GetSkinnedInstanceCount() const;

	/**
	 * Every collision component of a skeletal scatter type (bEnableCollision, G149), by region.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param OutComponents Region and component pairs
	 */
	void GetTypeCollisionComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>>& OutComponents) const;

	/** Collision components made (skeletal definitions with bEnableCollision, one per type and region). */
	int32 GetCollisionComponentCount() const { return CollisionComponents.Num(); }

	/** Capsules in collision components (one per skinned instance of a definition with bEnableCollision). */
	int32 GetSkinnedCollisionCount() const;

	/**
	 * Whether a definition's instances meet a pawn as trunk capsules (G336): it asks for it
	 * (FScatterDefinition::WantsTrunkCollision) and voxel.Scatter.TrunkCollision was on when this renderer initialized.
	 *
	 * @param Definition The definition
	 * @return Whether its HISMs ignore the Pawn channel and its instances get trunk capsules
	 */
	bool UsesTrunkCollision(const FScatterDefinition& Definition) const;

	/**
	 * Every trunk component of a static scatter type (G336), by region.
	 *
	 * @param ScatterTypeID Scatter type ID
	 * @param OutComponents Region and component pairs
	 */
	void GetTypeTrunkComponents(int32 ScatterTypeID, TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>>& OutComponents) const;

	/** @return Trunk components made (static definitions using trunk collision, one per type and region; G336) */
	int32 GetTrunkComponentCount() const { return TrunkComponents.Num(); }

	/** @return Trunk capsules live (one per instance of a static definition using trunk collision; G336) */
	int32 GetTrunkCapsuleCount() const;

	/**
	 * A chunk's trunk capsules of a type (G336): the capsules its instances added and its releases have not removed.
	 *
	 * @param ChunkCoord The chunk
	 * @param ScatterTypeID Scatter type ID
	 * @return The capsules
	 */
	int32 GetChunkTrunkCapsuleCount(const FIntVector& ChunkCoord, int32 ScatterTypeID) const;

	/**
	 * A static definition's trunk capsule at instance scale 1 (G336): its TrunkCollisionRadius and TrunkCollisionHeight, a
	 * zero one from the mesh's bounds as a skeletal definition's (GetSkeletalCollisionCapsule's rule: the radius a fifth of
	 * the smaller horizontal half extent, the height the bounds' top above the base), the radius at most half the height.
	 *
	 * @param Definition The definition
	 * @param Mesh Its static mesh (loaded), for the bounds; null = the fields alone
	 * @return X the radius, Y the height (cm); zero when there is none to make
	 */
	static FVector2D GetTrunkCollisionCapsule(const FScatterDefinition& Definition, const UStaticMesh* Mesh);

	/** @return Trunk capsules added and removed this session, and the seconds their adds and removals took (G336) */
	int64 GetTotalTrunkCapsulesAdded() const { return TotalTrunkCapsulesAdded; }
	int64 GetTotalTrunkCapsulesRemoved() const { return TotalTrunkCapsulesRemoved; }
	double GetTrunkCapsuleSeconds() const { return TrunkCapsuleSeconds; }

	/**
	 * A skeletal definition's collision capsule at instance scale 1 (G149): its SkeletalCollisionRadius and
	 * SkeletalCollisionHeight, a zero one from the mesh's bounds (the radius a fifth of the smaller horizontal half extent,
	 * the height the bounds' top above the base), the radius at most half the height.
	 *
	 * @param Definition The definition
	 * @param Mesh Its skeletal mesh (loaded), for the bounds; null = the fields alone
	 * @return X the radius, Y the height (cm); zero when there is none to make
	 */
	static FVector2D GetSkeletalCollisionCapsule(const FScatterDefinition& Definition, const USkeletalMesh* Mesh);

	/**
	 * A skinned instance's capsule transform (G149): the unit capsule (radius 50, height 100, base at its origin) scaled
	 * to the capsule, then the instance's transform.
	 *
	 * @param Capsule X the radius, Y the height (GetSkeletalCollisionCapsule)
	 * @param Instance The instance's transform
	 * @return The capsule's transform, in the instance's space
	 */
	static FTransform MakeSkinnedCollisionTransform(const FVector2D& Capsule, const FTransform& Instance);

	/**
	 * The transform provider class a skeletal definition's components animate with: the engine's Dynamic Wind plugin's
	 * UDynamicWindData, found by name (VoxelWorlds takes no dependency on the experimental plugin).
	 *
	 * @return The class; null when the plugin is not loaded (the plants are drawn at rest)
	 */
	static UClass* GetSkinnedTransformProviderClass();

	/**
	 * Get total instance count across all HISMs.
	 */
	int32 GetTotalInstanceCount() const;

	/** Instances placed into HISMs since Initialize (recycled or new), for the streaming bench. */
	int64 GetTotalInstancesAdded() const { return TotalInstancesAdded; }

	/** Instances released to the pools since Initialize (zero-scaled), for the streaming bench. */
	int64 GetTotalInstancesRemoved() const { return TotalInstancesRemoved; }

	/**
	 * The HISMs by size, for voxel.Scatter.Stats (world modes review G42): per type its HISMs, instances and pooled
	 * (zero-scaled) instances, and the largest HISMs.
	 *
	 * @param TopN How many of the largest HISMs to list
	 * @return One line per type and per listed HISM
	 */
	FString GetHISMBreakdown(int32 TopN = 10) const;

	/**
	 * Get approximate total memory usage of HISM instances in bytes.
	 */
	int64 GetTotalMemoryUsage() const;

	// ==================== Queries ====================

	/**
	 * Nearest active (non-hidden) instance of a scatter type within Radius of Location.
	 * @param ScatterTypeID  The scatter type whose HISM is searched.
	 * @param Location       World query point.
	 * @param Radius         Search radius (world units).
	 * @param OutIndex       Instance index in the type's HISM.
	 * @param OutTransform   Instance world transform.
	 * @return True when an instance was found.
	 */
	bool FindNearestInstance(int32 ScatterTypeID, const FVector& Location, float Radius, int32& OutIndex, FTransform& OutTransform) const;

	/**
	 * Instances a chunk holds: those in its HISMs plus those still queued for the per-frame add budget. A chunk's
	 * scatter renders once when this equals its cached spawn point count (world modes review G30). O(types + queued adds).
	 * @param ChunkCoord    The chunk.
	 * @param ScatterTypeID One scatter type, or INDEX_NONE for every type.
	 * @return Its instance count.
	 */
	int32 GetChunkInstanceCount(const FIntVector& ChunkCoord, int32 ScatterTypeID = INDEX_NONE) const;

	/**
	 * A chunk's instances of a static scatter type as its HISM holds them, the held writes applied: what the chunk's indices
	 * address (G303: kept right through compactions and clears). Queued adds are not included.
	 *
	 * @param ChunkCoord The chunk
	 * @param ScatterTypeID The scatter type
	 * @param OutTransforms World transforms, in the chunk's index order; emptied first
	 * @return False when the chunk holds no instance of the type in a HISM
	 */
	bool GetChunkInstanceTransforms(const FIntVector& ChunkCoord, int32 ScatterTypeID, TArray<FTransform>& OutTransforms) const;

	/**
	 * The scatter types the renderer tracks for a chunk (the types RemoveChunkInstances releases on unload).
	 * @param ChunkCoord The chunk.
	 * @return Its types; empty when it has none.
	 */
	TArray<int32> GetChunkScatterTypes(const FIntVector& ChunkCoord) const;

	/**
	 * The dynamic material instances made for definitions with bDynamicMaterials (one per override slot, shared by the
	 * definition's components in every region); the scatter manager publishes them.
	 *
	 * @param OutMaterials Appended with one entry per definition slot
	 */
	void GetDynamicMaterials(TArray<struct FVoxelScatterDynamicMaterial>& OutMaterials) const;

	// ==================== Visibility ====================

	// ==================== Debug ====================

	/**
	 * Get debug statistics string.
	 */
	FString GetDebugStats() const;

protected:
	// ==================== Internal Methods ====================

	/**
	 * Create HISM component for a scatter definition, located at a render region's origin.
	 */
	UHierarchicalInstancedStaticMeshComponent* CreateHISMComponent(const FScatterDefinition& Definition, const FIntVector& Region);

	/**
	 * Configure HISM component from scatter definition.
	 */
	void ConfigureHISMComponent(UHierarchicalInstancedStaticMeshComponent* HISM, const FScatterDefinition& Definition);

	/**
	 * A definition's override materials on a component of it (a HISM or a skinned component): each slot's loaded override,
	 * through the definition's dynamic instance with bDynamicMaterials.
	 */
	void ApplyOverrideMaterials(UMeshComponent* Component, const FScatterDefinition& Definition);

	/**
	 * Create a skeletal definition's skinned component in a region, its mesh loaded (IsDefinitionLoaded): at the region's
	 * origin, the definition's fade and cull, shadows and materials, the transform provider, no tick, no collision of its own
	 * (a definition with bEnableCollision collides through its collision component, G149).
	 */
	UInstancedSkinnedMeshComponent* CreateSkinnedComponent(const FScatterDefinition& Definition, const FIntVector& Region);

	/**
	 * Get or create a skeletal definition's collision component in a region (G149): a UInstancedStaticMeshComponent of the
	 * unit capsule (GetCollisionCapsuleMesh) at the region's origin, hidden (never in the render scene), blocking every
	 * channel as a static definition's HISM does, no tick, no navigation.
	 *
	 * @param Definition The definition (bEnableCollision)
	 * @param Region Render region
	 * @return The component; null when the capsule mesh could not be made
	 */
	UInstancedStaticMeshComponent* GetOrCreateCollisionComponent(const FScatterDefinition& Definition, const FIntVector& Region);

	/** The unit capsule every collision component instances (radius 50, height 100, base at the origin), made once. */
	UStaticMesh* GetCollisionCapsuleMesh();

	/**
	 * A hidden collision-only component of the unit capsule at a region's origin (G149, G336): never in the render scene, no
	 * tick, no navigation, static; the caller sets what it blocks.
	 *
	 * @param Name The component's name (made unique in the container)
	 * @param Origin The component's place: its region's origin (the capsules are local to it)
	 * @return The component, not registered (the caller sets its collision and registers it); null when the capsule mesh
	 *         could not be made
	 */
	UInstancedStaticMeshComponent* CreateCapsuleComponent(const FName& Name, const FVector& Origin);

	/**
	 * Get or create a static definition's trunk component in a region (G336): a capsule component that blocks the Pawn
	 * channel alone and that no pawn can stand on (its walkable slope unwalkable).
	 *
	 * @param Definition The definition (UsesTrunkCollision)
	 * @param Region The type's region (GetTypeRegions)
	 * @return The component; null when the capsule mesh could not be made
	 */
	UInstancedStaticMeshComponent* GetOrCreateTrunkComponent(const FScatterDefinition& Definition, const FIntVector& Region);

	/**
	 * Add trunk capsules for a chunk's instances of a static definition (G336), in the type's region's trunk component.
	 *
	 * @param Definition The definition (UsesTrunkCollision)
	 * @param Key The definition and region
	 * @param Mesh The definition's mesh (the HISM's), for a capsule size taken from its bounds
	 * @param ChunkCoord The chunk
	 * @param Transforms The instances' world transforms
	 */
	void AddTrunkCapsules(const FScatterDefinition& Definition, const FVoxelScatterHISMKey& Key, const UStaticMesh* Mesh,
		const FIntVector& ChunkCoord, TConstArrayView<FTransform> Transforms);

	/**
	 * Remove a chunk's trunk capsules of a type (G336): with its instances' release (an unload, the distance cleanup, an edit,
	 * an exclusion volume, a harvest).
	 *
	 * @param Key The definition and region
	 * @param ChunkCoord The chunk
	 * @return The capsules removed
	 */
	int32 RemoveTrunkCapsules(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord);

	/**
	 * Add a chunk's instances of a skeletal definition to its region's component (world transforms, stored local to it), and
	 * with bEnableCollision their capsules to its region's collision component (G149).
	 *
	 * @param Key The definition and region
	 * @param ChunkCoord The chunk
	 * @param Transforms World transforms
	 * @return False when the component could not be made (the instances are dropped)
	 */
	bool AddSkinnedInstances(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord, TConstArrayView<FTransform> Transforms);

	/**
	 * Remove a chunk's instances of a skeletal definition from its region's component, and their capsules from its collision
	 * component.
	 *
	 * @param Key The definition and region
	 * @param ChunkCoord The chunk
	 * @return The instances removed
	 */
	int32 RemoveSkinnedInstances(const FVoxelScatterHISMKey& Key, const FIntVector& ChunkCoord);

	/**
	 * A definition's dynamic material instance for a slot (bDynamicMaterials): made from the slot's override material the
	 * first time a component asks, then the same one for every region; the manager's OnDynamicMaterialCreated fires once.
	 *
	 * @param Definition The definition
	 * @param Slot The material slot
	 * @param Parent The slot's override material (loaded)
	 * @return The instance; null when it could not be made
	 */
	UMaterialInstanceDynamic* GetOrCreateDynamicMaterial(const FScatterDefinition& Definition, int32 Slot, UMaterialInterface* Parent);

	/** Drop every dynamic material instance, firing the manager's OnDynamicMaterialReleased for each (Shutdown). */
	void ReleaseDynamicMaterials();

protected:
	// ==================== Components ====================

	/** Container actor for HISM components */
	UPROPERTY()
	TObjectPtr<AActor> ContainerActor;

	/** HISM components per scatter type and render region (WM-BP7) */
	TMap<FVoxelScatterHISMKey, TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> HISMComponents;

	/** Every HISM component (keeps HISMComponents' values referenced for the garbage collector) */
	UPROPERTY()
	TArray<TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> AllHISMComponents;

	/** The render regions (SetRenderRegions); one at the world origin unless a planet splits them */
	FVoxelRenderRegions Regions;

	/** The dense types' region edge in chunks (SetDenseTypeRegions; 0 = no type is dense), taken by Initialize */
	int32 DenseRegionChunksSetting = 0;

	/** A type's instances a chunk at most that make it dense (SetDenseTypeRegions) */
	float DenseMinPerChunk = 256.0f;

	/** The dense types' regions (DenseRegionChunksSetting at Initialize; RegionChunks 0 = no type is dense, G292, D198) */
	FVoxelRenderRegions DenseRegions;

	/** Whether each type asked for is dense (GetTypeRegions), decided once a session */
	mutable TMap<int32, bool> DenseTypeDecisions;

	/** Skinned components per skeletal scatter type and region (the foliage and bolt plan's D68) */
	TMap<FVoxelScatterHISMKey, TObjectPtr<UInstancedSkinnedMeshComponent>> SkinnedComponents;

	/** Every skinned component (keeps SkinnedComponents' values referenced for the garbage collector) */
	UPROPERTY()
	TArray<TObjectPtr<UInstancedSkinnedMeshComponent>> AllSkinnedComponents;

	/** The instances of each skinned component, by chunk */
	TMap<FVoxelScatterHISMKey, FSkinnedInstanceSet> SkinnedInstances;

	/** Collision components per skeletal scatter type with bEnableCollision and region (G149) */
	TMap<FVoxelScatterHISMKey, TObjectPtr<UInstancedStaticMeshComponent>> CollisionComponents;

	/** Every collision component (keeps CollisionComponents' values referenced for the garbage collector) */
	UPROPERTY()
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> AllCollisionComponents;

	/** The unit capsule the collision components instance (GetCollisionCapsuleMesh) */
	UPROPERTY()
	TObjectPtr<UStaticMesh> CollisionCapsuleMesh;

	/** Trunk components per static scatter type using trunk collision and region (G336) */
	TMap<FVoxelScatterHISMKey, TObjectPtr<UInstancedStaticMeshComponent>> TrunkComponents;

	/** Every trunk component (keeps TrunkComponents' values referenced for the garbage collector) */
	UPROPERTY()
	TArray<TObjectPtr<UInstancedStaticMeshComponent>> AllTrunkComponents;

	/** The capsules of each trunk component, by chunk (G336) */
	TMap<FVoxelScatterHISMKey, FTrunkCapsuleSet> TrunkCapsules;

	/** The static definitions warned of once that no trunk capsule could be made for them (G336) */
	TSet<int32> TrunkWarnings;

	/** voxel.Scatter.TrunkCollision when this renderer initialized: a definition's bTrunkCollision applies (G336) */
	bool bTrunkCollisionOn = true;

	/** Trunk capsules added and removed this session, and the seconds their adds and removals took (G336) */
	int64 TotalTrunkCapsulesAdded = 0;
	int64 TotalTrunkCapsulesRemoved = 0;
	double TrunkCapsuleSeconds = 0.0;

	/**
	 * A definition's asynchronous load (PreloadDefinition): the assets it is for, the handle keeping them loaded for the
	 * world, when (the world's seconds) it was asked for and seen done (-1 until then; looked at every tick while loads are
	 * pending), and how many ticks the type's instances waited for it
	 */
	struct FDefinitionLoad
	{
		TArray<FSoftObjectPath> Paths;
		TSharedPtr<FStreamableHandle> Handle;
		double RequestedAt = 0.0;
		double LoadedAt = -1.0;
		/** Ticks in which some of the type's queued instances waited for the load */
		int32 HeldTicks = 0;
	};

	/** The definitions' loads, by ScatterID */
	TMap<int32, FDefinitionLoad> DefinitionLoads;

	/** Loads requested start stalled (SetDefinitionLoadsStalled, tests) */
	bool bStallDefinitionLoads = false;

	/** Add queue waits for a definition's assets (GetTotalDefinitionLoadWaits) */
	int64 TotalDefinitionLoadWaits = 0;

	/** Whether a definition's assets load ahead: a skeletal one's always, a static one's with voxel.Scatter.PreloadAssets */
	static bool IsLoadedAhead(const FScatterDefinition& Definition);

	/** A definition's load for the log: when it was asked for and in, the ticks its instances were held, or how its assets load */
	FString DescribeDefinitionLoad(int32 ScatterTypeID) const;

	/** The types whose first component (HISM or skinned) was logged at Log since the renderer started (G327) */
	TSet<int32> FirstComponentLogged;

	/**
	 * Whether a new component of this type is the type's first since the renderer started: its line is then written at
	 * Log (the type's first use, G287), every other region's at Verbose (G327). Notes the type.
	 * @param ScatterTypeID The component's type
	 * @return True for the type's first component
	 */
	bool NoteFirstComponent(int32 ScatterTypeID);

	/** Loads requested and not yet seen done (UpdateDefinitionLoads stamps them; 0 skips its walk) */
	int32 DefinitionLoadsInFlight = 0;

	/** Stamp the loads that finished since the last tick with the world's time (each tick while any is in flight) */
	void UpdateDefinitionLoads();

	/** The streamable manager the loads go through (made at Initialize) */
	TSharedPtr<FStreamableManager> Streamable;

	/** Skeletal definitions already warned about (collision asked, a mesh that did not load), by ScatterID */
	TSet<int32> SkeletalWarnings;

	/** One definition slot's dynamic material instance (bDynamicMaterials) */
	struct FDynamicMaterialSlot
	{
		int32 ScatterID = 0;
		int32 Slot = 0;
		FString DefinitionName;
		TObjectPtr<UMaterialInstanceDynamic> Material;
	};

	/** The dynamic material instances made, in the order made */
	TArray<FDynamicMaterialSlot> DynamicMaterialSlots;

	/** The same instances, referenced for the garbage collector */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialInstanceDynamic>> AllDynamicMaterials;

	// ==================== Instance Tracking ====================

	/**
	 * Track which scatter types have instances from each chunk.
	 * Structure: ChunkCoord -> Set of ScatterTypeIDs
	 * Works alongside InstancePools which tracks individual instance indices.
	 */
	TMap<FIntVector, TSet<int32>> ChunkScatterTypes;

	/**
	 * Per-HISM instance pool. Tracks free (zero-scaled) and active
	 * instance indices to enable recycling without structural HISM changes.
	 * Keyed by scatter type and region, matching HISMComponents.
	 */
	TMap<FVoxelScatterHISMKey, FHISMInstancePool> InstancePools;

	// ==================== Deferred Instance Additions ====================

	/** Pending instance additions queued by UpdateChunkInstances for budget-limited flushing */
	struct FPendingInstanceAdd
	{
		int32 ScatterTypeID;
		FIntVector ChunkCoord;
		TArray<FTransform> Transforms;
	};

	TArray<FPendingInstanceAdd> PendingInstanceAdds;

	/** Maximum instances to add to HISMs per frame (across all scatter types) */
	int32 MaxInstanceAddsPerFrame = 2000;

	/** Flush pending instance additions within the per-frame budget. Called by Tick(). */
	void FlushPendingInstanceAdds();

	// ==================== Batched HISM Writes (world modes review G42) ====================

	/**
	 * One HISM's writes held for a batch. A UE 5.8 HISM keeps its instances in legacy mode: a change that is not in place
	 * rebuilds its whole cluster tree (an O(instances) copy on the game thread; a change during the build throws it away
	 * and starts again), and the rebuilt tree recreates its scene proxy, which registers every instance again with the
	 * distance-field and ray-tracing scenes. Writing each change as it came cost that every frame for every HISM the
	 * streaming touched; held here, a HISM takes its writes at most once per voxel.Scatter.HISMBatchSeconds.
	 */
	struct FPendingHISMWrites
	{
		/** Instance index -> its new transform (local to the HISM): a release (zero scale where it stands) or a recycled placement */
		TMap<int32, FTransform> Updates;
		/** New instances (local to the HISM), indices from the HISM's instance count when they were queued */
		TArray<FTransform> Grows;
		/** Whether a placement (a recycled index's new transform) or a new instance was held here (G309; a later release of it leaves it set) */
		bool bPlaces = false;
	};

	/** Writes held per HISM */
	TMap<FVoxelScatterHISMKey, FPendingHISMWrites> PendingHISMWrites;

	/** When each HISM last took its writes (FPlatformTime::Seconds) */
	TMap<FVoxelScatterHISMKey, double> LastHISMWriteSeconds;

	/** Whether writes are held for batches (voxel.Scatter.HISMBatchSeconds > 0); otherwise every write goes to its HISM at once */
	static bool IsBatchingHISMWrites();

	/**
	 * An instance's transform (local to its HISM) with the write held for it applied.
	 *
	 * @param Key The HISM's key
	 * @param HISM The HISM
	 * @param Index Instance index (a held grow's included)
	 * @param OutLocal Its transform
	 * @return False if the index is not an instance
	 */
	bool GetEffectiveInstanceTransform(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM, int32 Index,
		FTransform& OutLocal) const;

	/**
	 * A HISM's instance count with its held grows.
	 *
	 * @param Key The HISM's key
	 * @param HISM The HISM
	 * @return The count
	 */
	int32 GetEffectiveInstanceCount(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM) const;

	/**
	 * Apply held writes: each HISM whose batch is due (its last batch voxel.Scatter.HISMBatchSeconds ago and its tree not
	 * building, or held for voxel.Scatter.HISMMaxHoldSeconds), or all of them.
	 *
	 * @param bAll Apply every HISM's writes now
	 */
	void ApplyPendingHISMWrites(bool bAll);

	/**
	 * Rewrite a HISM with its live instances only (each chunk's, the held writes applied), dropping its pooled ones and
	 * the writes held for it: one cleared and refilled HISM, after which every change to it costs its live instances
	 * rather than every instance it ever pooled.
	 *
	 * @param Key The HISM's key
	 * @param HISM The HISM
	 * @param Pool Its pool (its chunks' indices are renumbered, its free list emptied)
	 */
	void CompactHISM(const FVoxelScatterHISMKey& Key, UHierarchicalInstancedStaticMeshComponent* HISM, FHISMInstancePool& Pool);

	/**
	 * Clear a HISM no chunk holds an instance of (G303): its instances, held writes and pool dropped. An empty HISM has no
	 * scene proxy, so nothing of it stays in the GPU scene or the distance-field scene; the component is kept for the
	 * viewer's return (cheaper than making it again: no new component, material set-up or registration).
	 *
	 * @param Key The HISM's key
	 * @param HISM The HISM
	 * @param Pool Its pool (no chunk's indices in it)
	 * @param Now FPlatformTime::Seconds, as the HISM's last write
	 */
	void ClearEmptiedHISM(const FVoxelScatterHISMKey& Key, UHierarchicalInstancedStaticMeshComponent* HISM, FHISMInstancePool& Pool, double Now);

	/**
	 * The trim pass (G303), after a tick's batches, at most once per batch interval: of the HISMs whose pool grew
	 * (TrimCandidates) and that hold no write, not building and not written within the interval, each with no live instance
	 * is cleared, and each whose pool is at least MinPooled and outnumbers its live instances is compacted when every viewer
	 * is beyond its type's cull distance (nothing of it drawn); the farthest first, until the write budget is spent, one
	 * compaction a tick (none if a batch compacted), within the budget by the write estimate unless it is the tick's first
	 * costly write.
	 *
	 * @param StartCycles When the tick's writes began (FPlatformTime::Cycles64)
	 * @param BudgetMs The tick's write budget (0 = none)
	 * @param CostlyWritten The tick's writes so far other than clears
	 * @param bCompacted Whether a batch of the tick compacted a HISM
	 * @param MinPooled voxel.Scatter.HISMCompactMinPooled
	 * @param Now FPlatformTime::Seconds
	 * @param Interval The batch interval (voxel.Scatter.HISMBatchSeconds)
	 * @param OutCleared Incremented per HISM cleared
	 * @param OutCompacted Incremented per HISM compacted
	 */
	void TrimHISMPools(uint64 StartCycles, float BudgetMs, int32 CostlyWritten, bool bCompacted, int32 MinPooled, double Now, double Interval,
		int32& OutCleared, int32& OutCompacted);

	/**
	 * Write one HISM's held batch so it starts one tree build, after all its changes (G292). The HISM's own
	 * UpdateInstanceTransform starts a build at the first placement, and every later change of the batch then throws that
	 * build away, which starts another when it lands: two copies of every instance on the game thread for one batch.
	 * In-place changes (a release's zero scale where the instance stands) go through the HISM's own call, which builds
	 * nothing; placements are written through the instanced mesh's call with the HISM's bookkeeping (WriteInstanceUnbuilt);
	 * new instances are added last, which starts the one build (or BuildTreeIfOutdated does, when nothing was added).
	 *
	 * @param HISM The HISM
	 * @param Writes Its held writes
	 * @return Whether a tree build was started
	 */
	bool WriteHISMBatch(UHierarchicalInstancedStaticMeshComponent* HISM, const FPendingHISMWrites& Writes);

	/**
	 * Write an instance's new transform as the HISM's UpdateInstanceTransform does for a change that is not in place (the
	 * tree out of date, the instance's bounds among the unbuilt ones) but without starting the tree build (G292); the
	 * caller starts one after the batch.
	 *
	 * @param HISM The HISM
	 * @param Index Instance index
	 * @param Local Its new transform, local to the HISM
	 */
	static void WriteInstanceUnbuilt(UHierarchicalInstancedStaticMeshComponent* HISM, int32 Index, const FTransform& Local);

	/**
	 * Whether a change to an instance is in place by the HISM's own rule (a built instance keeping its location, in a game
	 * world): the HISM takes it without rebuilding its tree.
	 *
	 * @param HISM The HISM
	 * @param Index Instance index
	 * @param Local Its new transform, local to the HISM
	 * @return True when in place
	 */
	static bool IsInPlaceChange(const UHierarchicalInstancedStaticMeshComponent* HISM, int32 Index, const FTransform& Local);

	/** HISM write batches applied (GetTotalHISMWriteBatches) */
	int64 TotalHISMWriteBatches = 0;

	/** HISMs compacted (GetTotalHISMCompactions) */
	int64 TotalHISMCompactions = 0;

	/** Due batches left for a later tick by the write budget (GetTotalHISMBatchesLeft) */
	int64 TotalHISMBatchesLeft = 0;

	/** Tree builds the writes started (GetTotalHISMTreeBuilds, G292) */
	int64 TotalHISMTreeBuilds = 0;

	/** HISMs whose pool grew (a release) and that the trim pass has not looked at since (G303) */
	TSet<FVoxelScatterHISMKey> TrimCandidates;

	/** When the trim pass last ran (FPlatformTime::Seconds) */
	double LastTrimSeconds = 0.0;

	/** Emptied HISMs cleared (GetTotalHISMClears, G303) */
	int64 TotalHISMClears = 0;

	/** HISMs the trim pass compacted (GetTotalHISMTrimCompactions, G303) */
	int64 TotalHISMTrimCompactions = 0;

	/**
	 * A write that starts a tree build, in nanoseconds per instance of its HISM (GetEstimatedWriteNsPerInstance, G292): a
	 * moving average of the writes measured, starting from what G281 measured on VoxelDemo's grass
	 */
	double EstimatedWriteNsPerInstance = 200.0;

	/** The viewer Tick was last given: the due batches are written nearest it first (G281) */
	FVector LastViewerPosition = FVector::ZeroVector;

	/** What the last Tick did (GetLastTickStats, G309) */
	FTickStats LastTickStats;

	/**
	 * A tick's one allowance for its adds, writes and trim pass (G309, IsUsingFlushAllowance): the milliseconds from the
	 * tick's start, and whether a piece of work was done already (the tick's first piece is always done, the later ones
	 * while time is left). Inactive outside Tick and with the flag off: each part keeps its own rule.
	 */
	struct FFlushAllowance
	{
		bool bActive = false;
		uint64 StartCycles = 0;
		double Ms = 0.0;
		bool bPieceDone = false;

		/** @return Milliseconds since the tick's start */
		double SpentMs() const { return FPlatformTime::ToMilliseconds64(FPlatformTime::Cycles64() - StartCycles); }

		/** @return Whether a piece may go on: the tick's first always, the others while time is left (always when inactive) */
		bool MayContinue() const { return !bActive || !bPieceDone || SpentMs() < Ms; }
	};
	FFlushAllowance Allowance;

	/** Whether the next tick's writes go before its adds: the last tick's adds left every due batch waiting (G309) */
	bool bWritesFirstNextTick = false;

	/** GetTotalUnseenReleasesHeld (G309) */
	int64 TotalUnseenReleasesHeld = 0;

	/** GetTotalAddTicksCut (G309) */
	int64 TotalAddTicksCut = 0;

	/**
	 * Whether no viewer sees any of a HISM's instances: every viewer beyond its type's CullDistance (> 0) from its bounds
	 * (which hold its pooled instances too, so never farther than the live ones). G303's trim pass compacts by the same rule.
	 *
	 * @param Key The HISM's key
	 * @param HISM The HISM
	 * @param OutDistance The nearest a viewer comes to its bounds
	 * @return True when nothing of it is drawn
	 */
	bool IsUnseen(const FVoxelScatterHISMKey& Key, const UHierarchicalInstancedStaticMeshComponent* HISM, float& OutDistance) const;

	// ==================== References ====================

	/** Reference to scatter manager */
	UPROPERTY()
	TObjectPtr<UVoxelScatterManager> ScatterManager;

	/** Cached world reference */
	UPROPERTY()
	TObjectPtr<UWorld> CachedWorld;

	/** Whether renderer is initialized */
	bool bIsInitialized = false;

	// ==================== Statistics ====================

	/** Total instances added */
	int64 TotalInstancesAdded = 0;

	/** Total instances removed */
	int64 TotalInstancesRemoved = 0;
};
