// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Containers/Queue.h"
#include "VoxelCoreTypes.h"
#include "ChunkDescriptor.h"
#include "VoxelFaceSlabs.h"
#include "Tasks/Task.h"
#include "ChunkRenderData.h"
#include "LODTypes.h"
#include "IVoxelNoiseGenerator.h"
#include "VoxelTerrainConditioning.h"
#include "IVoxelMesher.h"
#include "VoxelMeshingTypes.h"
#include "VoxelSeamTransitionHolds.h"
#include "VoxelLODEvalSchedule.h"
#include "VoxelWorldComponentOwners.h"
#include "VoxelWaterTiles.h"
#include "VoxelStreamingViewerPolicy.h"
#include "VoxelConditioningSources.h"
#include "VoxelWaterBodySources.h"
#include "VoxelWaterLevels.h"
#include "VoxelTickBudget.h"
#include "VoxelStreamingBacklog.h"
#include <atomic>
#include "VoxelChunkManager.generated.h"

// Forward declarations
class UVoxelWorldConfiguration;
class FVoxelGPUNoiseGenerator;
class IVoxelLODStrategy;
class IVoxelMeshRenderer;
class UVoxelMaterialAtlas;
class FVoxelMaterialTable;
class UVoxelEditManager;
class UVoxelCollisionManager;
class UVoxelScatterManager;
class UVoxelWaterPropagation;
class FVoxelChunkWaterReader;
class FVoxelHydrologyNetwork;
class FVoxelSeamRegistry;
class FVoxelStreamingBenchmark;
struct FVoxelBenchConfig;
struct FVoxelSurfaceSample;
struct FVoxelClimateSample;
struct FVoxelReliefTop;
struct FVoxelCaveEntranceContext;
struct FVoxelCaveEntranceSettings;
enum class EVoxelSurfaceLayer : uint8;
struct FVoxelTreeClearings;
struct FVoxelTreeInstance;
struct FVoxelTreeVoxel;
class FVoxelFarField;
class UBoxComponent;
class UProceduralMeshComponent;
class UVoxelFarFieldPatchComponent;
struct FIslandBowlParams;
enum class EEditSource : uint8;
class FVoxelCaveEntrances;
struct FVoxelCaveEntranceSite;

/**
 * What a chunk manager's cave entrance cells have done and cost since Initialize (UVoxelChunkManager::GetCaveEntranceStats):
 * plain counts, written and read on the game thread. All zero on a world without entrances.
 */
struct FVoxelCaveEntranceStats
{
	/** Generation requests put back in the queue because a cell in their chunk's reach was not stored yet (each put-back counts) */
	int64 RequestsHeld = 0;
	/** Cell jobs started: a cell's context made on the game thread and its computation queued for a worker */
	int64 CellJobsStarted = 0;
	/** Cell jobs seen over: the store held their cell when the game thread looked again (the job's result, or the same cell stored first by the synchronous path) */
	int64 CellsStored = 0;
	/** Cells computed and stored on the calling thread by EnsureCaveEntranceCells and ListCaveEntrances (the synchronous request, the listing) */
	int64 CellsComputedHere = 0;
	/** The longest MakeCaveEntranceContext call made for a cell job, in ms of the game thread */
	double ContextMsMax = 0.0;
	/** The summed ms of the game thread's MakeCaveEntranceContext calls made for cell jobs */
	double ContextMsTotal = 0.0;
	/** The most cell jobs in flight at once (a held job counts) */
	int32 MaxCellJobsInFlight = 0;
	/** The cell jobs in flight now (a held job counts) */
	int32 CellJobsInFlight = 0;
};

/**
 * Where a chunk manager generates its chunks, and why: the first rule that keeps it off the GPU names the CPU (G289).
 */
enum class EVoxelGeneratorChoice : uint8
{
	/** The world allows the GPU and nothing in the process forbids it */
	GPU,
	/** The world's configuration asks for the CPU (bUseGPUGeneration false) */
	CPUConfigured,
	/** -VoxelForceCPU on the command line */
	CPUForcedBySwitch,
	/** voxel.Stream.GPUGeneration 0 */
	CPUForcedByCVar,
	/** The process cannot run the GPU path (a dedicated server process, -nullrhi, a commandlet: FVoxelGPUNoiseGenerator::CanRunInThisProcess) */
	CPUProcessCannotRunGPU,
};

/**
 * Internal chunk state tracking.
 */
USTRUCT()
struct FVoxelChunkState
{
	GENERATED_BODY()

	/** Chunk descriptor with voxel data */
	UPROPERTY()
	FChunkDescriptor Descriptor;

	/** Current state in the streaming lifecycle */
	UPROPERTY()
	EChunkState State = EChunkState::Unloaded;

	/** Target LOD level (updated immediately when LOD change is queued) */
	UPROPERTY()
	int32 LODLevel = 0;

	/** LOD level of the currently rendered mesh (updated when mesh is submitted to renderer) */
	UPROPERTY()
	int32 MeshedLODLevel = 0;

	/** Frame number when state last changed */
	UPROPERTY()
	int64 LastStateChangeFrame = 0;

	/** Frame number when last updated */
	UPROPERTY()
	int64 LastUpdateFrame = 0;

	/** Priority for processing queues */
	float Priority = 0.0f;

	/**
	 * An edit reached the chunk while its mesh was on a worker (world modes review G57): that mesh was built before the
	 * edit, so the chunk re-meshes once it lands. Cleared when a mesh is dispatched (it reads the edit layer then).
	 */
	bool bRemeshAfterMeshing = false;

	/**
	 * A mesh was submitted since the chunk's voxel data arrived, and with it the chunk's water flags were pulled across its
	 * faces from its neighbours (PropagateWaterFromNeighbors): a chunk wholly under a heightmap sea has none before that.
	 * Edit-driven water propagation reads the chunk only then (world modes review G58), and is told when it first becomes
	 * true (UVoxelWaterPropagation::OnChunkWaterSettled, G59).
	 */
	bool bWaterSettled = false;

	/** When the chunk's last mesh was submitted (FPlatformTime::Seconds; 0 = never): G296's measure of a mesh's age at its cook */
	double MeshSubmitSeconds = 0.0;

	/** When the chunk's last generation completed on its worker, until its first mesh submit after it (0 = none; G310) */
	double GenerationCompleteSeconds = 0.0;

	FVoxelChunkState() = default;

	explicit FVoxelChunkState(const FIntVector& InChunkCoord)
	{
		Descriptor.ChunkCoord = InChunkCoord;
	}
};

/**
 * Delegate fired when a chunk completes generation.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnChunkGenerated, FIntVector, ChunkCoord);

/**
 * Delegate fired when a chunk completes meshing and is visible.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnChunkLoaded, FIntVector, ChunkCoord);

/**
 * Delegate fired when a chunk is unloaded.
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnChunkUnloaded, FIntVector, ChunkCoord);

class UVoxelChunkManager;

/** What a chunk's own drawn mesh is against a collision cook's LOD when the cook launches (G296's measure). */
enum class EVoxelCollisionOwnMesh : uint8
{
	/** Drawn at the cook's LOD, of the current voxels (loaded, no mesh queued or on a worker) */
	DrawnAtLOD,
	/** A mesh at the cook's LOD is queued, on a worker or waiting for its submit */
	ComingAtLOD,
	/** Drawn or to be drawn at another LOD (a coarser band) */
	OtherLOD,
	/** No mesh drawn or coming */
	None,
	Count
};

/**
 * Where a chunk's drawn mesh and its 26 neighbours' stand when its collision cook launches (G296's measure): the share of
 * cooks that could take a mesh job's mesh (its own at the cook's LOD, the boundary band from seam meshers over neighbours
 * drawn at that LOD too).
 */
struct FVoxelCollisionMeshReach
{
	EVoxelCollisionOwnMesh Own = EVoxelCollisionOwnMesh::None;
	/** Seconds since the chunk's mesh was submitted (DrawnAtLOD only) */
	double OwnMeshAgeSeconds = 0.0;
	/** Neighbours drawn at the cook's LOD of current voxels */
	int32 NeighborsDrawnAtLOD = 0;
	/** Neighbours whose target LOD is the cook's and that have voxels (drawn there now or later) */
	int32 NeighborsTargetLOD = 0;
	/** Neighbours with voxel data */
	int32 NeighborsWithVoxels = 0;
};

/**
 * Fired at the end of every UVoxelChunkManager::Initialize, before the manager's first tick and so before it builds a
 * generation request (UVoxelChunkManager::OnInitialized). The manager is the one that started.
 */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnVoxelChunkManagerInitialized, UVoxelChunkManager& /*Manager*/);

/** Why a chunk was (re)queued for meshing — used to attribute re-mesh thrash in the benchmark. */
enum class EVoxelRemeshReason : uint8
{
	Other = 0,        // first-time mesh or uncategorised path
	LODTransition,    // the chunk's LOD level changed as the viewer moved
	Dirty,            // explicit dirty (voxel edit, forced remesh)
	Count
};

/**
 * What the streaming bench counts inside the chunk manager's pipeline: re-mesh churn by reason, seam meshes applied,
 * how long and how far chunks wait to unload (FVoxelStreamingBenchmark reads them through the manager's GetBench*
 * getters). The manager increments them where the work happens and resets them at a run's start (ResetBenchCounters).
 */
struct FVoxelStreamingCounters
{
	/**
	 * Re-mesh churn: mesh jobs launched for chunks that already had a mesh. Counted at launch, not when a
	 * chunk enters the meshing queue: the legacy whole-chunk path re-queues a chunk waiting for its
	 * neighbours every frame, and counting insertions reported those waits as re-meshes (G5, KC14).
	 */
	int64 RemeshCount = 0;

	/** Re-mesh thrash attributed by source (see EVoxelRemeshReason). */
	int64 RemeshByReason[static_cast<int32>(EVoxelRemeshReason::Count)] = {};

	/** Seam meshes applied during the active benchmark (UVoxelChunkManager::GetBenchSeamJobsCompleted). */
	int64 SeamJobsCompleted = 0;

	/**
	 * Chunks with a mesh submitted since they were loaded (to detect re-mesh churn): filled at every mesh submission,
	 * emptied of a chunk when its state is removed. Kept outside a benchmark too, so a run counts the re-meshes of
	 * chunks meshed before it started (G14: a bench started after a slower, cold PIE start had meshed fewer of them and
	 * counted about twice as many LOD re-meshes).
	 */
	TSet<FIntVector> EverMeshed;

	/**
	 * Why each queued chunk is waiting to mesh, recorded by AddToMeshingQueue while a benchmark runs and read
	 * when its job launches. The first reason wins: a deferral re-queue (Other) does not hide the LOD change
	 * or neighbour update that queued the chunk.
	 */
	TMap<FIntVector, EVoxelRemeshReason> QueuedRemeshReason;

	/** Unload-lag: per-chunk enqueue time + accumulated dwell (enqueue -> actual unload) stats. */
	TMap<FIntVector, double> UnloadEnqueueTimeSeconds;
	double UnloadLagSumMs = 0.0;
	double UnloadLagMaxMs = 0.0;
	int64 UnloadLagCount = 0;

	/** Unload distance: viewer-to-chunk distance at the moment of actual unload (uu) — how far
	 *  past the active radius chunks survive (the "lazy deletion" decision, distance form). */
	double UnloadDistSumUU = 0.0;
	double UnloadDistMaxUU = 0.0;

	/** Start a run's counts over, keeping the chunks meshed before the run (G14). */
	void Reset()
	{
		RemeshCount = 0;
		for (int64& C : RemeshByReason) { C = 0; }
		SeamJobsCompleted = 0;
		UnloadLagSumMs = 0.0;
		UnloadLagMaxMs = 0.0;
		UnloadLagCount = 0;
		UnloadDistSumUU = 0.0;
		UnloadDistMaxUU = 0.0;
		UnloadEnqueueTimeSeconds.Reset();
		QueuedRemeshReason.Reset();
	}
};

/**
 * Voxel Chunk Manager Component.
 *
 * Main streaming coordinator for voxel terrain. Manages the lifecycle of
 * chunks from loading through generation, meshing, and rendering.
 *
 * Responsibilities:
 * - Track chunk states (Unloaded, PendingGeneration, Generating, etc.)
 * - Query LOD strategy for streaming decisions
 * - Queue and process generation/meshing requests (time-sliced)
 * - Update renderer with completed meshes
 * - Handle LOD transitions
 *
 * This is a skeleton implementation. Actual generation and meshing
 * will be implemented in Phase 2.
 *
 * @see IVoxelLODStrategy
 * @see IVoxelMeshRenderer
 * @see Documentation/ARCHITECTURE.md
 */
/**
 * Where the loaded chunks are, seen from the streaming viewer (spherical Phase 6, WM-BP2 / WM-BP3): vox.Planet's voxel
 * reach and the streaming bench's residency columns. Plain data, built on demand by UVoxelChunkManager::GetResidencySnapshot.
 */
struct VOXELSTREAMING_API FVoxelResidencySnapshot
{
	/** Chunks the streaming holds (UVoxelChunkManager::GetLoadedChunkCount: loaded or on their way). */
	int32 Tracked = 0;

	/** Of them, chunks in state Loaded (meshed and drawn). */
	int32 Ready = 0;

	/** Ready chunks per committed LOD level (index = LOD). */
	TArray<int32> ByLOD;

	/**
	 * Tracked chunks per layer. A planet's layers are radial: floor(altitude of the chunk centre over the datum / chunk
	 * size), so layer 0 is the chunk-thick slab just above WorldRadius and -1 the one below it; a heightmap world's are
	 * the chunk Z.
	 */
	TMap<int32, int32> ByLayer;

	/** True when ByLayer is keyed by radial layer (a planet). */
	bool bRadialLayers = false;

	/** The viewer the distances are measured from (the streaming viewer of the last tick). */
	FVector Viewer = FVector::ZeroVector;

	/** The viewer's altitude over the datum (planet), else its Z over WorldOrigin. */
	double ViewerAltitude = 0.0;

	/** Farthest tracked chunk centre from the viewer (3D), 0 with none. */
	double MaxDistance = 0.0;

	/**
	 * Farthest tracked chunk centre from the viewer's ground point, as the LOD strategy measures its horizons
	 * (IVoxelLODStrategy::GetStreamingHorizon): on a planet along the ground from the terrain under the viewer (spherical
	 * Phase 6, WM-BP8), on a heightmap world from the viewer's XY (2D distance).
	 */
	double MaxGroundDistance = 0.0;

	/** Lowest and highest tracked chunk centre altitude (as ViewerAltitude). */
	double MinChunkAltitude = 0.0;
	double MaxChunkAltitude = 0.0;

	/** The camera the streaming follows; on a planet the streaming viewer may lie under it (the descent prefetch, WM-BP10). */
	FVector Camera = FVector::ZeroVector;

	/** How far under the camera the streaming viewer is, along local down (uu; 0 = at the camera). */
	double StreamingLead = 0.0;

	/** Planets: the voxel window is suspended above the cut-over, the far field alone drawing the planet (WM-BP10). */
	bool bWindowSuspended = false;

	/**
	 * Planets: the cut-over altitude in force, the altitude under which a suspended window resumes, and the streaming
	 * viewer's altitude over the surface under it (uu).
	 */
	double CutoverAltitude = 0.0;
	double CutoverResumeAltitude = 0.0;
	double ViewerSurfaceAltitude = 0.0;
};

/**
 * What the game module adds to the voxel world's report (vox.Planet / vox.World), each note at its place in a line (code
 * review CR2, FW-18 / CM-34: the plugin owns the voxel.* diagnostics; voxel.World.Stats prints the report with no notes).
 */
struct FVoxelWorldReportNotes
{
	/** After the streaming viewer's place in the reach line (" (the orbit camera)"). */
	FString Viewer;

	/** At the end of the cut-over line (a flight in progress, the landing hold). */
	FString Cutover;
};

/**
 * A planet's far field (spherical Phase 6, D19: the analytic surface beyond the voxel window) as the bench and vox.Planet
 * report it. Inactive (all zero) until a far field exists.
 */
struct VOXELSTREAMING_API FVoxelFarFieldStats
{
	/** A far field is built and drawn. */
	bool bActive = false;

	/** Game-thread time of its last update (ms). */
	float UpdateMs = 0.0f;

	/**
	 * Of UpdateMs (G282): the selection (FVoxelFarField::Update: builds taken, patches selected, builds launched) and the
	 * components (the presenter: patches built made into components, shown and hidden); the edge patches whose covered
	 * state the selection worked out again, and the chunk lookups that took.
	 */
	float SelectMs = 0.0f;
	float ApplyMs = 0.0f;
	int32 CoveredTests = 0;
	int32 CoveredChunkLookups = 0;

	/**
	 * G293: the last update was skipped (nothing to change: voxel.World.FarFieldIncremental), the covered answers it kept
	 * without a test (none of the patch's chunks changed state), and the updates skipped in all
	 */
	bool bSkipped = false;
	int32 CoveredKept = 0;
	int64 SkippedUpdates = 0;

	/**
	 * G293's checking mode (voxel.World.FarFieldCheck), in all: skips that would have changed the selection, kept covered
	 * answers a test changed; and the skips and kept covers it checked
	 */
	int64 CheckSkipDifferences = 0;
	int64 CheckCoveredDifferences = 0;
	int64 CheckSkips = 0;
	int64 CheckCovered = 0;

	/**
	 * G304 (voxel.World.FarFieldSubtreeSkip): the last walk's settled subtrees skipped and their patches; the checking mode's
	 * subtrees that would have been skipped, and those whose visit changed what they selected, in all
	 */
	int32 SubtreesSkipped = 0;
	int32 PatchesSkipped = 0;
	int64 CheckSubtreeSkips = 0;
	int64 CheckSubtreeDifferences = 0;

	/** Patches in its trees, and the ones drawn (outside the voxel window's hole). */
	int32 Patches = 0;
	int32 DrawnPatches = 0;

	/** Patch meshes built or rebuilt in the last update, and the memory its meshes hold (MB, CPU and GPU copies, estimated) */
	int32 PatchesBuilt = 0;
	float MemoryMB = 0.0f;

	/** Drawn patches drawing their terrain, and their sea */
	int32 DrawnTerrain = 0;
	int32 DrawnSea = 0;

	/** Edge patches whose terrain is hidden because every voxel chunk under them is drawn (the hole) */
	int32 HiddenEdge = 0;

	/** Builds waiting or in flight, builds in all, and their mean time on the build threads (ms) */
	int32 BuildsPending = 0;
	int64 TotalBuilt = 0;
	float BuildMsMean = 0.0f;

	/** The far field draws the sea (the sea sphere's sag is past its budget: at scale) */
	bool bDrawsSea = false;

	/** Patch components alive (built patches, shown or not) */
	int32 Components = 0;

	/**
	 * Stand-ins over the voxel window (visual polish VP4): patches drawn in the last update because a patch under them was
	 * not ready, reaching into the window, where their coarse surface shows through the voxel terrain; the coarsest one's
	 * level (-1 none); in all, and the updates that had any
	 */
	int32 StandIns = 0;
	int32 StandInMinLevel = -1;
	int64 TotalStandIns = 0;
	int64 StandInUpdates = 0;

	/**
	 * Updates run again in a frame for the camera it renders with, after a cut (visual polish F4.3:
	 * UVoxelChunkManager::UpdateFarFieldForCamera), in all
	 */
	int64 CameraUpdates = 0;
};

/**
 * The chunk manager's work for the camera a frame renders with (visual polish F4.3; world modes review WM-MP4). The chunk
 * manager ticks in TG_PrePhysics, before the player camera managers update (UWorld::Tick: after TG_PostPhysics), so its
 * camera is the frame before's; this runs in TG_PostUpdateWork, after them (UVoxelChunkManager::TickAfterCameraUpdate):
 * after a cut the far field updates again for this frame's camera, and so do the streaming decisions.
 */
USTRUCT()
struct FVoxelFarFieldCameraTickFunction : public FTickFunction
{
	GENERATED_BODY()

	/** The chunk manager this ticks */
	class UVoxelChunkManager* Target = nullptr;

	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
	virtual FString DiagnosticMessage() override;
	virtual FName DiagnosticContext(bool bDetailed) override;
};

template<>
struct TStructOpsTypeTraits<FVoxelFarFieldCameraTickFunction> : public TStructOpsTypeTraitsBase2<FVoxelFarFieldCameraTickFunction>
{
	enum
	{
		WithCopy = false
	};
};

/**
 * A viewer beside the streaming viewer (G217): on a server, the pawn of a player other than the first, whose camera the
 * streaming follows. The chunk manager gathers them every tick (UVoxelChunkManager::GetFurtherViewers).
 */
struct FVoxelFurtherViewer
{
	/** The pawn's position */
	FVector Position = FVector::ZeroVector;

	/** The pawn's velocity (its collision shell's lead and path coverage) */
	FVector Velocity = FVector::ZeroVector;
};

UCLASS(ClassGroup = (Voxel), meta = (BlueprintSpawnableComponent))
class VOXELSTREAMING_API UVoxelChunkManager : public UActorComponent
{
	GENERATED_BODY()

public:
	UVoxelChunkManager();
	/** Out of line, as the destructor: the owners below are forward-declared, and UHT's generated vtable-helper
	 * constructor would destroy them incomplete. */
	UVoxelChunkManager(FVTableHelper& Helper);
	/** Out-of-line (defaulted in .cpp) so the TUniquePtr<FVoxelSeamRegistry> deleter sees the complete type. */
	virtual ~UVoxelChunkManager() override;

	// ==================== UActorComponent Interface ====================

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// ==================== Initialization ====================

	/**
	 * Initialize the chunk manager with configuration.
	 *
	 * Must be called before the manager can process chunks.
	 * Sets up LOD strategy, renderer, and internal state.
	 *
	 * @param InConfig World configuration asset
	 * @param InLODStrategy LOD strategy to use (ownership transferred)
	 * @param InRenderer Mesh renderer to use (ownership NOT transferred)
	 */
	void Initialize(
		UVoxelWorldConfiguration* InConfig,
		IVoxelLODStrategy* InLODStrategy,
		IVoxelMeshRenderer* InRenderer
	);

	/**
	 * Shutdown and cleanup all resources.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	void Shutdown();

	/**
	 * Check if manager is initialized and ready.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	bool IsInitialized() const { return bIsInitialized; }

	/**
	 * A chunk manager has started: fired at the end of every manager's Initialize, in every world, before that manager's
	 * first tick. Whatever supplies terrain conditioning or water bodies registers on it (AddTerrainConditioner,
	 * AddConditioningLine, AddConditioningZone, AddWaterBody, AddWaterBodySource), since a chunk whose generation request
	 * is built before a source is registered generates without it and is not generated again: the game's POI conditioner
	 * and UVoxelTerrainLineComponent both do (G187).
	 * A handler checks the manager's world against its own. Static, so a subsystem made before the world's actors can
	 * bind before any manager exists.
	 */
	static FOnVoxelChunkManagerInitialized OnInitialized;

	// ==================== Finding the manager ====================

	/**
	 * The world's chunk manager: the first UVoxelChunkManager component on any actor of World, the one finder every
	 * system uses (code review CR2: CM-02, VCP-23, POI-25). The last hit is cached, so a hot caller (a movement
	 * component's tick) pays no actor iteration; a manager's Shutdown drops the cache.
	 *
	 * @param World The world to search (null returns null).
	 * @param bRequireInitialized true: only a manager whose Initialize has run (gameplay, POI, the map and PCG);
	 *        false: any manager, initialized or not (navigation binds before initialization).
	 * @return The manager, or null when the world has none.
	 */
	static UVoxelChunkManager* Find(const UWorld* World, bool bRequireInitialized = true);

	/** Every chunk manager component in World, in actor order, initialized or not (the console commands' loop). */
	static TArray<UVoxelChunkManager*> FindAll(const UWorld* World);

	// ==================== Streaming Control ====================

	/**
	 * Enable or disable chunk streaming.
	 *
	 * When disabled, no new chunks will be loaded or unloaded.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	void SetStreamingEnabled(bool bEnabled);

	/**
	 * Check if streaming is enabled.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	bool IsStreamingEnabled() const { return bStreamingEnabled; }

	/**
	 * Force update of streaming state.
	 *
	 * Call to immediately process streaming decisions without
	 * waiting for the next tick.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	void ForceStreamingUpdate();

	// ==================== Chunk Requests ====================

	/**
	 * Mark a chunk as dirty (needs remeshing).
	 *
	 * @param ChunkCoord Chunk coordinate to mark dirty
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	void MarkChunkDirty(const FIntVector& ChunkCoord);

	/**
	 * Re-mesh every loaded chunk in place and rebuild every seam they touch, without moving the LOD (voxel.Mesh.RemeshAll:
	 * the way to see a mesher cvar change mid-session, as the meshers read theirs per job). It works with streaming paused,
	 * the usual way to hold a scene for an A/B (G115): the paused tick then launches these chunks' meshes and builds their
	 * seams, and nothing else of the queue. A chunk already queued for another mesh (a LOD change) keeps that request.
	 *
	 * @return The chunks marked for re-meshing
	 */
	int32 RemeshAllLoadedChunks();

	// ==================== Queries ====================

	/**
	 * Get the current state of a chunk.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return Chunk state (Unloaded if not tracked)
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	EChunkState GetChunkState(const FIntVector& ChunkCoord) const;

	/**
	 * Check if a chunk is fully loaded and visible.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return True if chunk is in Loaded state
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	bool IsChunkLoaded(const FIntVector& ChunkCoord) const;

	/**
	 * Get total number of tracked chunks (all states).
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	int32 GetTotalChunkCount() const { return ChunkStates.Num(); }

	/**
	 * Get number of fully loaded chunks.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	int32 GetLoadedChunkCount() const;

	/**
	 * Get number of chunks pending generation.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	int32 GetPendingGenerationCount() const { return GenerationQueue.Num(); }

	/**
	 * Get number of chunks pending meshing.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	int32 GetPendingMeshingCount() const { return MeshingQueue.Num(); }

	/**
	 * Get all loaded chunk coordinates.
	 *
	 * @param OutChunks Array to fill with coordinates
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	void GetLoadedChunks(TArray<FIntVector>& OutChunks) const;

	/**
	 * Get the chunk coordinate containing a world position.
	 *
	 * @param WorldPosition Position in world space
	 * @return Chunk coordinate
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	FIntVector WorldToChunkCoord(const FVector& WorldPosition) const;

	/**
	 * The voxel at a world position as the chunk holds it, without the edit layer: generation's voxel, with the water
	 * flags the generated pull set; a flood an edit caused lives in the edit layer and is not here (GetVoxelAt has it).
	 * Returns Air if the position is in an unloaded or ungenerated chunk. GetVoxelAtWorldPosition until CR3.
	 *
	 * @param WorldPosition Position in world space
	 * @return Voxel data at that position
	 */
	FVoxelData GetGeneratedVoxelAt(const FVector& WorldPosition) const;

	/**
	 * The voxel at a world position as it is: GetGeneratedVoxelAt with the chunk's edit layer applied (player and system
	 * edits, edit-driven floods). Returns Air for unloaded/ungenerated chunks. Game thread only.
	 * GetEditMergedVoxelAtWorldPosition until CR3 (the glossary's "voxel": the read with edits is the plain one).
	 */
	FVoxelData GetVoxelAt(const FVector& WorldPosition) const;

	/**
	 * Start the snapshots of a neighbourhood's far-compressed chunks (the chunk and its 26 neighbours) decoding on workers
	 * ahead of their readers (world modes review G65). A chunk queued for a mesh or a collision cook is about to be read
	 * with its neighbours (its seam jobs, the water pull at its mesh's completion, the cook): each reads the snapshot,
	 * decoded by then, instead of expanding the chunk on the game thread. Chunks that are resident, empty or edited are
	 * left alone.
	 *
	 * @param ChunkCoord Centre of the neighbourhood
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Streaming")
	void PrefetchVoxelSnapshotsAround(const FIntVector& ChunkCoord);

	/**
	 * Snapshots of far-compressed chunks decoded on workers this session (G65; voxel.FarCompression.Decodes reports it).
	 *
	 * @return Decode tasks launched
	 */
	int64 GetSnapshotDecodeCount() const { return SnapshotDecodeTasks; }

	/**
	 * The snapshot cache's age sweep this session (G344): the last references it dropped (arrays and shells no other
	 * reader held, so dropping them frees them), counted where they went.
	 *
	 * @param OutOnWorker      Last references handed to a worker task (voxel.Snapshot.ReleaseOnWorker 1)
	 * @param OutOnGameThread  Last references freed in the sweep itself, on the game thread (voxel.Snapshot.ReleaseOnWorker 0)
	 */
	void GetSnapshotSweepReleases(int64& OutOnWorker, int64& OutOnGameThread) const
	{
		OutOnWorker = SnapshotCounters.SweepReleasedOnWorker;
		OutOnGameThread = SnapshotCounters.SweepFreedOnGameThread;
	}

	/** Wait until the worker tasks dropping what the age sweep evicted have run (G344; tests). Game thread. */
	void WaitForSnapshotReleases();

	/**
	 * The seam snapshot cache's contents and session counters (world modes review G69): entries and MB by how they were
	 * made (copied from a resident chunk, with edits, decoded from a compressed or a uniform chunk), by the reader that
	 * made them and the last that read them, by age since their last read and by reads; how many workers still hold;
	 * what was made, read, replaced, evicted and removed this session.
	 *
	 * @return Multi-line description (voxel.Snapshot.Stats logs it)
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Streaming|Debug")
	FString DescribeSnapshotCache() const;

	/** Clear the snapshot cache's session counters (voxel.Snapshot.Stats reset). */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Streaming|Debug")
	void ResetSnapshotCacheCounters()
	{
		SnapshotCounters = FSnapshotCacheCounters();
		RecentlyEvictedSnapshots.Reset();
		FMemory::Memzero(FaceSlabsMade, sizeof(FaceSlabsMade));
		ShellHits = 0;
		VoxelResidencyStats::ResetSharedArrayClones();
	}

	/**
	 * A chunk's edit-merged voxels as a shared, immutable snapshot (ChunkSize^3, chunk-local index
	 * X + Y*CS + Z*CS*CS). Built at most once per chunk content version and shared with the seam pipeline and the
	 * async collision cooks, so readers outside streaming (the map's edit overlay, QA R22) get edit-aware data
	 * without another full copy. Workers may keep the snapshot alive for as long as they need it. Game thread only.
	 * Not a UFUNCTION: TSharedPtr cannot be exposed to Blueprint.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return The snapshot, or null when the chunk has no voxel data
	 */
	TSharedPtr<const TArray<FVoxelData>> GetVoxelSnapshot(const FIntVector& ChunkCoord);

	/**
	 * GetVoxelSnapshot without waiting here: a far-compressed chunk's snapshot may still be decoding on a worker (G65), and
	 * the decode to wait for comes back instead of running on the game thread (G310: the collision manager's arrival check
	 * reads it a tick later). Game thread only.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param OutReady Receives the decode to wait for (invalid when the snapshot is filled now)
	 * @return The snapshot (filled once OutReady completes), or null when the chunk has no voxel data
	 */
	TSharedPtr<const TArray<FVoxelData>> GetVoxelSnapshotNoWait(const FIntVector& ChunkCoord, UE::Tasks::FTask& OutReady);

	/**
	 * Whether a chunk has voxel data (resident or compressed), i.e. whether GetVoxelSnapshot would return one.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return True if the chunk is tracked and its voxel data is available
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	bool HasChunkVoxelData(const FIntVector& ChunkCoord) const;

	/**
	 * The LOD level a tracked chunk streams at (its state's LODLevel), for diagnostics (voxel.World.VoxelAt). Game thread
	 * only.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return The chunk's LOD level, or INDEX_NONE when the chunk is not tracked
	 */
	int32 GetChunkLODLevel(const FIntVector& ChunkCoord) const;

	/**
	 * Whether a chunk's voxels are held far-compressed (EVoxelDataResidency::Compressed): a settled chunk of a far band
	 * of the streaming viewer's and, in a further viewer's ground window, of that viewer's too (G217).
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return True if the chunk is tracked and its voxel data is in the compressed side buffer
	 */
	bool IsChunkFarCompressed(const FIntVector& ChunkCoord) const;

	/**
	 * A chunk held uniform (every voxel one value: EVoxelDataResidency::Uniform) with no edits (G283): what a reader of it
	 * gets is that one voxel everywhere, known without its snapshot.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param OutValue Receives the voxel when the chunk is uniform
	 * @return True if the chunk is tracked, held uniform and has no edits
	 */
	bool GetUniformVoxel(const FIntVector& ChunkCoord, FVoxelData& OutValue) const;

	/**
	 * Whether a chunk's water flags are in place: it has voxel data and has submitted a mesh since that data arrived, which
	 * pulls the flags across its faces from its neighbours (PropagateWaterFromNeighbors; a chunk wholly under a heightmap
	 * sea gets all of its water that way). Edit-driven water propagation reads a chunk only then (world modes review G58).
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return True if the chunk has voxel data with its water flags pulled
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	bool IsChunkWaterSettled(const FIntVector& ChunkCoord) const;

	/**
	 * EDIT-AWARE surface on the local up-line through a position, in any world mode (spherical SP-A3): the form of
	 * QueryEditMergedSurface that works on a planet. Heightmap modes run QueryEditMergedSurface at (X, Y) and return
	 * Position (X, Y, Height). On a planet it starts from the analytic surface along the direction from the centre and
	 * walks a digital line of edit-merged voxels along local up, one chunk either side (one voxel read per step, as the
	 * column does) to the topmost solid voxel with air above it, then finds the crossing on the up-line itself in the
	 * trilinear edit-merged density around it; the normal from that density's gradient (turned toward local up), the
	 * slope against local up. False when no loaded chunk holds the surface there (the caller falls back to
	 * GetGeneratedSurfacePoint or FVoxelSurfaceQuery::SampleSurfacePoint). Game thread only.
	 *
	 * @param WorldPos Any position on the up-line
	 * @param OutSample The surface (Position, Normal, Up, SlopeDegrees, Altitude, MaterialID, BiomeID)
	 * @return true if a loaded edit-merged surface was found
	 */
	bool QueryEditMergedSurfacePoint(const FVector& WorldPos, FVoxelSurfaceSample& OutSample) const;

	/**
	 * The surface ladder at a position, in any world mode (code review CR2, CM-21: the one entry over the three rungs):
	 * the natural surface (the world mode's, no zones), the generated surface (the conditioning zones there applied, and
	 * on a block world the top face of the block column's topmost block, as GetGeneratedSurfacePoint gives it), or the
	 * edit-merged surface of the loaded voxels (QueryEditMergedSurfacePoint; false where none is loaded). The natural and
	 * generated rungs sample the conditions through FVoxelSurfaceQuery::SampleSurfacePoint (the biome pipeline, no loaded
	 * chunk needed) and always succeed once the manager is initialized. On a world whose generated rung reads the 3D relief
	 * (HasGeneratedRelief) the generated sample is at the relief's top (GetGeneratedReliefTop's Z), its normal and slope
	 * the field's and its material read at that Z; the natural rung stays at the height (D233). On a block world with the
	 * relief it is at the made top (the same Z), its normal up and its slope 0 (a block world with no relief gives the
	 * terrain's), its material and biome read at the top block's own voxel but as the surface layer (depth 0), so two
	 * points of one block answer alike (D435); where generation counts that block as deeper than the surface layer, the
	 * material here is not the block's own. On a smooth world the sample reads the column at float X and Y (SampleSurfacePoint), GetGeneratedReliefTop
	 * at doubles: the two read the same column only to a float's step in X and Y, about 1e-4 uu near the origin but about
	 * 0.06 uu at 10 km and 1 uu at 100 km (1e7 uu).
	 * Game thread only.
	 *
	 * @param WorldPos Any position on the up-line
	 * @param Layer Which rung
	 * @param OutSample The surface (Position, Normal, Up, SlopeDegrees, Altitude, MaterialID, BiomeID)
	 * @return true when the rung has a surface there
	 */
	bool QuerySurfacePoint(const FVector& WorldPos, EVoxelSurfaceLayer Layer, FVoxelSurfaceSample& OutSample) const;

	/**
	 * The climate at a position (the weather plan's P2): the three dimensionless fields the biome there came from
	 * (FVoxelSurfaceQuery::QueryClimateAt at the generated surface on the position's up-line, with the conditioning zones
	 * there), the surface's altitude, the latitude on a planet and the local up. Game thread only.
	 *
	 * @param WorldPos Any position on the up-line
	 * @param OutSample The climate (invalid, fields 0, when the world has no valid biome configuration)
	 * @return true once the manager is initialized and the sample is valid
	 */
	bool GetClimateAt(const FVector& WorldPos, FVoxelClimateSample& OutSample) const;

	/**
	 * The generated (analytic) surface point on the local up-line through a position, without loaded chunks (spherical
	 * SP-A3): in heightmap modes (X, Y) at the generated column's height (the continentalness-modulated base terrain with the
	 * conditioning zones there, as generation produces it; on a block world the top of the block column's topmost block,
	 * WM-C5), the far-band estimate for a caller that stands something on the ground, such as spawn and navigation (the
	 * near band's edits are QueryEditMergedSurfacePoint's); on a planet the terrain along the direction from the centre
	 * with the planet zones there applied (SP-B10), as the planet generator conditions it. GetSurfacePointAt is the world
	 * mode's natural surface, without zones. The one generated rung (code review CR2, CM-21).
	 *
	 * On a world whose generated rung reads the 3D relief (HasGeneratedRelief) the point is (X, Y) at the relief's top,
	 * GetGeneratedReliefTop's Z: the highest ground generation makes on the column, rock standing over the height
	 * included (D223); on a block world with the relief that is the made top, the top face of the highest block generation
	 * makes in the column (D435). Everywhere else it is GetGeneratedHeightPoint's, bit for bit. A reader the design keeps
	 * on the height (siting, hydrology, the map's altitude) calls GetGeneratedHeightPoint instead. Game thread (the
	 * conditioning and the water bodies are gathered on it).
	 *
	 * @param WorldPos Any position on the up-line
	 * @return World position of the surface point (WorldPos before Initialize)
	 */
	FVector GetGeneratedSurfacePoint(const FVector& WorldPos) const;

	/**
	 * The generated height on the position's up-line: GetGeneratedSurfacePoint without the 3D relief (the conditioning
	 * applied, the height's block top on a block world, the planet's conditioned surface). For a reader the design keeps on
	 * the height (the terrain variety plan: siting, roads, water, the map, the viewer's altitude). Game thread.
	 *
	 * @param WorldPos Any position on the up-line
	 * @return World position of the height point (WorldPos before Initialize)
	 */
	FVector GetGeneratedHeightPoint(const FVector& WorldPos) const;

	/**
	 * The 3D relief's top on a heightmap column with its normal and the column's amplitude: FVoxelSurfaceQuery::GetReliefTop
	 * with this world's conditioning over the column and the columns one voxel either way (whose heights its slope weight
	 * and normal read), the water gathered for it as a reader of a chunk's voxels gathers it
	 * (GatherWaterLevelsForChunkReader: every body within the relief's water margin) and the voxel grid's Z origin. On a
	 * block world with the relief it is the made top (D435): FVoxelSurfaceQuery::GetReliefBlockTop of the block column
	 * holding (X, Y), all of it read at the column's corner, so Z is the top face of the highest block generation makes
	 * (caves and trees not read), Height the generated height at the corner (not its block top), the normal up. Where
	 * the generated rung does not read the relief (HasGeneratedRelief false: no relief, a planet, the
	 * development switch voxel.Relief.ReadersOnHeight at 1) it is the height's form: Z and Height are
	 * GetGeneratedHeightPoint's Z, the amplitude 0, the normal the height's (its central differences one voxel either way;
	 * up on a block world, the local up on a planet). Game thread.
	 *
	 * @param WorldX World X of the column
	 * @param WorldY World Y of the column
	 * @return The top (Z 0 and Height 0 before Initialize)
	 */
	FVoxelReliefTop GetGeneratedReliefTop(double WorldX, double WorldY) const;

	/**
	 * Whether this world's generated rung reads the 3D relief: the world mode has the relief (a plane or an island with a
	 * terrain shape asset whose relief is on, smooth or of blocks (D435), never a planet) and, outside Shipping, the
	 * development switch voxel.Relief.ReadersOnHeight is 0. Every reader that chooses between the relief's top and the
	 * height asks this, never the switch. Any thread while the manager is initialised: it reads the configuration and the
	 * world mode without a lock, and the switch with GetValueOnAnyThread.
	 *
	 * @return True when GetGeneratedSurfacePoint answers with the relief's top
	 */
	bool HasGeneratedRelief() const;

	/**
	 * The ground the descent prefetch stops over, at a camera's column (ApplyDescentPrefetch's ground function): on a
	 * planet the distance from the centre of the terrain along the direction; on a heightmap world the generated height
	 * at the camera's (X, Y), raised by the relief's reach above (IVoxelWorldMode::GetReliefReach) where the generated
	 * rung reads the relief (and by a voxel more on a block world, whose top block can stand that far over the reach), so
	 * the prefetch never ends under the relief's top at that column and pays for no walk; then
	 * the water's level over the camera where it lies higher (D233). Game thread.
	 *
	 * @param Up Local up at the camera
	 * @param Camera The camera's position
	 * @return The ground's height in the terms of the world (the distance from the centre on a planet, world Z otherwise)
	 */
	double GetDescentPrefetchGround(const FVector& Up, const FVector& Camera) const;

	/**
	 * Whether a position is inside the ground generation makes there: the single-voxel reader
	 * (FVoxelSurfaceQuery::GenerateVoxelAt, with this world's conditioning, caves and water at the point) gives a density
	 * at or over the surface threshold. Caves are air, and so are the cave entrances' tunnels whose cells are stored (none
	 * is computed here: GetCaveEntrances); edits and voxel trees are not read (the loaded voxels answer for
	 * those). Any world mode; on a block world the position reads the block holding it (the voxel at its lower corner on
	 * the grid). Reads the voxel generation makes whatever voxel.Relief.ReadersOnHeight says. On a heightmap world the
	 * cave carve takes biome 0, as GenerateVoxelAt does there without a hint. Game thread.
	 *
	 * @param WorldPos The position
	 * @return True when the generated voxel there is solid; false before Initialize
	 */
	bool IsUnderGeneratedGround(const FVector& WorldPos) const;

	/**
	 * The level of the surface under a position (the generated terrain on the up-line through it, or the water over it
	 * where that lies higher: the sea, a lake or a river reach, SampleWater), as a flight level: a distance from the
	 * centre on a planet, world Z on a heightmap world (what debug flight holds, UVCMovementComponent::GetFlightLevel;
	 * code review CR2, FW-20). The generated terrain is GetGeneratedSurfacePoint's: on a world whose generated rung reads
	 * the 3D relief (HasGeneratedRelief) the relief's top (a roof or a floating rock's top over a hollow, a hollow's carved
	 * ground under the height; on a block world the made top), so a column the relief carved under the water's level
	 * answers with the water and a column it raised over the level answers with its top (D233).
	 * @param WorldPos Any position on the up-line
	 * @param bOutSea Whether water is the surface there
	 * @return The level
	 */
	double GetSurfaceOrSeaLevel(const FVector& WorldPos, bool& bOutSea) const;

	// ==================== World Bounds and Local Frame (WM-A2) ====================
	// The configured world mode's bounds and frame (IVoxelWorldMode), for Blueprint and for game plugins, which reach
	// them through the world actor's chunk manager like the surface queries above. Before Initialize (no world mode)
	// they describe an unbounded heightmap world: inside everywhere, +Z up, altitude = Z, surface = (0, X, Y).

	/**
	 * Whether the vertical line at (X, Y) passes through the world (an island's R + falloff footprint; always on a
	 * plane). Use it to keep placement, exploration, spawning and navigation inside the world.
	 *
	 * @param WorldX World X
	 * @param WorldY World Y
	 * @return True when (X, Y) is inside the world's footprint
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool IsInsideWorld(double WorldX, double WorldY) const;

	/**
	 * Where the world ends: unbounded (plane), a circle or rectangle footprint (island), a shell (planet).
	 *
	 * @return The world's bounds
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVoxelWorldBounds GetWorldBounds() const;

	/**
	 * Local up at a world position (+Z in heightmap modes, radial on a planet).
	 *
	 * @param WorldPos World position
	 * @return Unit up vector
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVector GetUpVectorAt(const FVector& WorldPos) const;

	/**
	 * Signed height above the datum (SeaLevel in heightmap modes, the planet radius on a planet).
	 *
	 * @param WorldPos World position
	 * @return Altitude along the local up
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	float GetAltitudeAt(const FVector& WorldPos) const;

	/**
	 * A world position's surface coordinate, the key for 2D systems: (0, X, Y) in heightmap modes, a cube face and
	 * (U, V) on a planet.
	 *
	 * @param WorldPos World position
	 * @return Surface coordinate
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVoxelSurfaceCoord WorldToSurface(const FVector& WorldPos) const;

	/**
	 * The world position at a surface coordinate and an altitude above the datum (inverse of WorldToSurface).
	 *
	 * @param Coord Surface coordinate
	 * @param Altitude Height above the datum
	 * @return World position
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVector SurfaceToWorld(const FVoxelSurfaceCoord& Coord, float Altitude) const;

	/**
	 * The analytic terrain surface on the local up-line through a position, with its outward normal (spherical SP-A1):
	 * the point at (X, Y) in heightmap modes, along the direction from the centre on a planet. No caves, conditioning
	 * zones or edits (GetGeneratedSurfacePoint and QueryEditMergedSurfacePoint add those in heightmap modes).
	 *
	 * This is the Natural rung: the world mode's height, which the 3D relief is not in. A caller that stands something on
	 * the ground (a spawn, a placed thing) calls GetGeneratedSurfacePoint, which answers with the relief's top on a world
	 * that has one (D233).
	 *
	 * @param WorldPos Any position on the up-line
	 * @return The surface point, its normal and its altitude
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVoxelTerrainSurfacePoint GetSurfacePointAt(const FVector& WorldPos) const;

	/**
	 * Whether this world's walking surface is block tops (cubic meshing in a heightmap world mode; world modes review
	 * WM-C5, KC6). There GetGeneratedSurfacePoint and QueryEditMergedSurfacePoint return the top face of
	 * the block column's topmost block, not the density isosurface up to a block under it, and anything placed on a pad or
	 * the generated ground should stand on SnapToBlockTop of its height.
	 *
	 * @return True in a cubic heightmap world
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool IsBlockSurface() const;

	/**
	 * The walking surface for a generated column height: in a block world the top face of the topmost block the generator
	 * makes from it (FVoxelBlockSurface::BlockTopForHeight, between Height and Height + VoxelSize); Height itself elsewhere.
	 *
	 * @param Height A generated column height (a pad height, GetTerrainHeightAt plus zones)
	 * @return World Z to stand things on
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	float SnapToBlockTop(float Height) const;

	// ==================== Voxel trees (world modes review WM-C8, KC9) ====================
	// Cubic worlds inject trees into the voxel data (FVoxelTreeInjector). They are recomputed from the same seeded
	// positions here, so gameplay can find the tree a trunk block belongs to and fell it. Game thread only.

	/**
	 * Whether this world injects voxel trees (cubic meshing in a heightmap mode, TreeMode not HISM, templates and a density).
	 *
	 * @return True when FindVoxelTreeAt can find anything
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|Trees")
	bool HasVoxelTrees() const;

	/**
	 * The voxel tree whose trunk passes through a world position: of the trees the injector places with a trunk block in
	 * that voxel, the one whose trunk is there (the voxel is solid and carries the trunk material). Not a UFUNCTION
	 * (FVoxelTreeInstance is plain C++).
	 *
	 * @param WorldPos A position inside the trunk block
	 * @param OutTree The tree
	 * @return False in a world without voxel trees, or when that voxel is no placed tree's trunk block
	 */
	bool FindVoxelTreeAt(const FVector& WorldPos, FVoxelTreeInstance& OutTree) const;

	/**
	 * The voxel trees placed within a horizontal radius of a position (their bases), nearest first, that still have a trunk
	 * block above the ground in loaded voxels (QA: vox.Chop, vox.Trees).
	 *
	 * @param WorldPos Search centre
	 * @param Radius Horizontal search radius (uu)
	 * @param OutTrees Receives the trees (reset first)
	 */
	void FindVoxelTreesNear(const FVector& WorldPos, float Radius, TArray<FVoxelTreeInstance>& OutTrees) const;

	/**
	 * A voxel tree's blocks that are still as its stamp wrote them: the edit-merged voxel is solid and carries the stamp's
	 * material (a dug block, or one replaced by a neighbouring tree's stamp or by an edit, is left out).
	 *
	 * @param Tree The tree (FindVoxelTreeAt)
	 * @param OutBlocks Receives the blocks (reset first)
	 */
	void GetVoxelTreeBlocks(const FVoxelTreeInstance& Tree, TArray<FVoxelTreeVoxel>& OutBlocks) const;

	/**
	 * The voxel trees generation plants in one column of chunks, computed from the generator's inputs as the injection
	 * computes them, whether or not the column is loaded and the trees still stand (voxel.World.Trees.Census). Game thread.
	 *
	 * @param ChunkColumn The chunks' X and Y
	 * @param OutTrees Receives the trees (reset first); none on a world without voxel trees
	 * @return The positions drawn there: the ones not in OutTrees were refused by a placement rule, a clear area, the water
	 *         or the ground
	 */
	int32 ComputePlantedVoxelTrees(const FIntPoint& ChunkColumn, TArray<FVoxelTreeInstance>& OutTrees) const;

	/**
	 * Where the voxel trees over a world XY region are not planted for a cave entrance (D435): the clearings of the world's
	 * stored entrance cells over the region grown as GatherTreeConditioning grows it. Every reader of the trees gathers
	 * through here, as it does the conditioning; a chunk is generated only once the cells it needs are stored
	 * (GetCaveEntranceHoldBox), so it and its neighbours refuse the same trees. Game thread.
	 *
	 * @param Region The region whose trees are wanted (a chunk's XY box, a query's)
	 * @param Out Set to the clearings; empty on a world without entrances or with a ClearRadius of 0
	 */
	void GatherTreeClearings(const FBox2D& Region, FVoxelTreeClearings& Out) const;

	/**
	 * Fell a voxel tree: one edit operation (outside the undo history, the edit source as set by the caller) that empties
	 * every block of it GetVoxelTreeBlocks returns, except, with bKeepStump, its trunk's ground-level layer, which stays as
	 * a stump flush with the ground. Scatter, collision and navigation follow as for any edit; the edit layer saves it.
	 *
	 * @param Tree The tree
	 * @param bKeepStump Keep the trunk's lowest layer (the ground's top voxel the trunk replaced)
	 * @return Blocks removed (trunk and leaves)
	 */
	int32 FellVoxelTree(const FVoxelTreeInstance& Tree, bool bKeepStump = true);

	/**
	 * World position of a global voxel's cell centre (global voxel coordinates count from WorldOrigin in voxels).
	 *
	 * @param GlobalVoxel Global voxel coordinate
	 * @return The cell's centre
	 */
	FVector GlobalVoxelToWorldCentre(const FIntVector& GlobalVoxel) const;

	/**
	 * Where the player spawns, in every world mode: on a planet the terrain surface along the configuration's spawn
	 * direction (PlanetSpawnLocation) plus PlanetSpawnAltitude along its up (spherical SP-B11;
	 * UVoxelWorldConfiguration::GetPlanetSpawnPosition, which has no world mode, gives the datum's point instead); in the
	 * heightmap modes the configuration's WorldOrigin. GetPlanetSpawnPosition until CR3 (CM-22).
	 *
	 * @return World position
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVector GetSpawnPosition() const;

	/**
	 * The sea's water levels (the water plan's W2): an immutable snapshot whose one body is the sea, holding over the
	 * whole world. For what means the sea itself: GetSea for the geometry drawn at it, HasWater, IsRadial, and the
	 * readers the hydrology plan leaves on the sea (the water tiles, the far ocean, a planet's shell). A reader of "the
	 * water here" asks SampleWater at a point or GatherWaterLevels over its bounds, which know the lakes and river
	 * reaches too. Built from the configuration as it is when asked (the one place this component reads the
	 * configuration's water); a value, safe to hand to a worker.
	 *
	 * @return The snapshot (no water before Initialize)
	 */
	FVoxelWaterLevels GetWaterLevels() const;

	/**
	 * The sea body's surface (GetWaterLevels().GetSea()): the sphere of the sea's radius on a planet, the plane at its
	 * level in heightmap modes, where generation floods and the water tiles draw wherever WorldOrigin is (review plan
	 * G19). bEnabled is false with water off. Kept for the callers that draw or test the sea itself; a reader of "the
	 * water here" asks GetWaterLevels.
	 *
	 * @return The sea surface (disabled before Initialize)
	 */
	FVoxelSeaSurface GetSeaSurface() const;

	/**
	 * Signed depth of a world position below the water surface over it (the water levels' sample; spherical SP-E1):
	 * along the radius on a planet, along Z in heightmap modes.
	 *
	 * @param WorldPos World position
	 * @return Positive below the surface, negative above; a large negative value where there is no water
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	float GetSeaDepthAt(const FVector& WorldPos) const;

	// ==================== Lakes and river reaches (the hydrology plan's H1) ====================

	/**
	 * Add a lake or a river reach to the world (a hand-placed one: FVoxelWaterBody::MakeLake, MakeReach). Every reader
	 * of the water levels sees it from the next gather; the readers that keep something per place are told
	 * (OnWaterBodiesChanged). Add bodies when the world starts (OnInitialized), as conditioning: a body added after a
	 * generation request was built is warned about and counted (GetNumLateConditioningSources), since the chunks
	 * requested before it generated without it. A body of the other kind of world (a planet lake on a heightmap world)
	 * is kept and never applies; the sea's record and a body with no footprint are refused.
	 * @param Body The record
	 */
	void AddWaterBody(const FVoxelWaterBody& Body);

	/** @return How many lakes and river reaches were added to this manager (AddWaterBody; a source's are not counted) */
	int32 GetNumWaterBodies() const { return WaterBodySources.GetBodies().Num(); }

	/** @return The lakes and river reaches added to this manager, in the order they were added */
	const TArray<FVoxelWaterBody>& GetStaticWaterBodies() const { return WaterBodySources.GetBodies(); }

	/**
	 * Register a source of lakes and river reaches, gathered by bounds (IVoxelWaterBodySource: the hydrology
	 * generator's network). Not owned; the caller removes it before it dies. Register on OnInitialized, as a
	 * conditioner: a source registered after a generation request was built is warned about and counted.
	 * @param Source The source (null is ignored)
	 */
	void AddWaterBodySource(IVoxelWaterBodySource* Source);

	/** Take a source of water bodies out (RemoveWaterBodySource of one never added does nothing). */
	void RemoveWaterBodySource(IVoxelWaterBodySource* Source);

	/** @return Whether the world may hold a lake or a river reach: a static body or a source is registered */
	bool HasWaterBodies() const { return !WaterBodySources.IsEmpty(); }

	/**
	 * The world's generated hydrology (the hydrology plan's section 5.8): the network that works ponds and brooks out
	 * from the seed, in a world whose configuration names a hydrology configuration (FVoxelHydrology::IsEnabled). Made
	 * in Initialize and registered as a water body source and a conditioner before OnInitialized fires, so what
	 * registers there (a hand-placed river, the game's POI layer) finds it. Its gathers answer on any thread.
	 * @return The network, or null in a world without generated hydrology
	 */
	TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> GetHydrologyNetwork() const { return HydrologyNetwork; }

	/**
	 * The world's sources of water bodies that answer a gather on any thread, for a reader that works on a worker (the
	 * POI layer's placement and road searches): the hydrology network, when the world has one. The bodies added to the
	 * manager (GetStaticWaterBodies) are read on the game thread and copied.
	 * @return The source, or null
	 */
	TSharedPtr<const IVoxelWaterBodySource, ESPMode::ThreadSafe> GetThreadSafeWaterBodySource() const;

	/**
	 * Whether a voxel of a chunk is at or under the water level over its own column, as generation's fill tests it
	 * (the hydrology plan's section 5.4): the water pull's and the edit-driven flood's test. Where a lake or a river
	 * reach may reach the chunk it reads the chunk's water columns (FVoxelChunkWaterReader: a level per column, or per
	 * down-line on a planet, worked out when first asked and kept for the chunks asked last); everywhere else it is
	 * the sea's own arithmetic at the voxel's sample point. Game thread.
	 *
	 * @param ChunkCoord The chunk
	 * @param Local The voxel's local coordinates, each in [0, ChunkSize)
	 * @return True at or under a water surface
	 */
	bool IsVoxelUnderWater(const FIntVector& ChunkCoord, const FIntVector& Local) const;

	/**
	 * @return How many generation requests carried a lake's or a river reach's levels since Initialize: the chunks
	 *         whose generators built water columns in place of the one level
	 */
	int64 GetNumWaterColumnRequests() const { return WaterColumnRequests; }

	/**
	 * The water levels over a world box, in any mode: the sea and the lakes and river reaches whose footprints may
	 * reach the box's columns (its XY on a heightmap world, the cap it subtends on a planet). A value, safe to hand to
	 * a worker; it holds over the box and says nothing true outside it. With no body in the world it is the sea's
	 * (GetWaterLevels). Game thread.
	 *
	 * @param Box  The bounds the reader works on
	 * @param Need Complete for a reader that must agree with the generated voxels (a chunk, a point, scatter), Ready
	 *             for one whose region is too wide to wait for a body (the far field, the map): it is told later
	 *             (OnWaterBodiesChanged)
	 * @return The snapshot
	 */
	FVoxelWaterLevels GatherWaterLevels(const FBox& Box, EVoxelConditioningGather Need) const;

	/**
	 * Planets: the water levels over a cap of the sphere, as GatherWaterLevels.
	 * @param Direction     Unit direction from the planet centre to the cap's centre
	 * @param AngularRadius The cap's half-angle (radians)
	 * @param Need          Complete or Ready
	 * @return The snapshot (the sea's on a heightmap world)
	 */
	FVoxelWaterLevels GatherWaterLevelsOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need) const;

	/** The water levels over a chunk, complete: what its voxels are generated and read with. */
	FVoxelWaterLevels GatherWaterLevelsForChunk(const FIntVector& ChunkCoord) const;

	/**
	 * The water levels a reader of a chunk's generated voxels is handed (scatter's extraction, SetWaterGatherer):
	 * complete, over the chunk's box grown by two voxels (an extraction reads points on and past the chunk's faces) and,
	 * on a world with the 3D relief, by its water margin in X and Y (FVoxelRelief3D::GrowWaterGatherBox), so the reader's
	 * keep weight (FVoxelRelief3D::KeepAt) sees the bodies the generation requests of the chunk and of its neighbours
	 * were built with. A world without the relief gathers over the box grown by two voxels alone.
	 * @param ChunkBox The chunk's world box
	 * @return The snapshot
	 */
	FVoxelWaterLevels GatherWaterLevelsForChunkReader(const FBox& ChunkBox) const;

	/**
	 * The water levels around a world position: the snapshot of the place the point gather keeps (a cell a chunk
	 * across), complete. For a reader that samples a few points close together; one point asks SampleWater.
	 * @param WorldPos World position
	 * @return The snapshot (the sea's with no body in the world)
	 */
	FVoxelWaterLevels GatherWaterLevelsAt(const FVector& WorldPos) const;

	/**
	 * The range of the water levels over a world box (FVoxelWaterLevels::GetRange of the gather over it), without
	 * making a snapshot where the world has no body.
	 * @param Box  The bounds a level is copied for
	 * @param Need Complete or Ready, as GatherWaterLevels
	 * @return The range
	 */
	FVoxelWaterLevelRange GetWaterRange(const FBox& Box, EVoxelConditioningGather Need) const;

	/**
	 * The water over a world position (the point gather): the body covering its column (the highest level, where
	 * several do), its surface there and the position's depth under it. What a swimmer, the breath, the underwater
	 * view, a floating item, the spawn search and an NPC's deep-water test ask. With no body in the world it is the
	 * sea's own arithmetic; with one, the snapshots of the places asked last are kept, so a sample stays a lookup. Game
	 * thread.
	 *
	 * @param WorldPos World position
	 * @param Out The sample (bWater false and Depth NoWaterDepth where no body covers the position)
	 * @return True when a body covers the position's column
	 */
	bool SampleWater(const FVector& WorldPos, FVoxelWaterSample& Out) const;

	/**
	 * Signed depth of a world position below the water over it, the sea, a lake or a river reach (SampleWater's depth).
	 *
	 * @param WorldPos World position
	 * @return Positive below the surface, negative above; a large negative value where there is no water
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	float GetWaterDepthAt(const FVector& WorldPos) const;

	/**
	 * GetWaterDepthAt in double, for C++ (the cheap form of SampleWater: the depth alone).
	 * @param WorldPos World position
	 * @return Positive below the surface; FVoxelWaterSample::NoWaterDepth where no body covers the position
	 */
	double GetWaterDepth(const FVector& WorldPos) const;

	/**
	 * Heightmap worlds: tell the readers that the lakes or river reaches over a world XY region changed after they may
	 * have read them. The entry a source calls when it has worked out a body a Ready gather did not get: the point
	 * gather and the LOD window drop what they kept, the far field rebuilds its patches there, and
	 * OnWaterBodiesChanged fires. Chunks generated earlier keep their voxels.
	 * @param Region The region whose bodies changed (a body's footprint)
	 */
	void NotifyWaterBodiesChanged(const FBox2D& Region);

	/**
	 * Planets: NotifyWaterBodiesChanged for a cap on the sphere.
	 * @param Direction     Unit direction from the planet centre to the cap's centre
	 * @param AngularRadius The cap's half-angle in radians
	 */
	void NotifyWaterBodiesChangedOnSphere(const FVector& Direction, double AngularRadius);

	/**
	 * Fired when the world's lakes or river reaches change, with where: a body added (its footprint), the region a
	 * source named (NotifyWaterBodiesChanged), or everywhere (a source was registered or removed). The map draws the
	 * tiles there again, and the character plugin's bridge passes it to the framework's water subsystem
	 * (UCGFWaterSubsystem::NotifyWaterChanged), so a floating item rests again.
	 */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnVoxelWaterBodiesChanged, const FVoxelConditioningRegion& /*Region*/);
	FOnVoxelWaterBodiesChanged OnWaterBodiesChanged;

	/** What the point gather did (voxel.Water.Stats). */
	struct FWaterGatherStats
	{
		/** SampleWater and GetWaterDepthAt calls answered from a kept or a new snapshot (a world with bodies) */
		int64 PointSamples = 0;
		/** Of those, the ones that gathered a new snapshot */
		int64 PointGathers = 0;
		/** Snapshots kept now */
		int32 PointSnapshots = 0;
		/** GatherWaterLevels calls that asked the sources (a world with bodies) */
		int64 BoxGathers = 0;
		/** Generation requests that carried a lake's or a river reach's levels (the chunks with water columns) */
		int64 ColumnRequests = 0;
		/** Chunks the pull or the flood looked up that a body may reach (a reader of the chunk's water columns was made) */
		int64 ChunkReaders = 0;
	};

	/** @return The point gather's counters since Initialize */
	FWaterGatherStats GetWaterGatherStats() const
	{
		FWaterGatherStats Out = WaterGatherStats;
		Out.PointSnapshots = WaterPointCache.Num();
		Out.ColumnRequests = WaterColumnRequests;
		return Out;
	}

	/**
	 * Where KillZ has to be for a planet and the space around it not to be cut by it (spherical SP-F5, Phase 6): one
	 * margin below the lowest point of the planet's world, Center.Z - OrbitRadius (the orbit ceiling, so a pawn flying or
	 * held over the southern hemisphere at any altitude up to it lives; OuterRadius when the bounds carry none), when the
	 * current KillZ lies above that, else the current value. The chunk manager applies it to the world's settings when a
	 * planet initialises.
	 *
	 * @param CurrentKillZ The world settings' KillZ
	 * @param Bounds The planet's bounds (a shell); other shapes return CurrentKillZ
	 * @param Margin Extra depth below the lowest point
	 * @return The KillZ to use
	 */
	static double ComputePlanetKillZ(double CurrentKillZ, const FVoxelWorldBounds& Bounds, double Margin);

	/**
	 * What generated this world, for saves (WM-A4): world mode, shape params, voxel grid and generation version.
	 * A save whose fingerprint differs is not loaded into this world.
	 *
	 * @return The fingerprint; an unrecorded one (GenerationVersion 0) before Initialize
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	FVoxelWorldFingerprint GetWorldFingerprint() const;

	/**
	 * Distance in X and Y from a point to the world's edge (FVoxelWorldBounds::GetDistanceToEdgeXY): what a soft
	 * push-back or a HUD hint near an island's R + falloff reads (WM-I5).
	 *
	 * @param WorldX World X
	 * @param WorldY World Y
	 * @return Positive inside, negative outside; a very large value for an unbounded world
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	double GetDistanceToWorldEdge(double WorldX, double WorldY) const;

	/**
	 * Number of invisible walls blocking the world's edge (WM-I5): one per chord of a circular island, four for a
	 * rectangle, none when the world is unbounded or UVoxelWorldConfiguration::bWorldBoundary is off.
	 *
	 * @return Wall count
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	int32 GetWorldBoundaryWallCount() const { return WorldBoundary.Num(); }

	/** Turn the edge walls' collision on or off (voxel.World.Boundary). The walls stay; only their collision changes. */
	void SetWorldBoundaryCollisionEnabled(bool bEnabled);

	/**
	 * The bounds the edge walls are built from (WM-I5): the world's bounds with MinZ at the lowest ground
	 * (IVoxelWorldMode::GetSurfaceMinZ), so a world's underground depth (D228) does not move the walls' bottom.
	 *
	 * @param WorldMode The world's mode
	 * @return The walls' bounds
	 */
	static FVoxelWorldBounds GetBoundaryWallBounds(const IVoxelWorldMode& WorldMode);

	// ==================== Far Ocean (WM-E1) ====================

	/**
	 * Whether this world draws a far ocean: the sea and the seabed past what is streamed, out to
	 * UVoxelWorldConfiguration::IslandFarOceanDistance past the edge (islands with bIslandFarOcean; see FVoxelFarOcean).
	 *
	 * @return True when the far ocean's meshes exist (they may be hidden by voxel.World.FarOcean 0)
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool HasFarOcean() const { return FarOcean.GetComponent() != nullptr; }

/** Show or hide the far ocean (voxel.World.FarOcean). */
	void SetFarOceanVisible(bool bVisible);

	/** One-line summary of the far ocean for logs (voxel.World.FarOceanStats). */
	FString GetFarOceanDebugString() const;

	// ==================== Planet Ocean (spherical SP-E2) ====================

	/**
	 * Whether this planet draws its sea surface: a cube sphere at WaterRadius with the configuration's water material
	 * (FVoxelPlanetOcean). Planets with water on and a WaterMeshMaterial.
	 *
	 * @return True when the ocean's mesh exists (it may be hidden by voxel.World.PlanetOcean 0)
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool HasPlanetOcean() const { return PlanetOcean.GetComponent() != nullptr; }

	/** Whether the planet ocean's underside is shown now (the viewer is inside the sea radius). */
	bool IsPlanetOceanUndersideShown() const { return PlanetOcean.IsUndersideShown(); }

	/** Show or hide the planet ocean (voxel.World.PlanetOcean). */
	void SetPlanetOceanVisible(bool bVisible);

	// ==================== Lakes and river reaches drawn (the hydrology plan's H3) ====================

	/**
	 * The drawn lakes and river reaches: one mesh a body (FVoxelWaterBodyMeshOwner), for the bodies a Ready gather finds
	 * within the far field's distance of the streaming viewer. Made when the bodies change (OnWaterBodiesChanged) and
	 * when the viewer has moved an eighth of that distance; none on a dedicated server, outside a game world, or
	 * without a water material.
	 */
	const FVoxelWaterBodyMeshOwner& GetWaterBodyMeshes() const { return WaterBodyMeshes; }

	/** Show or hide the lakes' and river reaches' meshes (voxel.Water.BodyMeshes). */
	void SetWaterBodyMeshesVisible(bool bVisible);

	/**
	 * Whether a world draws its lakes and river reaches: a game world that is not a dedicated server's (the rule the
	 * far ocean, a planet's shell and the far field keep).
	 * @param bGameWorld Whether the world is a game world (PIE or a game)
	 * @param bDedicatedServer Whether it is a dedicated server's
	 */
	static bool DrawsWaterBodies(bool bGameWorld, bool bDedicatedServer) { return bGameWorld && !bDedicatedServer; }

	// ==================== Far Field (spherical Phase 6, WM-BP9; heightmap worlds WM-MP1) ====================

	/**
	 * Whether this world draws its far field: the analytic surface beyond the voxel window, to the horizon and from orbit
	 * (FVoxelFarField, decision D19; on a heightmap world a quadtree of root tiles over the plane, WM-MP1 / D36). Game
	 * worlds on a planet or a heightmap world with voxel.World.FarField on.
	 *
	 * @return True when the far field exists
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool HasFarField() const { return FarField.IsValid(); }

	/** Whether the far field draws the sea, in place of the sea sphere (at scale: FVoxelFarField::ShouldDrawSea). */
	bool DoesFarFieldDrawSea() const;

	/**
	 * Build or drop the far field, the sea sphere and the far ocean for voxel.World.FarField: with the far field off the
	 * sea sphere draws a planet's sea and an island's far ocean builds its grid water, as before.
	 *
	 * @param bEnabled Far field on
	 */
	void SetFarFieldEnabled(bool bEnabled);

	/** One-line summary of the far field for logs (voxel.World.FarFieldStats). */
	FString GetFarFieldDebugString() const;

	/**
	 * The far field for the camera a frame renders with (visual polish F4.3). The tick updates the far field in
	 * TG_PrePhysics with the player camera manager's camera, which is the frame before's (the camera managers update after
	 * TG_PostPhysics), so after a cut (a teleport) the first frame was drawn with the selection for the old position: on a
	 * face the camera never saw, nothing. When this frame's camera lies more than a chunk from the camera of the last
	 * update, the far field updates again for it, the streaming viewer (the window's centre) as the last update had it.
	 * Called from TG_PostUpdateWork (FVoxelFarFieldCameraTickFunction).
	 *
	 * @param CameraPosition This frame's camera
	 * @param FieldOfView Its horizontal field of view (degrees)
	 * @return Whether the far field updated
	 */
	bool UpdateFarFieldForCamera(const FVector& CameraPosition, float FieldOfView);

	/**
	 * The camera tick's body, with the first player camera manager's camera (nothing while the bench drives the view,
	 * SetBenchmarkView, or without a camera manager): UpdateFarFieldForCamera, then UpdateStreamingForCamera.
	 */
	void TickAfterCameraUpdate();

	/**
	 * The streaming decisions again for the camera a frame renders with, after a cut (world modes review WM-MP4, every world
	 * mode). The tick streamed for the camera of the frame before; when this frame's camera lies more than a chunk from it
	 * (a teleport, a respawn, a switch of view target), the strategy's view, the load and unload decisions, the queues'
	 * order and the first generation launches run again for it, so the chunks under the new position are requested in the
	 * frame of the cut rather than the next. The camera becomes the streaming viewer for the pass (the descent prefetch's
	 * speed starts over after a jump). Under a chunk of motion a frame (every ordinary frame) nothing runs.
	 *
	 * @param CameraPosition This frame's camera
	 * @return Whether the decisions ran again
	 */
	bool UpdateStreamingForCamera(const FVector& CameraPosition);

	// ==================== The voxel window's cut-over (spherical Phase 6 WM-BP10, D18; every world mode since MP3) ====================

	/**
	 * Whether the voxel window is suspended: the streaming viewer above the voxel cut-over
	 * (UVoxelWorldConfiguration::VoxelCutoverAltitude, voxel.Stream.VoxelCutover), where every chunk unloads and the
	 * far field alone draws the world (IVoxelLODStrategy::IsWindowSuspended). It streams back below a fraction of it,
	 * fading in over the far field.
	 *
	 * @return True while suspended (always false off a planet)
	 */
	UFUNCTION(BlueprintPure, Category = "Voxel|World")
	bool IsVoxelWindowSuspended() const;

	/** How far under the camera the streaming viewer is this tick (uu along local down; 0 = at the camera). */
	double GetStreamingViewerLead() const { return ViewerPolicy.GetLead(); }

	/**
	 * The window's cut-over transitions since the world started, oldest first (at most MaxCutoverTransitions kept; the
	 * count of all of them is GetCutoverTransitionCount). G49's instrument: a suspension soon after a resume, with the
	 * chunks it held and the generations it dropped, is the window resumed for nothing.
	 */
	const TArray<FVoxelCutoverTransition>& GetCutoverTransitions() const { return ViewerPolicy.GetTransitions(); }
	int64 GetCutoverTransitionCount() const { return ViewerPolicy.GetTransitionCount(); }
	static constexpr int32 MaxCutoverTransitions = FVoxelStreamingViewerPolicy::MaxCutoverTransitions;

	/** The descent prefetch's lead (FVoxelStreamingViewerPolicy::ComputeDescentLead, which this forwards to). */
	static double ComputeDescentLead(double RadialSpeed, double AltitudeOverSurface, double LeadSeconds, double MinDescentSpeed, double Clearance)
	{
		return FVoxelStreamingViewerPolicy::ComputeDescentLead(RadialSpeed, AltitudeOverSurface, LeadSeconds, MinDescentSpeed, Clearance);
	}

	// ==================== Configuration Access ====================

	/**
	 * Get the world configuration.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	UVoxelWorldConfiguration* GetConfiguration() const { return Configuration; }

	/**
	 * Get the current LOD strategy.
	 */
	IVoxelLODStrategy* GetLODStrategy() const { return LODStrategy; }

	/**
	 * Get the edit manager.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	UVoxelEditManager* GetEditManager() const { return EditManager; }

	/**
	 * Get the edit-driven water propagation (floods the voxels an edit opens to the sea), for tests and debugging.
	 *
	 * @return The propagation, or null when water is off (bEnableWaterLevel) or before Initialize
	 */
	UVoxelWaterPropagation* GetWaterPropagation() const { return WaterPropagation; }

	/**
	 * The 2D water tile's column over a world position (heightmap worlds with water tiles): the chunk layers that mark it wet,
	 * as the tile's mask has them before its dilation. For the voxel.Water.Stats command (world modes review G59).
	 *
	 * @param WorldPosition Any point over the column
	 * @param OutWetChunkZ Receives the chunk Z of each layer whose voxels hold water in the column
	 * @return True if the column's tile exists
	 */
	bool GetWaterTileColumn(const FVector& WorldPosition, TArray<int32>& OutWetChunkZ) const;

	/**
	 * Whether a chunk column (chunk X, Y) has a 2D water tile (heightmap worlds): the far field hides an edge patch's sea
	 * there (WM-MP1).
	 *
	 * @param Column Chunk X and Y
	 * @return True while the column's tile exists
	 */
	bool HasWaterTile(const FIntPoint& Column) const;

	/**
	 * Audit the 2D water tiles against the generated surface (G77). Every voxel column whose generated ground lies more
	 * than a voxel under the water plane should be wet in its chunk column's tile (the tile's masks OR-ed over the
	 * layers). Logs the totals over every chunk column with a tile or a loaded chunk at the water plane's layer, then
	 * the chunk columns with the most columns missing, each with its loaded chunks (residency, edits, water settled,
	 * LOD, the stored mask's wet columns, and the mask rebuilt from the chunk's voxels as UpdateWaterTileContribution
	 * reads them: a stored mask that differs from the rebuilt one is stale; a rebuilt mask still missing columns under
	 * the water plane has no water flags there).
	 *
	 * @param MaxList      At most this many chunk columns listed (the worst first)
	 * @param DetailColumn A chunk column (X, Y) detailed whatever its count; (MAX_int32, MAX_int32) for none
	 */
	void AuditWaterTiles(int32 MaxList, const FIntPoint& DetailColumn);

	/** A diagnostic (G77): mark every water tile dirty so its mesh is sent to the renderer again. @return The tile count */
	int32 ResendWaterTiles();

	/**
	 * Get the collision manager.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	UVoxelCollisionManager* GetCollisionManager() const { return CollisionManager; }

	/**
	 * Get the world mode used for terrain generation.
	 * Allows external code to query deterministic terrain height without loaded chunks.
	 *
	 * @return World mode interface, or nullptr if not initialized
	 */
	const IVoxelWorldMode* GetWorldMode() const { return WorldMode.Get(); }

	/**
	 * The generation request the streaming sends for a chunk at LOD 0 (world mode, biomes, caves, the water bodies and the
	 * conditioning gathered over it): a diagnostic reads the voxels the world would fill the chunk with from it. It builds
	 * the request as the streaming does, so it counts as a request: the request counters (GetNumWaterColumnRequests and
	 * the requests built) go up with each call. On a world with cave entrances the cells in the chunk's reach are computed
	 * first on this thread where they are not stored (EnsureCaveEntranceCells), so the request's store holds every tunnel
	 * that can reach the chunk. Game thread.
	 *
	 * @param ChunkCoord The chunk
	 * @param OutRequest The filled request
	 */
	void GetGenerationRequestForChunk(const FIntVector& ChunkCoord, FVoxelNoiseGenerationRequest& OutRequest) const;

	/**
	 * @return The world's store of cave entrance cells (FVoxelCaveEntrances::Create at Initialize), or null on a world
	 *         without entrances and after Shutdown
	 */
	TSharedPtr<const FVoxelCaveEntrances> GetCaveEntrances() const { return CaveEntrances; }

	/**
	 * Whether the cave entrance cells in a box's reach (FVoxelCaveEntrances::GetCellsInReach) are stored; where one is not,
	 * a job is started for each missing cell that has none in flight: its context made here (MakeCaveEntranceContext), its
	 * computation and its store on a worker. At most voxel.World.CaveEntrances.CellsPerFrame new jobs a tick and
	 * voxel.World.CaveEntrances.MaxCellJobs in flight; the nearest chunks' cells start first because the generation queue
	 * asks in its own order. Game thread.
	 *
	 * @param Box The box, in world units (its Z is not read)
	 * @return True when every cell in the box's reach is stored (always on a world without entrances)
	 */
	bool RequestCaveEntranceCells(const FBox& Box);

	/**
	 * Computes and stores, on the calling thread, the cave entrance cells in a box's reach that are not stored: the
	 * synchronous request's path (GetGenerationRequestForChunk). A cell with a job in flight may be computed twice; the
	 * store keeps the first, and both are the same (FVoxelCaveEntrances::ComputeCell is pure). Nothing on a world without
	 * entrances. Game thread.
	 *
	 * @param Box The box, in world units (its Z is not read)
	 */
	void EnsureCaveEntranceCells(const FBox& Box) const;

	/**
	 * The cave entrances' sites whose mouth lies in some bounds: the cells meeting the bounds are computed on the calling
	 * thread where they are not stored, then the store's FVoxelCaveEntrances::ListSites. The bounds are not capped: the
	 * caller pays for every missing cell they meet, on its own thread (about 0.1 ms a cell). Empty on a world without
	 * entrances. Game thread.
	 *
	 * @param Bounds The bounds in world XY (inclusive)
	 * @param Out Set to the sites, by cell Y then X
	 */
	void ListCaveEntrances(const FBox2D& Bounds, TArray<FVoxelCaveEntranceSite>& Out) const;

	/**
	 * @return What this world's cave entrance cells have done and cost since Initialize (zeros on a world without entrances)
	 */
	FVoxelCaveEntranceStats GetCaveEntranceStats() const;

#if WITH_DEV_AUTOMATION_TESTS
	/**
	 * Tests only: holds the cave entrance cell jobs. While held, a job's context is made and it counts as in flight, but
	 * its computation is queued here instead of started; released, the queued jobs start (after a Shutdown too: they
	 * hold everything they read and store into the store they hold, never into this manager).
	 *
	 * @param bHeld Whether to hold them
	 */
	void SetCaveEntranceJobsHeldForTest(bool bHeld);
#endif

	/**
	 * What a cave entrance cell's computation reads (FVoxelCaveEntrances::ComputeCell), filled from this world: the world
	 * mode, the noise, the voxel size, the biomes' switch, the caves, the settings sanitised, the voxel grid's origin Z (as
	 * GetGeneratedReliefTop passes it), the world's floor, and the conditioning and the water gathered complete over the
	 * cell's gather bounds (FVoxelCaveEntrances::GetCellGatherBounds) through the world's whole height, the water's box
	 * grown as the 3D relief asks (FVoxelRelief3D::GrowWaterGatherBox). The result is a value: a worker may compute the cell
	 * from it. Game thread. Before Initialize the context has no world mode (the cell then has no site) and its settings are
	 * sanitised for the context's default voxel size.
	 *
	 * @param Cell The lattice cell
	 * @param Settings The entrance settings (sanitised here for the world's voxel size)
	 * @param Out The context, replaced
	 */
	void MakeCaveEntranceContext(const FIntPoint& Cell, const FVoxelCaveEntranceSettings& Settings, FVoxelCaveEntranceContext& Out) const;

	/**
	 * Get the scatter manager.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	UVoxelScatterManager* GetScatterManager() const { return ScatterManager; }

	/**
	 * What system and editor edits did to scatter since Initialize (world modes review G33), for tests and
	 * voxel.Scatter.EditAudit. An edited chunk's scatter re-extracts with its re-mesh; the chunks whose extraction reads
	 * its edited voxels (UVoxelScatterManager::GetEditReaders) re-extract once per tick from their voxels, unless they were
	 * edited themselves.
	 */
	struct FEditScatterStats
	{
		/** OnChunkEdited broadcasts from system and editor edits. */
		int64 Broadcasts = 0;
		/** Readers re-extracted (each once per tick however many edited chunks it reads). */
		int64 ReadersReextracted = 0;
		/** Readers edited in the same tick, which re-extract with their own re-mesh. */
		int64 ReadersFolded = 0;
		/** Readers without voxel data: not loaded yet (their extraction reads the edit when they load), or unloading. */
		int64 ReadersWithoutData = 0;
	};

	/** @return What system and editor edits did to scatter since Initialize (see FEditScatterStats) */
	const FEditScatterStats& GetEditScatterStats() const { return EditScatterStats; }

	/**
	 * Meshing work since Initialize (world modes review G56, G57), for tests and voxel.Edit.MeshWork: chunk meshes and seam
	 * jobs with their worker time (streaming's as well as edits'), and what edits asked of the meshing pipeline. An edit
	 * re-meshes the chunks it changed and restales their seams (G56: not their face neighbours).
	 */
	struct FMeshWorkStats
	{
		/** Chunk mesh jobs dispatched to a worker. */
		int64 ChunkMeshJobs = 0;
		/** Their worker time. */
		double ChunkMeshWorkerMs = 0.0;
		/** Seam jobs dispatched to a worker. */
		int64 SeamJobs = 0;
		/** Their worker time, counted when their results land. */
		double SeamWorkerMs = 0.0;
		/** OnChunkEdited broadcasts the chunk manager handled (one per chunk an edit changed). */
		int64 EditBroadcasts = 0;
		/** Edited chunks that were loaded: queued for a re-mesh, their seams restaled. */
		int64 EditedRemeshes = 0;
		/** Edits that reached a chunk on its way to a mesh (queued or on a worker): its seams restaled (G57). */
		int64 EditedOnTheWay = 0;
		/** Of those, chunks whose mesh was on a worker: re-meshed once it landed (G57). */
		int64 RemeshesAfterMeshing = 0;
	};

	/** @return The meshing work since Initialize (see FMeshWorkStats) */
	const FMeshWorkStats& GetMeshWorkStats() const { return MeshWorkStats; }

	/**
	 * The water pull's second passes since Initialize (world modes review G70), for tests and voxel.Water.Stats. A chunk pulls
	 * the water flags across its faces from its neighbours when its mesh lands (PropagateWaterFromNeighbors); a neighbour
	 * whose water rose after that (its own pull, or its generated water arriving) has it pulled again, so the flood reaches
	 * the same voxels whatever order the chunks finish meshing in.
	 */
	struct FWaterRepullStats
	{
		/** Chunks queued to pull again (a face neighbour's water rose after their pull). */
		int64 Queued = 0;
		/** Pulls run from the queue (Loaded chunks; the others pull again when their next mesh lands). */
		int64 Run = 0;
		/** Of those, pulls that flooded voxels. */
		int64 Flooded = 0;
		/** Voxels those pulls flooded. */
		int64 FloodedVoxels = 0;
		/** Queued chunks skipped: no voxel data any more, or not Loaded (a mesh on its way pulls when it lands). */
		int64 Skipped = 0;
		/** Chunks still queued. */
		int32 Pending = 0;
	};

	/** @return The water pull's second passes since Initialize (see FWaterRepullStats) */
	FWaterRepullStats GetWaterRepullStats() const
	{
		FWaterRepullStats Out = WaterRepullStats;
		Out.Pending = WaterRepullQueue.Num();
		return Out;
	}

	/**
	 * What the water pull's face scans did since Initialize (G307), for tests and voxel.Water.Stats: the pulls (a mesh
	 * submit's and the second pulls), the faces they tested by the faces' summaries (FVoxelChunkFaceSummary: two faces' bits
	 * ANDed) or by reading the voxels, the voxels tested against the water's level and the seeds found.
	 */
	struct FWaterPullStats
	{
		/** Calls of PropagateWaterFromNeighbors, and of those the second pulls'. */
		int64 Calls = 0;
		int64 RepullCalls = 0;
		/** Pulls that reached the face scan (the chunk has voxels and is not wholly above the water). */
		int64 Scanned = 0;
		/** Faces tested (a neighbour with voxels across them, not above the water). */
		int64 Faces = 0;
		/** Of those, tested by the summaries, and of those with no dry air on this side or no water on the other. */
		int64 SummaryFaces = 0;
		int64 SummaryFacesEmpty = 0;
		/** Of those, tested by reading the voxels (voxel.Water.FaceSummary 0, or a size the summary does not fit). */
		int64 VoxelFaces = 0;
		/** Voxels tested against the water's level (dry air here, water across: the summaries' AND, or the scan's). */
		int64 LevelTests = 0;
		/** Faces with a seed, the seeds, and the pulls that seeded. */
		int64 SeedFaces = 0;
		int64 Seeds = 0;
		int64 SeededPulls = 0;
		/** Summaries built on the game thread (a chunk without one: generated with the summary off, or a test's chunk). */
		int64 SummariesBuilt = 0;
		/**
		 * Summaries of a GPU readback's voxels built on a worker after the install (LaunchFaceSummaryBuild): launched,
		 * installed, and discarded (the chunk's array changed or went first), and the faces scanned because one was on its way.
		 */
		int64 SummariesLaunched = 0;
		int64 SummariesInstalled = 0;
		int64 SummariesDiscarded = 0;
		int64 SummaryPendingFaces = 0;
		/** voxel.Water.FaceSummaryVerify: pulls whose summary seeds were compared with the scan's, and how many differed. */
		int64 Verified = 0;
		int64 VerifyMismatches = 0;
		/**
		 * voxel.Water.PullCensus: of the faces tested by the summaries, those holding dry air under the water on this side
		 * (each dry voxel tested against the level), those holding water on the other, and those holding both.
		 */
		int64 CensusDryUnderFaces = 0;
		int64 CensusWaterFaces = 0;
		int64 CensusBothFaces = 0;
		/**
		 * The water tile's column masks at a mesh submit or a second pull, of a chunk not wholly above its tile's level (F3):
		 * read from the face summary (voxel.Water.TileMaskFromSummary 1, built with it on a worker), and scanned from the
		 * voxels on the game thread (the cvar 0, a chunk with edits, a summary without the mask or none).
		 */
		int64 TileMasksFromSummary = 0;
		int64 TileMasksScanned = 0;
		/** voxel.Water.FaceSummaryVerify: masks from the summary also scanned and compared, and how many differed. */
		int64 TileMasksVerified = 0;
		int64 TileMaskVerifyMismatches = 0;
	};

	/** @return The water pull's face scans since Initialize (see FWaterPullStats) */
	const FWaterPullStats& GetWaterPullStats() const { return WaterPullStats; }

	/**
	 * The memory the chunks' face summaries hold (G307; voxel.Water.Stats). A summary is shared with the descriptor's copies,
	 * so each counts once per chunk state.
	 */
	struct FFaceSummaryMemory
	{
		/** Chunk states with voxel data, and of those with a summary. */
		int32 ChunksWithData = 0;
		int32 ChunksWithSummary = 0;
		/** The summaries' bytes (struct and words). */
		int64 Bytes = 0;
		/** Masks held as None, All and bits, over every summary's twelve. */
		int64 MasksNone = 0;
		int64 MasksAll = 0;
		int64 MasksBits = 0;
	};

	/** @return The face summaries' memory over the chunk states (see FFaceSummaryMemory) */
	FFaceSummaryMemory GetFaceSummaryMemory() const;

	// ==================== Terrain Conditioning (Phase 6c) ====================

	/**
	 * Add a gen-time terrain conditioning zone (flattens terrain toward a target under POIs/claims).
	 * Affects chunks generated AFTER this call: add zones when the world starts (OnInitialized), so chunks generate
	 * already conditioned. A zone added after a generation request was built is warned about and counted
	 * (GetNumLateConditioningSources); the chunks requested before it keep their terrain.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager|Conditioning")
	void AddConditioningZone(const FVoxelConditioningZone& Zone);

	/**
	 * Add a gen-time terrain conditioning line (a polyline that levels, lowers or raises the terrain along it;
	 * Documentation/TERRAIN_LINES_PLAN.md). The line is made from the values (FVoxelConditioningLine::Make) and the
	 * limits it breaks are logged as warnings (the cut and fill cap, the widths, the bend bound, a line that comes back
	 * on itself, a block world's step: FVoxelConditioningLine::GetWarnings); a line that breaks one is still added.
	 * Affects chunks generated AFTER this call, as a zone does: add lines when the world starts (OnInitialized; a line
	 * added after a generation request was built is warned about and counted). A line of the other kind of world (a
	 * planet line on a heightmap world) is kept and never applies. A spline in a level becomes a line through
	 * UVoxelTerrainLineComponent.
	 * @param Line The line's vertices and values
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager|Conditioning")
	void AddConditioningLine(const FVoxelConditioningLineParams& Line);

	/**
	 * Add a conditioning line that is already made (shared: the gathers hand out this object). As the overload above,
	 * with the same warnings.
	 * @param Line The line
	 * @param bLogWarnings Log the limits the line breaks (false for a caller that reports them itself:
	 *                     GetConditioningLineWarnings)
	 */
	void AddConditioningLine(const FVoxelConditioningLineRef& Line, bool bLogWarnings = true);

	/**
	 * The limits of the plan's section 4.1 a line breaks in this world (FVoxelConditioningLine::GetWarnings with this
	 * world's voxel size, block surface, planet radius, natural surface and cut and fill cap: half a chunk).
	 * @param Line The line
	 * @return One sentence per limit broken; empty when the line keeps them all or the manager has no configuration
	 */
	TArray<FString> GetConditioningLineWarnings(const FVoxelConditioningLine& Line) const;

	/** @return How many lines were added to this manager (AddConditioningLine; the conditioner's are not counted) */
	UFUNCTION(BlueprintPure, Category = "Voxel|ChunkManager|Conditioning")
	int32 GetNumConditioningLines() const { return ConditioningSources.NumLines(); }

	/**
	 * Heightmap worlds: tell the readers that the conditioning over a world XY region changed after they may have read
	 * it. The entry a conditioner calls when it has worked out a line a Ready gather did not get (the far field, the
	 * map): the far field rebuilds its patches there that take conditioning, and OnTerrainConditioningChanged fires.
	 * Chunks generated earlier keep their terrain.
	 * @param Region The region whose conditioning changed (a line's bounds with its reach)
	 */
	void NotifyTerrainConditioningChanged(const FBox2D& Region);

	/**
	 * Planets: NotifyTerrainConditioningChanged for a cap on the sphere.
	 * @param Direction     Unit direction from the planet centre to the cap's centre
	 * @param AngularRadius The cap's half-angle in radians
	 */
	void NotifyTerrainConditioningChangedOnSphere(const FVector& Direction, double AngularRadius);

	/**
	 * Register a dynamic terrain conditioner (game-side, boundary-safe: the POI layer's zones from claims and lines
	 * from roads; since the hydrology plan a world may have more than one, each supplying its own beds). Queried per
	 * chunk at generation-request build time, in the order they were registered. Not owned; the caller removes it
	 * before it dies (RemoveTerrainConditioner). Broadcasts OnTerrainConditioningChanged. Register on OnInitialized: a
	 * conditioner registered after a generation request was built is warned about and counted
	 * (GetNumLateConditioningSources), since the chunks requested before it generated without it (G187).
	 * @param InConditioner The conditioner (null, or one registered already, is ignored)
	 */
	void AddTerrainConditioner(IVoxelTerrainConditioner* InConditioner);

	/**
	 * Take a dynamic terrain conditioner out. Broadcasts OnTerrainConditioningChanged when it was registered.
	 * @param InConditioner The conditioner
	 */
	void RemoveTerrainConditioner(IVoxelTerrainConditioner* InConditioner);

	/** @return Whether a dynamic conditioner is registered (AddTerrainConditioner) */
	bool HasTerrainConditioner() const { return ConditioningSources.NumConditioners() > 0; }

	/** @return How many dynamic conditioners are registered */
	int32 GetNumTerrainConditioners() const { return ConditioningSources.NumConditioners(); }

	/** Fire OnTerrainConditioningChanged and OnTerrainConditioningChangedIn for a region. */
	void BroadcastTerrainConditioningChanged(const FVoxelConditioningRegion& Region);

	/** @return How many generation requests this manager has built since it was initialized */
	int64 GetNumGenerationRequestsBuilt() const { return GenerationRequestsBuilt; }

	/**
	 * @return How many conditioning sources (a zone, a line, the conditioner) were registered after this manager had
	 *         built a generation request: each was warned about, since the chunks requested before it generated without
	 *         it. 0 in a world whose sources register on OnInitialized.
	 */
	int32 GetNumLateConditioningSources() const { return LateConditioningSources; }

	/**
	 * Append the conditioning (the static zones and lines and the dynamic conditioner's zones and lines) whose influence
	 * overlaps a world XY region — what generation layers onto the base height there (apply with FVoxelConditioning::
	 * ApplyToHeight). Game thread. Used by height consumers outside chunk generation, e.g. map tiles.
	 * @param Region World-space XY region
	 * @param Need   What the gather is for (EVoxelConditioningGather): Complete for a reader that must agree with the
	 *               generated voxels there, Ready for one whose region is too wide to wait for a line (the map, the far
	 *               field), which draws again when the conditioning changes
	 * @param Out    Appended with the overlapping conditioning
	 */
	void GatherConditioning(const FBox2D& Region, EVoxelConditioningGather Need, FVoxelConditioning& Out) const
	{
		GatherConditioningForRegion(Region, Need, Out);
	}

	/**
	 * Append the conditioning a world box's terrain takes, in any world mode (code review CR2, CM-20: the one
	 * gather a caller with a box needs, so it never asks the mode): on a planet what reaches the cap the box
	 * subtends (GetPlanetCapOfBox, GatherConditioningOnSphere); on a heightmap world what overlaps its XY
	 * region. Game thread.
	 * @param Box  World box
	 * @param Need What the gather is for (see the region overload)
	 * @param Out  Appended with the conditioning
	 */
	void GatherConditioning(const FBox& Box, EVoxelConditioningGather Need, FVoxelConditioning& Out) const;

	/**
	 * Planets (spherical SP-B10): append the conditioning (the static planet zones, with a Direction, the static planet
	 * lines and the dynamic conditioner's GatherConditioningOnSphere and GatherConditioningLinesOnSphere) whose influence reaches a cap on the
	 * sphere: what generation layers onto the radial height there (apply with FVoxelConditioning::ApplyToAltitude). Game
	 * thread. The map, scatter and PCG use it for their analytic planet surfaces; generation gathers each chunk's by the
	 * cap its box subtends. Nothing on a heightmap world.
	 * @param Direction     Unit direction from the planet centre to the cap's centre
	 * @param AngularRadius The cap's half-angle in radians (0 for a point)
	 * @param Need          What the gather is for (see the region overload)
	 * @param Out           Appended with the conditioning
	 */
	void GatherConditioningOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need, FVoxelConditioning& Out) const;

	/**
	 * Planets: the cap (direction and half-angle) a world box subtends from the planet centre, the query
	 * GatherConditioningOnSphere takes for a chunk or a region: the box centre's direction and asin(half diagonal /
	 * distance), the whole sphere for a box around the centre.
	 * @param Box           World box
	 * @param OutDirection  The cap's direction
	 * @param OutAngle      The cap's half-angle (radians)
	 * @return False when the world is not a planet
	 */
	bool GetPlanetCapOfBox(const FBox& Box, FVector& OutDirection, double& OutAngle) const;

	/**
	 * Fired when the terrain conditioning changes (a conditioner registered, a zone or a line added, or a conditioner's
	 * NotifyTerrainConditioningChanged). Chunks
	 * generated earlier keep their terrain; caches of analytic heights should rebuild. A reader that keeps something per
	 * place binds OnTerrainConditioningChangedIn, which says where.
	 */
	FSimpleMulticastDelegate OnTerrainConditioningChanged;

	/**
	 * Fired with OnTerrainConditioningChanged, with where the conditioning changed: a zone's or a line's reach, the
	 * region a conditioner named (NotifyTerrainConditioningChanged: a road worked out after a Ready gather), or
	 * everywhere (a conditioner was registered or removed). The map draws again only the tiles the region meets: a conditioner's lines
	 * arrive one by one, and each used to make every tile stale.
	 */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnVoxelTerrainConditioningChangedIn, const FVoxelConditioningRegion& /*Region*/);
	FOnVoxelTerrainConditioningChangedIn OnTerrainConditioningChangedIn;

	// ==================== Collision Mesh Generation ====================

	/**
	 * Prepare a meshing request for a collision cook (game thread only). Collision is meshed whole-chunk
	 * by the main mesher on a worker (VoxelCollisionManager), so nothing heavy happens here (P4a: the
	 * full-volume copy and the strided 26-neighbour slice extraction were the dominant per-cook
	 * game-thread costs): the chunk's edit-merged shared snapshot and its neighbours' are handed out,
	 * OutMeshRequest.VoxelData is left EMPTY, and the worker materializes it and runs
	 * VoxelNeighborSlices::Extract over the neighbour snapshots.
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @param LODLevel LOD level for collision mesh
	 * @param OutMeshRequest Output meshing request (metadata; voxels come from OutSharedVoxels)
	 * @param OutSharedVoxels Receives the chunk's shared voxel snapshot
	 * @param OutNeighborSnapshots Receives the snapshots of the 26 neighbours that have data
	 * @param OutMissingNeighborMask If set, receives the neighbours without data (bits of
	 *        UVoxelCollisionManager::GetNeighborBit): the mesher reads them as air, so the cook is re-run when they arrive (G32)
	 * @param OutSnapshotsReady If set, receives the worker tasks still decoding snapshots or shells, for the cook's worker
	 *        to wait for (G65); else the game thread waits for them here
	 * @param OutNeighborFaceSlabs If set and the depth takes shells (ShouldUseCollisionShells), receives the neighbours'
	 *        boundary shells instead of their snapshots (G69: a cook reads only VoxelNeighborSlices::GetNeighborDepth planes of each);
	 *        OutNeighborSnapshots is then left empty
	 * @return True if request was prepared successfully
	 */
	bool PrepareCollisionMeshRequest(
		const FIntVector& ChunkCoord,
		int32 LODLevel,
		FVoxelMeshingRequest& OutMeshRequest,
		TSharedPtr<const TArray<FVoxelData>>& OutSharedVoxels,
		TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>>& OutNeighborSnapshots,
		uint32* OutMissingNeighborMask = nullptr,
		TArray<UE::Tasks::FTask>* OutSnapshotsReady = nullptr,
		TMap<FIntVector, TSharedPtr<const FVoxelFaceSlabs>>* OutNeighborFaceSlabs = nullptr);

	/**
	 * Where a chunk's drawn mesh and its neighbours' stand when its collision cook launches (G296's measure,
	 * voxel.Collision.CookStats' reach line): whether a cook could take the chunk's mesh job's mesh at that LOD instead of
	 * meshing again. Read only; game thread.
	 *
	 * @param ChunkCoord The chunk being cooked
	 * @param LODLevel   The cook's LOD level
	 * @return The chunk's and its neighbours' mesh state against that LOD
	 */
	FVoxelCollisionMeshReach GetCollisionMeshReach(const FIntVector& ChunkCoord, int32 LODLevel) const;

	/**
	 * Start the inputs of a queued collision cook decoding on workers (G65, G69): with shells (ShouldUseCollisionShells),
	 * the 26 neighbours' boundary shells (the far-compressed ones without edits; the chunk's own snapshot is decoded when the
	 * cook starts, so a long queue holds no whole snapshots); without, the 27 snapshots as PrefetchVoxelSnapshotsAround.
	 *
	 * @param ChunkCoord The chunk to be cooked
	 * @param LODLevel   The cook's LOD level (sets the shells' depth)
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|Streaming")
	void PrefetchCollisionInputs(const FIntVector& ChunkCoord, int32 LODLevel);

	/**
	 * Whether a cook at this neighbour depth takes shells (G69): a shell of that depth is at most three quarters of a chunk (8 * Depth <= ChunkSize: one plane at 64^3 is 9%, the stride + 1 planes of
	 * collision LOD 2 47%); a deeper shell would hold about as much as the chunk, so the cook reads whole snapshots.
	 *
	 * @param Depth Planes per face (VoxelNeighborSlices::GetNeighborDepth)
	 * @return True if shells are used
	 */
	bool ShouldUseCollisionShells(int32 Depth) const;

/**
	 * Get raw pointer to the mesher (for async dispatch).
	 * The mesher's GenerateMeshCPU is stateless and thread-safe.
	 */
	IVoxelMesher* GetMesherPtr() const { return Mesher.Get(); }

	/**
	 * The count of worker jobs Shutdown waits for before the meshers and the generator go: a job on a worker holding
	 * GetMesherPtr counts itself in it from dispatch to its end (FVoxelWorkerJobGuard; the collision cook, G104).
	 * @return The shared counter
	 */
	const TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe>& GetWorkerJobs() const { return WorkerJobs; }

	/** True when terrain generation runs on the GPU (bUseGPUGeneration, and not forced to the CPU). */
	bool IsUsingGPUGeneration() const { return GPUGeneratorPtr != nullptr; }

	/** Where this chunk manager generates and why, as Initialize chose it (G289). */
	EVoxelGeneratorChoice GetGeneratorChoice() const { return GeneratorChoice; }

	/**
	 * The generator's choice from its four inputs, in order: the world's configuration, the -VoxelForceCPU switch, the
	 * voxel.Stream.GPUGeneration cvar, and whether the process can run the GPU path (G289: a dedicated server process
	 * generates on the CPU by itself; PIE's dedicated server, a listen server and a client are processes that render).
	 *
	 * @param bConfigAllowsGPU UVoxelWorldConfiguration::ShouldUseGPUGeneration
	 * @param bForceCPUSwitch -VoxelForceCPU is on the command line
	 * @param bCVarAllowsGPU voxel.Stream.GPUGeneration is not 0
	 * @param bProcessCanRunGPU FVoxelGPUNoiseGenerator::CanRunInThisProcess
	 * @return GPU, or the first rule that keeps generation on the CPU
	 */
	static EVoxelGeneratorChoice ChooseGenerator(bool bConfigAllowsGPU, bool bForceCPUSwitch, bool bCVarAllowsGPU, bool bProcessCanRunGPU);

	/**
	 * @param Choice A generator choice
	 * @return Its name for a log line or a test ("GPU", "CPU (configured)", ...)
	 */
	static const TCHAR* GeneratorChoiceToString(EVoxelGeneratorChoice Choice);

	// ==================== Performance Stats ====================

	/** Voxel-specific memory breakdown */
	struct FVoxelMemoryStats
	{
		int64 VoxelDataBytes = 0;      // ChunkStates voxel data
		int64 EditDataBytes = 0;       // Edit manager memory
		int64 RendererGPUBytes = 0;    // Renderer GPU memory
		int64 CollisionBytes = 0;      // Collision manager memory
		int64 ScatterBytes = 0;        // Scatter manager + renderer memory
		int64 TotalBytes = 0;          // Sum of above
		int64 SnapshotBytes = 0;       // Shared voxel snapshots cached for seam jobs and cooks, shells included (not in TotalBytes; G65)
		int64 ShellBytes = 0;          // Of which the neighbours' boundary shells for collision cooks (G69)

		// Far-chunk compression residency breakdown (chunk counts + bytes reclaimed).
		int32 ResidentChunks = 0;      // raw array in memory
		int32 UniformChunks = 0;       // collapsed to a single value
		int32 CompressedChunks = 0;    // held in a compressed side buffer (PR C)
		int32 EmptyChunks = 0;         // no voxel payload
		int64 CompressionSavedBytes = 0; // raw bytes NOT resident thanks to uniform/compressed tiers
	};

	/** Per-system timing breakdown (milliseconds) */
	struct FVoxelTimingStats
	{
		float GenerationMs = 0.0f;
		float MeshingMs = 0.0f;
		float RenderSubmitMs = 0.0f;
		float CollisionMs = 0.0f;
		// Collision sub-phases (P4a attribution): cook-launch preparation (request build +
		// neighbor slices) vs completed-cook application (BodySetup + component recreation).
		float CollisionPrepMs = 0.0f;
		float CollisionApplyMs = 0.0f;
		float ScatterMs = 0.0f;
		// Scatter sub-steps (ScatterMs = edit readers + the scatter manager's Update steps; world modes review G42)
		float ScatterEditMs = 0.0f;     // ProcessEditScatterReaders
		float ScatterApplyMs = 0.0f;    // completed extractions into the caches and the renderer
		float ScatterLaunchMs = 0.0f;   // extraction contexts and launches (with exclusion regrows)
		float ScatterDistanceMs = 0.0f; // the distance spawn: completed passes and the periodic pass
		float ScatterFlushMs = 0.0f;    // the renderer's queued instance adds into the HISMs
		int32 ScatterApplied = 0;       // completed extractions applied this tick
		int32 ScatterApplyHeld = 0;     // completed extractions and distance results waiting after this tick's applies (G295)
		int32 ScatterDistanceHeld = 0;  // the distance pass's releases, hand-offs and launches left to a later tick by the budget (G295)
		int32 ScatterReleased = 0;      // chunks whose out-of-range types the distance pass released this tick (G295)
		int32 ScatterOutstanding = 0;   // the scatter manager's outstanding work (GetOutstandingWorkCount, G295)
		int32 ScatterAddsPending = 0;   // the scatter renderer's queued instance adds (G295)
		int32 ScatterWritesPending = 0; // the scatter renderer's held HISM writes, instances (G295)
		// The renderer's flush split (G309; UVoxelScatterRenderer::FTickStats): its instance adds, its HISM writes, its trim pass
		float ScatterAddsMs = 0.0f;
		float ScatterWritesMs = 0.0f;
		float ScatterTrimMs = 0.0f;
		int32 ScatterAdded = 0;           // instances the adds took from the queue
		int32 ScatterHISMsMade = 0;       // HISM components the adds created
		int32 ScatterBatches = 0;         // HISM batches written
		int32 ScatterReleaseBatches = 0;  // of them, releases alone
		int32 ScatterBatchesLeft = 0;     // due batches left for a later tick
		int32 ScatterPlacesHeld = 0;      // HISMs whose held writes place or add an instance, after the tick
		float ScatterNearestPlaced = -1.0f; // the nearest a viewer came to a HISM written with placements (uu; -1 none)
		int32 ScatterLaunched = 0;      // extractions launched this tick
		float LODMs = 0.0f;
		float LODUpdateMs = 0.0f;   // LOD strategy Update (balanced-LOD cache rebuild), before the streaming section
		float StreamingMs = 0.0f;
		float TotalMs = 0.0f;
		// What the sections above leave out (G275): the generated hydrology's update, the water bodies' meshes, the far field.
		float HydrologyMs = 0.0f;
		float WaterBodyMeshMs = 0.0f;
		float FarFieldMs = 0.0f;
		// The far field's update split (G282; FVoxelFarFieldStats): the selection and the components, and the covered tests.
		float FarFieldSelectMs = 0.0f;
		float FarFieldApplyMs = 0.0f;
		int32 FarFieldCoveredTests = 0;
		int32 FarFieldCoveredLookups = 0;
		// G293: the far field's update skipped (nothing to change), the covered answers kept without a test, its patches,
		// drawn ones and components, and the checking mode's differences in all.
		bool bFarFieldSkipped = false;
		int32 FarFieldCoveredKept = 0;
		int32 FarFieldPatches = 0;
		int32 FarFieldDrawn = 0;
		int32 FarFieldComponents = 0;
		int64 FarFieldCheckDifferences = 0;
		// G304: the patches in the settled subtrees the far field's last walk skipped.
		int32 FarFieldPatchesSkipped = 0;
		// The tick budget (G282): its milliseconds (0: none) and what waited for the next tick: far-field build launches,
		// lake and river reach meshes still to build, collision components of chunks that left the shell still to destroy.
		float TickBudgetMs = 0.0f;
		int32 FarFieldLaunchesHeld = 0;
		int32 WaterBodiesPending = 0;
		int32 CollisionDestroysPending = 0;

		// Generation sub-phases (GenerationMs = launch + poll + apply). Added to attribute the
		// residual game-thread generation cost after the post-passes moved to the GPU.
		float GenLaunchMs = 0.0f;   // ProcessGenerationQueue: build requests + dispatch
		float GenPollMs = 0.0f;     // ProcessPendingGPUReadbacks: poll fences + hand off ready data
		float GenApplyMs = 0.0f;    // ProcessCompletedAsyncGenerations total
		float GenStoreMs = 0.0f;    // apply: move result into chunk state (frees any old data)
		float GenNotifyMs = 0.0f;   // apply: OnChunkGenerationComplete (queues + neighbors + delegates)
		int32 GenApplyCount = 0;    // completions applied this tick
		// The apply's parts (G310): the store's uniform collapse (the array dropped), the face summaries' install
		// (ProcessCompletedFaceSummaries), and within the notify the meshing queue's insert, the seam registry, the collision
		// manager's arrival and the delegate.
		float GenCollapseMs = 0.0f;
		float GenFaceSumMs = 0.0f;
		float GenMeshQueueMs = 0.0f;
		float GenSeamsMs = 0.0f;
		float GenCollArrivalMs = 0.0f;
		float GenBroadcastMs = 0.0f;
		int32 GenUniformCount = 0;  // applies collapsed to uniform this tick
		int32 GenApplyLeft = 0;     // 1 when results were still queued after the drain (its cap reached)
		float GenWaitMaxMs = 0.0f;  // the longest an applied result waited in the queue after its generation completed
		float GenToMeshMs = 0.0f;   // summed over this tick's first submits after a generation: completion to submit
		int32 GenToMeshCount = 0;   // those submits
		float CollArrivalWaitMs = 0.0f; // the collision update's wait for the arrival checks' workers (G310)

		// Meshing sub-phases (MeshingMs = launch + apply)
		float MeshLaunchMs = 0.0f;  // ProcessMeshingQueue: snapshot + slices + dispatch
		float MeshApplyMs = 0.0f;   // ProcessCompletedAsyncMeshes

		// Launch-path breakdown (subsets of MeshLaunchMs)
		float MeshSnapshotMs = 0.0f;  // voxel-data snapshot copy + edit merge
		float MeshDispatchMs = 0.0f;  // LaunchAsyncMeshGeneration (worker handoff)
		int32 MeshLaunchCount = 0;    // mesh jobs launched this tick

		// Seam pipeline (seam-ownership P1+): TickSeamScheduler total — registry scheduling,
		// job drain/dispatch (snapshot lookups), and completed-seam submits to the renderer.
		float SeamMs = 0.0f;

		// Far-chunk compression sweep (ProcessFarCompressionSweep total): the candidate scan, free
		// re-applies, copies for async encodes and installs of finished ones.
		float FarCompressMs = 0.0f;
		int32 FarCompressDispatchCount = 0; // fresh encodes started this tick

		int32 FarCompressApplyCount = 0;    // finished async encodes installed this tick

		// Render-submit breakdown (RenderSubmitMs = mesh drain + unload + water tiles; flush is separate)
		float RenderMeshMs = 0.0f;       // OnChunkMeshingComplete drain loop total
		float RenderSubRendererMs = 0.0f; // subset: renderer UpdateChunkMeshFromCPU (vertex convert + handoff)
		float RenderSubScatterMs = 0.0f; // subset: ScatterManager HandOffChunkVoxels
		float RenderSubWaterMs = 0.0f;   // subset: PropagateWaterFromNeighbors + UpdateWaterTileContribution
		float RenderUnloadMs = 0.0f;     // ProcessUnloadQueue
		float RenderWaterTileMs = 0.0f;  // ProcessDirtyWaterTiles (water tile mesh rebuilds)
		float RenderFlushMs = 0.0f;      // MeshRenderer FlushPendingOperations (end of tick)
		int32 RenderSubmitCount = 0;     // meshes submitted to the renderer this tick

		// LOD level evaluation (KI12): whether EvaluateLODLevelChanges ran this tick and what it found.
		int32 LODEvalCandidates = -1;    // chunks whose committed LOD differs from the strategy; -1 = no evaluation
		int32 LODEvalQueued = 0;         // LOD re-meshes it queued (at most the per-frame cap)
	};

	/** Get voxel-specific memory usage breakdown */
	FVoxelMemoryStats GetVoxelMemoryStats() const;

	/**
	 * The loaded chunks about the streaming viewer by layer (voxel.Stream.ViewerLayers): for each layer offset from
	 * MinLayerOffset to MaxLayerOffset (a chunk's Z less the viewer chunk's, positive above), the chunks loaded in the nine
	 * columns about the viewer's (its own and the eight around it) and their LODs; the loaded total; the memory figures.
	 * It shows whether a viewer underground has the ground at its own level and how much of the column above it is held.
	 */
	struct FViewerLayerCensus
	{
		/** The lowest layer offset counted */
		static constexpr int32 MinLayerOffset = -4;
		/** The highest layer offset counted */
		static constexpr int32 MaxLayerOffset = 8;

		/** One layer of the nine columns */
		struct FLayer
		{
			/** The layer's offset from the viewer's chunk (positive above) */
			int32 Offset = 0;
			/** Of the nine chunks at this offset, those loaded */
			int32 Loaded = 0;
			/** Of the nine chunks at this offset, those the streaming tracks (loaded or on their way) */
			int32 Tracked = 0;
			/** The loaded chunks by LOD level (index = the chunk's LOD level) */
			TArray<int32> LoadedByLOD;
		};

		/** The streaming viewer the census is about */
		FVector Viewer = FVector::ZeroVector;
		/** The chunk holding the viewer */
		FIntVector ViewerChunk = FIntVector::ZeroValue;
		/** The layers from MinLayerOffset to MaxLayerOffset, in that order */
		TArray<FLayer> Layers;
		/** The loaded chunks of the whole world */
		int32 TotalLoaded = 0;
		/** The tracked chunks of the whole world (all states) */
		int32 TotalTracked = 0;
		/** GetVoxelMemoryStats at the census */
		FVoxelMemoryStats Memory;

		/**
		 * @param Offset A layer offset
		 * @return The layer at that offset; null outside MinLayerOffset .. MaxLayerOffset
		 */
		const FLayer* FindLayer(int32 Offset) const
		{
			const int32 Index = Offset - MinLayerOffset;
			return Layers.IsValidIndex(Index) ? &Layers[Index] : nullptr;
		}
	};

	/**
	 * The census of the loaded chunks about the streaming viewer (GetStreamingViewerPosition), by layer.
	 * @return The census; empty layers before Initialize
	 */
	FViewerLayerCensus GetViewerLayerCensus() const;

	/**
	 * The generation times (voxel.Stream.GenTimes, 0 by default): for every chunk generation stored while the variable was
	 * 1, the time from the request's dispatch to its result (the worker's end on the CPU, the readback's landing and the
	 * post-passes on the GPU; the stamps the manager already takes, not the game thread's wait to apply it), by generator
	 * and by the chunk's depth class under its column's generated ground (the chunk's centre against the generated surface
	 * at its column, the relief's top on a relief world). Bounded: a bucket keeps its count, its least, greatest and total
	 * and the latest SampleCap times, from which the median and the 90th percentile are read.
	 */
	struct FGenerationTimeCensus
	{
		/** The depth classes: above the ground, 0-50 m, 50-100 m, 100-200 m, 200 m and more */
		static constexpr int32 NumDepthClasses = 5;
		/** The generators: 0 the CPU, 1 the GPU */
		static constexpr int32 NumGenerators = 2;
		/** The most times a bucket keeps for its percentiles (the latest; older ones are overwritten in turn) */
		static constexpr int32 SampleCap = 4096;

		/** One generator's times in one depth class */
		struct FBucket
		{
			/** Every time recorded in the bucket */
			int64 Count = 0;
			/** The least time, ms */
			double MinMs = 0.0;
			/** The greatest time, ms */
			double MaxMs = 0.0;
			/** The sum of the times, ms */
			double TotalMs = 0.0;
			/** The latest times, ms, at most SampleCap */
			TArray<float> Samples;
			/** Where the next time goes in Samples once it is full */
			int32 NextSample = 0;

			/**
			 * Record one time.
			 * @param Ms The time, ms
			 */
			void Add(double Ms);

			/**
			 * A percentile of the kept times.
			 * @param Share 0.5 for the median, 0.9 for the 90th percentile
			 * @return The time at that share of the sorted kept times by the nearest rank (the smallest kept time with at least
			 *         that share of the kept times at or under it), ms; 0 with none
			 */
			double GetPercentile(double Share) const;
		};

		/** The buckets, [generator][depth class] */
		FBucket Buckets[NumGenerators][NumDepthClasses];

		/**
		 * @param DepthMetres The chunk centre's depth under its column's ground, m (under 0: above it)
		 * @return The depth class: 0 above, 1 to 4 the classes from 0-50 m to 200 m and more
		 */
		static int32 GetDepthClass(double DepthMetres);

		/**
		 * @param DepthClass A depth class
		 * @return Its name: above, 0-50, 50-100, 100-200, 200+
		 */
		static const TCHAR* GetDepthClassName(int32 DepthClass);

		/**
		 * @param Generator 0 or 1
		 * @return CPU or GPU
		 */
		static const TCHAR* GetGeneratorName(int32 Generator);

		/** @return The times recorded over every bucket */
		int64 GetTotalCount() const;

		/** Empty every bucket */
		void Reset();
	};

	/**
	 * The generation times recorded with voxel.Stream.GenTimes at 1 (voxel.Stream.GenTimes.Report prints them).
	 * @return The census; empty while the variable has stayed 0
	 */
	const FGenerationTimeCensus& GetGenerationTimeCensus() const { return GenerationTimeCensus; }

	/** Empty the generation times' census (voxel.Stream.GenTimes.Report reset); turning the variable off keeps it. */
	void ResetGenerationTimeCensus();

	/** Get per-system timing stats from last frame */
	const FVoxelTimingStats& GetTimingStats() const { return LastTimingStats; }

	/** Get effective (adaptive) throttle values */
	int32 GetEffectiveMaxAsyncGenerationTasks() const { return EffectiveMaxAsyncGenerationTasks; }
	int32 GetEffectiveMaxAsyncMeshTasks() const { return EffectiveMaxAsyncMeshTasks; }
	int32 GetEffectiveMaxLODRemeshPerFrame() const { return EffectiveMaxLODRemeshPerFrame; }
	int32 GetEffectiveMaxPendingMeshes() const { return EffectiveMaxPendingMeshes; }

	/** Get count of async generation tasks in flight */
	int32 GetAsyncGenerationInProgressCount() const { return AsyncGenerationInProgress.Num(); }

	/** Get count of async mesh tasks in flight */
	int32 GetAsyncMeshingInProgressCount() const { return AsyncMeshingInProgress.Num(); }

	/** Get count of async seam-mesh jobs in flight */
	int32 GetSeamJobsInFlightCount() const { return SeamJobsInFlight.Num(); }

	/** Total chunks meshed this session (monotonic — drives HUD throughput display) */
	int64 GetTotalChunksMeshed() const { return TotalChunksMeshed; }

	// ==================== Streaming Benchmark ====================

	/** Drive streaming from a fixed position instead of the camera (deterministic benchmark). */
	void SetBenchmarkView(bool bActive, const FVector& Position) { bBenchmarkViewActive = bActive; BenchmarkViewPosition = Position; }

	// ==================== Further viewers and their ground windows (G217) ====================

	/**
	 * The further viewers given by hand instead of the world's players (tests; beside SetBenchmarkView's fixed view, which
	 * alone has none). Each stands still. Inactive, the further viewers are the pawns of the world's players other than
	 * the first.
	 *
	 * @param bActive Whether Positions replace the players
	 * @param Positions The further viewers
	 */
	void SetFurtherViewerOverride(bool bActive, const TArray<FVector>& Positions = TArray<FVector>());

	/**
	 * The viewers beside the streaming viewer, as the last tick found them (G217): the pawn of every player controller
	 * of the world but the first, whose camera the streaming follows; a player with no pawn is none. A client and a
	 * standalone game have none. Each gets a ground window: the chunks of the LOD strategy's window for a viewer
	 * standing there, out to its collision shell's radius and two chunks more (GroundWindowMarginChunks), loaded as any chunk is (voxels, a mesh
	 * at the LOD its distance from the streaming viewer gives, scatter, water) and kept while a viewer needs them; the
	 * collision manager cooks its shell around each, and the scatter manager measures from the nearest. Worked out
	 * again every tick: nothing is kept per player.
	 */
	const TArray<FVoxelFurtherViewer>& GetFurtherViewers() const { return FurtherViewers; }

	/**
	 * How far past its collision shell's radius a further viewer's ground window streams chunks in, in chunk widths: a
	 * chunk's diagonal (a cook reads its 26 neighbours' voxels) and GroundWindowStepChunks twice (the viewer's move and
	 * its radius's change before the windows are worked out again). A chunk more is kept.
	 */
	static constexpr float GroundWindowMarginChunks = 2.0f;

	/** A further viewer's move, or its shell radius's change, that works the ground windows out again, in chunk widths. */
	static constexpr float GroundWindowStepChunks = 0.125f;

	/** @return Whether a chunk is in a further viewer's ground window (kept loaded whatever the streaming viewer's window says) */
	bool IsChunkInGroundWindow(const FIntVector& ChunkCoord) const { return GroundKeepChunks.Contains(ChunkCoord); }

	/** @return The chunks the ground windows stream in (their load windows' union) */
	int32 GetGroundWindowLoadCount() const { return GroundLoadChunks.Num(); }

	/** @return The chunks the ground windows keep (their keep windows' union, a superset of what is loaded) */
	int32 GetGroundWindowKeepCount() const { return GroundKeepChunks.Num(); }

	/** @return How many times the ground windows were worked out (a viewer came, left, moved an eighth of a chunk, or a second passed) */
	int64 GetGroundWindowRebuilds() const { return GroundWindowRebuilds; }

	/** @return The game-thread time the last tick spent on the further viewers (gathering them, their windows, their loads), ms */
	float GetLastGroundWindowMs() const { return LastGroundWindowMs; }

	/**
	 * The further viewers and their ground windows in lines (voxel.World.Viewers): the streaming viewer, each further
	 * viewer with its shell's radius and whether the chunk under it has collision, the windows' sizes and what of them
	 * is loaded, and the last tick's cost.
	 */
	void GetViewersReport(TArray<FString>& OutLines) const;

	/** Queue depths for benchmark sampling. */
	int32 GetPendingUnloadCount() const { return UnloadQueue.Num(); }
	int32 GetPendingMeshUploadCount() const { return PendingMeshQueue.Num(); }

	/**
	 * Everything the streaming still has queued or in flight: generation, meshing, uploads, seams, the far field and
	 * scatter. Reads only; for tools that wait until the world is finished for its view.
	 *
	 * @return The counts by kind (Total() is 0 when nothing is left)
	 */
	FVoxelStreamingBacklog GetStreamingBacklog() const;

	/** Thrash: chunks re-queued for meshing after they already had a mesh. */
	int64 GetBenchRemeshCount() const { return BenchCounters.RemeshCount; }
	int64 GetBenchRemeshByReason(EVoxelRemeshReason Reason) const { return BenchCounters.RemeshByReason[static_cast<int32>(Reason)]; }

	/** Seam meshes applied (submitted to the renderer) since the benchmark started. */
	int64 GetBenchSeamJobsCompleted() const { return BenchCounters.SeamJobsCompleted; }

	/**
	 * Far-compression encodes this session: fresh encodes started (async or sync), async results
	 * installed into their chunk, and async results discarded because the chunk's array changed or the
	 * chunk went away while the worker ran.
	 */
	void GetBenchFarCompressionCounts(int64& OutEncodes, int64& OutInstalled, int64& OutStale) const
	{
		OutEncodes = FarCompressEncodes;
		OutInstalled = FarCompressInstalled;
		OutStale = FarCompressStale;
	}

	/** Unload-lag (enqueue -> actual unload), in milliseconds. */
	void GetBenchUnloadLagStats(double& OutMeanMs, double& OutMaxMs, int64& OutCount) const
	{
		OutCount = BenchCounters.UnloadLagCount;
		OutMeanMs = (BenchCounters.UnloadLagCount > 0) ? (BenchCounters.UnloadLagSumMs / static_cast<double>(BenchCounters.UnloadLagCount)) : 0.0;
		OutMaxMs = BenchCounters.UnloadLagMaxMs;
	}

	/** Unload distance (viewer -> chunk at actual unload), in world units — the "lazy deletion"
	 *  decision in distance form (how far past the active radius chunks linger before deletion). */
	void GetBenchUnloadDistStats(double& OutMeanUU, double& OutMaxUU) const
	{
		OutMeanUU = (BenchCounters.UnloadLagCount > 0) ? (BenchCounters.UnloadDistSumUU / static_cast<double>(BenchCounters.UnloadLagCount)) : 0.0;
		OutMaxUU = BenchCounters.UnloadDistMaxUU;
	}

	/**
	 * LOD backlog for benchmark sampling (KI12): Loaded chunks (none of their work queued or in flight)
	 * whose committed LOD differs from the LOD strategy's current answer, i.e. LOD changes the manager
	 * has not queued yet. Walks every loaded chunk; call from the benchmark only.
	 * @param OutStale     All such chunks.
	 * @param OutStaleNear The subset the strategy puts at LOD 0 (shown coarser than they should be, near the viewer).
	 */
	void GetBenchLODBacklog(int32& OutStale, int32& OutStaleNear) const;

	/**
	 * Loaded chunks per chunk layer (Z), for benchmark sampling (§13.11). Walks every loaded chunk.
	 * @param OutByLayer Receives layer -> count (reset first).
	 */
	void GetBenchLoadedByLayer(TMap<int32, int32>& OutByLayer) const;

	/**
	 * Where the loaded chunks are, from the streaming viewer (spherical Phase 6, WM-BP2 / WM-BP3): per committed LOD, per
	 * layer (radial on a planet) and how far they reach. vox.Planet reports it as the voxel reach; the bench samples it.
	 * Walks every tracked chunk.
	 * @return The snapshot
	 */
	FVoxelResidencySnapshot GetResidencySnapshot() const;

	/**
	 * The voxel world's report, three lines with no prefix (voxel.World.Stats logs them; vox.Planet and vox.World log them
	 * under their own names and add the pawn's line; code review CR2, FW-18 / CM-34): the world (a planet: centre, radius,
	 * shell, sea, KillZ, orbit radius and sea sphere; a heightmap world: mode, bounds, terrain Z, sea, KillZ and far
	 * ocean), the voxel window's reach from the streaming viewer with the far field (GetResidencySnapshot,
	 * GetFarFieldStats), and the cut-over and descent prefetch.
	 * @param Notes The caller's notes, each at its place in a line (empty for none)
	 * @param OutLines Receives the lines (none without a configuration)
	 */
	void GetWorldReport(const FVoxelWorldReportNotes& Notes, TArray<FString>& OutLines) const;

	/** Chunks generated this session (monotonic; the bench's generated chunks per second). */
	int64 GetTotalChunksGenerated() const { return TotalChunksGenerated; }

	/**
	 * The planet far field's figures (spherical Phase 6, D19), for the bench and vox.Planet.
	 * @return Inactive (all zero) while there is no far field
	 */
	FVoxelFarFieldStats GetFarFieldStats() const { return FarFieldStats; }

	/** Start a deterministic streaming benchmark run (drives the streaming origin, samples each
	 *  frame from TickComponent, and writes a CSV + JSON report on completion). */
	void StartBenchmark(const FVoxelBenchConfig& InConfig);

	/**
	 * Reset benchmark counters (call at the start of a benchmark run). The chunks that already have a mesh stay known, so
	 * their re-meshes count like those of chunks meshed during the run (world modes review G14).
	 */
	void ResetBenchCounters();

	// ==================== Debug ====================

	/**
	 * Get debug statistics string.
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager")
	FString GetDebugStats() const;

	/**
	 * Residency audit (voxel.Stream.AuditResidency): finds geometry or pipeline state that outlived
	 * the chunk it belongs to. Counts, by category:
	 *  - chunks the manager still tracks beyond the unload radius, by state;
	 *  - renderer chunks the manager no longer tracks;
	 *  - seam buckets (renderer, and the manager's per-owner slot store) whose owner is not tracked;
	 *  - async generation / mesh jobs in flight longer than voxel.Stream.MeshStuckSeconds.
	 * After streaming settles every count must be zero (transient non-zero counts right after a
	 * teleport are expected). The report also carries the worst dispatch-to-complete time seen this
	 * session for generation and meshing, which is what the stuck threshold must stay well above.
	 *
	 * @param OutReport Multi-line human-readable report (counts plus the first offenders).
	 * @return Total number of findings (0 = healthy).
	 */
	UFUNCTION(BlueprintCallable, Category = "Voxel|ChunkManager|Debug")
	int32 AuditResidency(FString& OutReport) const;

	/**
	 * Draw debug visualization.
	 */
	void DrawDebugVisualization() const;

	/**
	 * The material atlas the renderer draws with (the world actor's MaterialAtlas), or null before Initialize or without
	 * one. The map subsystem builds its palette from it (code review CR1, REND-20).
	 */
	UVoxelMaterialAtlas* GetMaterialAtlas() const;

	/**
	 * The world's material definitions: its atlas's table (built at Initialize), or the registry's defaults without an atlas
	 * or before Initialize. A game reads a material's gameplay data here, such as the surface class under a pawn's feet
	 * (G247), the same on a dedicated server and a client. Game thread; the reference is valid until the world's next
	 * Initialize or Deinitialize.
	 * @return The table
	 */
	const FVoxelMaterialTable& GetMaterialTable() const;

	// ==================== Test access ====================
	// Public for the automation tests alone (code review CR4, CM-17): nothing in the plugins or the game calls these.

	/**
	 * Run one far-field update now for a viewer (tests; the tick does this every frame after the streaming sections).
	 *
	 * @param ViewerPosition The streaming viewer and camera
	 * @param FieldOfView Horizontal field of view (degrees)
	 */
	void UpdateFarFieldForViewer(const FVector& ViewerPosition, float FieldOfView = 90.0f);

	/** The far field, mutable (tests: synchronous builds). */
	FVoxelFarField* GetFarFieldMutable() { return FarField.Get(); }

	/** Patch components alive. */
	int32 GetFarFieldComponentCount() const { return FarFieldPresenter.Num(); }

/** A built patch's component (section 0 terrain, 1 sea, 2 the sea's underside), or null. */
	UVoxelFarFieldPatchComponent* GetFarFieldComponent(uint64 PackedPatchKey) const;

	/** The tick function that runs TickAfterCameraUpdate after the camera managers (tests run it as a world tick would). */
	FVoxelFarFieldCameraTickFunction& GetFarFieldCameraTickFunction() { return FarFieldCameraTick; }

	/** Streaming updates run again for a frame's camera after a cut (UpdateStreamingForCamera), in all. */
	int64 GetCameraCutUpdates() const { return CameraCutUpdates; }

	/** The camera the streaming follows this tick, before the descent prefetch moves the streaming viewer under it. */
	FVector GetCameraPosition() const { return CurrentCameraPosition; }

	/** The streaming viewer this tick: the camera, or under it while it descends (the descent prefetch, every world mode). */
	FVector GetStreamingViewerPosition() const { return CurrentViewerPosition; }

	/** The far ocean's meshes: section 0 the seabed, 1 the open-sea water, 2 its underside (null without one). */
	UProceduralMeshComponent* GetFarOceanStaticComponent() const { return FarOcean.GetComponent(); }

	/** The settings the far ocean was built with. */
	const FVoxelFarOceanSettings& GetFarOceanSettings() const { return FarOcean.GetSettings(); }

	/** The planet ocean: section 0 the top (faces outward), section 1 the underside (null without an ocean). */
	UProceduralMeshComponent* GetPlanetOceanComponent() const { return PlanetOcean.GetComponent(); }

	/**
	 * Snapshots of resident chunks that shared the chunk's own array this session instead of copying it (world modes review
	 * G71), and those copied (without edits).
	 *
	 * @param OutCopied Receives the copies made from resident chunks without edits
	 * @return The shared ones
	 */
	int64 GetResidentSnapshotsShared(int64& OutCopied) const
	{
		OutCopied = SnapshotCounters.Made[static_cast<int32>(ESnapshotKind::Copied)];
		return SnapshotCounters.Made[static_cast<int32>(ESnapshotKind::SharedResident)];
	}

	/**
	 * Chunks collapsed to uniform as they were generated this session (world modes review G67).
	 *
	 * @return The count
	 */
	int64 GetUniformAtGenerationCount() const { return UniformAtGenerationCount; }

	// ==================== Events ====================

	/** Called when a chunk completes voxel generation */
	UPROPERTY(BlueprintAssignable, Category = "Voxel|ChunkManager")
	FOnChunkGenerated OnChunkGenerated;

	/** Called when a chunk is fully loaded and visible */
	UPROPERTY(BlueprintAssignable, Category = "Voxel|ChunkManager")
	FOnChunkLoaded OnChunkLoaded;

	/** Called when a chunk is unloaded */
	UPROPERTY(BlueprintAssignable, Category = "Voxel|ChunkManager")
	FOnChunkUnloaded OnChunkUnloaded;

protected:
	/** Registers the far field's camera tick (FarFieldCameraTick) with the primary tick, which it follows. */
	virtual void RegisterComponentTickFunctions(bool bRegister) override;

	// ==================== Internal Update Methods ====================

	/**
	 * Build LOD query context from current camera state. The tick moves its viewer by the descent prefetch
	 * (ApplyDescentPrefetch); BuildStreamingContext gives the context with this tick's lead applied.
	 */
	FLODQueryContext BuildQueryContext() const;

	/** BuildQueryContext with the streaming viewer where the tick put it (under the camera by StreamingViewerLead). */
	FLODQueryContext BuildStreamingContext() const;

	/**
	 * This tick's further viewers (G217): the override's when one is set; none under the bench's fixed view or with
	 * voxel.Stream.GroundWindows 0; else every player controller's pawn but the first controller's.
	 */
	void GatherFurtherViewers(TArray<FVoxelFurtherViewer>& OutViewers) const;

	/**
	 * The further viewers' ground windows (G217), every tick after the LOD strategy's update: gathers the viewers, works
	 * the windows out again when one came, left, moved an eighth of a chunk or changed its shell's radius by as much, when an
	 * edit reached a chunk nobody tracks, and once a second (IVoxelLODStrategy::GetWindowChunksAround for each, plus the
	 * edited chunks within reach, as the streaming viewer's edit pins), queues the generation of their chunks that are
	 * not tracked, and hands the collision and the scatter managers the viewers. The unload decisions, the queues'
	 * eviction and the stale cull leave a chunk of the keep set alone (IsChunkInGroundWindow), and far compression
	 * judges it by the nearest viewer's distance band.
	 *
	 * @param Context The streaming viewer's context (the world's origin and mode; the LOD a ground chunk meshes at)
	 */
	void UpdateGroundWindows(const FLODQueryContext& Context);

	/**
	 * A point's distance from the nearest viewer, given its distance from the streaming viewer: that distance without
	 * further viewers (the same arithmetic as before them), else the least of them all. The queues order by it.
	 */
	float GetNearestViewerDistance(const FVector& Point, float StreamingViewerDistance) const;

	/**
	 * Planets: move the context's viewer (the camera) down along local up by the descent prefetch's lead
	 * (ComputeDescentLead, voxel.Stream.DescentLead), from the camera's smoothed radial speed. A teleport resets the speed.
	 */
	void ApplyDescentPrefetch(FLODQueryContext& Context, float DeltaTime);

	/**
	 * Resolve the per-frame chunk load/submit budget: voxel.Stream.MaxLoadPerFrame override when > 0,
	 * else the configured MaxChunksToLoadPerFrame. Raise for fast/far traversal (high-speed regime).
	 */
	int32 ResolveMaxLoadPerFrame() const;

	/**
	 * Update LOAD decisions based on LOD strategy.
	 * Called only when viewer chunk changes (expensive operation).
	 */
	void UpdateLoadDecisions(const FLODQueryContext& Context);

	/**
	 * Update UNLOAD decisions based on LOD strategy.
	 * Called every frame to ensure orphaned chunks are cleaned up.
	 */
	void UpdateUnloadDecisions(const FLODQueryContext& Context);

	/**
	 * Process the generation queue (time-sliced).
	 *
	 * @param TimeSliceMS Maximum time to spend in milliseconds
	 */
	void ProcessGenerationQueue(float TimeSliceMS);

	/**
	 * Process the meshing queue (time-sliced; fills the mesh-launch sub-timers).
	 *
	 * @param TimeSliceMS Maximum time to spend in milliseconds
	 * @param Timing Receives the launch-path cost breakdown for this tick
	 */
	void ProcessMeshingQueue(float TimeSliceMS, FVoxelTimingStats& Timing);

	/**
	 * Process the unload queue.
	 *
	 * @param MaxChunks Maximum chunks to unload this frame
	 */
	void ProcessUnloadQueue(int32 MaxChunks);

	/**
	 * Evaluate LOD level changes for loaded chunks and queue remeshes (at most the per-frame cap).
	 * Separated from morph updates; LODEvalSchedule decides when it runs.
	 *
	 * @param Context      This tick's query context.
	 * @param OutQueued    LOD re-meshes queued.
	 * @param OutCapReached True when it stopped at the per-frame cap with candidates left over.
	 * @return Number of candidates: tracked chunks whose committed LOD differs from the strategy's.
	 */
	int32 EvaluateLODLevelChanges(const FLODQueryContext& Context, int32& OutQueued, bool& OutCapReached);

	/**
	 * What an edit asks of the pipeline (the edit manager's OnChunkEdited): the chunk's content version, its re-mesh and
	 * seams, its neighbours' collision, the scatter that reads it, the water.
	 * @param ChunkCoord  The edited chunk
	 * @param Source      Who edited (player, system, editor)
	 * @param EditCenter  The edit's centre
	 * @param EditRadius  The edit's radius
	 */
	void HandleChunkEdited(const FIntVector& ChunkCoord, EEditSource Source, const FVector& EditCenter, float EditRadius);

	// ==================== Chunk State Management ====================

	/**
	 * Get or create chunk state for a coordinate.
	 */
	FVoxelChunkState& GetOrCreateChunkState(const FIntVector& ChunkCoord);

	/**
	 * Set chunk state and fire appropriate events.
	 */
	void SetChunkState(const FIntVector& ChunkCoord, EChunkState NewState);

	/**
	 * Remove chunk state tracking.
	 */
	void RemoveChunkState(const FIntVector& ChunkCoord);

	/**
	 * Budgeted per-tick far-chunk voxel-data compression sweep. Compacts idle, settled far chunks
	 * (see voxel.FarCompression.* cvars); access transparently re-materializes via EnsureResident().
	 * "Far" means the chunk's distance band has reached voxel.FarCompression.MinStride, which also
	 * holds with the LOD system off (cubic worlds).
	 * A fresh encode runs on a background worker from a copy of the array;
	 * the sweep installs finished encodes whose chunk array is unchanged (FChunkDescriptor::AsyncCompactTicket).
	 *
	 * @param Context This tick's query context, used to place LOD-off chunks in a distance band.
	 * @param Timing  Receives this tick's dispatch and install counts.
	 */
	void ProcessFarCompressionSweep(const FLODQueryContext& Context, FVoxelTimingStats& Timing);

	/**
	 * Start an async encode of a resident far chunk: copy its array into a pooled scratch array, stamp
	 * the descriptor with a new ticket and hand the copy to a background worker.
	 *
	 * @param ChunkCoord Chunk to encode
	 * @param Descriptor Its descriptor (Resident, no encode in flight)
	 * @param Codec      General codec for a non-uniform array
	 */
	void DispatchFarCompression(const FIntVector& ChunkCoord, FChunkDescriptor& Descriptor, EVoxelChunkCodec Codec);

	// ==================== Generation/Meshing Callbacks ====================

	/**
	 * The renderer lost its geometry (a recreated scene proxy starts empty): re-mesh every chunk whose mesh it
	 * held, and send every seam bucket and water tile again. Each chunk is meshed once on the seam path, so
	 * nothing else would ever replace a lost mesh. Called at the start of each tick, paused or not; while streaming is
	 * paused the chunks it re-meshes go to PausedRemeshChunks for TickWhilePaused.
	 */
	void RecoverLostRenderData();

	/**
	 * The tick while streaming is paused (SetStreamingEnabled(false), `vox.Freeze 1 streaming`): nothing is discovered,
	 * generated, unloaded or changes LOD, but the chunks re-meshed in place since the pause (PausedRemeshChunks) alone of
	 * the meshing queue launch here: those a recreated scene proxy lost (a material or render-state change, a Lumen
	 * toggle; RecoverLostRenderData, visual polish F3.4) and those RemeshAllLoadedChunks marked (G115), whose restaled
	 * seams are rebuilt here too. The meshes that land are submitted (with them the meshes already on workers when the
	 * pause began) and the water tiles are sent again. Without either since the pause it does nothing.
	 */
	void TickWhilePaused();

	/**
	 * Called when chunk generation completes.
	 */
	void OnChunkGenerationComplete(const FIntVector& ChunkCoord);

	/**
	 * Called when chunk meshing completes.
	 */
	void OnChunkMeshingComplete(const FIntVector& ChunkCoord);

	/**
	 * Re-mesh a chunk that just became Loaded if an edit reached it while that mesh was on a worker (world modes review G57,
	 * FVoxelChunkState::bRemeshAfterMeshing).
	 *
	 * @param ChunkCoord The chunk
	 */
	void RemeshIfEditedWhileMeshing(const FIntVector& ChunkCoord);

	/**
	 * Hand a chunk's voxels (edit-merged when it has edits) to scatter for surface extraction, as a mesh completion does.
	 * Scatter reads voxels, never the mesh (world modes review G27).
	 *
	 * @param ChunkCoord The chunk
	 * @param State Its state; its voxel data must be available
	 */
	void HandOffChunkScatter(const FIntVector& ChunkCoord, FVoxelChunkState& State);

	/**
	 * Re-extract the scatter of the chunks whose extraction reads voxels a system or editor edit changed (world modes review
	 * G33), noted by the edit handler since the last tick: each once, skipping those edited themselves (they re-extract with
	 * their re-mesh). Called every tick before the scatter manager's update.
	 */
	void ProcessEditScatterReaders();

	/**
	 * Propagate water flags from loaded neighbor chunks into this chunk.
	 *
	 * Checks 6 face-neighbor chunks for water-flagged voxels at their shared
	 * boundary. Any dry air voxels on this chunk's boundary that are below the water's surface
	 * (FVoxelWaterLevels::IsUnder: the sea's plane, or a planet's sea sphere, SP-B8)
	 * and adjacent to a neighbor's water voxel become seeds for an intra-chunk BFS flood fill.
	 *
	 * It reads and writes the generated voxels: water an edit-driven flood put in the edit layer crosses chunk faces
	 * through UVoxelWaterPropagation instead, which scans the faces a chunk shares with its neighbours when its water
	 * settles (world modes review G59).
	 *
	 * The pull runs when the chunk's mesh lands. Its neighbours pull again when its water rises after theirs (G70:
	 * QueueWaterRepulls, ProcessWaterRepulls), so a flood that reaches a chunk only through a neighbour that floods later
	 * arrives whatever order the chunks mesh in.
	 *
	 * @param ChunkCoord The chunk to propagate water into
	 * @param OutFloodedFaces If set, the faces (bit = FaceOffsets index: +X, -X, +Y, -Y, +Z, -Z) on which it flooded voxels
	 * @param OutFloodedVoxels If set, the number of voxels it flooded
	 * @return True if any new water flags were set (caller should regenerate water mesh)
	 */
	bool PropagateWaterFromNeighbors(const FIntVector& ChunkCoord, uint8* OutFloodedFaces = nullptr, int32* OutFloodedVoxels = nullptr);

	/**
	 * Queue the face neighbours across the faces in FaceMask to pull water again (world modes review G70): those that have
	 * pulled once (their water settled) and reach below the sea, so the flood reaches the same voxels whatever order the
	 * chunks finish meshing in (before G70 each chunk pulled once, when its mesh landed).
	 *
	 * @param ChunkCoord The chunk whose water rose
	 * @param FaceMask The faces to queue across (bit = FaceOffsets index: +X, -X, +Y, -Y, +Z, -Z)
	 */
	void QueueWaterRepulls(const FIntVector& ChunkCoord, uint8 FaceMask);

	/**
	 * Run queued second pulls (G70) within about a millisecond a tick, at least one: each Loaded chunk pulls from its
	 * neighbours again, refreshes its water tile if it flooded, and queues the neighbours across the faces it flooded.
	 */
	void ProcessWaterRepulls();

	// ==================== 2D Water Tile System ====================

	/**
	 * Whether the per-chunk water tiles run: water on with a WaterMeshMaterial, in a heightmap world. They are XY
	 * columns meshed at the sea's plane, so a planet has none: its sea is the sea sphere (FVoxelPlanetOcean).
	 *
	 * @return True when water tiles are built, updated and drawn
	 */
	bool UsesWaterTiles() const;

	/**
	 * Scan a chunk's voxel data and update its water tile contribution.
	 * Called after meshing completes for a 3D chunk. A chunk with edits is scanned edit-merged (GetVoxelSnapshot), so
	 * the water an edit-driven flood put in the edit layer draws its tile (world modes review G59).
	 *
	 * @param ChunkCoord 3D chunk coordinate
	 */
	void UpdateWaterTileContribution(const FIntVector& ChunkCoord);

	/**
	 * Remove a chunk's water tile contribution.
	 * Called when a 3D chunk is unloaded.
	 *
	 * @param ChunkCoord 3D chunk coordinate
	 */
	void RemoveWaterTileContribution(const FIntVector& ChunkCoord);

	/**
	 * Process dirty water tiles (time-sliced, called from TickComponent).
	 * Combines partial masks, generates water mesh, and sends to renderer.
	 *
	 * @param MaxTilesPerFrame Maximum number of water tiles to process this frame
	 */
	void ProcessDirtyWaterTiles(int32 MaxTilesPerFrame);

	/** The water tiles' chunk grid and sea plane, from the configuration (needs one). */
	FVoxelWaterTileGrid GetWaterTileGrid() const;

	// ==================== Queue Management ====================

	/**
	 * Add a chunk to the generation queue with sorted insertion.
	 * Uses O(1) set lookup for duplicate detection, O(log n) binary search for insertion.
	 *
	 * @param Request The chunk request to add
	 * @return True if added, false if already in queue
	 */
	bool AddToGenerationQueue(const FChunkLODRequest& Request);

	/**
	 * Add a chunk to the meshing queue with sorted insertion.
	 * Uses O(1) set lookup for duplicate detection, O(log n) binary search for insertion.
	 *
	 * @param Request The chunk request to add
	 * @return True if added, false if already in queue
	 */
	bool AddToMeshingQueue(const FChunkLODRequest& Request, EVoxelRemeshReason Reason = EVoxelRemeshReason::Other);

	/**
	 * Add a chunk to the unload queue.
	 * Uses O(1) set lookup for duplicate detection.
	 *
	 * @param ChunkCoord The chunk coordinate to add
	 * @return True if added, false if already in queue
	 */
	bool AddToUnloadQueue(const FIntVector& ChunkCoord);

	/** True if ChunkCoord is beyond the LOD strategy's unload horizon from the current viewer
	 *  position. Used to stale-cull chunks from the mesh queue before wasting a mesh job on them. */
	bool IsChunkBeyondUnloadDistance(const FIntVector& ChunkCoord) const;

	/**
	 * Remove a chunk from the generation queue.
	 *
	 * @param ChunkCoord The chunk coordinate to remove
	 */
	void RemoveFromGenerationQueue(const FIntVector& ChunkCoord);

	/**
	 * Remove a chunk from the meshing queue.
	 *
	 * @param ChunkCoord The chunk coordinate to remove
	 */
	void RemoveFromMeshingQueue(const FIntVector& ChunkCoord);

	/**
	 * Remove a chunk from the unload queue.
	 *
	 * @param ChunkCoord The chunk coordinate to remove
	 */
	void RemoveFromUnloadQueue(const FIntVector& ChunkCoord);

	/**
	 * Re-prioritize generation and meshing queues based on current viewer position.
	 * Called on viewer chunk change to ensure closest chunks are processed first.
	 * Also updates LOD levels for queued items so they mesh at the correct LOD
	 * without needing a post-load LOD transition. Evicts generation work beyond ViewDistance.
	 *
	 * @param Context Current LOD query context (viewer position, forward, etc.)
	 * @return The generation requests evicted
	 */
	int32 ReprioritizeQueues(const FLODQueryContext& Context);

protected:
	// ==================== Configuration ====================

	/** World configuration */
	UPROPERTY()
	TObjectPtr<UVoxelWorldConfiguration> Configuration;

	/** LOD strategy (owned by this manager) */
	IVoxelLODStrategy* LODStrategy = nullptr;

	/** Mesh renderer (NOT owned by this manager) */
	IVoxelMeshRenderer* MeshRenderer = nullptr;

	/** Whether the manager has been initialized */
	bool bIsInitialized = false;

	/** Whether streaming is enabled */
	bool bStreamingEnabled = true;

	/**
	 * While streaming is paused: the chunks re-meshed in place (RecoverLostRenderData, F3.4; RemeshAllLoadedChunks, G115),
	 * until their meshes are submitted
	 */
	TSet<FIntVector> PausedRemeshChunks;

	/** While streaming is paused: a recovery or a RemeshAllLoadedChunks ran since the pause, so the paused tick sends meshes and water tiles */
	bool bPausedRemeshActive = false;

	/** While streaming is paused: RemeshAllLoadedChunks restaled every seam since the pause, so the paused tick runs the seam scheduler (G115) */
	bool bPausedSeamRebuild = false;

	// ==================== Chunk State ====================

	/** Map of chunk coordinates to their state */
	UPROPERTY()
	TMap<FIntVector, FVoxelChunkState> ChunkStates;

	/**
	 * Single-owner seam registry (seam-ownership refactor P0 — SEAM_OWNERSHIP_ARCHITECTURE.md §2).
	 * Tracks which physical chunk boundary (face/edge/corner) is owned by which chunk, dirty-tracks
	 * seams off the same content-version/rendered-LOD change points the #42 revalidation uses, and
	 * schedules seam jobs. In P0 the seam job is a stub that produces NO geometry, so this runs
	 * alongside the existing per-chunk meshing with no visual/behavioural change. Gated by
	 * voxel.Seam.Registry. Non-UPROPERTY (plain C++ helper, not reflected/serialized).
	 */
	TUniquePtr<FVoxelSeamRegistry> SeamRegistry;

	/** Push this-tick seam enable/debug flags from cvars, then run the seam scheduler + stub processor. */
	void TickSeamScheduler();

	// ==================== Seam meshing runtime pipeline ====================
	// When voxel.Seam.Meshing is on AND the active mesher is the CPU DC mesher, chunks mesh
	// interior-only (EVoxelMeshCellDomain::Interior — zero neighbor deps, no slices/defer/weld)
	// and drained seam-registry jobs execute the single-owner face-seam mesher async, submitting
	// per-owner seam buckets to the renderer. Off by default: the legacy path is untouched.

	/** A finished async face-seam mesh awaiting game-thread submit to the renderer. */
	struct FCompletedSeamMesh
	{
		FVoxelSeamKey Key;
		int32 LODLevel = 0;
		FChunkMeshData MeshData;
		bool bSuccess = false;
		/** Carried from the FVoxelSeamJob so completion can report dirty->visible latency. */
		double DirtiedAtSeconds = 0.0;
		double ReadyAtSeconds = 0.0;
		double ScheduledAtSeconds = 0.0;
		/** Stamped at dispatch (registry clock) and measured on the worker: splits scheduled->completed. */
		double DispatchedAtSeconds = 0.0;
		double WorkerMs = 0.0;
		/** The owner's residency epoch the job was scheduled against (FVoxelSeamJob::OwnerResidencyEpoch). */
		uint32 OwnerResidencyEpoch = 0;
	};

	/** Thread-safe queue for completed async seam meshes. */
	TQueue<FCompletedSeamMesh, EQueueMode::Mpsc> CompletedSeamMeshQueue;

	/** Seam jobs currently meshing on the worker pool (bounds pipeline depth; prevents dupes). */
	TSet<FVoxelSeamKey> SeamJobsInFlight;

	/** Instrumentation (voxel.Seam.LogLatency): in-flight high-water mark and ticks on which the
	 *  per-tick drain budget (in-flight cap) could not empty the job queue, both since the previous readout. */
	int32 SeamInFlightPeak = 0;
	int32 SeamSlotStarvedTicks = 0;
	/** Instrumentation: game-thread cost of ProcessCompletedSeamMeshes (ticks that submitted >= 1
	 *  mesh) and the frame time seen by the seam scheduler tick, both since the previous readout. */
	double SeamSubmitMsAccum = 0.0;
	double SeamSubmitMsMax = 0.0;
	int32 SeamSubmitTicks = 0;
	int32 SeamSubmitCount = 0;
	double SeamFrameMsAccum = 0.0;
	double SeamFrameMsMax = 0.0;
	int32 SeamFrameTicks = 0;

	/**
	 * Version-keyed shared voxel snapshots for seam jobs. A chunk participates in up to 26 seams;
	 * without sharing, every dispatch copied 128KB per participant on the game thread — the
	 * traverse-phase cost found by the flip-qualification bench. One immutable snapshot is built
	 * per (chunk, ContentVersion) and shared by every job; workers keep the data alive via their
	 * TSharedPtr refs, so eviction here is always safe. Entries are dropped on unload, on
	 * deactivation, and by an age sweep in TickSeamScheduler (the cache is only useful while a
	 * chunk's seam wave is dispatching).
	 */
	struct FVoxelSnapshotEntry
	{
		uint32 ContentVersion = 0;
		uint64 LastUsedTick = 0;
		TSharedPtr<const TArray<FVoxelData>> Data;
		/**
		 * The decode of a far-compressed chunk's snapshot on a worker (G65): Data is filled once it completes. Invalid
		 * (nothing to wait for) for a snapshot copied from a resident array.
		 */
		UE::Tasks::FTask Ready;

		// Instrumentation (G69): how the snapshot was made, when, how often it was read again and by which readers.
		uint8 Kind = 0;                       // ESnapshotKind
		uint64 CreatedTick = 0;
		int32 Hits = 0;                       // reads after the one that made it
		const TCHAR* FirstReason = nullptr;   // VoxelResidencyStats read reason that made it
		const TCHAR* LastReason = nullptr;    // and the last one that read it
		uint8 ReaderMask = 0;                 // ESnapshotReader bits of every reader that took it
	};
	TMap<FIntVector, FVoxelSnapshotEntry> VoxelSnapshotCache;

	/** Who read a cached snapshot (G69 instrumentation; FVoxelSnapshotEntry::ReaderMask). */
	enum ESnapshotReader : uint8
	{
		SnapReaderCollisionOwn = 1 << 0,
		SnapReaderCollisionNeighbor = 1 << 1,
		SnapReaderSeamJob = 1 << 2,
		SnapReaderChunkMesh = 1 << 3,
		SnapReaderPrefetch = 1 << 4,
		SnapReaderWater = 1 << 5,
		SnapReaderScatter = 1 << 6,
		SnapReaderOther = 1 << 7,
	};

	/** How a cached snapshot was made (G69). */
	enum class ESnapshotKind : uint8
	{
		Copied = 0,             // copied from a resident chunk's array
		CopiedWithEdits = 1,    // copied, the chunk's edits applied
		DecodedCompressed = 2,  // decoded on a worker from a far-compressed chunk (G65)
		SharedUniform = 3,      // a uniform chunk's, the shared array for its value (G69)
		SharedResident = 4,     // a resident chunk's own array, shared copy-on-write (G71)
		Num = 5
	};

	/** The snapshot cache's session counters (G69; voxel.Snapshot.Stats). */
	struct FSnapshotCacheCounters
	{
		int64 Made[static_cast<int32>(ESnapshotKind::Num)] = {};
		int64 Hits = 0;
		int64 Replaced = 0;          // made again for a newer ContentVersion
		int64 EvictedByAge = 0;
		int64 EvictedByAgeUnread = 0; // evicted without a single read after the one that made it
		int64 EvictedAgeTicksSum = 0; // their lifetimes, for the mean
		int64 RemovedOnUnload = 0;
		int64 RemovedOnWater = 0;
		int64 RemadeAfterEviction = 0; // made again within 600 ticks of its eviction by age
		int64 ReleasedAfterCook = 0;   // a cook's own snapshot dropped once the cook took it, no other reader having (G69)
		/** The age sweep's last references (arrays and shells no one else held), dropped on a worker or freed in the sweep (G344). */
		int64 SweepReleasedOnWorker = 0;
		int64 SweepReleasedOnWorkerBytes = 0;
		int64 SweepFreedOnGameThread = 0;
		int64 SweepFreedOnGameThreadBytes = 0;
		int64 Sweeps = 0;
		int64 SweepMaxLastBytes = 0;   // the most one sweep dropped
		double SweepMaxMs = 0.0;       // the longest sweep on the game thread
	};

	/**
	 * One immutable array per uniform value (G69): the snapshot of every uniform chunk with that value shares it, so an
	 * all-air or all-rock chunk costs its cache entry nothing. Keyed by the packed voxel; counted once in the memory stats.
	 */
	TMap<uint32, TSharedPtr<const TArray<FVoxelData>>> UniformSnapshotArrays;

	/** The shared array for a uniform chunk's snapshot (G69), made on first use. */
	TSharedPtr<const TArray<FVoxelData>> GetUniformSnapshotArray(const FVoxelData& Value, int32 TotalVoxels);

	/**
	 * The memory a cache entry holds of its own: none for a uniform value's shared array (counted once) or for a resident
	 * chunk's array it shares while the chunk still holds it (counted in the voxel data, G71), the chunk's full size while
	 * it decodes, else its array.
	 *
	 * @param Coord The entry's chunk
	 * @param Snap  The entry
	 * @return Bytes
	 */
	int64 GetSnapshotOwnBytes(const FIntVector& Coord, const FVoxelSnapshotEntry& Snap) const;

	/** How a cached boundary shell was made (G69). */
	enum class EFaceSlabsKind : uint8
	{
		FromResident = 0,       // cut from a resident chunk's array on the game thread (the faces only)
		FromSnapshot = 1,       // cut from the chunk's cached full snapshot (edit-merged), on a worker
		DecodedCompressed = 2,  // a far-compressed chunk decoded on a worker, only the shell kept
		SharedUniform = 3,      // a uniform chunk's: the shared shell for its value and depth
		Num = 4
	};

	/**
	 * A neighbour's boundary shell for collision cooks (G69): the voxels a cook reads from it, within the cook's
	 * neighbour depth of each face, instead of its whole array. Keyed per chunk; valid for one ContentVersion and any
	 * depth up to Depth; dropped with the chunk's snapshot (unload, the water pull's flags) and by the same age sweep.
	 */
	struct FChunkFaceSlabsEntry
	{
		uint32 ContentVersion = 0;
		int32 Depth = 0;
		uint64 LastUsedTick = 0;
		TSharedPtr<const FVoxelFaceSlabs> Shell;
		/** The worker task that fills Shell (cut from a decoding snapshot or a compressed chunk); invalid when built. */
		UE::Tasks::FTask Ready;
		uint8 Kind = 0;   // EFaceSlabsKind
		int32 Hits = 0;
	};
	TMap<FIntVector, FChunkFaceSlabsEntry> FaceSlabsCache;

	/** One shell per uniform value and depth (G69), shared like UniformSnapshotArrays. Key: packed voxel | depth << 32. */
	TMap<uint64, TSharedPtr<const FVoxelFaceSlabs>> UniformFaceSlabs;

	/** Shells made per kind and cache hits this session (G69; voxel.Snapshot.Stats). */
	int64 FaceSlabsMade[static_cast<int32>(EFaceSlabsKind::Num)] = {};
	int64 ShellHits = 0;

	/**
	 * A chunk's boundary shell of at least Depth planes for a collision cook (G69; game thread). A far-compressed chunk
	 * without edits is decoded on a worker and only its shell kept (OutReady receives that task); a resident one is cut
	 * here from its array (the faces only); a chunk with edits is cut from its edit-merged snapshot.
	 *
	 * @param Coord    The chunk
	 * @param State    Its state
	 * @param Depth    Planes needed next to each face
	 * @param OutReady If set, receives the task still filling the shell (invalid when it is built); else this waits
	 * @return The shell (being filled while OutReady is pending), or null if the chunk has no data
	 */
	TSharedPtr<const FVoxelFaceSlabs> GetChunkFaceSlabs(const FIntVector& Coord, FVoxelChunkState& State, int32 Depth,
		UE::Tasks::FTask* OutReady);

	/** Store a shell just made in FaceSlabsCache and count it (G69). */
	TSharedPtr<const FVoxelFaceSlabs> StoreChunkFaceSlabs(const FIntVector& Coord, uint32 Version, int32 Depth,
		TSharedPtr<const FVoxelFaceSlabs> Shell, UE::Tasks::FTask Ready, EFaceSlabsKind Kind);

	/** Chunks whose snapshot the age sweep evicted, and when (pruned after 600 ticks; G69 instrumentation). */
	TMap<FIntVector, uint64> RecentlyEvictedSnapshots;
	FSnapshotCacheCounters SnapshotCounters;

	/** Stamp a snapshot just made with its kind, tick and reader, and count it (G69). */
	void NoteSnapshotMade(const FIntVector& Coord, FVoxelSnapshotEntry& Entry, ESnapshotKind Kind);

	/** Snapshots of far-compressed chunks decoded on workers this session (G65). */
	int64 SnapshotDecodeTasks = 0;

	/** Chunks collapsed to uniform as they were generated (G67). */
	int64 UniformAtGenerationCount = 0;

	/** Monotonic TickSeamScheduler counter (drives the snapshot age sweep). */
	uint64 SeamTickCounter = 0;

	/**
	 * The age sweep of the snapshot and shell caches (every 64 seam ticks): evicts the entries unread for
	 * voxel.Snapshot.MaxAgeTicks; what they held is dropped by a worker task (voxel.Snapshot.ReleaseOnWorker, G344).
	 */
	void SweepSnapshotCaches();

	/** The last worker task dropping what a sweep evicted; each waits for the one before (G344). */
	UE::Tasks::FTask LastSnapshotRelease;

	/**
	 * Dedicated mesher for seam jobs (created lazily when the pipeline activates), matching
	 * the configured meshing mode (CPU DC for Dual Contouring configs, CPU MC for Marching
	 * Cubes — P3, cubic since M5). Seam strips are tiny, so meshing them is cheap; a dedicated
	 * instance keeps their Config stable.
	 */
	TUniquePtr<IVoxelMesher> SeamMesher;

	/** Lazily create (mode + config matched to the main mesher) and return the CPU seam mesher. */
	IVoxelMesher* EnsureSeamMesher();

	/**
	 * Jobs on workers that hold a raw pointer to Mesher, SeamMesher or NoiseGenerator (chunk meshes, seam jobs, generations
	 * and tree injections, the collision manager's cooks; each counts itself from dispatch to its end): Shutdown waits
	 * for them before those go (G76, G104).
	 */
	TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe> WorkerJobs = MakeShared<std::atomic<int32>, ESPMode::ThreadSafe>(0);

public:
	/** Seam registry access for diagnostics (performance HUD, tests). May be null. */
	const FVoxelSeamRegistry* GetSeamRegistry() const { return SeamRegistry.Get(); }

private:

	/**
	 * Local up at a chunk's centre: +Z in heightmap modes, the radial direction on a planet. The meshing and seam requests
	 * carry it (FVoxelMeshingRequest::LocalUp; spherical SP-D1, SP-D2).
	 *
	 * @param ChunkCoord Chunk coordinate
	 * @return Unit up vector
	 */
	FVector GetChunkLocalUp(const FIntVector& ChunkCoord) const;

	/**
	 * Per-owner seam slot meshes, kept CPU-side so the renderer receives ONE merged bucket per
	 * owner instead of up to 7 (3 face + 3 edge + 1 corner). With per-slot buckets the scene
	 * proxy's per-frame batch cap was exhausted by near geometry and far seams never drew —
	 * seams appeared to vanish at distance. Re-merging on a slot update is a cheap concat of
	 * strip meshes. Slots: 0-2 face +X/+Y/+Z, 3-5 edge parallel X/Y/Z, 6 corner.
	 */
	struct FSeamOwnerSlots
	{
		FChunkMeshData Slots[7];
		int32 SlotLOD[7] = { -1, -1, -1, -1, -1, -1, -1 };
	};
	TMap<FIntVector, FSeamOwnerSlots> SeamOwnerSlots;

	/**
	 * Get (building at most once per content version) the shared edit-merged snapshot of a chunk. The snapshot of a
	 * far-compressed chunk without edits is decoded by a worker task (G65): with OutReady the caller receives that task and
	 * waits for it on its own worker before reading the data; without, the game thread waits here.
	 *
	 * @param Coord    Chunk coordinate
	 * @param State    Its state
	 * @param OutReady Receives the decode to wait for (invalid when the data is ready); nullptr to wait here
	 * @return The snapshot (filled once OutReady completes)
	 */
	TSharedPtr<const TArray<FVoxelData>> GetVoxelSnapshot(const FIntVector& Coord, FVoxelChunkState& State,
		UE::Tasks::FTask* OutReady = nullptr);

	/**
	 * Validate + dispatch one drained seam job (face, edge or corner, same or mixed LOD). Builds the
	 * seam request from the participants' shared edit-merged snapshots and hands it to a thread-pool
	 * worker running the mode-matched seam mesher (EnsureSeamMesher); the result lands in
	 * CompletedSeamMeshQueue.
	 */
	void DispatchSeamJob(const FVoxelSeamJob& Job);

	/** Drain completed seam meshes (game thread) and submit them to the renderer's seam buckets. */
	void ProcessCompletedSeamMeshes();

	// ==================== Coordinated LOD transitions (R24) ====================

	/**
	 * Held LOD transitions: chunk interiors submitted at a new LOD with their crossfade held at
	 * alpha 0, plus the seam buckets their rebuilt seams landed in, released together once those
	 * seams have landed (or voxel.MeshFade.SeamHoldMs passes) so old interior + old seams fade to
	 * new interior + new seams on one alpha — no opening at the chunk boundary during the swap.
	 * Also defers seam buckets that are still fading from an earlier submit (see DeferBucket).
	 */
	FVoxelSeamTransitionHolds SeamHolds;

	/** Seams whose build was dropped because an older job was still in flight: rebuilt when that job finishes. */
	TSet<FVoxelSeamKey> SeamRedirtyAfterFlight;

	/** Hold instrumentation since the previous [SeamLat] readout. */
	int32 SeamHoldGroupsInterval = 0;
	double SeamHoldSecondsSumInterval = 0.0;
	double SeamHoldSecondsMaxInterval = 0.0;
	int32 SeamHoldTimeoutsInterval = 0;
	int32 SeamHoldLeftPendingInterval = 0;
	/** Seam bucket submits deferred behind a running fade since the previous readout. */
	int32 SeamBucketDeferralsInterval = 0;

	/** Hold instrumentation, lifetime. */
	int64 TotalSeamHoldGroups = 0;
	int64 TotalSeamHoldTimeouts = 0;
	double SeamHoldSecondsMaxLifetime = 0.0;

	/** True when an interior submit should wait for its seams: an LOD change of a visible chunk (PreviousMeshedLOD -> NewLOD), or a first appearance the renderer fades in (R24 P3, voxel.MeshFade.AppearHold). */
	bool ShouldHoldForSeams(const FIntVector& ChunkCoord, int32 PreviousMeshedLOD, int32 NewLOD, const FChunkMeshData& NewMesh) const;

	/** Start waiting for the seams a just-submitted LOD change or first appearance of ChunkCoord builds (its fade is already held). */
	void BeginSeamHold(const FIntVector& ChunkCoord);

	/** Release held fades in the renderer and record the hold stats. */
	void ApplySeamHoldReleases(const FVoxelSeamTransitionHolds::FRelease& Release);

	/**
	 * Merge the owner's stored seam slots into its bucket and submit it (crossfading from the one it
	 * replaces; held at alpha 0 while an open LOD transition holds the owner). An all-empty merge
	 * removes the bucket.
	 */
	void SubmitSeamOwnerBucket(const FIntVector& Owner);

	/** Submit the deferred seam buckets whose running fade has ended (see FVoxelSeamTransitionHolds::DeferBucket). */
	void FlushDueSeamBuckets();

	/**
	 * A dispatched (or drained) seam job ended: tell the registry so a seam re-dirtied in flight is
	 * rebuilt, rebuild a seam whose newer build was dropped behind it, and stop holding a transition
	 * for a seam that will not land.
	 */
	void FinishSeamJob(const FVoxelSeamKey& Key, bool bAbandoned);

	/** Set of loaded chunk coordinates (for fast lookup) */
	TSet<FIntVector> LoadedChunkCoords;

	// ==================== Processing Queues ====================

	/** Chunks waiting to be generated (sorted ascending — highest priority at back for O(1) pop) */
	TArray<FChunkLODRequest> GenerationQueue;

	/** Set of chunk coords in GenerationQueue for O(1) duplicate detection */
	TSet<FIntVector> GenerationQueueSet;

	/** Chunks waiting to be meshed (sorted ascending — highest priority at back for O(1) pop) */
	TArray<FChunkLODRequest> MeshingQueue;

	/** Set of chunk coords in MeshingQueue for O(1) duplicate detection */
	TSet<FIntVector> MeshingQueueSet;

	/** Chunks waiting to be unloaded */
	TArray<FIntVector> UnloadQueue;

	/** Set of chunk coords in UnloadQueue for O(1) duplicate detection */
	TSet<FIntVector> UnloadQueueSet;

	// ==================== Runtime State ====================

	/** Current frame number */
	int64 CurrentFrame = 0;

	/** Cached viewer position */
	FVector CachedViewerPosition = FVector::ZeroVector;

	/** Cached viewer forward direction */
	FVector CachedViewerForward = FVector::ForwardVector;

	// ==================== Streaming Decision Caching ====================

	/**
	 * Cached viewer chunk coordinate - only recompute visible chunks when viewer moves to a new chunk.
	 * This dramatically reduces LOD strategy calls from every frame to only on chunk boundary crossings.
	 */
	FIntVector CachedViewerChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);

	/**
	 * Last position where streaming decisions were updated.
	 * Used to skip redundant streaming updates when viewer hasn't moved significantly.
	 */
	FVector LastStreamingUpdatePosition = FVector(FLT_MAX, FLT_MAX, FLT_MAX);

	/**
	 * Flag to force streaming update on next tick.
	 * Set by ForceStreamingUpdate(), cleared after use.
	 */
	bool bForceStreamingUpdate = false;

	/** When EvaluateLODLevelChanges runs (viewer movement, cap left-overs, idle sweep); see FVoxelLODEvalSchedule. */
	FVoxelLODEvalSchedule LODEvalSchedule;

	// ==================== Statistics ====================

	/** Total chunks generated this session */
	int64 TotalChunksGenerated = 0;

	/** Total chunks meshed this session */
	int64 TotalChunksMeshed = 0;

	/** Total chunks unloaded this session */
	int64 TotalChunksUnloaded = 0;

	/** System and editor edits' scatter work (GetEditScatterStats). */
	FEditScatterStats EditScatterStats;

	/** Meshing work and what edits asked of it (GetMeshWorkStats). */
	FMeshWorkStats MeshWorkStats;

	/** Chunks to pull water again, in the order queued, and the set of them (G70; ProcessWaterRepulls). */
	TArray<FIntVector> WaterRepullQueue;
	TSet<FIntVector> WaterRepullSet;

	/** The water pull's second passes (GetWaterRepullStats). */
	FWaterRepullStats WaterRepullStats;

	/** The water pull's face scans (GetWaterPullStats). */
	FWaterPullStats WaterPullStats;

	/**
	 * A chunk's face summary for the water pull (G307): the one its descriptor holds, else built from its voxels on the game
	 * thread and kept (a chunk generated with voxel.Water.FaceSummary 0, or one a test made). Null for a chunk size the
	 * summary does not fit.
	 */
	TSharedPtr<const FVoxelChunkFaceSummary> GetOrBuildFaceSummary(const FIntVector& ChunkCoord, FVoxelChunkState& State);

	/** A face summary built on a worker for voxels that came without one (G307: a GPU readback's), and the array it read. */
	struct FFaceSummaryBuildResult
	{
		FIntVector ChunkCoord;
		TSharedPtr<const TArray<FVoxelData>> Voxels;
		TSharedPtr<const FVoxelChunkFaceSummary> Summary;
	};

	/** Summaries built on workers, waiting for the game thread (ProcessCompletedFaceSummaries). */
	TQueue<FFaceSummaryBuildResult, EQueueMode::Mpsc> CompletedFaceSummaries;

	/** Chunks whose summary a worker is building, and how many builds (a pull scans their faces meanwhile). */
	TMap<FIntVector, int32> FaceSummaryBuildsInFlight;

	/**
	 * Build a stored chunk's face summary on a worker (G307): a GPU readback's voxels, whose summary the game thread would
	 * otherwise wait for in the readbacks' pass (about 0.2 ms a 64-voxel chunk). A uniform chunk's is set at once.
	 *
	 * @param ChunkCoord The chunk
	 * @param State Its state, its voxels just stored
	 * @param bWithWetColumns Also build the water tile's column mask with it (F3: WantsWetColumns)
	 */
	void LaunchFaceSummaryBuild(const FIntVector& ChunkCoord, FVoxelChunkState& State, bool bWithWetColumns = false);

	/**
	 * Whether a chunk lies wholly above its water tile's level (UpdateWaterTileContribution's skip: no water tile column
	 * of it can be wet). World Z, as generation floods (G19).
	 *
	 * @param ChunkCoord The chunk
	 * @return True when the chunk's bottom is over the level (false without a configuration)
	 */
	bool IsChunkAboveWaterTileLevel(const FIntVector& ChunkCoord) const;

	/**
	 * Whether a chunk's face summary should hold its water tile's column mask (F3): voxel.Water.TileMaskFromSummary on, the
	 * world draws water tiles, and the chunk is not wholly above its tile's level. Read on the game thread when a
	 * generation or a summary build launches, and handed to the worker by value.
	 *
	 * @param ChunkCoord The chunk
	 * @return True when the worker should build the mask
	 */
	bool WantsWetColumns(const FIntVector& ChunkCoord) const;

	/** Install the summaries the workers built, each only on the array it was built from (G307). */
	void ProcessCompletedFaceSummaries();

	/** Chunks a system or editor edit changed since the last ProcessEditScatterReaders (their scatter re-extracts with their re-mesh). */
	TSet<FIntVector> EditScatterEditedChunks;

	/** Chunks whose extraction reads voxels a system or editor edit changed since the last ProcessEditScatterReaders. */
	TSet<FIntVector> EditScatterReaderChunks;

	// ==================== Generation Components ====================

	/** Voxel data generator — CPU (FVoxelCPUNoiseGenerator) or GPU (FVoxelGPUNoiseGenerator) per config. */
	TUniquePtr<IVoxelNoiseGenerator> NoiseGenerator;

	/** Non-owning alias to NoiseGenerator when GPU generation is active (for the poll-based readback API). */
	FVoxelGPUNoiseGenerator* GPUGeneratorPtr = nullptr;

	/** True when bUseGPUGeneration resolved on (config flag && !-VoxelForceCPU && voxel.Stream.GPUGeneration && a process that can run it). */
	bool bUseGPUGenerationActive = false;

	/** Where Initialize chose to generate, and why (ChooseGenerator) */
	EVoxelGeneratorChoice GeneratorChoice = EVoxelGeneratorChoice::CPUConfigured;

	/** Analytic world mode matching the config's WorldMode (FVoxelWorldModeFactory::Create) */
	TSharedPtr<IVoxelWorldMode> WorldMode;

	/**
	 * The world's material table, its atlas's (UVoxelMaterialAtlas::MakeMaterialTable, built at Initialize), or null for
	 * the registry's defaults: the cubic mesher reads it from its config, and the configuration's checks at world start
	 * (G101).
	 */
	TSharedPtr<const FVoxelMaterialTable> MaterialTable;

	/** The static terrain conditioning zones and lines (gen-time flattening under POIs/claims; Phase 6c) and the dynamic conditioners */
	FVoxelConditioningSources ConditioningSources;

	/** The lakes and river reaches added to the world and the sources of more (the hydrology plan's section 5.2) */
	FVoxelWaterBodySources WaterBodySources;

	/** The generated hydrology's network (null in a world without it): a source of WaterBodySources and a conditioner of ConditioningSources */
	TSharedPtr<FVoxelHydrologyNetwork, ESPMode::ThreadSafe> HydrologyNetwork;

	/** Where the hydrology's worker was last asked to work ahead around each viewer, and the frame it was */
	TArray<FVector> HydrologyWarmedAt;
	int64 HydrologyWarmedFrame = 0;

	/** Tiles arrived with bodies since the drawn bodies were last gathered, and the frame they were last gathered for it */
	bool bHydrologyBodiesArrived = false;
	int64 HydrologyMeshesFrame = 0;

	/** One place the point gather keeps: a cell a chunk across (its key) and the water levels gathered over it */
	struct FWaterPointSnapshot
	{
		FIntVector Cell = FIntVector::ZeroValue;
		FVoxelWaterLevels Levels;
		uint32 LastUsed = 0;
	};

	/** How many places the point gather keeps: the swimmers, the items and the NPCs asked last */
	static constexpr int32 WaterPointCacheSize = 16;

	/** The point gather's snapshots, least recently used replaced (SampleWater); emptied when the bodies change */
	mutable TArray<FWaterPointSnapshot, TInlineAllocator<WaterPointCacheSize>> WaterPointCache;
	mutable uint32 WaterPointClock = 0;
	mutable FWaterGatherStats WaterGatherStats;

	/** The point gather's snapshot for the place holding a position (a world with bodies), gathered when it is not kept. */
	const FVoxelWaterLevels& FindOrGatherWaterAt(const FVector& WorldPos) const;

	/** One chunk the pull or the flood asked about: the reader of its water columns, or none where the sea alone holds */
	struct FChunkWaterReaderSlot
	{
		FIntVector Chunk = FIntVector::ZeroValue;
		TSharedPtr<FVoxelChunkWaterReader> Reader;
		uint32 LastUsed = 0;
	};

	/** How many chunks' readers are kept: a pull asks about a chunk and its six neighbours, a flood about the chunks it is in */
	static constexpr int32 ChunkWaterReaderCacheSize = 64;

	/** The readers of the chunks asked last, least recently used replaced; emptied when the bodies change */
	mutable TArray<FChunkWaterReaderSlot> ChunkWaterReaders;
	mutable int32 LastChunkWaterReader = INDEX_NONE;
	mutable uint32 ChunkWaterReaderClock = 0;

	/**
	 * Generation requests that carried bodies (GetNumWaterColumnRequests); on a world with the 3D relief this counts too
	 * the chunks whose own water is uniform but which lie within the relief's water margin of a body
	 */
	mutable int64 WaterColumnRequests = 0;

	/**
	 * The reader of a chunk's water columns in a world with bodies: made from the water levels gathered over the chunk
	 * (complete, as its generation request's) when a lake or a river reach may reach it, and kept.
	 * @return The reader, or null where one level holds over the chunk (the sea's, or none)
	 */
	FVoxelChunkWaterReader* FindChunkWaterReader(const FIntVector& ChunkCoord) const;

	/** Make the edit-driven flood if the world has water and none was made: a lake in a world with the sea off needs it too. */
	void EnsureWaterPropagation();

	/** Drop what was kept from the water levels and fire OnWaterBodiesChanged. */
	void BroadcastWaterBodiesChanged(const FVoxelConditioningRegion& Region);

	/**
	 * Make the hydrology network of a world that generates hydrology, register it, and work out the bodies around
	 * where the world will first stream, waiting for them (the end of Initialize, before OnInitialized fires).
	 */
	void StartHydrology();

	/** Take the hydrology network out and stop its worker (Shutdown). */
	void StopHydrology();

	/**
	 * Each tick: have the hydrology's worker work ahead around the viewers, and announce the tiles that arrived with a
	 * body after a reader that takes what is at hand (the far field, the map) had missed them.
	 */
	void UpdateHydrology();

	/**
	 * The water levels the voxel trees over a world XY region are planted with, where a lake or a river reach lies
	 * there: a complete gather over the region grown as GatherTreeConditioning grows it. Null with the sea alone (the
	 * injector then tests the chunk's scalar). On a world with the 3D relief (D435) the region is grown by the relief's
	 * water margin too and the levels are given with the sea alone as well, never null: the made top the trees root at
	 * reads them.
	 */
	TSharedPtr<const FVoxelWaterLevels> GatherTreeWater(const FBox2D& Region) const;

	/** Generation requests built with at least one conditioning line gathered over the chunk (the world report) */
	mutable int64 LineConditionedRequests = 0;

	/** Generation requests built since Initialize (BuildChunkGenerationRequest) */
	mutable int64 GenerationRequestsBuilt = 0;

	/**
	 * The world's store of cave entrance cells (D241): made at Initialize (FVoxelCaveEntrances::Create, null on a world
	 * without entrances), put on every generation request, dropped at Shutdown. A cell job holds its own reference.
	 */
	TSharedPtr<const FVoxelCaveEntrances> CaveEntrances;

	/** The cells with a job in flight (held ones too): game thread only; a job never touches it, the tick's sweep removes a cell once the store holds it */
	TSet<FIntPoint> CaveEntranceCellsInFlight;

	/** Cell jobs started this tick (voxel.World.CaveEntrances.CellsPerFrame bounds it; the sweep resets it) */
	int32 CaveEntranceJobsStartedThisTick = 0;

	/** GetCaveEntranceStats' counts (mutable: the synchronous path counts from const callers) */
	mutable FVoxelCaveEntranceStats CaveEntranceStats;

#if WITH_DEV_AUTOMATION_TESTS
	/** Whether the cell jobs are held (SetCaveEntranceJobsHeldForTest) */
	bool bCaveEntranceJobsHeldForTest = false;
	/** The held jobs' launches, each holding its context, the store and the job counter */
	TArray<TUniqueFunction<void()>> HeldCaveEntranceJobs;
#endif

	/** Each tick on a world with entrances, before the generation queue: the cells the store now holds leave the in-flight set, and the tick's job count starts over */
	void UpdateCaveEntranceCellJobs();

	/** Whether a cell's context can be made (a store, a configuration, a world mode); if not, a Warning once a store */
	bool CanMakeCaveEntranceCells() const;

	/** Whether CanMakeCaveEntranceCells has warned since Initialize */
	mutable bool bWarnedCaveEntranceCells = false;

	/**
	 * Starts a cell's job: its context made here (timed) with the store's own settings, its computation and its store on a
	 * worker. @return False when no context can be made (CanMakeCaveEntranceCells): no job started
	 */
	bool StartCaveEntranceCellJob(const FIntPoint& Cell);

	/** Computes and stores on the calling thread the cells of a list the store does not hold */
	void ComputeCaveEntranceCellsHere(const TArray<FIntPoint>& Cells) const;

	/**
	 * The box whose cells a chunk's generation waits for: the chunk's world box grown by two voxels (the readers' margin),
	 * and on a world with voxel trees grown in X and Y by GetTreeSourceReach as well, so the cells of every mouth whose
	 * clearing a tree of the chunk could stand in are stored (GatherTreeClearings; a cell's reach, GetCellsInReach, holds
	 * the tunnel's length, which is at least ClearRadius plus ClearLength)
	 */
	FBox GetCaveEntranceHoldBox(const FIntVector& ChunkCoord) const;

	/** Conditioning sources registered after a generation request was built (GetNumLateConditioningSources) */
	int32 LateConditioningSources = 0;

	/** How many generation requests had been built when the last late source was registered (the world report) */
	int64 RequestsBeforeLastLateSource = 0;

	/**
	 * A conditioning source is being registered: warn, and count it, when generation requests were already built (the
	 * chunks requested so far generated without it) or, on a world with cave entrances, a cell's context was already
	 * gathered (a cell job started or a cell computed on the calling thread: the stored cells do not know it).
	 * @param What The source, for the warning ("a conditioning line", "the terrain conditioner")
	 */
	void NoteConditioningSourceRegistered(const TCHAR* What);

	/** A chunk's world box: the bounds a per-chunk reader of the water levels asks its range over. */
	FBox GetChunkWorldBox(const FIntVector& ChunkCoord) const;

	/**
	 * Collect the conditioning over a chunk into Out (game thread): its XY footprint on a heightmap world, the cap its
	 * box subtends on a planet. Complete: a chunk's voxels are generated once, so it takes every line. With the steep-face
	 * density or the 3D relief (the world mode's UsesSlopeCorrectedDensity or GetRelief3D) the footprint is grown by a
	 * voxel each way, for the columns just outside the chunk its divisors and height gradients read.
	 */
	void GatherConditioningForChunk(const FIntVector& ChunkCoord, FVoxelConditioning& Out) const;

	/**
	 * Build the generation request the streaming sends for a chunk (world mode, biomes, caves, water, conditioning).
	 *
	 * @param ChunkCoord Chunk to generate
	 * @param LODLevel LOD of the request (0 when LOD is off)
	 * @param OutRequest Filled request
	 */
	void BuildChunkGenerationRequest(const FIntVector& ChunkCoord, int32 LODLevel, FVoxelNoiseGenerationRequest& OutRequest) const;

	/** Append the conditioning (static + dynamic) whose influence overlaps a world-space XY region. */
	void GatherConditioningForRegion(const FBox2D& Region, EVoxelConditioningGather Need, FVoxelConditioning& Out) const;

	/**
	 * How far about a region the trees that may reach into it are read: the chunks a tree may be planted in around it
	 * (FVoxelTreeInjector::GetSourceChunkRadius) and one more, in world units. Asks for a configuration.
	 */
	double GetTreeSourceReach() const;

	/**
	 * The conditioning the voxel trees over a world XY region are planted with (FVoxelTreeInjector): a complete gather,
	 * lines and zones, over the region grown by the chunks a tree may be planted in around it (GetSourceChunkRadius). A
	 * tree stands on the ground generation makes at its column, a road's shoulder or a POI's pad (G206). Every reader of
	 * the trees gathers through here, so each computes the trees generation injected.
	 * @param Region The region whose trees are wanted (a chunk's XY box, a query's)
	 * @param Out Reset and filled
	 */
	void GatherTreeConditioning(const FBox2D& Region, FVoxelConditioning& Out) const;

	/**
	 * Append the conditioning (static + dynamic) whose influence covers a single world-space XY point. Complete: a point
	 * query answers for the generated voxels there.
	 */
	void GatherConditioningForPoint(double WorldX, double WorldY, FVoxelConditioning& Out) const;

	/**
	 * The generated column height (GetTerrainHeightAt plus the conditioning zones there) at a sample point, as the heightmap
	 * generators compute it for a voxel column. GetGeneratedHeightPoint's Z in smooth worlds.
	 */
	float GetGeneratedColumnHeight(double WorldX, double WorldY) const;

	/**
	 * QueryEditMergedSurface in a block world (FVoxelBlockSurface::UsesBlockSurface; WM-C5, KC6): the top face of the
	 * topmost ground voxel with no ground above it in the edit-merged column of the block containing (X, Y). Leaves of the
	 * configured voxel trees are not ground (a canopy is walked under, not on), a trunk is. The normal and slope are the
	 * edit-merged density gradient's, the terrain's slope, as in smooth worlds. The column is searched a chunk's height
	 * either way of the estimate (the height), and by the 3D relief's reach more on a world that has it.
	 */
	bool QueryEditMergedBlockSurface(double WorldX, double WorldY, float EstimateZ,
		float& OutHeight, FVector& OutNormal, float& OutSlopeDegrees, uint8& OutMaterialID, uint8& OutBiomeID) const;

	/**
	 * QuerySurfacePoint's generated rung on a block world with the 3D relief (HasGeneratedRelief and IsBlockSurface): the
	 * made top at GetGeneratedReliefTop's Z, level, with the surface's material and the biome at the top block's voxel.
	 */
	void SampleReliefBlockTop(const FVector& WorldPos, FVoxelSurfaceSample& OutSample) const;

	/** CPU mesher for generating mesh geometry (polymorphic - can be cubic or smooth) */
	TUniquePtr<IVoxelMesher> Mesher;

	// ==================== Pending Mesh Storage ====================

	/** Pending mesh data waiting to be sent to renderer */
	struct FPendingMeshData
	{
		FIntVector ChunkCoord;
		int32 LODLevel;
		FChunkMeshData MeshData;
	};

	/** Queue of meshes waiting to be uploaded to renderer */
	TArray<FPendingMeshData> PendingMeshQueue;

	/** Note: MaxPendingMeshes is now in VoxelWorldConfiguration; runtime value in EffectiveMaxPendingMeshes */

	// ==================== Async Noise Generation ====================

	/**
	 * Dispatch stamp of one in-flight async job (generation or meshing). The serial ties a result to
	 * the dispatch that currently owns the chunk's in-flight slot: a result whose serial no longer
	 * matches was superseded (its slot was reclaimed by the stuck-job watchdog, or the chunk unloaded)
	 * and is discarded. The dispatch time feeds the watchdog and the dispatch-to-complete stats.
	 */
	struct FAsyncJobStamp
	{
		double DispatchedAtSeconds = 0.0;
		/** CurrentFrame at dispatch: the watchdog also requires a minimum number of manager ticks, so
		 *  time the manager did not tick (PIE pause, a debugger break, one long hitch) is not "stuck". */
		int64 DispatchFrame = 0;
		uint32 Serial = 0;
	};

	/** Next async job serial (0 is never issued). */
	uint32 NextAsyncJobSerial = 1;

	/** Stamp a new dispatch for ChunkCoord in InFlight (replacing any stale entry) and return its serial. */
	uint32 StampAsyncDispatch(TMap<FIntVector, FAsyncJobStamp>& InFlight, const FIntVector& ChunkCoord);

	/**
	 * Accept a completed result if it belongs to the dispatch that owns ChunkCoord's in-flight slot:
	 * removes the entry, records dispatch-to-complete time into WorstSeconds, returns true. Returns
	 * false (entry untouched) for a superseded result.
	 * @param OutDispatchedAtSeconds When given and the result is accepted, receives the dispatch's stamp (FPlatformTime::Seconds)
	 */
	bool AcceptAsyncResult(TMap<FIntVector, FAsyncJobStamp>& InFlight, const FIntVector& ChunkCoord, uint32 Serial, double& WorstSeconds,
		double* OutDispatchedAtSeconds = nullptr);

	/** Release ChunkCoord's in-flight generation slot (and its pending GPU readback, if any); a late result is then rejected. */
	void CancelInFlightGeneration(const FIntVector& ChunkCoord);

	/** Release ChunkCoord's in-flight mesh slot; a late result is then rejected. */
	void CancelInFlightMesh(const FIntVector& ChunkCoord);

	/**
	 * Stuck-job watchdog (voxel.Stream.MeshStuckSeconds): an async generation or mesh job in flight
	 * longer than the threshold logs a warning, gives up its slot and its chunk goes back to the
	 * pending queue. A mesher or readback that loses a request can then no longer strand a chunk
	 * (state Meshing / Generating forever: never unloads, never remeshes, holds a slot).
	 */
	void CheckStuckAsyncJobs();

	/** Worst dispatch-to-complete time seen this session (seconds), generation and meshing. */
	double WorstGenerationAsyncSeconds = 0.0;
	double WorstMeshAsyncSeconds = 0.0;

	/** The generation times recorded with voxel.Stream.GenTimes at 1 (GetGenerationTimeCensus). */
	FGenerationTimeCensus GenerationTimeCensus;

	/** Each chunk column's generated ground, world Z, by the column's chunk X and Y: the depth class's ground on a heightmap
	 *  world, worked out once a column while voxel.Stream.GenTimes is 1 (emptied past a few thousand columns and on reset). */
	TMap<FIntPoint, double> GenerationTimeGroundByColumn;

	/**
	 * Record one stored generation in the census (voxel.Stream.GenTimes at 1; game thread).
	 * @param ChunkCoord The chunk generated
	 * @param Seconds The time from its dispatch to its result, s
	 */
	void RecordGenerationTime(const FIntVector& ChunkCoord, double Seconds);

	/** Jobs the stuck watchdog re-queued this session. */
	int64 TotalStuckGenerationRequeues = 0;
	int64 TotalStuckMeshRequeues = 0;

	/** Result of an async noise generation task */
	struct FAsyncGenerationResult
	{
		FIntVector ChunkCoord;
		TArray<FVoxelData> VoxelData;
		bool bSuccess = false;
		/** Every voxel is UniformValue: found on the worker, so the chunk collapses as it is stored (G67). */
		bool bUniform = false;
		FVoxelData UniformValue;
		/** FAsyncJobStamp::Serial of the dispatch that produced this result. */
		uint32 DispatchSerial = 0;
		/** The voxels' face summary for the water pull, built with them off the game thread (G307), or null. */
		TSharedPtr<const FVoxelChunkFaceSummary> FaceSummary;
		/** When the result was queued (FPlatformTime::Seconds; 0 for a failure): the wait before its apply (G310). */
		double CompletedSeconds = 0.0;
	};

	/** Thread-safe queue for completed async generation results */
	TQueue<FAsyncGenerationResult, EQueueMode::Mpsc> CompletedGenerationQueue;

	/** Chunks currently being generated asynchronously, with their dispatch stamps */
	TMap<FIntVector, FAsyncJobStamp> AsyncGenerationInProgress;

	/** Process completed async generation tasks (called from game thread; fills the gen-apply sub-timers) */
	void ProcessCompletedAsyncGenerations(FVoxelTimingStats& Timing);

	/** Render-submit sub-cost accumulators (attribution; reset each tick, filled in OnChunkMeshingComplete) */
	double SubmitRendererSecondsThisTick = 0.0;
	double SubmitScatterSecondsThisTick = 0.0;
	double SubmitWaterSecondsThisTick = 0.0;
	int32 SubmitsThisTick = 0;

	/** The generation apply's notify parts (G310; reset each tick, filled in OnChunkGenerationComplete) */
	double ApplyMeshQueueSecondsThisTick = 0.0;
	double ApplySeamsSecondsThisTick = 0.0;
	double ApplyCollArrivalSecondsThisTick = 0.0;
	double ApplyBroadcastSecondsThisTick = 0.0;

	/** From a generation's completion to its chunk's first mesh submit (G310; summed until the tick reports them) */
	double GenerationToMeshSecondsThisTick = 0.0;
	int32 GenerationToMeshCountThisTick = 0;

	/** Count a chunk's first mesh submit since its generation completed in the G310 latency (its stamp cleared). */
	void NoteGenerationToMesh(FVoxelChunkState& State);

	/** Launch async noise generation for a chunk */
	void LaunchAsyncGeneration(const FChunkLODRequest& Request, FVoxelNoiseGenerationRequest GenRequest);

	// ==================== GPU generation (poll-based async readback) ====================

	/** A chunk whose GPU density generation was dispatched and is awaiting async readback. */
	struct FPendingGPUGeneration
	{
		FVoxelGenerationHandle Handle;
		FVoxelNoiseGenerationRequest GenRequest;  // retained for CPU post-passes (tree injection)
		uint32 DispatchSerial = 0;                // carried into the result (see FAsyncJobStamp)
	};

	/** GPU generations in flight, keyed by chunk coord; polled each frame in ProcessPendingGPUReadbacks. */
	TMap<FIntVector, FPendingGPUGeneration> PendingGPUReadbacks;

	/** Poll in-flight GPU readbacks; ready results are handed to a thread-pool worker for CPU post-passes. */
	void ProcessPendingGPUReadbacks();

	/**
	 * Finish a ready GPU readback and feed CompletedGenerationQueue. The water/underground
	 * post-passes already ran on the GPU inside the generation graph (AddVoxelPostPassDispatches),
	 * so this only runs cubic-mode voxel-tree injection — on a thread-pool worker, never the game
	 * thread (per-chunk volume work there caused multi-chunk frame spikes; readbacks arrive in
	 * batches). Without tree injection the result is enqueued directly, and its face summary is built on a worker once it is
	 * stored (G307: LaunchFaceSummaryBuild); the injector's worker builds its own after injecting.
	 */
	void LaunchPostReadbackProcessing(const FIntVector& ChunkCoord, FVoxelNoiseGenerationRequest GenRequest, TArray<FVoxelData> VoxelData, uint32 DispatchSerial,
		bool bUniform = false, const FVoxelData& UniformValue = FVoxelData());

	/** Whether GPU-generated chunks get voxel trees injected after the readback (cubic heightmap worlds with tree templates). */
	bool WillInjectTreesAfterReadback() const;

	// ==================== Async far-chunk compression ====================

	/** A finished far-compression encode, waiting for the game thread to install it. */
	struct FFarCompressResult
	{
		FIntVector ChunkCoord;
		/** FChunkDescriptor::AsyncCompactTicket of the dispatch; a mismatch means the array changed. */
		uint32 Ticket = 0;
		FVoxelChunkCompactForm Form;
	};
	using FFarCompressResultQueue = TQueue<FFarCompressResult, EQueueMode::Mpsc>;

	/**
	 * Finished encodes. The workers hold their own reference and never touch this UObject; Shutdown
	 * swaps in a fresh queue, so a late result from the old session lands in the orphaned one.
	 */
	TSharedPtr<FFarCompressResultQueue, ESPMode::ThreadSafe> FarCompressResults;

	/** Encodes dispatched and not yet drained (capped by voxel.FarCompression.MaxInFlight). */
	int32 FarCompressJobsInFlight = 0;

	/** Ticket source for FChunkDescriptor::AsyncCompactTicket (0 is never issued). */
	uint32 NextFarCompressTicket = 0;

	/** Session counters (see GetBenchFarCompressionCounts). */
	int64 FarCompressEncodes = 0;
	int64 FarCompressInstalled = 0;
	int64 FarCompressStale = 0;

	// ==================== Async Mesh Generation ====================

	/** Result of an async mesh generation task */
	struct FAsyncMeshResult
	{
		FIntVector ChunkCoord;
		int32 LODLevel;
		FChunkMeshData MeshData;
		bool bSuccess = false;
		/** FAsyncJobStamp::Serial of the dispatch that produced this result. */
		uint32 DispatchSerial = 0;
		/** The mesher's time on the worker (CPU meshers; 0 for a GPU mesher). */
		double WorkerMs = 0.0;
	};

	/** Thread-safe queue for completed async mesh results */
	TQueue<FAsyncMeshResult, EQueueMode::Mpsc> CompletedMeshQueue;

	/** Chunks currently being meshed asynchronously, with their dispatch stamps */
	TMap<FIntVector, FAsyncJobStamp> AsyncMeshingInProgress;

	/** Note: MaxAsyncMeshTasks is now in VoxelWorldConfiguration; runtime value in EffectiveMaxAsyncMeshTasks */

	/** Process completed async mesh tasks (called from game thread) */
	void ProcessCompletedAsyncMeshes();

	/** Launch async mesh generation for a chunk */
	void LaunchAsyncMeshGeneration(const FChunkLODRequest& Request, FVoxelMeshingRequest MeshRequest,
		TSharedPtr<const TArray<FVoxelData>> DeferredVoxels = nullptr, UE::Tasks::FTask DeferredDecode = UE::Tasks::FTask());

	// ==================== Edit & Collision Systems ====================

	/** Edit manager for terrain modifications */
	UPROPERTY()
	TObjectPtr<UVoxelEditManager> EditManager;

	/** Collision manager for physics */
	UPROPERTY()
	TObjectPtr<UVoxelCollisionManager> CollisionManager;

	/** Scatter manager for vegetation placement */
	UPROPERTY()
	TObjectPtr<UVoxelScatterManager> ScatterManager;

	/** Water propagation system for flooding caves on edit */
	UPROPERTY()
	TObjectPtr<UVoxelWaterPropagation> WaterPropagation;

	// ==================== World Boundary (WM-I5) ====================

	/** Invisible collision walls at the world's edge, owned by this component's actor (see FVoxelWorldBoundary) */
	UPROPERTY(Transient)
	FVoxelWorldBoundaryOwner WorldBoundary;

	/** Build the edge walls from the world mode's bounds (game worlds, bounded worlds, bWorldBoundary on). */
	void RebuildWorldBoundary();

	// ==================== Far Ocean (WM-E1) ====================

	/** The far ocean's meshes (owned by this component's actor): the seabed (section 0, terrain material) and the open sea
	 *  (section 1, water; section 2 its underside). Inside the footprint's box the far field draws the land and the sea. */
	UPROPERTY(Transient)
	FVoxelFarOceanOwner FarOcean;

	/** Build the far ocean from the world mode's bounds and the island's seabed (game worlds, islands, bIslandFarOcean). */
	void RebuildFarOcean();

	/** The voxel material generation gives the seabed beyond the edge (the most common one around it). */
	uint8 ResolveFarSeabedMaterial(const FIslandBowlParams& Island) const;

	// ==================== Planet Ocean (spherical SP-E2) ====================

	/**
	 * A planet's sea surface (FVoxelPlanetOcean): section 0 the top (faces outward), section 1 the underside (inward),
	 * shown only while the viewer is inside the sea radius. Owned by this component's actor, positioned at the planet
	 * centre; built once when the world starts.
	 */
	UPROPERTY(Transient)
	FVoxelPlanetOceanOwner PlanetOcean;

	// ==================== Lakes and river reaches drawn (the hydrology plan's H3) ====================

	/** One mesh component per drawn lake or river reach (owned by this component's actor) */
	UPROPERTY(Transient)
	FVoxelWaterBodyMeshOwner WaterBodyMeshes;

	/** The bodies changed since the meshes were last made (a body added, a source's announcement) */
	bool bWaterBodyMeshesDirty = false;

	/** Whether the meshes were ever gathered, and where the viewer stood then */
	bool bWaterBodyMeshesGathered = false;
	FVector WaterBodyMeshGatherPosition = FVector::ZeroVector;

	/**
	 * The last gather's bodies while some are still to build (the tick budget ran out, G282): handed to the owner again
	 * each tick until every one is drawn, unless the bodies are gathered again first
	 */
	TArray<FVoxelWaterBody> WaterBodiesToFinish;

	/** This tick's budget (G282; voxel.Stream.TickBudgetMs): set at the tick's start, read by the sections that can wait */
	FVoxelTickBudget TickBudget;

	/**
	 * Each tick: gather the bodies to draw again when they changed or the viewer moved far enough, hand them to the
	 * owner, and show each underside while the camera is under its body. A world with no body pays one test.
	 */
	void UpdateWaterBodyMeshes();

	/**
	 * Build the planet ocean (game worlds, planets with water on and a WaterMeshMaterial), unless the far field draws the
	 * sea (at scale).
	 */
	void RebuildPlanetOcean();

	/** Planets: move the world settings' KillZ below the planet when it would cut through it (spherical SP-F5). */
	void ApplyPlanetKillZ();

	// ==================== The far field (spherical Phase 6 WM-BP9; every world mode since MP3) ====================

	/** The far field's patches and their builds (pure; this component owns their mesh components) */
	TUniquePtr<FVoxelFarField> FarField;

	/**
	 * The far field's components, one per built patch at its origin (FVoxelFarFieldPresenter, owned by this component's actor).
	 */
	UPROPERTY(Transient)
	FVoxelFarFieldPresenter FarFieldPresenter;

	/** The last update's figures (GetFarFieldStats) */
	FVoxelFarFieldStats FarFieldStats;

	/** The viewer's ground radius (one terrain sample when the viewer moves) and the position it was taken at */
	double FarFieldGroundRadius = 0.0;
	FVector FarFieldGroundViewer = FVector(TNumericLimits<double>::Max());

	/** The camera and streaming viewer of the last far-field update (UpdateFarFieldForCamera compares this frame's camera) */
	FVector FarFieldLastCamera = FVector::ZeroVector;
	FVector FarFieldLastViewer = FVector::ZeroVector;
	bool bFarFieldHasLastCamera = false;

	/** Far-field updates run again for a frame's camera after a cut (F4.3), in all */
	int64 FarFieldCameraUpdates = 0;

	/** Streaming updates run again for a frame's camera after a cut (WM-MP4), in all */
	int64 CameraCutUpdates = 0;

	/** Runs TickAfterCameraUpdate in TG_PostUpdateWork, after the player camera managers (F4.3, WM-MP4) */
	UPROPERTY()
	FVoxelFarFieldCameraTickFunction FarFieldCameraTick;

	/**
	 * Bumped whenever a chunk changes state or leaves: the far field recomputes which edge patches the voxel chunks
	 * cover only when it moved.
	 */
	int64 ChunkStateVersion = 0;

	/**
	 * The chunks whose drawn state for the far field may have changed since its last update (G293: SetChunkState,
	 * RemoveChunkState, the loaded set, the renderer's chunks), handed to it with ChunkStateVersion so that only the edge
	 * patches over them test their cover again. Unknown after a reset and past FarFieldChangedChunksMax; cleared by an
	 * update that read it.
	 */
	TSet<FIntVector> FarFieldChangedChunks;
	bool bFarFieldChangesUnknown = true;
	static constexpr int32 FarFieldChangedChunksMax = 1 << 14;

	/** Note a chunk whose drawn state for the far field may have changed (G293). */
	void NoteFarFieldChunkChanged(const FIntVector& ChunkCoord)
	{
		if (FarField && !bFarFieldChangesUnknown)
		{
			FarFieldChangedChunks.Add(ChunkCoord);
			if (FarFieldChangedChunks.Num() > FarFieldChangedChunksMax)
			{
				bFarFieldChangesUnknown = true;
				FarFieldChangedChunks.Reset();
			}
		}
	}

	/** Every chunk's drawn state may have changed (a reset of the chunk states, G293). */
	void NoteFarFieldChunksUnknown()
	{
		bFarFieldChangesUnknown = true;
		FarFieldChangedChunks.Reset();
	}

	/**
	 * Build the far field (game worlds, planets; bEnabled from voxel.World.FarField). Before RebuildPlanetOcean: it decides
	 * the sea.
	 */
	void RebuildFarField(bool bEnabled);

	/** Drop the far field and destroy its components. */
	void DestroyFarField();

	/**
	 * One far-field update: select, build, apply to the components; fills FarFieldStats. The camera measures the screen
	 * error and the horizon; the streaming viewer (under the camera while it descends, WM-BP10) centres the hole.
	 */
	void UpdateFarField(const FVector& CameraPosition, const FVector& ViewerPosition, float FieldOfView);

	/** Whether a voxel chunk's mesh is on screen: loaded, or re-meshing with its old mesh still drawn. */
	bool IsChunkDrawnForFarField(const FIntVector& ChunkCoord) const;

	// ==================== 2D Water Tile State ====================

	/** 2D water tile tracking: XY chunk column → water state (FVoxelWaterTiles) */
	FVoxelWaterTiles WaterTiles;

	// ==================== Adaptive Throttling State ====================

	/** Effective throttle values (adjusted by adaptive throttling) */
	int32 EffectiveMaxAsyncGenerationTasks = 2;
	int32 EffectiveMaxAsyncMeshTasks = 4;
	int32 EffectiveMaxLODRemeshPerFrame = 4;
	int32 EffectiveMaxPendingMeshes = 4;

	/** Benchmark scheduler overrides parsed from the command line at Initialize (A/B tuning):
	 *  -VoxelMaxAsyncGen=N / -VoxelMaxAsyncMesh=N / -VoxelMaxLODRemesh=N / -VoxelMaxPending=N
	 *  substitute for the configuration values; -VoxelPinScheduler disables adaptive throttling
	 *  so the chosen limits hold for the whole run. -1 == use the configuration value. */
	int32 SchedOverrideAsyncGen = -1;
	int32 SchedOverrideAsyncMesh = -1;
	int32 SchedOverrideLODRemesh = -1;
	int32 SchedOverridePending = -1;
	bool bSchedPinned = false;

/** Latest viewer world position, cached each tick for the stale-cull distance test. */
	FVector CurrentViewerPosition = FVector::ZeroVector;

	/** Previous-tick viewer position for the speed estimate (FLT_MAX until first tick). */
	FVector LastViewerPosForSpeed = FVector(FLT_MAX);

	/** Ticks counted while LogVoxelStreaming is at Verbose: the viewer's position is logged every 120th (G319). */
	uint32 ViewerLogTicks = 0;

	/**
	 * Smoothed viewer speed (uu/s) that drives the speed-adaptive load budget: horizontal in heightmap worlds, 3D on a
	 * planet, where motion along any axis (a climb at a pole, a flight north) brings in new chunks (spherical Phase 6).
	 */
	float ViewerLoadSpeed = 0.0f;

	/** The camera this tick, before the descent prefetch moves the streaming viewer under it (spherical Phase 6, WM-BP10). */
	FVector CurrentCameraPosition = FVector::ZeroVector;

	/** The streaming viewer's lead under the camera and the cut-over record (the descent prefetch, G49's transitions) */
	FVoxelStreamingViewerPolicy ViewerPolicy;

	/** Smoothed frame time for stable throttle decisions (EMA) */
	float SmoothedFrameTimeMs = 16.67f;

	/**
	 * Lowest frame time observed recently (ms), drifting slowly upward. Floors the adaptive
	 * throttle's budget so its release test stays reachable: on a vsync-capped display the
	 * frame time can never drop below the present interval, and a TargetFrameRate faster than
	 * that would otherwise make the throttle a one-way latch for the whole session.
	 */
	float ObservedFrameFloorMs = 16.67f;

	// ==================== Per-Frame Timing ====================

	/** Timing stats from last frame */
	FVoxelTimingStats LastTimingStats;

	// ==================== Streaming Benchmark ====================

	/** When active, BuildQueryContext uses BenchmarkViewPosition instead of the camera/viewport,
	 *  giving a deterministic streaming origin for repeatable benchmarks (headless + PIE). */
	bool bBenchmarkViewActive = false;
	FVector BenchmarkViewPosition = FVector::ZeroVector;

	/** Active benchmark run, ticked from TickComponent; reset when it finishes. */
	TUniquePtr<FVoxelStreamingBenchmark> ActiveBenchmark;

	// ==================== Further viewers and their ground windows (G217) ====================

	/** This tick's further viewers (GatherFurtherViewers). */
	TArray<FVoxelFurtherViewer> FurtherViewers;

	/** The further viewers given by hand (SetFurtherViewerOverride), and whether they replace the players. */
	TArray<FVector> FurtherViewerOverride;
	bool bFurtherViewerOverride = false;

	/** The ground windows' chunks to stream in (the load windows' union, no repeats). */
	TArray<FIntVector> GroundLoadChunks;

	/** The ground windows' chunks to keep (the keep windows' union, the load chunks among them). */
	TSet<FIntVector> GroundKeepChunks;

	/** What the windows were worked out for: each viewer's position and shell radius then, and the tick. */
	TArray<FVector4> GroundWindowBuiltFor;
	int64 GroundWindowBuiltFrame = 0;

	/** Work the windows out again at the next tick (an edit reached a chunk nobody tracks). */
	bool bGroundWindowsDirty = false;

	/** The collision and the scatter managers hold further viewers from the last tick (they are told once more when the last leaves). */
	bool bFurtherViewersHandedOn = false;

	/** Ground chunks the last load pass found untracked and could not queue (the per-tick cap): the next tick goes on. */
	int32 GroundChunksUnqueued = 0;

	/** GetGroundWindowRebuilds, GetLastGroundWindowMs. */
	int64 GroundWindowRebuilds = 0;
	float LastGroundWindowMs = 0.0f;

	/** What the bench counts inside the pipeline (FVoxelStreamingCounters; ResetBenchCounters at a run's start) */
	FVoxelStreamingCounters BenchCounters;
};
