// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Queue.h"
#include "VoxelData.h"
#include "VoxelEditTypes.h"
#include "VoxelScatterTypes.h"
#include "VoxelWaterLevels.h"
#include "VoxelScatterManager.generated.h"

class UMaterialInstanceDynamic;
class UVoxelWorldConfiguration;
class UVoxelScatterRenderer;
class IVoxelWorldMode;
class FVoxelMaterialTable;
class UVoxelCaveConfiguration;
class FVoxelCaveEntrances;
struct FVoxelConditioning;
struct FVoxelTickBudget;

struct FScatterExtractionContext;

/**
 * Delegate fired when scatter data is ready for a chunk.
 */
/**
 * Which voxels past a chunk its extraction reads (UVoxelScatterManager::GetEditReaderOffsets): the edits there are the
 * neighbours' edits that change the chunk's points.
 */
enum class EVoxelScatterOutsideReads : uint8
{
	/** A cubic heightmap world's block tops: the voxel over each column's top layer (world modes review G26) */
	TopLayer,
	/** A smooth heightmap world's column scan: the layer past each of the six faces (the voxel over the top layer, G26; the
	 *  density gradient's voxels past the faces and under the bottom layer, G109) */
	FaceLayers,
	/** A planet's lines: the layers of the seven neighbours past the +X, +Y and +Z faces (G29, G31) */
	PlanetShell,
};

/** What a hand-off the distance pass asks for did (UVoxelScatterManager::SetChunkHandOffRequester). */
enum class EVoxelScatterHandOff : uint8
{
	/** The chunk's voxels were handed off (HandOffChunkVoxels) */
	HandedOff,
	/** Not yet: its voxels are being made ready off the game thread (a far-compressed chunk's snapshot decoding on a
	 *  worker, G130); the chunk stays awaiting and is asked for again on a later pass */
	Pending,
	/** The chunk has no voxel data any more: it is dropped */
	Gone,
};

DECLARE_MULTICAST_DELEGATE_TwoParams(FOnChunkScatterReady, const FIntVector& /*ChunkCoord*/, int32 /*SpawnPointCount*/);

/** A scatter definition's dynamic material instance made or released (FScatterDefinition::bDynamicMaterials). */
DECLARE_MULTICAST_DELEGATE_TwoParams(FOnScatterDynamicMaterial, const FString& /*DefinitionName*/, UMaterialInstanceDynamic* /*Material*/);

/** One dynamic material instance the scatter draws a definition's slot with (UVoxelScatterManager::GetAllDynamicMaterials). */
struct FVoxelScatterDynamicMaterial
{
	/** The definition's Name, the instance's published name */
	FString DefinitionName;
	/** The definition's ScatterID */
	int32 ScatterID = 0;
	/** The material slot */
	int32 Slot = 0;
	/** The instance, shared by every region's component of the definition */
	UMaterialInstanceDynamic* Material = nullptr;
};

/**
 * Voxel Scatter Manager.
 *
 * Manages scatter generation for voxel terrain. Coordinates surface point
 * extraction from mesh data and scatter placement based on definitions.
 *
 * Key responsibilities:
 * - Extract surface points when chunk meshes are ready
 * - Generate scatter spawn points based on placement rules
 * - Cache scatter data per chunk
 * - Provide debug visualization
 *
 * Integration:
 * - Created and owned by UVoxelChunkManager
 * - Listens for chunk mesh ready events
 * - Cleans up when chunks unload
 *
 * Thread Safety: Game thread for all public API. Surface extraction and placement
 * run on thread pool via LaunchAsyncScatterGeneration(). Results are consumed
 * on game thread via ProcessCompletedAsyncScatter().
 *
 * @see UVoxelChunkManager
 * @see FVoxelScatterPlacement
 */
UCLASS(BlueprintType)
class VOXELSCATTER_API UVoxelScatterManager : public UObject
{
	GENERATED_BODY()

public:
	UVoxelScatterManager();

	// ==================== Lifecycle ====================

	/**
	 * Initialize the scatter manager.
	 *
	 * @param Config World configuration
	 * @param World World reference for debug drawing
	 */
	void Initialize(UVoxelWorldConfiguration* Config, UWorld* World);

	/**
	 * Shutdown and cleanup all scatter resources.
	 */
	void Shutdown();

	/**
	 * Warn about scatter definitions whose distance settings guarantee visible popping:
	 * LODStartDistance >= CullDistance (no fade range) or CullDistance >= the effective
	 * SpawnDistance (instances drawn out to where they stop being generated). Run once at
	 * Initialize; these relationships are otherwise unenforced and only show up in motion.
	 */
	void ValidateScatterDistances() const;

	/**
	 * Start loading a definition's assets ahead (UVoxelScatterRenderer::PreloadDefinition: every definition's, a static
	 * one's with voxel.Scatter.PreloadAssets, G287) once the renderer is up; Initialize does every configured definition,
	 * AddScatterDefinition the one it adds or replaces.
	 *
	 * @param Definition The definition
	 */
	void PreloadDefinitionAssets(const FScatterDefinition& Definition);

	/**
	 * Check if manager is initialized.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	bool IsInitialized() const { return bIsInitialized; }

	// ==================== Per-Frame Update ====================

	/**
	 * Update scatter state based on viewer position: the completed extractions applied, the queued ones launched, the
	 * distance pass (the releases beyond each type's distance, the hand-offs at the horizon, the launches of the types
	 * come in range), the renderer's queued instance adds and held HISM writes.
	 *
	 * With a limited budget (G295; the chunk manager's FVoxelTickBudget, voxel.Scatter.TickBudget 1) the applies and the
	 * distance pass's pieces draw on what is left of it: each does at least one piece a tick, nearest the viewer first,
	 * and what is left waits for the next tick (a pass cut short resumes there before its next interval), so the work
	 * always finishes and the scatter settles to what it is without a budget.
	 *
	 * @param ViewerPosition Current viewer/camera position
	 * @param DeltaTime Time since last update
	 * @param Budget The tick's budget (null or unlimited: every piece of work goes on, as before G295)
	 */
	void Update(const FVector& ViewerPosition, float DeltaTime, const FVoxelTickBudget* Budget = nullptr);

	/**
	 * The viewers beside Update's (G217): on a server, the pawns of the players other than the one the streaming follows.
	 * Every distance the manager decides by (a type's spawn distance, the scatter radius, the clean-up beyond them) is a
	 * chunk's distance from the nearest viewer, so the server holds the scatter (its collision, what a player chops)
	 * around each of its players where it has their chunks. The chunk manager sets them each tick; nothing is kept per
	 * player.
	 *
	 * @param InViewers This tick's further viewers (empty on a client and in a standalone game)
	 */
	void SetFurtherViewers(const TArray<FVector>& InViewers) { FurtherViewers = InViewers; }

	/**
	 * A point's distance from the nearest viewer: Update's alone without further ones (the same arithmetic as before
	 * them), else the least of them all.
	 *
	 * @param Point A chunk's centre
	 * @return The distance (uu)
	 */
	float GetViewerDistance(const FVector& Point) const;

	// ==================== Scatter Definitions ====================

	/**
	 * Add a scatter type definition.
	 *
	 * @param Definition The scatter definition to add
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	void AddScatterDefinition(const FScatterDefinition& Definition);

	/** The spawn distance of a definition whose SpawnDistance is 0 (the configuration's ScatterRadius), uu. */
	float GetScatterRadius() const { return ScatterRadius; }

	/**
	 * Get all scatter definitions.
	 */
	const TArray<FScatterDefinition>& GetScatterDefinitions() const { return ScatterDefinitions; }

	/**
	 * Get a scatter definition by ID.
	 *
	 * @param ScatterID ID to look up
	 * @return Pointer to definition or nullptr if not found
	 */
	const FScatterDefinition* GetScatterDefinition(int32 ScatterID) const;

	// ==================== Visibility ====================

	// ==================== Scatter Data Access ====================

	/**
	 * Get scatter data for a chunk.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return Pointer to scatter data or nullptr if not available
	 */
	const FChunkScatterData* GetChunkScatterData(const FIntVector& ChunkCoord) const;

	/**
	 * Get surface data for a chunk.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return Pointer to surface data or nullptr if not available
	 */
	const FChunkSurfaceData* GetChunkSurfaceData(const FIntVector& ChunkCoord) const;

	/**
	 * Check if chunk has scatter data.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	bool HasScatterData(const FIntVector& ChunkCoord) const;

	/**
	 * Get read-only access to the scatter data cache.
	 * Used by the renderer to iterate all cached scatter data during rebuilds.
	 */
	const TMap<FIntVector, FChunkScatterData>& GetSpawnCache() const { return SpawnCache; }

	/**
	 * Chunks handed off with every scatter type out of range and so not extracted yet (world modes review G79): the
	 * distance pass asks for their hand-off again once they come within the scatter horizon. For tests and audits.
	 */
	int32 GetChunksAwaitingFirstExtractionCount() const { return ChunksAwaitingFirstExtraction.Num(); }

	/** The chunks awaiting their first extraction (GetChunksAwaitingFirstExtractionCount), for tests and audits. */
	TArray<FIntVector> GetChunksAwaitingFirstExtraction() const { return ChunksAwaitingFirstExtraction.Array(); }

	/** Hand-offs the distance pass asked for (G79: a chunk's first extraction once within the scatter horizon), since Initialize. */
	int64 GetTotalDeferredFirstExtractions() const { return TotalDeferredFirstExtractions; }

	/**
	 * Extractions launched from the pending queue that were not at its back, the nearest when queued: a viewer moved on
	 * while the queue was behind and a chunk nearer it now went first (voxel.Scatter.LaunchNearest, G299). Since Initialize.
	 */
	int64 GetLaunchedOutOfQueueOrder() const { return LaunchedOutOfQueueOrder; }

	/**
	 * The scatter horizon: the largest distance any enabled scatter type spawns at (its SpawnDistance, or ScatterRadius
	 * when 0; VoxelInjection types the tree mode rules out left out). A chunk beyond it has nothing to extract.
	 */
	float GetScatterHorizon() const;

	/**
	 * The renderer holding the HISM instances per chunk and scatter type, for tests and tools.
	 * @return The renderer; null before Initialize and after Shutdown.
	 */
	const UVoxelScatterRenderer* GetScatterRenderer() const;

	/**
	 * Apply the renderer's held instance writes now (UVoxelScatterRenderer::FlushHISMWrites). They wait on an interval of
	 * world time, which never passes for a tool that holds the world's clock still. The same instances, only sooner.
	 */
	void FlushHeldInstanceWrites();

	// ==================== Dynamic Materials ====================

	/**
	 * The dynamic material instances a definition is drawn with (FScatterDefinition::bDynamicMaterials): one per override
	 * slot, made when the definition's first component is, shared by every region's component, released at Shutdown.
	 *
	 * @param DefinitionName The definition's Name (every definition of that name)
	 * @return The instances; empty before the definition's first component, without the flag, or after Shutdown
	 */
	TArray<UMaterialInstanceDynamic*> GetDynamicMaterials(const FString& DefinitionName) const;

	/**
	 * Every dynamic material instance the scatter draws with, for a game that binds after some were made.
	 *
	 * @param OutMaterials Filled with one entry per definition slot
	 */
	void GetAllDynamicMaterials(TArray<FVoxelScatterDynamicMaterial>& OutMaterials) const;

	/** A definition's dynamic material instance was made (its first component, one call per slot). */
	FOnScatterDynamicMaterial OnDynamicMaterialCreated;

	/** A definition's dynamic material instance is dropped (Shutdown): stop using it. */
	FOnScatterDynamicMaterial OnDynamicMaterialReleased;

	/**
	 * A digest of every cached spawn point, for comparing two builds' scatter on the same route (spherical Phase 4's
	 * heightmap A/B, WORLD_MODES_REVIEW_PLAN.md §18): per scatter type the point count and a CRC of the points' type,
	 * position (to 0.1 uu), yaw, scale and local up, visited in chunk order. The console command voxel.Scatter.Digest
	 * logs it for every game world.
	 *
	 * @param OutChunkLines Optional: appended with one "X,Y,Z,count,crc" line per chunk (every type's points, in the same
	 *                      order), so two builds' digests can be compared chunk by chunk (voxel.Scatter.Digest file)
	 * @return "types=N chunks=M points=P | type <id>: <count> crc <hex> | ..."
	 */
	FString ComputeScatterDigest(TArray<FString>* OutChunkLines = nullptr) const;

	/**
	 * One cached chunk's spawn points, a line each in the cache's order with the values the digest's CRC reads (G265:
	 * which of a chunk's points two runs disagree on, and whether they disagree on the points or on their order).
	 * @param Chunk The chunk
	 * @param OutLines The lines (appended): type, position, yaw, scale, local up, and the point's flags
	 * @return Whether the chunk is cached
	 */
	bool DumpChunkPoints(const FIntVector& Chunk, TArray<FString>& OutLines) const;

	/**
	 * The two caches against each other and the renderer, to check that every chunk's scatter renders once (world modes
	 * review G30; voxel.Scatter.Digest logs it under the digest): chunks with spawn points, chunks with surface data,
	 * chunks with spawn points but no surface data (none since G30: an unloaded chunk drops both), spawn points, rendered
	 * instances (UVoxelScatterRenderer::GetChunkInstanceCount, queued adds included), chunks whose instance count
	 * differs from their spawn point count (a type whose mesh cannot load has spawn points and no instances), and spawn
	 * points that repeat another of their chunk (same type and position to 0.1 uu: a pass appended twice).
	 *
	 * @param OutMismatchLines Optional: appended with one "X,Y,Z,spawnPoints,instances,surface|noSurface,types" line per
	 *                         chunk whose counts differ; types lists "<id>:<spawn points>/<instances>" for each type that
	 *                         differs, with '!' where the renderer does not track the type for the chunk
	 * @return "scatterChunks=N surfaceChunks=M scatterOnly=S spawnPoints=P instances=I instanceMismatch=K duplicates=D (C chunks)"
	 */
	FString ComputeCacheResidency(TArray<FString>* OutMismatchLines = nullptr) const;

	/**
	 * Cleared scatter volume - represents an area where scatter should not regenerate.
	 * Used for player edits to surgically remove scatter in the affected area only.
	 */
	struct FClearedScatterVolume
	{
		FVector Center;
		float Radius;

		FClearedScatterVolume() : Center(FVector::ZeroVector), Radius(0.0f) {}
		FClearedScatterVolume(const FVector& InCenter, float InRadius) : Center(InCenter), Radius(InRadius) {}

		bool ContainsPoint(const FVector& Point) const
		{
			return FVector::DistSquared(Center, Point) <= (Radius * Radius);
		}
	};

	/**
	 * The extractor a chunk's pass runs: the block-face scan in cubic (bCubic), the radial rays on a planet (the context's
	 * world mode), the column scan otherwise. The async pass and CompareWithFreshExtraction both call it, and the tests
	 * and tools with no cleared volumes (code review CR2, SCAT-25: the one extractor entry). Pure and thread-safe.
	 */
	static void ExtractChunkSurfacePoints(
		bool bCubic,
		const TArray<FVoxelData>& VoxelData,
		const FIntVector& ChunkCoord,
		const FVector& ChunkWorldOrigin,
		int32 ChunkSize,
		float VoxelSize,
		float PointSpacing,
		const TArray<FClearedScatterVolume>& ClearedVolumes,
		const FScatterExtractionContext& Context,
		FChunkSurfaceData& OutSurfaceData);

	/**
	 * Planets (world modes review G31): the neighbours whose voxels a planet chunk's rays read past its faces, as chunk
	 * coordinate offsets: the seven on its +X, +Y and +Z sides (the three faces, their three edges and their corner), into
	 * which the chunk's last cell on each axis reaches. Pure.
	 * @param OutOffsets Receives the offsets (appended)
	 */
	static void GetPlanetShellNeighbours(TArray<FIntVector>& OutOffsets);

	/**
	 * Planets (world modes review G29, G31): the edits in the layers of GetPlanetShellNeighbours's neighbours touching a
	 * chunk, keyed by their coordinate in the chunk's frame, for FScatterExtractionContext::OutsideEdits.
	 * MakeExtractionContext calls it with the chunk manager's edit layers (SetEditLayerSource).
	 * @param ChunkCoord The chunk
	 * @param ChunkSize Voxels per chunk edge
	 * @param EditLayerSource A chunk's edit layer, or null when it has none
	 * @return The edits, or null when there are none
	 */
	static TSharedPtr<const TMap<FIntVector, FVoxelEdit>> GatherPlanetTouchingEdits(const FIntVector& ChunkCoord, int32 ChunkSize,
		TFunctionRef<const FChunkEditLayer*(const FIntVector&)> EditLayerSource);

	/**
	 * Heightmap worlds: the edits of the six face neighbours on their layer facing this chunk (the chunk above's bottom
	 * layer, the voxels over this chunk's top layer, G26; the layers past the other faces, which the column scan's density
	 * gradient reads, G109), keyed by their coordinate in this chunk's frame (one component -1 or ChunkSize, the others in
	 * [0, ChunkSize)), for FScatterExtractionContext::OutsideEdits. Null when those layers have none.
	 * @param ChunkCoord The chunk
	 * @param ChunkSize Voxels per chunk edge
	 * @param EditLayerSource A chunk's edit layer, or null when it has none
	 * @return The edits, or null when there are none
	 */
	static TSharedPtr<const TMap<FIntVector, FVoxelEdit>> GatherFaceLayerEdits(const FIntVector& ChunkCoord, int32 ChunkSize,
		TFunctionRef<const FChunkEditLayer*(const FIntVector&)> EditLayerSource);

	/**
	 * What a chunk's extraction reads past its own voxels on a world (EVoxelScatterOutsideReads).
	 * @param WorldMode The world's mode
	 * @param bCubic Whether the world meshes cubic (block tops)
	 * @return The reads
	 */
	static EVoxelScatterOutsideReads GetOutsideReads(const IVoxelWorldMode& WorldMode, bool bCubic);

	/**
	 * Which other chunks' extraction reads a chunk's edited voxels, as chunk coordinate offsets from it (world modes review
	 * G33): the inverse of what MakeExtractionContext reads past a chunk. TopLayer: the chunk below, whose top layer's voxel
	 * above is the bottom layer here (OutsideEdits at Z = ChunkSize, G26), when the edit reached local Z 0. FaceLayers: the
	 * face neighbour at -A when the edit reached local 0 on axis A and the one at +A when it reached ChunkSize - 1 (each
	 * reads the layer facing it, G109). PlanetShell: the chunks whose GetPlanetShellNeighbours include this one, offset -D
	 * for each of their offsets D, when the edit reached local 0 on every axis where D is 1 (a face neighbour reads the
	 * layer facing it, an edge neighbour the column along the shared edge, the corner neighbour the corner voxel;
	 * OutsideEdits, G29, G31). Pure.
	 *
	 * @param Reads What extraction reads past a chunk on the world (GetOutsideReads); the caller passes nothing when
	 *        extraction reads no edits at all
	 * @param ChunkSize Voxels per chunk edge
	 * @param EditMin The lowest chunk-local coordinate the edit reached on each axis (UVoxelEditManager::
	 *                GetBroadcastEditBounds); null when not known, which gives every chunk that could read it
	 * @param EditMax The highest, likewise
	 * @param OutOffsets Receives the offsets (appended)
	 */
	static void GetEditReaderOffsets(EVoxelScatterOutsideReads Reads, int32 ChunkSize, const FIntVector* EditMin, const FIntVector* EditMax,
		TArray<FIntVector>& OutOffsets);

	/**
	 * The chunks whose extraction reads an edited chunk's voxels on this world (GetEditReaderOffsets with this manager's
	 * world mode, meshing and edit layer source, as MakeExtractionContext reads them). The edited chunk itself is not among
	 * them.
	 *
	 * @param EditedChunk The edited chunk
	 * @param EditMin The lowest chunk-local coordinate the edit reached on each axis; null when not known
	 * @param EditMax The highest, likewise
	 * @param OutChunks Receives the chunk coordinates (appended)
	 */
	void GetEditReaders(const FIntVector& EditedChunk, const FIntVector* EditMin, const FIntVector* EditMax, TArray<FIntVector>& OutChunks) const;

	/** One cached chunk's surface points against a fresh extraction now (CompareWithFreshExtraction). */
	struct FFreshExtractionComparison
	{
		FIntVector ChunkCoord = FIntVector::ZeroValue;
		int32 CachedPoints = 0;
		int32 FreshPoints = 0;
		/** Points in one list with no equal point in the other (position to 0.1 uu, normal, material, classification). */
		int32 ChangedPoints = 0;
	};

	/** What CompareWithFreshExtraction compared and skipped. */
	struct FFreshExtractionStats
	{
		int32 Compared = 0;
		int32 Stale = 0;
		/** Queued or in flight: their cache is about to be replaced. */
		int32 SkippedPending = 0;
		/** With a cleared volume (a player edit clears scatter and never re-extracts, by design). */
		int32 SkippedCleared = 0;
		int32 SkippedNoVoxels = 0;
	};

	/**
	 * Re-run every cached chunk's surface extraction now, from its current voxels and a context made now (the edits of the
	 * chunks it reads past its faces, the conditioning zones), and compare it with the cached surface points: a chunk whose
	 * cache differs holds a stale view of something it reads (world modes review G33: a neighbour's edit it was not
	 * re-extracted for). For audits (voxel.Scatter.EditAudit) and tests; game thread (the extractions run in parallel).
	 *
	 * @param VoxelSource A chunk's edit-merged voxels, or null when it has none (the chunk is skipped)
	 * @param OutStale Receives the chunks whose cache differs, most changed points first
	 * @return The counts
	 */
	FFreshExtractionStats CompareWithFreshExtraction(TFunctionRef<TSharedPtr<const TArray<FVoxelData>>(const FIntVector&)> VoxelSource,
		TArray<FFreshExtractionComparison>& OutStale) const;

	/** Surface extractions launched since Initialize (each chunk pass on the thread pool), for tests and audits. */
	int64 GetTotalExtractionsLaunched() const { return TotalExtractionsLaunched; }

	/** RegenerateChunkScatter calls since Initialize, for tests and audits. */
	int64 GetTotalRegenerations() const { return TotalRegenerations; }

	/** Game-thread time of the last Update's steps (ms) and what they did, for the streaming bench (world modes review G42). */
	struct FUpdateTimings
	{
		float ApplyMs = 0.0f;     // ProcessCompletedAsyncScatter: completed extractions into the caches and the renderer
		float RegrowMs = 0.0f;    // ProcessPendingExclusionRegrow
		float LaunchMs = 0.0f;    // ProcessPendingGenerationQueue: extraction contexts and launches
		float DistanceMs = 0.0f;  // ProcessCompletedDistanceStream, the queued releases (G295) and PerformDistanceSpawn
		float FlushMs = 0.0f;     // the renderer's Tick: queued instance adds into the HISMs
		int32 Applied = 0;        // completed extractions applied
		int32 Launched = 0;       // extractions launched
		int32 ApplyHeld = 0;      // completed extractions and distance results waiting after this tick's applies (the caps, or the budget: G295)
		int32 DistanceHeld = 0;   // the distance pass's pieces left for a later tick by the budget: releases, hand-offs, launches (G295)
		int32 Released = 0;       // chunks whose out-of-range types the distance pass released this tick
	};

	/** The last Update's step timings. */
	const FUpdateTimings& GetLastUpdateTimings() const { return LastUpdateTimings; }

	/**
	 * Get number of chunks pending scatter generation (queued + in-flight async).
	 * Used to detect if world is still loading.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	int32 GetPendingGenerationCount() const { return PendingGenerationQueue.Num() + AsyncScatterInProgress.Num(); }

	/**
	 * Whether a chunk waits in the pending queue for its extraction's launch (not launched yet), for tests and audits.
	 * @param ChunkCoord The chunk
	 * @return True while it is queued; false once launched, done, or never handed off
	 */
	bool IsChunkQueuedForExtraction(const FIntVector& ChunkCoord) const { return PendingQueueSet.Contains(ChunkCoord); }

	// ==================== The hand-off ====================

	/**
	 * The chunk manager hands a chunk's voxels to scatter (at a mesh submit, before the mesh goes to the renderer, or
	 * on request; OnChunkMeshDataReady until CR3, SCAT-26: it takes no mesh).
	 * Queues surface extraction and scatter generation from the chunk's voxels, which are full resolution whatever the
	 * mesh's LOD, so a chunk's scatter does not depend on the LOD it was meshed at. The mesh itself is not read: it has
	 * no vertex in the cells along the chunk's max faces, which belong to its seams (world modes review G27).
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param VoxelData Full-resolution (edit-merged) voxel data of the chunk
	 * @param ChunkSize Number of voxels per edge
	 * @param VoxelSize World-space size of each voxel
	 */
	void HandOffChunkVoxels(const FIntVector& ChunkCoord, const TArray<FVoxelData>& VoxelData, int32 ChunkSize, float VoxelSize);

	/**
	 * HandOffChunkVoxels with the chunk's voxels as a shared, immutable snapshot (the chunk manager's GetVoxelSnapshot,
	 * G295): the queued extraction keeps the snapshot instead of a copy of the chunk's voxels (1 MB for a 64-voxel chunk,
	 * about 200 us of the submit's game thread for a chunk within the scatter horizon). The snapshot must not change
	 * while scatter holds it (a resident chunk's shared array is cloned by its next write, G71).
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param VoxelData Full-resolution (edit-merged) voxel data of the chunk; null hands nothing off
	 * @param ChunkSize Number of voxels per edge
	 * @param VoxelSize World-space size of each voxel
	 */
	void HandOffChunkVoxels(const FIntVector& ChunkCoord, TSharedPtr<const TArray<FVoxelData>> VoxelData, int32 ChunkSize, float VoxelSize);

	/**
	 * Scatter's outstanding work, for the probe and the tests (G295): extractions queued, in flight or completed and not
	 * applied, distance tasks in flight or completed and not applied, chunks with releases queued. The renderer's queued
	 * instance adds and held HISM writes are its own (UVoxelScatterRenderer::GetPendingInstanceAddCount,
	 * GetPendingHISMWriteCount).
	 *
	 * @return The pieces of work outstanding
	 */
	int32 GetOutstandingWorkCount() const;

	/**
	 * Take the extractions the workers finished off their queue, to wait for their apply (each Update does it first; G295).
	 * For tests: an apply's order is decided among the results waiting.
	 *
	 * @return The completed extractions waiting for an apply
	 */
	int32 TakeArrivedResults();

	/**
	 * The extractions launched a tick at most (2 by default; 0 = as many as the free worker slots). For tests.
	 *
	 * @param InMax Launches a tick
	 */
	void SetMaxScatterGenerationsPerFrame(int32 InMax) { MaxScatterGenerationsPerFrame = FMath::Max(0, InMax); }

	/**
	 * Called when a chunk is unloaded.
	 * Cleans up associated scatter data.
	 *
	 * @param ChunkCoord Chunk coordinate
	 */
	void OnChunkUnloaded(const FIntVector& ChunkCoord);

	/**
	 * Regenerate scatter for a chunk (e.g., after system edit).
	 * Clears existing scatter and allows regeneration when new mesh arrives.
	 *
	 * @param ChunkCoord Chunk coordinate
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	void RegenerateChunkScatter(const FIntVector& ChunkCoord);

	/**
	 * Clear scatter in a specific area (e.g., after player edit).
	 * Only removes instances within the edit radius, not the entire chunk.
	 * Prevents regeneration in the cleared area until chunk is fully unloaded/reloaded.
	 *
	 * @param WorldPosition Center of the edit in world space
	 * @param Radius Radius of the edit brush
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	void ClearScatterInRadius(const FVector& WorldPosition, float Radius);

	/**
	 * Check if a point falls within any cleared volume for a chunk.
	 * Used during scatter generation to skip points in player-edited areas.
	 */
	bool IsPointInClearedVolume(const FIntVector& ChunkCoord, const FVector& WorldPosition) const;

	// ==================== Exclusion Volumes ====================

	/**
	 * Register (or replace, by Id) a persistent scatter exclusion volume: an oriented box inside
	 * which scatter never spawns. Existing spawn points inside the volume are cleared immediately
	 * via the smooth per-(chunk,type) replace path (no flash), in-flight async results are filtered
	 * at consumption, and chunks that stream in later are born bare inside the volume. Unlike
	 * ClearScatterInRadius (transient, resets on chunk reload), exclusion volumes persist until
	 * unregistered. The canonical external entry point is UVoxelScatterExclusionSubsystem, which
	 * replays volumes to managers that initialize later.
	 *
	 * @param Volume The volume to register. Must have a valid Id and positive extents.
	 * @return True if the volume was accepted.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Exclusion")
	bool RegisterScatterExclusionVolume(const FScatterExclusionVolume& Volume);

	/**
	 * Remove a previously registered exclusion volume. Foliage regrows inside it: overlapped chunks
	 * re-run placement from their cached surface data (async, deterministic seeds) and replace their
	 * instances per type through the smooth update path — identical points outside the volume come
	 * back unchanged, points inside reappear.
	 *
	 * @param VolumeId Id the volume was registered under.
	 * @return True if a volume with this Id existed.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Exclusion")
	bool UnregisterScatterExclusionVolume(const FGuid& VolumeId);

	/** True if a volume with this Id is currently registered. */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Exclusion")
	bool HasScatterExclusionVolume(const FGuid& VolumeId) const { return ExclusionVolumes.Contains(VolumeId); }

	// ==================== Harvest (gameplay) ====================

	/**
	 * Find the nearest harvestable scatter instance (a definition with a HarvestCategory) within
	 * Radius of a world point, and optionally remove it for good.
	 *
	 * Removal registers an exclusion volume around the instance base (MakeHarvestExclusionVolume),
	 * which clears the instance now, keeps it from regrowing when its chunk re-scatters, and is
	 * replayed to managers created later. Call with bRemove on every machine that renders scatter
	 * (scatter is local): the server decides, then tells the clients.
	 *
	 * @param WorldLocation  Query point (an aim point in front of the player, typically).
	 * @param Radius         Search radius (world units).
	 * @param bRemove        Remove the found instance (exclusion volume).
	 * @param OutResult      What was found.
	 * @return True when a harvestable instance was within Radius.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Harvest")
	bool HarvestScatterNear(const FVector& WorldLocation, float Radius, bool bRemove, FScatterHarvestResult& OutResult);

	/**
	 * Pure: the exclusion volume a harvested instance leaves behind — a thin box around its base,
	 * with an Id derived from the base position so every machine builds the same volume.
	 * @param InstanceBase  World position of the instance base.
	 * @param TrunkRadius   Half-extent in X / Y (keeps neighbouring grass).
	 * @param Height        Box height above the base.
	 */
	static FScatterExclusionVolume MakeHarvestExclusionVolume(const FVector& InstanceBase, float TrunkRadius = 60.0f, float Height = 400.0f,
		const FVector& Up = FVector::UpVector);

	/** Pure: was this volume made by MakeHarvestExclusionVolume (a felled instance, worth persisting). */
	UFUNCTION(BlueprintPure, Category = "Voxel|Scatter|Harvest")
	static bool IsHarvestVolume(const FScatterExclusionVolume& Volume) { return Volume.Id.A == 0x48415256u; }

	// ==================== Configuration ====================

	/**
	 * Set the maximum distance for scatter generation.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	void SetScatterRadius(float Radius);

	/**
	 * Set the target spacing between surface sample points.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter")
	void SetSurfacePointSpacing(float Spacing);

	/** @return The target spacing between surface sample points (SetSurfacePointSpacing) */
	float GetSurfacePointSpacing() const { return SurfacePointSpacing; }

	/**
	 * Set the world seed for deterministic scatter.
	 */
	void SetWorldSeed(uint32 Seed);

	/**
	 * Provide the world mode for the analytic terrain-height coverage check during surface extraction.
	 * Lets the extractor classify surface points that are covered by terrain in a neighboring chunk
	 * (cross-chunk cave floors / overhangs) as underground. Shared with the chunk manager: every extraction
	 * context holds a reference too, so a task still on a worker when the chunk manager shuts down (a PIE stop)
	 * keeps the mode alive until it finishes (G104). Optional: when null, only the per-chunk/flag
	 * classification is used.
	 * @param InWorldMode The world's mode, or null
	 */
	void SetWorldMode(TSharedPtr<const IVoxelWorldMode> InWorldMode) { WorldMode = MoveTemp(InWorldMode); }

	/**
	 * Provide the world's material table (its atlas's), so the smooth terrain's surface points take the material the
	 * shader draws there: a material's slope rock on its steep ground (G106). Set before the first extraction; null =
	 * the voxels' materials.
	 * @param InMaterials The world's table, or null
	 */
	void SetMaterialTable(TSharedPtr<const FVoxelMaterialTable> InMaterials) { MaterialTable = MoveTemp(InMaterials); }

	/**
	 * How to gather the terrain conditioning over a chunk's world box, what generation layered onto it: the
	 * chunk manager's region gather on a heightmap (its XY footprint, world modes review G23), the cap the box subtends
	 * on a planet (GetPlanetCapOfBox + GatherConditioningOnSphere, spherical SP-B10). Called on the game thread
	 * when a chunk's extraction is set up (FScatterExtractionContext::Conditioning). Unset: no conditioning (the world
	 * mode's natural surface).
	 */
	void SetConditioningGatherer(TFunction<void(const FBox& /*ChunkBox*/, FVoxelConditioning& /*Out*/)> InGatherer)
	{
		ConditioningGatherer = MoveTemp(InGatherer);
	}

	/**
	 * How to gather the water levels over a chunk's world box (UVoxelChunkManager::GatherWaterLevels, complete): the sea
	 * and the lakes and river reaches there, which decide an instance's underwater class at its own position (the
	 * hydrology plan's section 5.5). Called on the game thread when a chunk's extraction is set up
	 * (FScatterExtractionContext::Water). Unset: the configuration's sea.
	 */
	void SetWaterGatherer(TFunction<FVoxelWaterLevels(const FBox& /*ChunkBox*/)> InGatherer)
	{
		WaterGatherer = MoveTemp(InGatherer);
	}

	/**
	 * The world's store of cave entrance cells (UVoxelChunkManager::GetCaveEntrances), so the voxels a chunk's extraction
	 * reads past its data carry the tunnels (FScatterExtractionContext::CaveEntrances). Set before the first extraction.
	 * @param InCaveEntrances The store, or null for a world without entrances
	 */
	void SetCaveEntrances(TSharedPtr<const FVoxelCaveEntrances> InCaveEntrances) { CaveEntrances = MoveTemp(InCaveEntrances); }

	/**
	 * Where a chunk's edit layer lives (the chunk manager's edit manager), so a heightmap chunk's extraction knows the
	 * voxel over its top layer, the chunk above's bottom voxel (world modes review G26): MakeExtractionContext copies the
	 * chunk above's edits on that layer into FScatterExtractionContext::OutsideEdits (keyed at Z = ChunkSize). On a planet
	 * it copies the edits in the layers past the chunk's +X, +Y and +Z faces into the same map (G29, G31). Called on
	 * the game thread when a chunk's extraction is set up. Unset: no edits (the generated voxel).
	 */
	void SetEditLayerSource(TFunction<const FChunkEditLayer*(const FIntVector& /*ChunkCoord*/)> InSource)
	{
		EditLayerSource = MoveTemp(InSource);
	}

	/**
	 * How to hand a chunk off again (the chunk manager's HandOffChunkScatter: its edit-merged voxels through
	 * HandOffChunkVoxels), for a chunk whose hand-off found every type out of range (world modes review G79). A chunk
	 * is handed off only when it submits a mesh, and while walking every chunk arrives at the window's front beyond every
	 * spawn distance, so without this its scatter waited for its next mesh, the LOD refine near the viewer, and popped
	 * there. The distance pass calls it on the game thread for the chunks awaiting their first extraction that have come
	 * within the scatter horizon, nearest first, MaxDistanceSpawnChunksPerPass a pass. Returns Gone when the chunk has
	 * no voxel data any more (it is dropped), Pending when its voxels are not ready without a game-thread wait (it stays
	 * awaiting for the next pass and counts against the pass's limit). Unset: those chunks wait for their next mesh (the
	 * behaviour before).
	 *
	 * @param InRequester Hands the chunk off; returns what it did
	 */
	void SetChunkHandOffRequester(TFunction<EVoxelScatterHandOff(const FIntVector& /*ChunkCoord*/)> InRequester)
	{
		ChunkHandOffRequester = MoveTemp(InRequester);
	}

	// ==================== Debug ====================

	/**
	 * Draw debug visualization.
	 * Call from tick or debug draw function.
	 *
	 * @param World World to draw in
	 */
	void DrawDebugVisualization(UWorld* World) const;

	/**
	 * Get approximate total memory usage of scatter system in bytes.
	 */
	int64 GetTotalMemoryUsage() const;

	/**
	 * Get statistics for debugging.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Debug")
	FScatterStatistics GetStatistics() const;

	/**
	 * Get debug stats as string.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Debug")
	FString GetDebugStats() const;

	/**
	 * Restart the worker extraction timing GetDebugStats reports (world modes review G28: chunks extracted on the thread
	 * pool, their extraction and placement time, the surface points they found). voxel.Scatter.Stats reset.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Scatter|Debug")
	void ResetExtractionTiming();

	// ==================== Events ====================

	/** Fired when scatter data is ready for a chunk */
	FOnChunkScatterReady OnChunkScatterReady;

protected:
	// ==================== Internal Methods ====================

	/**
	 * Remove scatter data for a chunk.
	 */
	void RemoveChunkScatter(const FIntVector& ChunkCoord);

	/**
	 * Remove spawn/surface points that fall inside any cleared volume registered for
	 * the chunk, and spawn points inside any persistent exclusion volume. Applied to
	 * async results at consumption time (game thread): a result may have been generated
	 * from a snapshot taken before a player edit registered a new cleared volume (or a
	 * new exclusion volume arrived), so launch-time filtering alone is not sufficient.
	 * Exclusion volumes never remove SURFACE points — the surface cache must stay whole
	 * so unregistering a volume can regrow foliage from it. Either pointer may be null.
	 */
	void ApplyClearedVolumesToResult(const FIntVector& ChunkCoord, FChunkScatterData* ScatterData, FChunkSurfaceData* SurfaceData) const;

	/**
	 * Get chunk world origin for coordinate conversion.
	 */
	FVector GetChunkWorldOrigin(const FIntVector& ChunkCoord) const;

protected:
	// ==================== Sub-Managers ====================

	/** Renderer for HISM instances */
	UPROPERTY()
	TObjectPtr<UVoxelScatterRenderer> ScatterRenderer;

	// ==================== Configuration ====================

	/** World configuration reference */
	UPROPERTY()
	TObjectPtr<UVoxelWorldConfiguration> Configuration;

	/** Cached world reference */
	UPROPERTY()
	TObjectPtr<UWorld> CachedWorld;

	/** World mode for analytic terrain-height coverage queries during extraction (shared; see SetWorldMode). */
	TSharedPtr<const IVoxelWorldMode> WorldMode;

	/** The world's material table for the drawn material (see SetMaterialTable). */
	TSharedPtr<const FVoxelMaterialTable> MaterialTable;

	/** The chunk's conditioning (see SetConditioningGatherer). */
	TFunction<void(const FBox&, FVoxelConditioning&)> ConditioningGatherer;

	/** The chunk's water levels (see SetWaterGatherer). */
	TFunction<FVoxelWaterLevels(const FBox&)> WaterGatherer;

	/** The world's store of cave entrance cells (see SetCaveEntrances). */
	TSharedPtr<const FVoxelCaveEntrances> CaveEntrances;

	/** A chunk's edit layer (see SetEditLayerSource). */
	TFunction<const FChunkEditLayer*(const FIntVector&)> EditLayerSource;

	/** How to hand a chunk off again (see SetChunkHandOffRequester). */
	TFunction<EVoxelScatterHandOff(const FIntVector&)> ChunkHandOffRequester;

	/**
	 * Chunks handed off with every type out of range and nothing cached (G79). The distance pass hands them off again
	 * once within the scatter horizon (ProcessDeferredFirstExtractions); an unload or a regeneration drops them.
	 */
	TSet<FIntVector> ChunksAwaitingFirstExtraction;

	/** Hand-offs the distance pass asked for (GetTotalDeferredFirstExtractions). */
	int64 TotalDeferredFirstExtractions = 0;

	/** Launches out of the queue's order (GetLaunchedOutOfQueueOrder, G299). */
	int64 LaunchedOutOfQueueOrder = 0;

	/** A type's spawn distance: its SpawnDistance, or ScatterRadius when 0. */
	float GetEffectiveSpawnDistance(const FScatterDefinition& Def) const
	{
		return Def.SpawnDistance > 0.0f ? Def.SpawnDistance : ScatterRadius;
	}

	/**
	 * Whether a definition spawns in a chunk at a distance: enabled, the tree-mode rule (PassesTreeModeRule) and within
	 * its effective spawn distance. The one eligibility rule of the hand-off and the regrow (code review CR2, SCAT-17).
	 */
	bool IsDefinitionEligible(const FScatterDefinition& Def, float ChunkDistance) const;

	/** The chunks a world box touches, floored on the chunk grid (code review CR2, SCAT-18: the one range loop). */
	void ForEachChunkInBounds(const FBox& Bounds, TFunctionRef<void(const FIntVector&)> Visit) const;

	/** Each affected type's instances in a chunk replaced with its surviving spawn points (the flash-free edit path). */
	void ReplaceChunkTypeInstances(const FIntVector& ChunkCoord, const FChunkScatterData& ScatterData, const TSet<int32>& AffectedTypes);

	/** Whether the hand-off's tree-mode rule lets a type spawn at this distance (VoxelInjection types only). */
	bool PassesTreeModeRule(const FScatterDefinition& Def, float ChunkDistance) const;

	/** Hand off the chunks awaiting their first extraction that have come within the scatter horizon, nearest first (G79). */
	void ProcessDeferredFirstExtractions(const FVoxelTickBudget* Budget = nullptr);

	/** Build the cross-chunk classification context from the world mode + configuration (water level, noise params). */
	FScatterExtractionContext MakeExtractionContext(const FIntVector& ChunkCoord) const;

	/** Whether the manager is initialized */
	bool bIsInitialized = false;

	// ==================== Scatter Settings ====================

	/** Maximum distance for scatter generation */
	float ScatterRadius = 10000.0f;

	/** Target spacing between surface sample points (cm) */
	float SurfacePointSpacing = 100.0f;

	/** World seed for deterministic scatter */
	uint32 WorldSeed = 12345;

	// ==================== Scatter Definitions ====================

	/** All scatter type definitions */
	UPROPERTY()
	TArray<FScatterDefinition> ScatterDefinitions;

	// ==================== Data Caches ====================

	/** Per-chunk surface data cache */
	TMap<FIntVector, FChunkSurfaceData> SurfaceCache;

	/** Per-chunk scatter data cache */
	TMap<FIntVector, FChunkScatterData> SpawnCache;

	/** Per-chunk list of cleared volumes from player edits */
	TMap<FIntVector, TArray<FClearedScatterVolume>> ClearedVolumesPerChunk;

	// ==================== Exclusion Volumes (persistent, world-level) ====================

	/**
	 * Registered exclusion volumes by Id. Persistent across chunk streaming — deliberately NOT
	 * per-chunk and NOT cleared on chunk unload/regeneration (unlike ClearedVolumesPerChunk,
	 * which models transient player-edit clears).
	 */
	TMap<FGuid, FScatterExclusionVolume> ExclusionVolumes;

	/**
	 * Chunks queued to regrow after an exclusion volume was unregistered. Processed a few per
	 * Update tick, and only when the chunk is quiet (no async extraction/stream in flight) so
	 * the replacement result can't interleave with another pipeline's append. Entries for
	 * chunks whose surface cache is gone (unloaded / awaiting re-mesh) drop out harmlessly.
	 */
	TSet<FIntVector> PendingExclusionRegrow;

	/** Max regrow placements to launch per Update tick. */
	int32 MaxExclusionRegrowLaunchesPerTick = 2;

	/** Remove cached spawn points inside Volume and release their instances (smooth per-type replace). */
	void ClearSpawnPointsInExclusionVolume(const FScatterExclusionVolume& Volume);

	/** Queue every loaded chunk overlapping Bounds for a regrow placement pass. */
	void QueueExclusionRegrowForBounds(const FBox& Bounds);

	/** Launch queued regrow placements (throttled; skips chunks with work in flight). */
	void ProcessPendingExclusionRegrow();

	/** True if Position is inside any registered exclusion volume (hot-path helper). */
	bool IsPointExcluded(const FVector& Position) const;

	/**
	 * Definitions eligible at ChunkDistance under the same rules as a fresh mesh hand-off
	 * (enabled, tree-mode HISM gating, per-definition spawn distance). Used by the exclusion
	 * regrow relaunch, which re-places every eligible type from cached surface data.
	 */
	TArray<FScatterDefinition> BuildEligibleDefinitionsForDistance(float ChunkDistance) const;

	/**
	 * Extract surface points from voxel data (LOD-independent).
	 * Scans voxel columns top-down for surface transitions, interpolates exact Z,
	 * computes normals from density gradient, reads MaterialID/BiomeID from voxel data.
	 * Produces consistent results regardless of which LOD level the mesh was generated at.
	 * The voxel over the top layer is the chunk above's: the context's GetVoxelOutsideChunk (solid: the top voxel is
	 * no surface and the column below it is covered, world modes review G26; at any depth, caves included, G28).
	 */
	static void ExtractSurfacePointsByColumn(
		const TArray<FVoxelData>& VoxelData,
		const FIntVector& ChunkCoord,
		const FVector& ChunkWorldOrigin,
		int32 ChunkSize,
		float VoxelSize,
		float SurfacePointSpacing,
		const TArray<FClearedScatterVolume>& ClearedVolumes,
		const FScatterExtractionContext& Context,
		FChunkSurfaceData& OutSurfaceData);


	/**
	 * ExtractSurfacePointsByColumn on a planet (spherical SP-G1; world modes review G31): the column scan's columns
	 * are the planet's radial lines, one through the centre of each cell of the cube-sphere grid at the point spacing
	 * (FVoxelCubeSphereGrid, Stride voxels per cell on the datum sphere), the same lattice for every chunk. Down each ray
	 * through the chunk the density is the trilinear interpolation of the voxels (sampled in the cells whose corners change
	 * sign); every rise through the surface threshold going down is a point (the first on the ray open, the rest
	 * underground, as in a column, and all underground when the ray enters the chunk solid), and the chunk keeps the points
	 * that lie in its own box [0, ChunkSize) on each axis, so each crossing has one owner. The chunk's last cell on each
	 * axis reaches the voxels past its +X, +Y and +Z faces: the context's GetVoxelOutsideChunk, the planet
	 * generator's voxel there with the neighbour's edit. Material, biome and the underground and water flags come from the
	 * crossing cell's nearest own solid and air voxels; the normal is the trilinear gradient; local up is the ray. Face
	 * type, slope and the elevation filter go by the point's radial up and altitude; SpawnWeight is the cell's area at the
	 * point over the column scan's per point, so the weighted density per area is the column scan's. The async pipeline
	 * calls it for planet chunks.
	 */
	static void ExtractSurfacePointsByRay(
		const TArray<FVoxelData>& VoxelData,
		const FIntVector& ChunkCoord,
		const FVector& ChunkWorldOrigin,
		int32 ChunkSize,
		float VoxelSize,
		float PointSpacing,
		const TArray<FClearedScatterVolume>& ClearedVolumes,
		const FScatterExtractionContext& Context,
		FChunkSurfaceData& OutSurfaceData);

	/**
	 * Extract surface points using block-face snapping (cubic terrain).
	 * Positions snap to block face centers instead of interpolated positions.
	 * One point per exposed top face, normal is always up, no interpolation.
	 * The block over the top layer is decided as in ExtractSurfacePointsByColumn (G26). On a world with the 3D relief a
	 * column is judged at its block's corner, where its voxels are sampled: the buried-chunk test takes the relief's
	 * reach there, a roof past the chunk's top face is looked for, and a point under a roof the relief made carries
	 * bIsUnderRelief, as in ExtractSurfacePointsByColumn.
	 */
	static void ExtractSurfacePointsByBlockTop(
		const TArray<FVoxelData>& VoxelData,
		const FIntVector& ChunkCoord,
		const FVector& ChunkWorldOrigin,
		int32 ChunkSize,
		float VoxelSize,
		const TArray<FClearedScatterVolume>& ClearedVolumes,
		const FScatterExtractionContext& Context,
		FChunkSurfaceData& OutSurfaceData);

	// ==================== Debug ====================

	/** Whether debug visualization is enabled */
	bool bDebugVisualization = false;

	/** Last viewer position (for debug drawing) */
	FVector LastViewerPosition = FVector::ZeroVector;

	/** The viewers beside Update's (SetFurtherViewers, G217) */
	TArray<FVector> FurtherViewers;

	/**
	 * The hand-off's body (HandOffChunkVoxels, either form): the voxels are taken only when an extraction is queued.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param NumVoxels The voxels handed off (checked against ChunkSize^3)
	 * @param TakeVoxels Gives the voxels the queued extraction keeps (a copy, or the shared snapshot)
	 * @param ChunkSize Number of voxels per edge
	 * @param VoxelSize World-space size of each voxel
	 */
	void HandOffChunkVoxelsImpl(const FIntVector& ChunkCoord, int32 NumVoxels, TFunctionRef<TSharedPtr<const TArray<FVoxelData>>()> TakeVoxels,
		int32 ChunkSize, float VoxelSize);

	// ==================== Deferred Generation Queue ====================

	/**
	 * Pending scatter generation request: the chunk's voxels and the definitions to place.
	 */
	struct FPendingScatterGeneration
	{
		FIntVector ChunkCoord;
		float DistanceToViewer;

		// Definitions to generate (captured at queue time based on distance rules)
		TArray<FScatterDefinition> CapturedDefinitions;

		// Voxel data for LOD-independent surface extraction: the chunk's snapshot, shared with the chunk manager (G295), or
		// a copy of its own (HandOffChunkVoxels with an array)
		TSharedPtr<const TArray<FVoxelData>> ChunkVoxelData;
		int32 ChunkSize = VOXEL_DEFAULT_CHUNK_SIZE;
		float VoxelSize = 100.0f;

		bool operator<(const FPendingScatterGeneration& Other) const
		{
			return DistanceToViewer > Other.DistanceToViewer; // Farthest first, closest at back for O(1) pop
		}
	};

	/** Queue of pending scatter generations, sorted by distance */
	TArray<FPendingScatterGeneration> PendingGenerationQueue;

	/** Set of chunks in the pending queue (O(1) duplicate check) */
	TSet<FIntVector> PendingQueueSet;

	/** Maximum scatter generations per frame (0 = unlimited) */
	int32 MaxScatterGenerationsPerFrame = 2;

	/** Process pending scatter generation queue */
	void ProcessPendingGenerationQueue();

	/**
	 * The pending queue's entry whose chunk is nearest a viewer now (GetViewerDistance), of equal distances the one
	 * furthest back (G299). The queue is sorted by the distances its chunks had when queued, which go stale as a viewer
	 * moves while the queue is behind.
	 * @return The entry's index; the queue must not be empty
	 */
	int32 FindNearestPendingIndex() const;

	// ==================== Async Scatter Generation ====================

	/** Result from async scatter generation on thread pool */
	struct FAsyncScatterResult
	{
		FIntVector ChunkCoord;
		FChunkSurfaceData SurfaceData;
		FChunkScatterData ScatterData;
		TSet<int32> GeneratedTypeIDs;
		bool bSuccess = false;
		/** Worker time on the chunk (G28 timing): surface extraction, then spawn placement. */
		double ExtractSeconds = 0.0;
		double PlaceSeconds = 0.0;
		/** Surface points the extraction found (0 when it found none: no surface data cached). */
		int32 ExtractedPoints = 0;
	};

	/** The async results' worker timing since the last reset (G28), summed on the game thread as they are consumed. */
	struct FExtractionTiming
	{
		int64 Chunks = 0;
		int64 Points = 0;
		double ExtractSeconds = 0.0;
		double ExtractMaxSeconds = 0.0;
		double PlaceSeconds = 0.0;
		double PlaceMaxSeconds = 0.0;
	};
	FExtractionTiming ExtractionTiming;

	/** MPSC queue for completed async scatter results (written by thread pool, read by game thread) */
	TQueue<FAsyncScatterResult, EQueueMode::Mpsc> CompletedScatterQueue;

	/** The completed results taken from CompletedScatterQueue and not applied yet, in the order they arrived: applied
	 *  MaxProcessPerFrame a tick, the nearest first under a budget (G295). Game thread only. */
	TArray<FAsyncScatterResult> ReadyScatterResults;

	/** Chunks currently being processed asynchronously */
	TSet<FIntVector> AsyncScatterInProgress;

	/** Supplemental passes deferred because async scatter was in-flight.
	 *  E.g., LOD 0 mesh arrived while LOD > 0 trees are being generated.
	 *  Re-queued when async result arrives in ProcessCompletedAsyncScatter(). */
	TMap<FIntVector, FPendingScatterGeneration> DeferredSupplementalPasses;

	/**
	 * Queue the pass deferred behind a chunk's extraction, if there is one, now that the extraction's result is in.
	 * @param Completed the scatter types the chunk has by now: the pass leaves them out, and is dropped if none is left
	 */
	void RequeueDeferredPass(const FIntVector& ChunkCoord, const TSet<int32>& Completed);

	/** Per-chunk set of scatter type IDs that have been fully generated.
	 *  Types are cleared when they go out of SpawnDistance range,
	 *  allowing regeneration when the player returns. */
	TMap<FIntVector, TSet<int32>> CompletedScatterTypes;

	/** Maximum concurrent async scatter tasks */
	int32 MaxAsyncScatterTasks = 2;

	// ==================== Distance-Based Streaming ====================

	/**
	 * Generate scatter for definitions that have come into SpawnDistance range.
	 * Launches async tasks on the thread pool using cached surface data.
	 * Fully decoupled from the chunk generation async pipeline — uses its own
	 * DistanceStreamQueue and DistanceStreamInProgress tracking.
	 * Also clears CompletedScatterTypes entries for out-of-range definitions
	 * so they can regenerate when the player returns.
	 */
	void PerformDistanceSpawn(const FVoxelTickBudget* Budget = nullptr);

	/**
	 * Process completed distance stream results on game thread: MaxDistanceStreamResultsPerFrame a tick in the order they
	 * arrived, or under a limited budget the nearest first, the first always and the others while time is left (G295).
	 *
	 * @param Budget The tick's budget (null: every result up to the cap)
	 * @return The results waiting for a later tick
	 */
	int32 ProcessCompletedDistanceStream(const FVoxelTickBudget* Budget = nullptr);

	/**
	 * Make the distance pass's queued releases (PendingDistanceReleases): each chunk's types still on the chunk and still
	 * beyond their cleanup distance from every viewer, out of CompletedScatterTypes, the renderer and the spawn cache.
	 * Without a budget all of them, in the order the pass found them (the release before G295); under a limited budget
	 * the first chunk of the tick always, the others while time is left (G295).
	 *
	 * @param Budget The tick's budget (null: all of them)
	 */
	void ProcessPendingDistanceReleases(const FVoxelTickBudget* Budget);

	/**
	 * The distance pass's spawn part (PerformDistanceSpawn after its releases), or the part a pass the budget cut short
	 * left (G295).
	 *
	 * @param Budget The tick's budget
	 * @param bResume True to go on with the pass the budget cut short (no new releases, what is left of its quotas)
	 */
	void PerformDistanceSpawnPass(const FVoxelTickBudget* Budget, bool bResume);

	/** Result from async distance stream generation */
	struct FDistanceStreamResult
	{
		FIntVector ChunkCoord;
		FChunkScatterData ScatterData;
		TArray<int32> GeneratedTypeIDs;
		bool bSuccess = false;
	};

	/** Dedicated MPSC queue for distance stream results (separate from chunk generation) */
	TQueue<FDistanceStreamResult, EQueueMode::Mpsc> DistanceStreamQueue;

	/** The distance results taken from DistanceStreamQueue and not applied yet, in the order they arrived (G295) */
	TArray<FDistanceStreamResult> ReadyDistanceResults;

	/** The distance pass's releases not made yet (G295): per chunk, each type it found beyond its cleanup distance and that
	 *  distance. Made within the tick budget; checked again when made (still on the chunk, still out of range); an unload
	 *  or a regeneration drops the chunk's entry. Without a budget they are all made in the pass that found them. */
	TMap<FIntVector, TArray<TPair<int32, float>>> PendingDistanceReleases;

	/** A distance pass the budget cut short (a hand-off or a launch left): the next tick runs it again, before its
	 *  interval (G295) */
	bool bDistancePassCutShort = false;

	/** What is left of the current distance pass's quotas (MaxDistanceSpawnChunksPerPass each): the hand-offs at the
	 *  horizon and the launches. A new pass starts them again; a pass the budget cut short resumes with them (G295). */
	int32 DistancePassHandOffsLeft = 0;
	int32 DistancePassLaunchesLeft = 0;

	/** This Update's pieces, each part counting its own for the budget's first piece (G295) */
	int32 ReleasesThisTick = 0;
	int32 HandOffsThisTick = 0;
	int32 DistanceLaunchesThisTick = 0;

	/** The distance pass's hand-offs and launches the budget left for a later tick in this Update (G295) */
	int32 DistancePiecesHeld = 0;

	/** Chunks currently being processed by distance streaming (separate from AsyncScatterInProgress) */
	TSet<FIntVector> DistanceStreamInProgress;

	/** Maximum concurrent distance stream async tasks */
	int32 MaxDistanceStreamTasks = 4;

	/** Maximum distance stream results to process per frame */
	int32 MaxDistanceStreamResultsPerFrame = 8;

	/** Interval between distance streaming checks (seconds) */
	float DistanceStreamingInterval = 0.25f;

	/** Time accumulated since last distance streaming check */
	float TimeSinceLastDistanceCheck = 0.0f;

	/** Hysteresis multiplier for cleanup distance.
	 *  Scatter is removed at SpawnDistance * (1 + Hysteresis) to prevent thrashing.
	 *  E.g., 0.1 means remove at 110% of SpawnDistance, respawn at 100%. */
	float DistanceCleanupHysteresis = 0.1f;

	/** Maximum chunks to launch per distance-spawn pass */
	int32 MaxDistanceSpawnChunksPerPass = 8;

	/** Launch async scatter generation on thread pool */
	void LaunchAsyncScatterGeneration(FPendingScatterGeneration PendingData);

	/**
	 * Process completed async scatter results on game thread: MaxProcessPerFrame a tick, in the order they arrived, or
	 * under a limited budget the nearest the viewer first, the first always and the others while time is left (G295).
	 *
	 * @param Budget The tick's budget (null: every result up to the cap)
	 * @return The results left for a later tick
	 */
	int32 ProcessCompletedAsyncScatter(const FVoxelTickBudget* Budget = nullptr);

	/**
	 * Whether this tick's scatter work goes under the budget (G295): a limited budget and voxel.Scatter.TickBudget 1.
	 *
	 * @param Budget The tick's budget
	 * @return True to take the pieces nearest first while time is left
	 */
	static bool IsBudgeted(const FVoxelTickBudget* Budget);

	/**
	 * The entry nearest a viewer (GetViewerDistance of its chunk's centre) among Count entries, the earliest of equal
	 * ones, so a chunk's results keep the order they arrived in (G295).
	 *
	 * @param Count The entries
	 * @param ChunkOf An entry's chunk
	 * @return The index (INDEX_NONE when Count is 0)
	 */
	int32 FindNearestIndex(int32 Count, TFunctionRef<FIntVector(int32)> ChunkOf) const;

	// ==================== Statistics ====================

	/** Total chunks processed */
	int64 TotalChunksProcessed = 0;

	/** Surface extractions launched (GetTotalExtractionsLaunched) */
	int64 TotalExtractionsLaunched = 0;

	/** RegenerateChunkScatter calls (GetTotalRegenerations) */
	int64 TotalRegenerations = 0;

	/** The last Update's step timings (GetLastUpdateTimings) */
	FUpdateTimings LastUpdateTimings;

	/** Total surface points extracted */
	int64 TotalSurfacePointsExtracted = 0;

	/** Total spawn points generated */
	int64 TotalSpawnPointsGenerated = 0;
};
