// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkManager.h"
#include "VoxelWaterPullFaces.h"
#include "VoxelWorkerJobGuard.h"
#include "Diagnostics/VoxelStreamProbe.h"
#include "VoxelStreamingBenchmark.h"
#include "VoxelWorldsSettings.h"
#include "VoxelChunkManagerPrivate.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelStreaming.h"
#include "VoxelSeamRegistry.h"
#include "VoxelBoundedDrain.h"
#include "VoxelSeamTransitionHolds.h"
#include "VoxelSeamBucketMerge.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelCubeSphere.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "Algo/BinarySearch.h"
#include "Async/Async.h"
#include "Tasks/Task.h"
#include "VoxelCoordinates.h"
#include "VoxelDigitalLine.h"
#include "IVoxelLODStrategy.h"
#include "DistanceBandLODStrategy.h"
#include "IVoxelMeshRenderer.h"
#include "VoxelChunkMeshCards.h" // PrebuildVoxelChunkMeshCards: the chunks' fitted Lumen cards on their mesh workers (G116)
#include "IVoxelWorldMode.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelBlockSurface.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelCPUCubicMesher.h"
#include "VoxelCPUMarchingCubesMesher.h"
#include "VoxelCPUDualContourMesher.h"
#include "VoxelResidencyStats.h"
#include "Async/ParallelFor.h"
#include "VoxelNeighborSliceExtraction.h"
#include "VoxelCPUNoiseGenerator.h"
#include "RenderGraphResources.h" // FRDGPooledBuffer: the GPU generator and meshers hold TRefCountPtrs to it
#include "VoxelGPUNoiseGenerator.h"
#include "VoxelEditManager.h"
#include "VoxelEditTypes.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelWaterPropagation.h"
#include "VoxelChunkWaterColumns.h"
#include "VoxelSeaSurface.h"
#include "VoxelWaterMesher.h"
#include "VoxelCollisionManager.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterRenderer.h"
#include "VoxelTreeInjector.h"
#include "VoxelTreeTypes.h"
#include "VoxelTreeQuery.h"
#include "VoxelFarOcean.h"
#include "VoxelFarField.h"
#include "VoxelPlanetOcean.h"
#include "VoxelWorldComponentOwners.h"
#include "Engine/GameViewportClient.h"
#include "IslandBowlWorldMode.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelBiomeSnapshot.h"
#include "ProceduralMeshComponent.h"
#include "VoxelFarFieldPatchComponent.h"
#include "UObject/UObjectIterator.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "Engine/Engine.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "GameFramework/Pawn.h"
#include "DrawDebugHelpers.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerStart.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "VoxelHydrologyNetwork.h"
#include "HAL/IConsoleManager.h"

#if WITH_EDITOR
#include "Editor.h"
#include "LevelEditorViewport.h"
#endif

// Runtime master-enable for GPU terrain generation. Lets you force CPU generation without editing the
// config asset or restarting the build: 1 = honor bUseGPUGeneration; 0 = force CPU. Read at chunk-manager
// Initialize (generator selection), so re-initialize the voxel world after toggling for it to take effect.
// World boundary (world modes review WM-I5): the edge walls' collision, for every live chunk manager.
static TAutoConsoleVariable<int32> CVarWorldBoundary(
	TEXT("voxel.World.Boundary"),
	1,
	TEXT("Invisible walls at a bounded world's edge (an island's R + falloff).\n")
	TEXT("  1 = block pawns, NPCs and physics bodies there (default)\n")
	TEXT("  0 = walls without collision (the world's edge is open; for repros)"),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			It->SetWorldBoundaryCollisionEnabled(Var->GetInt() != 0);
		}
	}),
	ECVF_Default);

// Far ocean (world modes review WM-E1): its visibility, for every live chunk manager.
static TAutoConsoleVariable<int32> CVarFarOcean(
	TEXT("voxel.World.FarOcean"),
	1,
	TEXT("The open sea and the seabed past a bounded world's streamed columns (an island's far ocean).\n")
	TEXT("  1 = drawn (default)\n")
	TEXT("  0 = hidden (the island floats in the void again; for before/after views)"),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			It->SetFarOceanVisible(Var->GetInt() != 0);
		}
	}),
	ECVF_Default);

// The drawn lakes and river reaches (the hydrology plan's H3): their visibility, for every live chunk manager.
static TAutoConsoleVariable<int32> CVarWaterBodyMeshes(
	TEXT("voxel.Water.BodyMeshes"),
	1,
	TEXT("The drawn surfaces of lakes and river reaches: one mesh a body, with the configuration's water and river materials.\n")
	TEXT("  1 = drawn (default)\n")
	TEXT("  0 = hidden (for before/after views; the voxels keep their water)"),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			It->SetWaterBodyMeshesVisible(Var->GetInt() != 0);
		}
	}),
	ECVF_Default);

// A planet's sea surface (spherical SP-E2): its visibility, for every live chunk manager.
static TAutoConsoleVariable<int32> CVarPlanetOcean(
	TEXT("voxel.World.PlanetOcean"),
	1,
	TEXT("A planet's sea surface: a cube sphere at WaterRadius with the configuration's water material.\n")
	TEXT("  1 = drawn (default)\n")
	TEXT("  0 = hidden (for before/after views)"),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			It->SetPlanetOceanVisible(Var->GetInt() != 0);
		}
	}),
	ECVF_Default);

// A planet's far field (spherical Phase 6, WM-BP9): on or off, for every live chunk manager (A/B against the sea sphere
// alone, which is what a planet drew beyond its voxel window before P6.4).
static TAutoConsoleVariable<int32> CVarFarField(
	TEXT("voxel.World.FarField"),
	1,
	TEXT("The far field: the analytic surface drawn beyond the voxel window to the horizon (FVoxelFarField). On a planet six\n")
	TEXT("cube-face quadtrees; on a heightmap world a quadtree of root tiles over the XY plane out to\n")
	TEXT("voxel.World.FarFieldDistance, with the sea at WaterLevel (an island's far ocean draws its open sea and seabed past the box).\n")
	TEXT("  1 = drawn (default); at scale a planet's patches also draw the sea in place of the sea sphere\n")
	TEXT("  0 = off, a development switch: nothing is drawn past the voxel window but a small planet's\n")
	TEXT("  sea sphere or an island's open sea and seabed"),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Var)
	{
		for (TObjectIterator<UVoxelChunkManager> It; It; ++It)
		{
			if (It->GetWorld() && It->GetWorld()->IsGameWorld())
			{
				It->SetFarFieldEnabled(Var->GetInt() != 0);
			}
		}
	}),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarFarFieldError(
	TEXT("voxel.World.FarFieldError"),
	2.0f,
	TEXT("The far field's screen-space error budget (pixels): a patch splits while its geometric error projects to more\n")
	TEXT("than this from the camera (default 2)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarFarFieldHeightmapError(
	TEXT("voxel.World.FarFieldHeightmapError"),
	4.0f,
	TEXT("Heightmap worlds: the far field's screen-space error budget (pixels) in place of\n")
	TEXT("voxel.World.FarFieldError (default 4; a plane has no horizon, so at 2 px VoxelDemo's far field held about 1,500\n")
	TEXT("patches and 300 MB from the ground, a planet's a tenth of that). <= 0 = voxel.World.FarFieldError."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarFieldQuads(
	TEXT("voxel.World.FarFieldQuads"),
	16,
	TEXT("Quads along a far-field patch's edge, a power of two from 4 to 64 (default 16). Read when the far field is built\n")
	TEXT("(voxel.World.FarField 0 then 1 rebuilds it)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarFieldMaxBuilds(
	TEXT("voxel.World.FarFieldMaxBuilds"),
	6,
	TEXT("Far-field patch builds in flight on the thread pool at once (default 6)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarFieldRootChunks(
	TEXT("voxel.World.FarFieldRootChunks"),
	0,
	TEXT("Heightmap worlds: chunks along a far-field root tile's edge, a power of two from 4 to\n")
	TEXT("4096. 0 (default) = about a quarter of the far distance (or an island's half extent) in chunks, rounded to a power of two\n")
	TEXT("(64 with 6,400 uu chunks and the 2,000,000 uu default: 409,600 uu tiles, a few rows of roots about the camera). Edge\n")
	TEXT("patches are one chunk column. Read when the far field is built (voxel.World.FarField 0 then 1 rebuilds it)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarFarFieldDistance(
	TEXT("voxel.World.FarFieldDistance"),
	2000000.0f,
	TEXT("Heightmap worlds: how far from the camera the far field draws (uu; default 2,000,000, the\n")
	TEXT("island far ocean's reach). Root tiles exist within it and patches past it are culled; a bounded world (an island) also\n")
	TEXT("stops at its bounds. 0 = no limit on a bounded world, the tile under the camera alone on a plane. Read when the far\n")
	TEXT("field is built."),
	ECVF_Default);

// G293: the far field's update skipped when it would change nothing, and its covered tests run only over the chunks that
// changed state (A/B against the full walk of every update), and a checking mode for tests and gates.
static TAutoConsoleVariable<int32> CVarFarFieldIncremental(
	TEXT("voxel.World.FarFieldIncremental"),
	1,
	TEXT("G293: the far field's update skipped when it would change nothing (the camera, the viewer, the chunk states and the\n")
	TEXT("builds as at the last update, which changed nothing, and no time rule due), and on a chunk-state change only the edge\n")
	TEXT("patches over the chunks that changed test their cover again. The selection is the same either way.\n")
	TEXT("  1 = on (default)\n")
	TEXT("  0 = every update walks the trees and every edge patch tests its cover again at each change (as before G293; A/B)"),
	ECVF_Default);

// G304: a walk while the camera moves skips the subtrees whose decisions it has not moved past (A/B against the walk of every
// patch; with voxel.World.FarFieldIncremental).
static TAutoConsoleVariable<int32> CVarFarFieldSubtreeSkip(
	TEXT("voxel.World.FarFieldSubtreeSkip"),
	1,
	TEXT("G304: the far field's walk skips a settled subtree: one whose last visit changed nothing, whose every cull, split,\n")
	TEXT("edge radius and stand-in lay further from changing than the camera and the viewer have moved since, with no time\n")
	TEXT("rule due and no chunk under it changed. While the camera moves only the patches near a threshold are visited. The\n")
	TEXT("selection is the same either way (voxel.World.FarFieldCheck compares). Needs voxel.World.FarFieldIncremental 1.\n")
	TEXT("  1 = on (default)\n")
	TEXT("  0 = every walk visits every patch (as before G304; A/B)"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarFieldCheck(
	TEXT("voxel.World.FarFieldCheck"),
	0,
	TEXT("G293's checking mode (tests and gates): every far-field update walks the trees and tests every cover in full, and\n")
	TEXT("counts and logs (Warning) an update voxel.World.FarFieldIncremental would have skipped whose walk changed the selection,\n")
	TEXT("and a cover it would have kept whose test changed it (vox.Planet / voxel.World.FarFieldStats show the counts).\n")
	TEXT("0 = off (default)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarFieldTrace(
	TEXT("voxel.World.FarFieldTrace"),
	0,
	TEXT("Every world mode with a far field: log every far-field update with a stand-in over the voxel window (a coarser patch drawn\n")
	TEXT("because a patch under it was not ready, over edge patches the chunks cover): the frame, the stand-ins and the coarsest's\n")
	TEXT("level, the edge patches not ready (covered by drawn chunks or not) and a chunk not drawn under one, with its state.\n")
	TEXT("0 = off (default)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarStreamDescentLead(
	TEXT("voxel.Stream.DescentLead"),
	3.0f,
	TEXT("Seconds ahead of a descending camera the streaming viewer goes along local down (the descent prefetch, in every\n")
	TEXT("world mode): the voxel window resumes from the cut-over and\n")
	TEXT("refines its LOD before the camera gets there. 0 = off (the streaming viewer is the camera)."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarStreamDescentMinSpeed(
	TEXT("voxel.Stream.DescentMinSpeed"),
	1500.0f,
	TEXT("The descent prefetch leads only a camera descending faster than this (uu/s), not a jump or a walk downhill."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarGPUGenerationEnable(
	TEXT("voxel.Stream.GPUGeneration"),
	1,
	TEXT("Master enable for GPU terrain generation. 1 = use bUseGPUGeneration from config; 0 = force CPU generation."),
	ECVF_Default);

#if !UE_BUILD_SHIPPING
// The generation times' census (UVoxelChunkManager::GetGenerationTimeCensus): a measurement, read once where a generation's
// result is stored; at 0 nothing is recorded and no time is read. Not in shipping builds.
static TAutoConsoleVariable<int32> CVarStreamGenTimes(
	TEXT("voxel.Stream.GenTimes"),
	0,
	TEXT("1: every chunk generation stored is recorded in its chunk manager's census: the time from its dispatch to its result,\n")
	TEXT("the generator (CPU or GPU) and the chunk's depth class under its column's generated ground (above, 0-50, 50-100, 100-200,\n")
	TEXT("200+ m, by the chunk's centre). Only results stored are recorded: a generation superseded, failed or whose chunk changed\n")
	TEXT("state is not. Recording asks the generated surface once per new column, which moves the water gather's statistics.\n")
	TEXT("voxel.Stream.GenTimes.Report [reset] prints it. 0 (default): nothing recorded; turning it off keeps what was recorded."),
	ECVF_Default);
#endif

// ==================== High-speed traversal: stream throughput overrides ====================
// The walk-speed fall-through is a collision-cook issue (see VoxelCollisionManager); at high speed the
// limiter shifts UPSTREAM to chunk generation — the pawn outruns the load front, so terrain ahead isn't
// even loaded (feetLd=0) and collision can't cook what doesn't exist. These raise the generation/submit
// throughput so the load front keeps up. Adaptive throttling still applies under frame pressure.

// G217: on a server the pawn of every player but the first is a further viewer with a ground window of its own.
static TAutoConsoleVariable<int32> CVarStreamGroundWindows(
	TEXT("voxel.Stream.GroundWindows"),
	1,
	TEXT("1: every player's pawn beside the first player's is a further viewer (a server's other players): the chunks its\n")
	TEXT("collision shell cooks from are loaded and kept around it, the shell is cooked there and scatter measures from the\n")
	TEXT("nearest viewer. 0: the first player only, as before G217 (a comparison: a second player far from the first has no\n")
	TEXT("ground on the server). A client and a standalone game have one viewer either way."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarStreamTickBudgetMs(
	TEXT("voxel.Stream.TickBudgetMs"),
	4.0f,
	TEXT("G282: milliseconds a chunk manager tick may take before the work that can wait a tick waits: the far field's build ")
	TEXT("launches, the lakes' and river reaches' meshes, the collision components of chunks that left the shell (each at least ")
	TEXT("one a tick, nearest first), and since G295 the scatter's distance pass and applies (voxel.Scatter.TickBudget). The ")
	TEXT("collision cooks and the meshes' submits are not held by it. 0 = no budget, every ")
	TEXT("section as before G282. The project's value is UVoxelWorldsSettings::StreamTickBudgetMs; the cvar overrides it once set."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarScatterHandOffSnapshot(
	TEXT("voxel.Scatter.HandOffSnapshot"),
	1,
	TEXT("A/B (G295): 1 (the default) hands a chunk's voxels to scatter at its mesh submit as its shared snapshot ")
	TEXT("(GetVoxelSnapshot: a resident chunk's own array, copy-on-write), so a queued extraction keeps no copy. 0 = a copy ")
	TEXT("of the chunk's voxels a hand-off within the scatter horizon (1 MB for a 64-voxel chunk), as before G295."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarMeshPrepareRenderVertices(
	TEXT("voxel.Mesh.PrepareRenderVertices"),
	1,
	TEXT("A/B (G294): 1 (the default) converts a chunk mesh to the renderer's vertices on its mesh worker, beside its Lumen ")
	TEXT("cards, so the submit on the game thread moves them in; 0 converts them at the submit, as before G294. The same ")
	TEXT("vertices and bounds either way. Never on a dedicated server (nothing draws there) nor for a renderer that reads the ")
	TEXT("mesher's attributes (IVoxelMeshRenderer::TakesPreparedVertices). Read when a mesh job launches."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarWaterStridedScans(
	TEXT("voxel.Water.StridedScans"),
	0,
	TEXT("A/B (G294): 1 walks a chunk's voxels for its water as before G294: the water tile's column mask up each column (with ")
	TEXT("voxel.Water.TileMaskFromSummary 0; at 1 a mask the summary holds is not walked at all) and ")
	TEXT("the water pull's faces along each face's columns, a slice (16 KB on a 64-voxel chunk) apart per step. 0 (the default) ")
	TEXT("walks them in the array's order: the same masks and the same flood, at a fraction of the cost on the game thread at ")
	TEXT("each mesh submit under the sea's level."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarWaterFaceSummary(
	TEXT("voxel.Water.FaceSummary"),
	1,
	TEXT("A/B (G307): 1 (the default) builds a summary of each generated chunk's six faces off the game thread (a bit a voxel ")
	TEXT("of its dry air and of its water-flagged voxels, FVoxelChunkFaceSummary), and the water pull ANDs its faces' bits with ")
	TEXT("its neighbours' and tests the water's level only at the voxels left. 0 reads the six faces' voxels at every pull and ")
	TEXT("builds no summary, as before G307. The same seeds, in the same order. Read at a generation's launch and at each pull; ")
	TEXT("voxel.Water.StridedScans 1 scans the voxels whatever this says."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarWaterFaceSummaryVerify(
	TEXT("voxel.Water.FaceSummaryVerify"),
	0,
	TEXT("Diagnostic (G307): 1 also scans the voxels at each pull the face summaries answered and compares the seeds, in order, ")
	TEXT("and each water tile column mask read from a face summary (F3) against the scan; a difference is a Warning, and the ")
	TEXT("counts are in voxel.Water.Stats. Costs the scans it checks."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarWaterTileMaskFromSummary(
	TEXT("voxel.Water.TileMaskFromSummary"),
	1,
	TEXT("A/B (F3): 1 (the default) builds a chunk's water-tile column mask with its face summary off the game thread (for a ")
	TEXT("chunk not wholly above its tile's level), keeps it up to date at the pull's flood, and reads it at the mesh submit; a ")
	TEXT("chunk with edits, or whose summary holds no mask, scans as before. 0 scans the chunk's voxels at every submit, as ")
	TEXT("before. The same masks. Read when a generation or a summary build launches and at each submit, so it flips live. ")
	TEXT("voxel.Water.FaceSummaryVerify 1 also scans and compares; the counts are in voxel.Water.Stats."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarWaterPullCensus(
	TEXT("voxel.Water.PullCensus"),
	0,
	TEXT("Diagnostic (G307): 1 counts, of the faces the pull tests by their summaries, those holding dry air under the water ")
	TEXT("on the chunk's side (every dry voxel tested against the level), water on the neighbour's, and both; in voxel.Water.Stats. ")
	TEXT("Costs a level test a dry voxel."),
	ECVF_Default);

namespace VoxelChunkManagerFaceSummary
{
	/**
	 * A generated chunk's face summary (G307), built where its voxels are final (a worker, or the readbacks' ParallelFor);
	 * with bWithWetColumns also its water tile's column mask (F3), read on the game thread at dispatch (WantsWetColumns).
	 */
	TSharedPtr<const FVoxelChunkFaceSummary> BuildGenerated(const TArray<FVoxelData>& Voxels, int32 ChunkSize, bool bUniform,
		const FVoxelData& UniformValue, bool bWithWetColumns)
	{
		return bUniform ? FVoxelChunkFaceSummary::BuildUniform(UniformValue, ChunkSize, bWithWetColumns)
			: FVoxelChunkFaceSummary::Build(Voxels, ChunkSize, bWithWetColumns);
	}
}

static TAutoConsoleVariable<float> CVarStreamSubmitBudgetMs(
	TEXT("voxel.Stream.SubmitBudgetMs"),
	4.0f,
	TEXT("Milliseconds a tick may spend submitting finished chunk meshes to the renderer (at least one a tick); ")
	TEXT("the rest wait for the next tick. Before G282 a fixed 4 ms. A lower value spreads a burst's submits over more ticks, at ")
	TEXT("the cost of the terrain showing later; at 1, 2 or 4 ms a teleport's burst measured the same (G282; the submits' own cost is G294)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarStreamMaxLoadPerFrame(
	TEXT("voxel.Stream.MaxLoadPerFrame"),
	0,
	TEXT("Override MaxChunksToLoadPerFrame (generation dispatch + queue admission + render submit). "
	     "0 = use configuration. Clamped [1,64]. Raise for fast/far traversal."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarStreamMaxAsyncGenTasks(
	TEXT("voxel.Stream.MaxAsyncGenTasks"),
	0,
	TEXT("Override max concurrent async chunk-generation tasks. 0 = use configuration. Clamped [1,16]."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarStreamSpeedAdaptive(
	TEXT("voxel.Stream.SpeedAdaptive"),
	1,
	TEXT("Auto-raise the per-frame load budget with viewer speed (horizontal; 3D on a planet) so the load front leads "
	     "during fast traversal (idle stays at the configured budget). 0 = disable. "
	     "Covers realistic fast movement; extreme speeds (~40 m/s+) still need forward-biased generation."),
	ECVF_Default);

// ==================== Mesh-consumer throughput (A/B ceiling knobs) ====================
// The mesh consumer is bounded by three limits: (1) a hardcoded per-frame GPU mesh-DISPATCH cap
// (min(MaxChunksToLoadPerFrame, 2)), (2) the in-flight async-mesh cap, and (3) the pending-mesh
// (awaiting-render-submit) cap. During sustained traversal the mesh queue does not drain because
// mesh work arrives faster than this consumer completes it. These cvars expose all three so the
// true throughput ceiling can be found live: raising the dispatch cap trades render-thread frame
// time (each dispatch = an RDG graph + ~150KB upload + 4 compute passes) and game-thread launch
// cost (26-neighbor slice extraction) for a higher drain rate. Raise all three together — the
// dispatch loop also stops at the in-flight and pending caps. 0 = keep the shipped/config value.
static TAutoConsoleVariable<int32> CVarStreamMaxMeshDispatch(
	TEXT("voxel.Stream.MaxMeshDispatchPerFrame"),
	0,
	TEXT("Override the per-frame GPU mesh-dispatch cap (shipped: min(MaxChunksToLoadPerFrame, 2)). "
	     "0 = shipped behavior. Clamped [1,32]. Raising trades render/game-thread frame time for mesh "
	     "drain rate; raise MaxAsyncMeshTasks + MaxPendingMeshes alongside it or the in-flight caps bind."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarStreamMaxAsyncMeshTasks(
	TEXT("voxel.Stream.MaxAsyncMeshTasks"),
	0,
	TEXT("Override max concurrent async chunk-meshing tasks (mesh pipeline depth). 0 = use "
	     "configuration/-VoxelMaxAsyncMesh. Clamped [1,32]. Adaptive throttling still halves it under "
	     "frame pressure (disable with voxel.Stream.SpeedAdaptive 0 / -VoxelPinScheduler for a clean A/B)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarStreamMaxPendingMeshes(
	TEXT("voxel.Stream.MaxPendingMeshes"),
	0,
	TEXT("Override max meshes awaiting render submit before mesh dispatch stalls. 0 = use "
	     "configuration/-VoxelMaxPending. Clamped [2,64]. Raise together with MaxMeshDispatchPerFrame."),
	ECVF_Default);

// ==================== Stranded-job safety net (R23c) ====================
// An async generation or mesh job whose result never comes back leaves its chunk in Generating /
// Meshing for the rest of the session: it never unloads (only Loaded chunks unload), never remeshes
// (every later request for it is skipped while it is "in flight"), and holds one async slot. That is
// how a result dropped by the old drain loop produced a terrain chunk that stayed visible wherever
// the player went (VOXEL_QA_FOLLOWUPS_PLAN.md R23). The drains are fixed; this watchdog makes sure
// any other lost request (a GPU readback, a mesher bug) cannot strand a chunk either.
TAutoConsoleVariable<float> CVarStreamMeshStuckSeconds(
	TEXT("voxel.Stream.MeshStuckSeconds"),
	10.0f,
	TEXT("Seconds an async chunk mesh or generation job may stay in flight before the watchdog logs a "
	     "warning, frees its slot and re-queues the chunk (a late result is then discarded). Must stay "
	     "well above real dispatch-to-complete times, including hitches and GPU readback queues; "
	     "voxel.Stream.AuditResidency reports the worst seen this session. 0 = disable the watchdog."),
	ECVF_Default);

// ==================== Seam-ownership pipeline ====================
// Every mesher meshes chunk interiors only and gives each chunk boundary to one single-owner seam job
// (Documentation/Research/Archive/SEAM_OWNERSHIP_ARCHITECTURE.md §2). FVoxelSeamRegistry tracks canonical
// (min-coordinate) ownership of every boundary, dirty-tracks seams off content-version and rendered-LOD
// changes, and schedules seam jobs by priority; the chunk manager runs them on workers and submits the
// results as per-owner seam buckets. Cubic joined in world modes review M5 (WM-C1), which deleted the
// legacy whole-chunk boundary path (neighbour slices, deferral, revalidation, neighbour re-mesh cascades).

static TAutoConsoleVariable<int32> CVarSeamNearChunkRadius(
	TEXT("voxel.Seam.NearChunkRadius"),
	3,
	TEXT("Chebyshev chunk radius within which a seam is prioritised at the near-correction tier (65). "
	     "Mirrors the near-field boundary-correction fast path in seam space."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSeamMaxSchedulePerTick(
	TEXT("voxel.Seam.MaxSchedulePerTick"),
	64,
	TEXT("Max dirty seams EXAMINED for scheduling per tick (0 = all). Bounds the per-tick seam "
	     "scheduler cost under a heavy streaming frontier; unexamined/not-yet-ready seams retry later."),
	ECVF_Default);

// Latency instrumentation for the seam scheduler. It was built to test (and confirmed) that the
// dirty-seam scan rotation, which used to hold every dirty seam, made a freshly-ready NEAR seam
// wait ~dirty/scan-rate (~300 ms) behind never-schedulable far ones; the rotation now holds only
// ready seams (scan wait p50 318 -> 18 ms) and the remaining near ready->done latency sits in the
// job queue / in-flight stage. It logs, every N ticks, dirty/ready->scheduled->completed windows
// for near seams alongside the dirty-set size and per-interval counters. Parse [SeamLat] lines
// from LogVoxelStreaming.
static TAutoConsoleVariable<int32> CVarSeamLogLatency(
	TEXT("voxel.Seam.LogLatency"),
	0,
	TEXT("Log seam-scheduler latency stats every N ticks (0 = off). Fields: dirty/nearDirty counts, "
	     "per-interval examined/requeued/scheduled/completed, and rolling p50/p95/max (ms) of "
	     "dirty->scheduled (near and far), dirty->completed and scheduled->completed (near)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSeamMaxJobsPerTick(
	TEXT("voxel.Seam.MaxJobsPerTick"),
	64,
	TEXT("Max seam jobs dispatched per tick (0 = only the in-flight cap, voxel.Seam.MaxInFlight, limits it)."),
	ECVF_Default);

// Seam-ownership meshing is UNCONDITIONAL (P4b retired the voxel.Seam.Meshing rollback flag; M5 brought cubic
// onto it): every configuration runs interior-only chunk meshes + single-owner seam jobs.
// Qualified vs legacy: thrash -96/-98%, catch-up 31.9->11.8s, GT MeshMs 8.5->0.6ms on GPU RHI
// (SEAM_OWNERSHIP_ARCHITECTURE.md §7.1); cubic in WORLD_MODES_REVIEW_PLAN.md §14.9.

// Job-stage caps. Seam jobs are strip-sized and finish within a frame (worker p50 ~0.2-0.7 ms), so
// the in-flight cap behaves as a PER-TICK DRAIN BUDGET rather than a concurrency limit: a near
// chunk-arrival / LOD-shift burst of hundreds of ready seams drains at MaxInFlight jobs per tick.
// Measured with voxel.Seam.LogLatency (VoxelWorldsTest, 600 uu/s, 5 min each), near ready->visible:
//   caps  8/16: p50 355 / p95 624 ms, 22% of ticks drain-capped   (the old constexpr values)
//   caps 32/32: p50  70 / p95 116 ms,  3% capped
//   caps 64/64: p50  35 / p95  68 ms,  0% capped
// at an unchanged 17 ms average frame; the submit pass costs 0.011 ms per mesh (worst tick 2.5 ms).
// 64/64 is the default; both stay cvars so the trade can be re-measured on other hardware.
static TAutoConsoleVariable<int32> CVarSeamMaxInFlight(
	TEXT("voxel.Seam.MaxInFlight"),
	64,
	TEXT("Max async seam-mesh jobs in flight. Jobs finish within a frame, so this is effectively the "
	     "number of seam jobs dispatched per tick; it bounds how fast a burst of newly buildable "
	     "boundaries lands (8 = ~350 ms p50 near the player, 64 = ~35 ms, same frame time)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSeamMaxSubmitsPerTick(
	TEXT("voxel.Seam.MaxSubmitsPerTick"),
	64,
	TEXT("Max completed seam meshes submitted to the renderer per tick (each is a game-thread vertex "
	     "convert + render command, ~0.01 ms). Leftovers keep their in-flight slot, backpressuring dispatch."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSeamPrepareRenderVertices(
	TEXT("voxel.Seam.PrepareRenderVertices"),
	1,
	TEXT("A/B (F1): 1 (the default) converts a seam's mesh to the renderer's vertices and their box on its seam worker, ")
	TEXT("and the bucket's merge on the game thread concatenates the slots' vertices and unites their boxes; 0 converts the ")
	TEXT("merged bucket at the submit, as before. The same vertices, indices and box either way; a bucket whose slots are ")
	TEXT("not all prepared alike is converted at the submit. Never on a dedicated server, nor for a renderer that does not ")
	TEXT("take prepared vertices. Read when a seam job launches and at each bucket merge."),
	ECVF_Default);

// Coordinated LOD transitions (R24): an LOD change swaps the interior with a crossfade, but its
// rebuilt seams land later (a few frames for one chunk, up to ~0.6 s while an LOD ring sweeps and
// its transitions merge) and, until then, the seams shown match the OLD interior while the fade is
// already showing the new one — the old rim and the new seam ring do not meet, and the player sees
// a brief opening at the chunk boundary. Holding the interior's fade at alpha 0 until its incident
// seams land, then fading interior and seams together, closes it. This caps the wait so a seam that
// never lands only delays detail.
static TAutoConsoleVariable<int32> CVarSeamHoldMs(
	TEXT("voxel.MeshFade.SeamHoldMs"),
	1000,
	TEXT("Max milliseconds an LOD-change interior swap waits (fully showing the old mesh) for its rebuilt "
	     "seams before fading in with them. A failsafe, not the normal release: a transition releases as soon "
	     "as its seams land (measured 0.2-0.6 s while an LOD ring sweeps, since the transitions of a sweep "
	     "merge). A release by this cap fades the interior before its seams and can open a gap. "
	     "0 = no hold (the interior fades at once and seams fade as they land)."),
	ECVF_Default);

// First appearances (R24 P3): beyond voxel.MeshFade.AppearMinDistance a new chunk fades in from
// nothing. Its seams land a tick or more later and would fade in behind it, leaving its boundary
// open while the interior is already showing; holding the new interior (invisible) until its ready
// seams land, under the same voxel.MeshFade.SeamHoldMs cap, fades them in together.
static TAutoConsoleVariable<int32> CVarAppearHold(
	TEXT("voxel.MeshFade.AppearHold"),
	1,
	TEXT("Hold a new chunk that fades in (beyond voxel.MeshFade.AppearMinDistance) until its ready seams land, then fade them in together "
	     "(capped by voxel.MeshFade.SeamHoldMs). 1 = on (default), 0 = the interior fades in at once and its seams follow."),
	ECVF_Default);

// ==================== Far-chunk voxel-data compression ====================
// Settled far chunks keep a resident ~1MB voxel array purely to serve rare events (neighbor-plane
// reads, LOD upgrades, edits, queries). A budgeted sweep compacts idle far chunks; any access
// transparently re-materializes the array via FChunkDescriptor::EnsureResident(). PR B ships the
// uniform tier only (all-air/all-solid chunks collapse to one value); PR C adds the general codec.

static TAutoConsoleVariable<int32> CVarFarCompression(
	TEXT("voxel.FarCompression"),
	1,
	TEXT("Master enable for far-chunk voxel-data compression sweep. 1 = on, 0 = off. "
	     "Access transparently decompresses regardless; this only gates the compress sweep."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarCompressionMinStride(
	TEXT("voxel.FarCompression.MinStride"),
	4,
	TEXT("Minimum stride (1<<LODLevel) of a chunk's distance band for it to qualify for compression: its LOD "
	     "level, or with the LOD system off (cubic) the band its distance falls in. "
	     "4 = stride-4 far band only (LOD>=2). 2 = also stride-2 (LOD>=1). Clamped to a power of two."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarCompressionIdleFrames(
	TEXT("voxel.FarCompression.IdleFrames"),
	300,
	TEXT("Frames a chunk must sit settled (Loaded, unchanged) before it qualifies for compression. "
	     "Primary thrash guard; ~300 = 5s @ 60fps. Keep >= ~180."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarCompressionMaxScansPerTick(
	TEXT("voxel.FarCompression.MaxScansPerTick"),
	4,
	TEXT("Budget: max fresh compress attempts per tick (uniform scan + general encode, ~3.5ms per 1MB chunk "
	     "in PIE), the encodes handed to workers. "
	     "Free re-collapses/re-compresses and skips of already-evaluated chunks are not counted against this."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarCompressionMaxInFlight(
	TEXT("voxel.FarCompression.MaxInFlight"),
	8,
	TEXT("Async encodes in flight at most. Each reads its chunk's own array, shared copy-on-write (a write to the chunk "
	     "meanwhile clones it), so this also caps the clones' memory (1MB each for a 64^3 chunk)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSnapshotMaxAgeTicks(
	TEXT("voxel.Snapshot.MaxAgeTicks"),
	128,
	TEXT("Seam snapshot cache: an entry not read for this many seam ticks (one a frame) is evicted by the sweep, which runs "
	     "every 64 ticks (world modes review G69)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSnapshotReleaseOnWorker(
	TEXT("voxel.Snapshot.ReleaseOnWorker"),
	1,
	TEXT("1 = the snapshot cache's age sweep hands the arrays and shells it evicts to a worker task, which drops them (a "
	     "sweep's frees took 10 to 30 ms of the game thread in a packaged game, G344); 0 = they are freed in the sweep, on "
	     "the game thread, as before. What is evicted, and when, is the same either way."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarFarCompressionCodec(
	TEXT("voxel.FarCompression.Codec"),
	3, // Oodle — bake-off winner (best ratio + fastest encode/decode; de-interleave hurts on
	   // run-heavy far chunks because the thin gradient band leaves long AoS tuple runs Oodle handles well)
	TEXT("Encode codec for non-uniform far chunks (EVoxelChunkCodec): 0=uniform-only (no general "
	     "codec), 2=LZ4, 3=Oodle, 4=LZ4Planar, 5=OodlePlanar. Uniform collapse always applies. "
	     "Buffers written by any codec still decode (codec id is stored in the buffer header)."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCaveEntranceCellsPerFrame(
	TEXT("voxel.World.CaveEntrances.CellsPerFrame"),
	2,
	TEXT("How many cave entrance cell jobs the generation queue may start a tick (at least 1): each makes its cell's context "
	     "on the game thread and computes the cell on a worker. A chunk in reach of a cell not stored waits in the queue."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarCaveEntranceMaxCellJobs(
	TEXT("voxel.World.CaveEntrances.MaxCellJobs"),
	4,
	TEXT("How many cave entrance cell jobs may be in flight at once (at least 1)."),
	ECVF_Default);

namespace VoxelChunkManagerCaveEntrances
{
	/**
	 * A cell's computation on a worker: ComputeCell from the context, then StoreCell into the store. The job holds the
	 * context (with its world mode, which holds the valley network, and its gathered conditioning and water), the store and
	 * a count in the manager's worker jobs, which Shutdown waits for (the context's cave configuration is the world's
	 * asset, as a generation request's is); it never touches the chunk manager.
	 */
	void Launch(const TSharedRef<std::atomic<int32>, ESPMode::ThreadSafe>& Jobs, const TSharedRef<const FVoxelCaveEntrances>& Store,
		const FIntPoint& Cell, FVoxelCaveEntranceContext&& Context)
	{
		Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(Jobs), Store, Cell, Context = MoveTemp(Context)]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_CaveEntranceCell);
			Store->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Cell));
		});
	}
}

/** A mesh job's own far-compressed chunk: its snapshot, decoded on a worker, copied into the request on the job's worker (G65). */
static void TakeDeferredMeshVoxels(TSharedPtr<const TArray<FVoxelData>>& DeferredVoxels, UE::Tasks::FTask& DeferredDecode,
	TArray<FVoxelData>& OutVoxels)
{
	if (!DeferredVoxels.IsValid())
	{
		return;
	}
	if (DeferredDecode.IsValid())
	{
		DeferredDecode.Wait();
	}
	OutVoxels = *DeferredVoxels;
	DeferredVoxels.Reset();
}

/** A seam job or cook waits on its worker for the snapshot decodes it reads (G65). */
static void WaitForSnapshotDecodes(TArray<UE::Tasks::FTask>& Decodes)
{
	for (UE::Tasks::FTask& Decode : Decodes)
	{
		Decode.Wait();
	}
	Decodes.Reset();
}

UVoxelChunkManager::UVoxelChunkManager()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;

	// The far field again for the frame's camera after a cut (F4.3): after the camera managers update.
	FarFieldCameraTick.bCanEverTick = true;
	FarFieldCameraTick.bStartWithTickEnabled = true;
	FarFieldCameraTick.TickGroup = TG_PostUpdateWork;
	FarFieldCameraTick.Target = this;

	// Seam-ownership registry: a plain C++ helper, always on (every mesher meshes through seam jobs).
	SeamRegistry = MakeUnique<FVoxelSeamRegistry>();
	SeamRegistry->SetEnabled(true);

	FarCompressResults = MakeShared<FFarCompressResultQueue, ESPMode::ThreadSafe>();
}

UVoxelChunkManager::UVoxelChunkManager(FVTableHelper& Helper) : Super(Helper) {}

// Defaulted here (not in the header) so ~TUniquePtr<FVoxelSeamRegistry> sees the complete type.
UVoxelChunkManager::~UVoxelChunkManager() = default;

int32 UVoxelChunkManager::ResolveMaxLoadPerFrame() const
{
	const int32 CvarOverride = CVarStreamMaxLoadPerFrame.GetValueOnGameThread();
	const int32 ConfigBase = Configuration ? Configuration->MaxChunksToLoadPerFrame : 8;
	int32 Budget = (CvarOverride > 0) ? CvarOverride : ConfigBase;

	// Speed-adaptive: the faster the viewer moves, the further the load front must lead, so raise the
	// per-frame budget with the viewer's speed (~+1 chunk/frame per 128 uu/s; see ViewerLoadSpeed). Idle stays at
	// ConfigBase. Realistic fast movement is covered; extreme speeds still need forward-biased generation.
	if (CVarStreamSpeedAdaptive.GetValueOnGameThread() != 0)
	{
		const int32 SpeedBudget = ConfigBase + FMath::CeilToInt(ViewerLoadSpeed / 128.0f);
		Budget = FMath::Max(Budget, SpeedBudget);
	}

	return FMath::Clamp(Budget, 1, 64);
}

void UVoxelChunkManager::BeginPlay()
{
	Super::BeginPlay();
}

void UVoxelChunkManager::RegisterComponentTickFunctions(bool bRegister)
{
	Super::RegisterComponentTickFunctions(bRegister);
	if (bRegister)
	{
		if (SetupActorComponentTickFunction(&FarFieldCameraTick))
		{
			FarFieldCameraTick.Target = this;
			FarFieldCameraTick.AddPrerequisite(this, PrimaryComponentTick);
		}
	}
	else if (FarFieldCameraTick.IsTickFunctionRegistered())
	{
		FarFieldCameraTick.UnRegisterTickFunction();
	}
}

void FVoxelFarFieldCameraTickFunction::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
	FActorComponentTickFunction::ExecuteTickHelper(Target, /*bTickInEditor=*/ false, DeltaTime, TickType, [this](float DilatedTime)
	{
		Target->TickAfterCameraUpdate();
	});
}

FString FVoxelFarFieldCameraTickFunction::DiagnosticMessage()
{
	return GetFullNameSafe(Target) + TEXT("[UVoxelChunkManager::TickAfterCameraUpdate]");
}

FName FVoxelFarFieldCameraTickFunction::DiagnosticContext(bool bDetailed)
{
	if (bDetailed)
	{
		return FName(*FString::Printf(TEXT("VoxelFarFieldCameraTick/%s"), *GetFullNameSafe(Target)));
	}
	return FName(TEXT("VoxelFarFieldCameraTick"));
}

void UVoxelChunkManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Shutdown();
	Super::EndPlay(EndPlayReason);
}

void UVoxelChunkManager::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ChunkManager);
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (!bIsInitialized)
	{
		return;
	}
	if (!bStreamingEnabled)
	{
		TickWhilePaused();
		return;
	}

	++CurrentFrame;

	// Drive an active streaming benchmark: advances the bench view position + samples this frame,
	// before BuildQueryContext picks the position up below. Cleared when the run completes.
	if (ActiveBenchmark.IsValid())
	{
		ActiveBenchmark->Tick(DeltaTime);
		if (ActiveBenchmark->IsDone())
		{
			ActiveBenchmark.Reset();
		}
	}

	RecoverLostRenderData();

	VoxelStreamProbe::BeginTick(*this);
	const double TickStartTime = FPlatformTime::Seconds();
	FVoxelTimingStats Timing;
	// The tick's budget (G282): what can wait a tick draws on what is left of it, after what the player stands on and sees.
	Timing.TickBudgetMs = VoxelSettings::Resolve(CVarStreamTickBudgetMs, UVoxelWorldsSettings::Get().StreamTickBudgetMs);
	TickBudget = FVoxelTickBudget(Timing.TickBudgetMs);

	// === Adaptive Throttling: update smoothed frame time ===
	{
		const float FrameTimeMs = DeltaTime * 1000.0f;
		constexpr float Alpha = 0.1f;
		SmoothedFrameTimeMs = SmoothedFrameTimeMs + Alpha * (FrameTimeMs - SmoothedFrameTimeMs);

		// Track the lowest frame time actually observed, drifting slowly back up so a single
		// unusually fast frame can't pin the floor for the session. On a vsync-capped display
		// this settles at the present interval -- the fastest this loop can ever see.
		ObservedFrameFloorMs += DeltaTime * 0.5f;
		if (FrameTimeMs > 0.0f)
		{
			ObservedFrameFloorMs = FMath::Min(ObservedFrameFloorMs, FrameTimeMs);
		}
		ObservedFrameFloorMs = FMath::Clamp(ObservedFrameFloorMs, 1.0f, 100.0f);

		const float TargetFPS = Configuration ? Configuration->TargetFrameRate : 60.0f;
		// -VoxelPinScheduler forces non-adaptive so the override/config limits hold for the run.
		const bool bAdaptive = bSchedPinned ? false : (Configuration ? Configuration->bAdaptiveThrottling : true);
		const int32 CvarAsyncGen = CVarStreamMaxAsyncGenTasks.GetValueOnGameThread();
		const int32 ConfigMaxAsyncGen = (CvarAsyncGen > 0) ? FMath::Clamp(CvarAsyncGen, 1, 16)
			: (SchedOverrideAsyncGen >= 0) ? SchedOverrideAsyncGen : (Configuration ? Configuration->MaxAsyncGenerationTasks : 2);
		const int32 CvarAsyncMesh = CVarStreamMaxAsyncMeshTasks.GetValueOnGameThread();
		const int32 ConfigMaxAsync = (CvarAsyncMesh > 0) ? FMath::Clamp(CvarAsyncMesh, 1, 32)
			: (SchedOverrideAsyncMesh >= 0) ? SchedOverrideAsyncMesh : (Configuration ? Configuration->MaxAsyncMeshTasks : 4);
		const int32 ConfigMaxLODRemesh = (SchedOverrideLODRemesh >= 0) ? SchedOverrideLODRemesh : (Configuration ? Configuration->MaxLODRemeshPerFrame : 4);
		const int32 CvarPending = CVarStreamMaxPendingMeshes.GetValueOnGameThread();
		const int32 ConfigMaxPending = (CvarPending > 0) ? FMath::Clamp(CvarPending, 2, 64)
			: (SchedOverridePending >= 0) ? SchedOverridePending : (Configuration ? Configuration->MaxPendingMeshes : 4);

		if (bAdaptive && TargetFPS > 0.0f)
		{
			const float TargetMs = 1000.0f / TargetFPS;

			// Both thresholds are measured against a budget that can never be faster than the
			// frame times this machine actually produces. A target above the present rate makes
			// the RELEASE test unreachable and the throttle latches on for the rest of the
			// session: measured on a 60 Hz display, the frame-time floor is 16.667 ms while the
			// old release test demanded < 13.333 ms -- 0 of 339 sampled frames could satisfy it,
			// so one loading hitch halved generation permanently while FPS looked perfectly fine.
			const float BudgetMs = FMath::Max(TargetMs, ObservedFrameFloorMs);

			if (SmoothedFrameTimeMs > BudgetMs * 1.2f)
			{
				// Over budget: reduce generation INFLOW to relieve frame pressure. Two caps are
				// deliberately NOT reduced here:
				//   - the mesh CONSUMER caps (async-mesh / pending): A/B showed halving them
				//     throttles the drain exactly when the backlog is worst (an inverted
				//     throttle), slowing catch-up with no frame benefit.
				//   - MaxLODRemeshPerFrame: LOD remeshes are the visible-detail consumer for
				//     chunks that are already resident. Halving it delays terrain reaching full
				//     detail underneath the player without meaningfully reducing frame cost.
				EffectiveMaxAsyncGenerationTasks = FMath::Max(1, ConfigMaxAsyncGen / 2);
				EffectiveMaxAsyncMeshTasks = ConfigMaxAsync;
				EffectiveMaxLODRemeshPerFrame = ConfigMaxLODRemesh;
				EffectiveMaxPendingMeshes = ConfigMaxPending;
			}
			else if (SmoothedFrameTimeMs < BudgetMs * 1.05f)
			{
				// Back within budget: restore configured limits. The 1.05 margin sits above the
				// achievable floor (unlike the old 0.8), so this branch is actually reachable.
				EffectiveMaxAsyncGenerationTasks = ConfigMaxAsyncGen;
				EffectiveMaxAsyncMeshTasks = ConfigMaxAsync;
				EffectiveMaxLODRemeshPerFrame = ConfigMaxLODRemesh;
				EffectiveMaxPendingMeshes = ConfigMaxPending;
			}
			// else: between 105% and 120% of budget, keep current values (hysteresis band)
		}
		else
		{
			EffectiveMaxAsyncGenerationTasks = ConfigMaxAsyncGen;
			EffectiveMaxAsyncMeshTasks = ConfigMaxAsync;
			EffectiveMaxLODRemeshPerFrame = ConfigMaxLODRemesh;
			EffectiveMaxPendingMeshes = ConfigMaxPending;
		}
	}

	// Build query context from camera state
	FLODQueryContext Context = BuildQueryContext();

	// The camera; the streaming viewer goes ahead of it under a descending camera (spherical Phase 6, WM-BP10: the descent
	// prefetch; every world mode since WM-MP3), so the window resumes from the cut-over and refines before the camera arrives.
	CurrentCameraPosition = Context.ViewerPosition;
	ApplyDescentPrefetch(Context, DeltaTime);
	ViewerPolicy.AdvanceClock(DeltaTime);

	// Cache the current viewer position for the stale-cull distance test used by the queue
	// processors (which don't build their own context). Reflects the benchmark view override.
	CurrentViewerPosition = Context.ViewerPosition;
	// The renderer fades new geometry in only away from the viewer (R24 P3): the camera, what the player sees from.
	if (MeshRenderer)
	{
		MeshRenderer->SetViewerPosition(CurrentCameraPosition);
	}

	// Track the viewer's speed for the speed-adaptive load budget (ResolveMaxLoadPerFrame): horizontal in heightmap
	// worlds (their window is a column per XY), 3D on a planet (its window is a shell around the viewer, so a climb at a
	// pole or a flight north streams as much as a walk east; spherical Phase 6, WM-BP2). Smoothed so a teleport spike
	// doesn't blow the budget out for a frame.
	if (DeltaTime > SMALL_NUMBER && LastViewerPosForSpeed.X != FLT_MAX)
	{
		const FVector ViewerDelta = CurrentViewerPosition - LastViewerPosForSpeed;
		const bool bPlanet = Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet;
		const float InstSpeed = static_cast<float>((bPlanet ? ViewerDelta.Size() : FVector2D(ViewerDelta.X, ViewerDelta.Y).Size()) / DeltaTime);
		ViewerLoadSpeed = FMath::FInterpTo(ViewerLoadSpeed, InstSpeed, DeltaTime, 4.0f);
	}
	LastViewerPosForSpeed = CurrentViewerPosition;

	// The viewer's position every 120th tick of this manager, at Verbose (G319: at Log, behind one counter every manager
	// shared, a line every two seconds of every play session); nothing is counted while the line is off.
	if (UE_LOG_ACTIVE(LogVoxelStreaming, Verbose) && ++ViewerLogTicks % 120 == 0)
	{
		UE_LOG(LogVoxelStreaming, Verbose, TEXT("Viewer position: (%.0f, %.0f, %.0f)"),
			Context.ViewerPosition.X, Context.ViewerPosition.Y, Context.ViewerPosition.Z);
	}

	// Calculate current viewer chunk coordinate
	const FIntVector CurrentViewerChunk = WorldToChunkCoord(Context.ViewerPosition);

	// Determine if we need to update streaming decisions
	const bool bViewerChunkChanged = (CurrentViewerChunk != CachedViewerChunk);
	const bool bNeedStreamingUpdate = bForceStreamingUpdate || bViewerChunkChanged;

	// Update LOD strategy (always update for morph factor interpolation). Timed on its own: it rebuilds
	// the balanced LOD cache over the whole candidate volume and sat outside every section (§13.11).
	if (LODStrategy)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_LODStrategyUpdate);
		const double LODUpdateStart = FPlatformTime::Seconds();
		LODStrategy->Update(Context, DeltaTime);
		Timing.LODUpdateMs = VoxelTickTiming::MsSince(LODUpdateStart);
	}

	// The voxel cut-over (spherical Phase 6, WM-BP10): when the window suspends, the queues let go of everything they held
	// for it (nothing is wanted up there) and every chunk unloads; when it resumes, the next streaming update asks for the
	// window again.
	const bool bWindowSuspended = IsVoxelWindowSuspended();
	FVoxelCutoverTransition Transition;
	if (ViewerPolicy.BeginTransition(bWindowSuspended, LODStrategy ? LODStrategy->GetViewerSurfaceAltitude() : 0.0,
		TotalChunksGenerated, TotalChunksMeshed, Transition))
	{
		bForceStreamingUpdate = true;
		if (bWindowSuspended)
		{
			Transition.ChunksHeld = LoadedChunkCoords.Num();
			Transition.GenerationsDropped = ReprioritizeQueues(Context);
		}
		ViewerPolicy.RecordTransition(Transition);
		if (bWindowSuspended)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("Voxel window suspended above the cut-over (unloading; the far field draws the world): camera %.0f over the surface, streaming viewer %.0f (lead %.0f); %d chunks held, %d queued generations dropped; %s, %lld chunks generated and %lld meshed in it."),
				Transition.CameraOverSurface, Transition.ViewerOverSurface, Transition.Lead, Transition.ChunksHeld, Transition.GenerationsDropped,
				Transition.ActiveSeconds >= 0.0 ? *FString::Printf(TEXT("active %.2f s since it resumed"), Transition.ActiveSeconds) : TEXT("active since the world started"),
				Transition.GeneratedSinceResume, Transition.MeshedSinceResume);
		}
		else
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("Voxel window resumed (streaming back): camera %.0f over the surface, streaming viewer %.0f (lead %.0f), %d chunks held."),
				Transition.CameraOverSurface, Transition.ViewerOverSurface, Transition.Lead, LoadedChunkCoords.Num());
		}
	}

	// === Streaming decisions ===
	double SectionStart = FPlatformTime::Seconds();
	// The further viewers (a server's other players) and their ground windows first (G217): the unload decisions and the
	// queues below leave their chunks alone.
	UpdateGroundWindows(Context);
	if (bNeedStreamingUpdate)
	{
		const bool bWasForced = bForceStreamingUpdate;
		bForceStreamingUpdate = false;

		UpdateLoadDecisions(Context);
		CachedViewerChunk = CurrentViewerChunk;
		LastStreamingUpdatePosition = Context.ViewerPosition;

		UE_LOG(LogVoxelStreaming, Verbose, TEXT("Streaming update: ViewerChunk=(%d,%d,%d), WasForced=%s, ContinueNextFrame=%s"),
			CurrentViewerChunk.X, CurrentViewerChunk.Y, CurrentViewerChunk.Z,
			bWasForced ? TEXT("Yes") : TEXT("No"),
			bForceStreamingUpdate ? TEXT("Yes") : TEXT("No"));
	}

	// ALWAYS update UNLOAD decisions (cheap operation, prevents orphaned chunks)
	UpdateUnloadDecisions(Context);

	// Re-prioritize queues when viewer moves to a new chunk
	// This ensures closest chunks are always processed first during fast movement
	// Also updates LOD levels for queued items so they mesh at the correct LOD
	if (bViewerChunkChanged)
	{
		ReprioritizeQueues(Context);
	}
	Timing.StreamingMs = VoxelTickTiming::MsSince(SectionStart);

	// === Generation queue (async launch + completed result processing) ===
	// Sub-timed per function so the benchmark CSV can attribute generation-phase cost.
	SectionStart = FPlatformTime::Seconds();
	const float TimeSlice = Configuration ? Configuration->StreamingTimeSliceMS : 2.0f;
	double SubStart = SectionStart;
	if (CaveEntrances.IsValid())
	{
		UpdateCaveEntranceCellJobs();
	}
	ProcessGenerationQueue(TimeSlice * 0.4f);
	double SubEnd = FPlatformTime::Seconds();
	Timing.GenLaunchMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);
	SubStart = SubEnd;
	ProcessPendingGPUReadbacks();
	SubEnd = FPlatformTime::Seconds();
	Timing.GenPollMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);
	SubStart = SubEnd;
	ProcessCompletedAsyncGenerations(Timing);
	const double FaceSumStart = FPlatformTime::Seconds();
	ProcessCompletedFaceSummaries();
	SubEnd = FPlatformTime::Seconds();
	Timing.GenFaceSumMs = VoxelTickTiming::MsBetween(FaceSumStart, SubEnd);
	Timing.GenApplyMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);
	Timing.GenerationMs = VoxelTickTiming::MsBetween(SectionStart, SubEnd);

	// === Meshing queue ===
	// Sub-timed per function so the benchmark CSV can attribute meshing-phase cost.
	SectionStart = FPlatformTime::Seconds();
	SubStart = SectionStart;
	ProcessMeshingQueue(TimeSlice * 0.4f, Timing);
	SubEnd = FPlatformTime::Seconds();
	Timing.MeshLaunchMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);
	SubStart = SubEnd;
	ProcessCompletedAsyncMeshes();
	// After both drains, so a result that landed this tick is never mistaken for a stuck job.
	CheckStuckAsyncJobs();
	SubEnd = FPlatformTime::Seconds();
	Timing.MeshApplyMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);
	Timing.MeshingMs = VoxelTickTiming::MsBetween(SectionStart, SubEnd);

	// === Render submit (time-budgeted; sub-timed for the benchmark CSV) ===
	SectionStart = FPlatformTime::Seconds();
	SubmitRendererSecondsThisTick = 0.0;
	SubmitScatterSecondsThisTick = 0.0;
	SubmitWaterSecondsThisTick = 0.0;
	SubmitsThisTick = 0;
	const int32 MaxRenderSubmitsPerFrame = ResolveMaxLoadPerFrame();
	// 4 ms by default, leaving headroom for other systems (voxel.Stream.SubmitBudgetMs; a fixed 4 ms before G282).
	const double RenderSubmitBudgetSec = FMath::Max(0.0f, CVarStreamSubmitBudgetMs.GetValueOnGameThread()) / 1000.0;
	if (PendingMeshQueue.Num() > 0)
	{
		int32 RenderSubmitCount = 0;
		while (PendingMeshQueue.Num() > 0 && RenderSubmitCount < MaxRenderSubmitsPerFrame)
		{
			const FIntVector ChunkCoord = PendingMeshQueue.Last().ChunkCoord;
			OnChunkMeshingComplete(ChunkCoord);
			++RenderSubmitCount;

			// Stop early if we've exhausted the frame budget for render submits.
			// Remaining chunks stay in PendingMeshQueue and process next frame.
			if ((FPlatformTime::Seconds() - SectionStart) >= RenderSubmitBudgetSec)
			{
				break;
			}
		}
		SubmitsThisTick = RenderSubmitCount;
	}
	SubEnd = FPlatformTime::Seconds();
	Timing.RenderMeshMs = VoxelTickTiming::MsBetween(SectionStart, SubEnd);
	Timing.RenderSubRendererMs = static_cast<float>(SubmitRendererSecondsThisTick * 1000.0);
	Timing.RenderSubScatterMs = static_cast<float>(SubmitScatterSecondsThisTick * 1000.0);
	Timing.RenderSubWaterMs = static_cast<float>(SubmitWaterSecondsThisTick * 1000.0);
	Timing.RenderSubmitCount = SubmitsThisTick;
	// From a generation's completion to its chunk's first mesh submit (G310), every submit since the last tick's report.
	Timing.GenToMeshMs = static_cast<float>(GenerationToMeshSecondsThisTick * 1000.0);
	Timing.GenToMeshCount = GenerationToMeshCountThisTick;
	GenerationToMeshSecondsThisTick = 0.0;
	GenerationToMeshCountThisTick = 0;

	SubStart = SubEnd;
	const int32 MaxUnloadsPerFrame = Configuration ? Configuration->MaxChunksToUnloadPerFrame : 8;
	ProcessUnloadQueue(MaxUnloadsPerFrame);
	SubEnd = FPlatformTime::Seconds();
	Timing.RenderUnloadMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);

	// === Process dirty water tiles (2D water grid) ===
	SubStart = SubEnd;
	if (UsesWaterTiles())
	{
		ProcessDirtyWaterTiles(8);
	}
	SubEnd = FPlatformTime::Seconds();
	Timing.RenderWaterTileMs = VoxelTickTiming::MsBetween(SubStart, SubEnd);

	Timing.RenderSubmitMs = VoxelTickTiming::MsBetween(SectionStart, SubEnd);

	// === Far ocean (WM-E1) ===
	// The open sea's underside shows only while the viewer is under the water plane.
	if (FarOcean.GetComponent())
	{
		FarOcean.UpdateUnderside(CurrentViewerPosition);
	}
// A planet's sea surface shows its underside only while the viewer is in the sea (SP-E2).
	PlanetOcean.UpdateUnderside(CurrentViewerPosition);

	// === Generated hydrology (the hydrology plan's H7) ===
	// The worker works ahead around the viewers; tiles that arrived late are announced. A world without it pays one test.
	SectionStart = FPlatformTime::Seconds();
	UpdateHydrology();
	Timing.HydrologyMs = VoxelTickTiming::MsSince(SectionStart);

	// === Lakes and river reaches (the hydrology plan's H3) ===
	// One mesh a body, made when the bodies change or the viewer has moved far; a world with none pays one test.
	SectionStart = FPlatformTime::Seconds();
	UpdateWaterBodyMeshes();
	Timing.WaterBodyMeshMs = VoxelTickTiming::MsSince(SectionStart);
	Timing.WaterBodiesPending = WaterBodiesToFinish.Num();

	// === Planet far field (spherical Phase 6, WM-BP9) ===
	// After this tick's generation results, meshes and unloads: an edge patch shows in the tick its chunks leave and
	// hides once they have been drawn a moment. Timed into FarFieldStats.UpdateMs (the bench's FarFieldMs).
	if (FarField)
	{
		SectionStart = FPlatformTime::Seconds();
		UpdateFarField(CurrentCameraPosition, CurrentViewerPosition, Context.FieldOfView);
		Timing.FarFieldMs = VoxelTickTiming::MsSince(SectionStart);
		Timing.FarFieldSelectMs = FarFieldStats.SelectMs;
		Timing.FarFieldApplyMs = FarFieldStats.ApplyMs;
		Timing.FarFieldCoveredTests = FarFieldStats.CoveredTests;
		Timing.FarFieldCoveredLookups = FarFieldStats.CoveredChunkLookups;
		Timing.FarFieldLaunchesHeld = FarField->GetLaunchesHeld();
		Timing.bFarFieldSkipped = FarFieldStats.bSkipped;
		Timing.FarFieldCoveredKept = FarFieldStats.CoveredKept;
		Timing.FarFieldPatches = FarFieldStats.Patches;
		Timing.FarFieldDrawn = FarFieldStats.DrawnPatches;
		Timing.FarFieldComponents = FarFieldStats.Components;
		Timing.FarFieldPatchesSkipped = FarFieldStats.PatchesSkipped;
		Timing.FarFieldCheckDifferences = FarFieldStats.CheckSkipDifferences + FarFieldStats.CheckCoveredDifferences + FarFieldStats.CheckSubtreeDifferences;
	}

	// === Water propagation (bounded BFS per frame) ===
	if (WaterPropagation && WaterPropagation->HasPendingWork())
	{
		WaterPropagation->ProcessPropagation(512);
	}

	// === The water pull's second passes (G70), within about a millisecond ===
	if (WaterRepullQueue.Num() > 0)
	{
		ProcessWaterRepulls();
	}

	// === LOD level changes and morph factor updates ===
	SectionStart = FPlatformTime::Seconds();
	{
		// Pipeline idle: no generation or meshing work queued, in flight or awaiting upload.
		const bool bQueuesEmpty = GenerationQueue.Num() == 0
			&& AsyncGenerationInProgress.Num() == 0
			&& MeshingQueue.Num() == 0
			&& AsyncMeshingInProgress.Num() == 0
			&& PendingMeshQueue.Num() == 0;

		// LOD level evaluation (KI12): viewer movement, left-overs from the per-frame cap, or an idle
		// sweep. See FVoxelLODEvalSchedule for why it is not tied to queue state.
		if (LODEvalSchedule.ShouldEvaluate(bViewerChunkChanged, Context.ViewerPosition, bQueuesEmpty))
		{
			int32 Queued = 0;
			bool bCapReached = false;
			Timing.LODEvalCandidates = EvaluateLODLevelChanges(Context, Queued, bCapReached);
			Timing.LODEvalQueued = Queued;
			LODEvalSchedule.OnEvaluated(Context.ViewerPosition, Queued, bCapReached);
		}
	}
	Timing.LODMs = VoxelTickTiming::MsSince(SectionStart);

	// === Seam-ownership scheduler ===
	// Runs after the generation/meshing/LOD sections so this-tick residency and rendered-LOD changes
	// are already pushed into the registry. Timed into its own bench column (SeamMs) — the flip
	// qualification found the seam pipeline's GT cost was invisible inside TotalMs.
	SectionStart = FPlatformTime::Seconds();
	TickSeamScheduler();
	Timing.SeamMs = VoxelTickTiming::MsSince(SectionStart);

	// === Far-chunk voxel-data compression sweep ===
	// Runs after LOD evaluation so a chunk just queued for an LOD remesh (now dirty) is excluded.
	// Timed into its own bench column (FarCompressMs): it used to show only as unattributed TotalMs (G6).
	SectionStart = FPlatformTime::Seconds();
	ProcessFarCompressionSweep(Context, Timing);
	Timing.FarCompressMs = VoxelTickTiming::MsSince(SectionStart);

	// === Collision manager ===
	// Always update collision (drains async results, creates physics bodies).
	// Skipping Update() when deferred blocks the async pipeline and prevents
	// collision from ever being generated during initial load.
	// New task launches are throttled internally by MaxAsyncCollisionTasks.
	SectionStart = FPlatformTime::Seconds();
	if (CollisionManager && Configuration && Configuration->bGenerateCollision)
	{
		CollisionManager->Update(Context.ViewerPosition, DeltaTime, &TickBudget);
		Timing.CollisionPrepMs = CollisionManager->LastPrepMs;
		Timing.CollisionApplyMs = CollisionManager->LastApplyMs;
		Timing.CollArrivalWaitMs = CollisionManager->LastArrivalWaitMs;
		Timing.CollisionDestroysPending = CollisionManager->GetPendingDestroyCount();
	}
	Timing.CollisionMs = VoxelTickTiming::MsSince(SectionStart);

	// === Scatter manager ===
	// Always update scatter (drains async results, updates HISM instances).
	// New task launches are throttled internally; skipping Update() entirely
	// when deferred causes async results to pile up and blocks new generations
	// once the generation queue drains.
	SectionStart = FPlatformTime::Seconds();
	if (ScatterManager && Configuration && Configuration->bEnableScatter)
	{
		ProcessEditScatterReaders();
		Timing.ScatterEditMs = VoxelTickTiming::MsSince(SectionStart);
		// The distance pass and the applies draw on what is left of the tick's budget (G295)
		ScatterManager->Update(Context.ViewerPosition, DeltaTime, &TickBudget);
		const UVoxelScatterManager::FUpdateTimings& ScatterSteps = ScatterManager->GetLastUpdateTimings();
		Timing.ScatterApplyMs = ScatterSteps.ApplyMs;
		Timing.ScatterLaunchMs = ScatterSteps.RegrowMs + ScatterSteps.LaunchMs;
		Timing.ScatterDistanceMs = ScatterSteps.DistanceMs;
		Timing.ScatterFlushMs = ScatterSteps.FlushMs;
		Timing.ScatterApplied = ScatterSteps.Applied;
		Timing.ScatterLaunched = ScatterSteps.Launched;
		Timing.ScatterApplyHeld = ScatterSteps.ApplyHeld;
		Timing.ScatterDistanceHeld = ScatterSteps.DistanceHeld;
		Timing.ScatterReleased = ScatterSteps.Released;
		Timing.ScatterOutstanding = ScatterManager->GetOutstandingWorkCount();
		if (const UVoxelScatterRenderer* ScatterRendererForStats = ScatterManager->GetScatterRenderer())
		{
			Timing.ScatterAddsPending = ScatterRendererForStats->GetPendingInstanceAddCount();
			Timing.ScatterWritesPending = ScatterRendererForStats->GetPendingHISMWriteCount();
			const UVoxelScatterRenderer::FTickStats& Flush = ScatterRendererForStats->GetLastTickStats();
			Timing.ScatterAddsMs = Flush.AddsMs;
			Timing.ScatterWritesMs = Flush.WritesMs;
			Timing.ScatterTrimMs = Flush.TrimMs;
			Timing.ScatterAdded = Flush.InstancesQueued;
			Timing.ScatterHISMsMade = Flush.HISMsMade;
			Timing.ScatterBatches = Flush.Batches;
			Timing.ScatterReleaseBatches = Flush.ReleaseBatches;
			Timing.ScatterBatchesLeft = Flush.BatchesLeft;
			Timing.ScatterPlacesHeld = ScatterRendererForStats->GetHeldPlacementHISMCount();
			Timing.ScatterNearestPlaced = Flush.NearestPlacedDistance;
		}

		if (Configuration->bScatterDebugVisualization)
		{
			ScatterManager->DrawDebugVisualization(GetWorld());
		}
	}
	Timing.ScatterMs = VoxelTickTiming::MsSince(SectionStart);

	// Flush all pending render operations as a single batched command
	if (MeshRenderer)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_RenderFlush);
		const double FlushStart = FPlatformTime::Seconds();
		MeshRenderer->FlushPendingOperations();
		Timing.RenderFlushMs = VoxelTickTiming::MsSince(FlushStart);
	}
	Timing.TotalMs = VoxelTickTiming::MsSince(TickStartTime);
	LastTimingStats = Timing;
	VoxelStreamProbe::EndTick(*this);
}

// ==================== Initialization ====================

EVoxelGeneratorChoice UVoxelChunkManager::ChooseGenerator(bool bConfigAllowsGPU, bool bForceCPUSwitch, bool bCVarAllowsGPU,
	bool bProcessCanRunGPU)
{
	if (!bConfigAllowsGPU)
	{
		return EVoxelGeneratorChoice::CPUConfigured;
	}
	if (bForceCPUSwitch)
	{
		return EVoxelGeneratorChoice::CPUForcedBySwitch;
	}
	if (!bCVarAllowsGPU)
	{
		return EVoxelGeneratorChoice::CPUForcedByCVar;
	}
	if (!bProcessCanRunGPU)
	{
		return EVoxelGeneratorChoice::CPUProcessCannotRunGPU;
	}
	return EVoxelGeneratorChoice::GPU;
}

const TCHAR* UVoxelChunkManager::GeneratorChoiceToString(EVoxelGeneratorChoice Choice)
{
	switch (Choice)
	{
	case EVoxelGeneratorChoice::GPU: return TEXT("GPU");
	case EVoxelGeneratorChoice::CPUConfigured: return TEXT("CPU (configured)");
	case EVoxelGeneratorChoice::CPUForcedBySwitch: return TEXT("CPU (-VoxelForceCPU)");
	case EVoxelGeneratorChoice::CPUForcedByCVar: return TEXT("CPU (voxel.Stream.GPUGeneration 0)");
	case EVoxelGeneratorChoice::CPUProcessCannotRunGPU: return TEXT("CPU (the process cannot run the GPU path)");
	}
	return TEXT("?");
}

void UVoxelChunkManager::Initialize(
	UVoxelWorldConfiguration* InConfig,
	IVoxelLODStrategy* InLODStrategy,
	IVoxelMeshRenderer* InRenderer)
{
	if (bIsInitialized)
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("ChunkManager::Initialize called when already initialized"));
		Shutdown();
	}

	if (!InConfig)
	{
		UE_LOG(LogVoxelStreaming, Error, TEXT("ChunkManager::Initialize called with null configuration"));
		return;
	}

	Configuration = InConfig;
	LODStrategy = InLODStrategy;
	MeshRenderer = InRenderer;
	GenerationRequestsBuilt = 0;
	LateConditioningSources = 0;
	RequestsBeforeLastLateSource = 0;
	// The voxel cut-over and the descent prefetch (spherical Phase 6, WM-BP10) start over with the world.
	ViewerPolicy.Reset();

	// The world's material table: its atlas's (the renderer's, bound before Initialize), or the registry's defaults without
	// one. The cubic mesher's non-occluding faces and the configuration's tree materials are checked against it (G101).
	const UVoxelMaterialAtlas* Atlas = MeshRenderer ? MeshRenderer->GetMaterialAtlas() : nullptr;
	MaterialTable = Atlas ? TSharedPtr<const FVoxelMaterialTable>(Atlas->MakeMaterialTable()) : nullptr;

	// Settings that run but give wrong results (tree template material ids, ...): say so at world start too,
	// since an editor session loads the asset long before Play. Cave layers over the generated layers' limit are an error,
	// logged once here (D243): their sentence is the one the warnings carry, so it is not logged twice.
	const FString CaveLayersOverLimit = Configuration->CaveConfiguration ? Configuration->CaveConfiguration->DescribeLayersOverLimit() : FString();
	if (!CaveLayersOverLimit.IsEmpty())
	{
		UE_LOG(LogVoxelStreaming, Error, TEXT("World configuration %s: %s"), *Configuration->GetName(), *CaveLayersOverLimit);
	}
	for (const FString& Warning : Configuration->GetSettingsWarningsAgainst(MaterialTable.IsValid() ? *MaterialTable : FVoxelMaterialTable::Defaults()))
	{
		if (Warning != CaveLayersOverLimit)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("World configuration %s: %s"), *Configuration->GetName(), *Warning);
		}
	}

	// Benchmark scheduler overrides (command line) — pin specific concurrency limits for A/B runs.
	// Absent keys leave the members at -1 (use the configuration value).
	FParse::Value(FCommandLine::Get(), TEXT("VoxelMaxAsyncGen="), SchedOverrideAsyncGen);
	FParse::Value(FCommandLine::Get(), TEXT("VoxelMaxAsyncMesh="), SchedOverrideAsyncMesh);
	FParse::Value(FCommandLine::Get(), TEXT("VoxelMaxLODRemesh="), SchedOverrideLODRemesh);
	FParse::Value(FCommandLine::Get(), TEXT("VoxelMaxPending="), SchedOverridePending);
	bSchedPinned = FParse::Param(FCommandLine::Get(), TEXT("VoxelPinScheduler"));
	if (SchedOverrideAsyncGen >= 0 || SchedOverrideAsyncMesh >= 0 || SchedOverrideLODRemesh >= 0 || SchedOverridePending >= 0 || bSchedPinned)
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("VoxelSched override: gen=%d mesh=%d lodRemesh=%d pending=%d pinned=%d"),
			SchedOverrideAsyncGen, SchedOverrideAsyncMesh, SchedOverrideLODRemesh, SchedOverridePending, bSchedPinned ? 1 : 0);
	}

// Pass water material to renderer for per-chunk water mesh sections
	if (MeshRenderer && UsesWaterTiles())
	{
		MeshRenderer->SetWaterMaterial(Configuration->WaterMeshMaterial);
	}

	// Cubic runs without the LOD system (decision D7): greedy meshing is its answer to distance and
	// the cubic mesher never reads the LOD level, so LOD changes would only re-mesh and crossfade
	// identical geometry. IsLODEnabled() applies the rule for every reader, including the LOD
	// strategy below; the asset is not written, so the same config meshed smooth keeps its LOD.
	// The bands still apply as distances (far-band slab, far-chunk compression).
	if (Configuration->MeshingMode == EMeshingMode::Cubic && Configuration->bEnableLOD)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("LOD system disabled for cubic mode (bEnableLOD is ignored; greedy meshing replaces LOD)"));
	}

	// Initialize LOD strategy
	WaterPointCache.Reset();
	WaterGatherStats = FWaterGatherStats();
	if (LODStrategy)
	{
		LODStrategy->Initialize(Configuration);
		// The window reads the water over a column and over a planet's near disk through this manager's gather, which
		// knows the lakes and river reaches (the hydrology plan's section 5.5); with none it is the sea's range.
		TWeakObjectPtr<UVoxelChunkManager> WeakManager(this);
		LODStrategy->SetWaterRangeGather([WeakManager](const FBox& Box, EVoxelConditioningGather Need)
		{
			const UVoxelChunkManager* Manager = WeakManager.Get();
			return Manager ? Manager->GetWaterRange(Box, Need) : FVoxelWaterLevelRange();
		});
	}

	// Clear any existing state
	ChunkStates.Empty();
	++ChunkStateVersion;
	NoteFarFieldChunksUnknown();
	BenchCounters.EverMeshed.Empty();
	LoadedChunkCoords.Empty();
	GenerationQueue.Empty();
	GenerationQueueSet.Empty();
	MeshingQueue.Empty();
	MeshingQueueSet.Empty();
	UnloadQueue.Empty();
	UnloadQueueSet.Empty();

	// Reset statistics
	TotalChunksGenerated = 0;
	TotalChunksMeshed = 0;
	TotalChunksUnloaded = 0;
	MeshWorkStats = FMeshWorkStats();
	CurrentFrame = 0;

	// Reset streaming decision caching (sentinel values force update on first tick)
	CachedViewerChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	LastStreamingUpdatePosition = FVector(FLT_MAX, FLT_MAX, FLT_MAX);
	bForceStreamingUpdate = false;
	LODEvalSchedule.Reset();
	FurtherViewers.Reset();
	GroundLoadChunks.Reset();
	GroundKeepChunks.Reset();
	GroundWindowBuiltFor.Reset();
	GroundWindowBuiltFrame = 0;
	bGroundWindowsDirty = false;
	bFurtherViewersHandedOn = false;
	GroundChunksUnqueued = 0;
	GroundWindowRebuilds = 0;
	LastGroundWindowMs = 0.0f;

	// Reset adaptive throttle state
	SmoothedFrameTimeMs = 16.67f;
	ObservedFrameFloorMs = 16.67f;
	EffectiveMaxAsyncGenerationTasks = (SchedOverrideAsyncGen >= 0) ? SchedOverrideAsyncGen : Configuration->MaxAsyncGenerationTasks;
	EffectiveMaxAsyncMeshTasks = (SchedOverrideAsyncMesh >= 0) ? SchedOverrideAsyncMesh : Configuration->MaxAsyncMeshTasks;
	EffectiveMaxLODRemeshPerFrame = (SchedOverrideLODRemesh >= 0) ? SchedOverrideLODRemesh : Configuration->MaxLODRemeshPerFrame;
	EffectiveMaxPendingMeshes = (SchedOverridePending >= 0) ? SchedOverridePending : Configuration->MaxPendingMeshes;
	LastTimingStats = FVoxelTimingStats();

	// Create generation components.
	// The analytic world mode matching config->WorldMode, so spawn / nav / POI / GetGeneratedSurfacePoint use the
	// right terrain math for every mode. Built by the one factory every other consumer uses (WM-A1), with the biome
	// context set, so its continentalness-modulated height matches generation.
	WorldMode = FVoxelWorldModeFactory::Create(*Configuration);
	// Cave layers that reach under the bound of a world with no underground depth (G575): a settings warning that needs the
	// bounds, so it is collected from the world mode, after the configuration's own warnings above
	for (const FString& Warning : FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Configuration, WorldMode.Get()))
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("World configuration %s: %s"), *Configuration->GetName(), *Warning);
	}

	// The cave entrances' store (D241): null unless the world's caves turn entrances on where they apply, and then no
	// request carries one and the generation queue holds nothing back
	CaveEntrances = FVoxelCaveEntrances::Create(*Configuration);
	CaveEntranceCellsInFlight.Reset();
	CaveEntranceJobsStartedThisTick = 0;
	CaveEntranceStats = FVoxelCaveEntranceStats();
	bWarnedCaveEntranceCells = false;
#if WITH_DEV_AUTOMATION_TESTS
	bCaveEntranceJobsHeldForTest = false;
	HeldCaveEntranceJobs.Reset();
#endif
	if (CaveEntrances.IsValid())
	{
		const FVoxelCaveEntranceSettings& Entrances = CaveEntrances->GetSettings();
		UE_LOG(LogVoxelStreaming, Log, TEXT("Cave entrances on: cells of %.0f uu, %d candidates, tunnels to %.0f uu, %.0f uu wide"),
			Entrances.CellSize, Entrances.Candidates, Entrances.MaxLength, Entrances.Width);
	}

	// Select the voxel data generator. Every world mode generates on the GPU when allowed: planets too since spherical
	// Phase 2 (SP-B4). -VoxelForceCPU (headless and benchmark runs) and the cvar voxel.Stream.GPUGeneration 0 force the
	// CPU by hand; a process that cannot run the GPU path (a dedicated server process: no renderer, no global shader map)
	// generates on the CPU by itself, where the first dispatch would assert (G289). The CPU's voxels are the GPU's
	// (the GPUvsCPU*Parity tests), so a server on the CPU and its clients on the GPU stand on the same terrain.
	const bool bForceCPU = FParse::Param(FCommandLine::Get(), TEXT("VoxelForceCPU"));
	FString WhyNotGPU;
	const bool bProcessCanRunGPU = FVoxelGPUNoiseGenerator::CanRunInThisProcess(&WhyNotGPU);
	GeneratorChoice = ChooseGenerator(Configuration->ShouldUseGPUGeneration(), bForceCPU,
		CVarGPUGenerationEnable.GetValueOnGameThread() != 0, bProcessCanRunGPU);
	if (GeneratorChoice == EVoxelGeneratorChoice::GPU)
	{
		TUniquePtr<FVoxelGPUNoiseGenerator> GPUGen = MakeUnique<FVoxelGPUNoiseGenerator>();
		GPUGen->Initialize();
		GPUGeneratorPtr = GPUGen.Get();
		NoiseGenerator = MoveTemp(GPUGen);
		bUseGPUGenerationActive = true;
		UE_LOG(LogVoxelStreaming, Log, TEXT("Using GPU noise generator (bUseGPUGeneration=true)"));
	}
	else
	{
		NoiseGenerator = MakeUnique<FVoxelCPUNoiseGenerator>();
		NoiseGenerator->Initialize();
		GPUGeneratorPtr = nullptr;
		bUseGPUGenerationActive = false;
		switch (GeneratorChoice)
		{
		case EVoxelGeneratorChoice::CPUForcedBySwitch:
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Using CPU noise generator: -VoxelForceCPU"));
			break;
		case EVoxelGeneratorChoice::CPUForcedByCVar:
			UE_LOG(LogVoxelStreaming, Log, TEXT("Using CPU noise generator: voxel.Stream.GPUGeneration 0"));
			break;
		case EVoxelGeneratorChoice::CPUProcessCannotRunGPU:
			UE_LOG(LogVoxelStreaming, Display, TEXT("Using CPU noise generator: the world allows the GPU, but %s (G289)"), *WhyNotGPU);
			break;
		default:
			UE_LOG(LogVoxelStreaming, Log, TEXT("Using CPU noise generator: the world's configuration (bUseGPUGeneration=false)"));
			break;
		}
	}

	// Create mesher based on configuration
	if (Configuration->MeshingMode == EMeshingMode::MarchingCubes)
	{
		FVoxelMeshingConfig MeshConfig;
		MeshConfig.IsoLevel = 0.5f;
		MeshConfig.bCalculateAO = Configuration->bCalculateAO;
		MeshConfig.UVScale = Configuration->UVScale;

		// Disable LOD seam handling if configured
		if (!Configuration->bEnableLODSeams)
		{
			MeshConfig.bUseTransvoxel = false;
		}

		auto CPUMCMesher = MakeUnique<FVoxelCPUMarchingCubesMesher>();
		CPUMCMesher->Initialize();
		CPUMCMesher->SetConfig(MeshConfig);
		Mesher = MoveTemp(CPUMCMesher);
		UE_LOG(LogVoxelStreaming, Log, TEXT("Using CPU MarchingCubes mesher (AO=%s, UVScale=%.2f)"),
			Configuration->bCalculateAO ? TEXT("true") : TEXT("false"),
			Configuration->UVScale);
	}
	else if (Configuration->MeshingMode == EMeshingMode::DualContouring)
	{
		FVoxelMeshingConfig MeshConfig;
		MeshConfig.IsoLevel = 0.5f;
		MeshConfig.bCalculateAO = Configuration->bCalculateAO;
		MeshConfig.UVScale = Configuration->UVScale;

		// DC uses its own LOD boundary merging, not Transvoxel transition cells
		MeshConfig.bUseTransvoxel = false;

		auto DCMesher = MakeUnique<FVoxelCPUDualContourMesher>();
		DCMesher->Initialize();
		DCMesher->SetConfig(MeshConfig);
		Mesher = MoveTemp(DCMesher);
		UE_LOG(LogVoxelStreaming, Log, TEXT("Using CPU Dual Contouring mesher (AO=%s, UVScale=%.2f)"),
			Configuration->bCalculateAO ? TEXT("true") : TEXT("false"),
			Configuration->UVScale);
	}
	else
	{
		auto CubicMesher = MakeUnique<FVoxelCPUCubicMesher>();
		CubicMesher->Initialize();

		// Configure cubic meshing parameters from world config
		FVoxelMeshingConfig MeshConfig = CubicMesher->GetConfig();
		MeshConfig.bUseGreedyMeshing = Configuration->bUseGreedyMeshing;
		MeshConfig.bCalculateAO = Configuration->bCalculateAO;
		MeshConfig.UVScale = Configuration->UVScale;
		// The world's material table for the non-occluding faces; the seam mesher copies this config (G101)
		MeshConfig.Materials = MaterialTable;
		const FVoxelMaterialTable& Materials = MeshConfig.Materials.IsValid() ? *MeshConfig.Materials : FVoxelMaterialTable::Defaults();
		CubicMesher->SetConfig(MeshConfig);

		Mesher = MoveTemp(CubicMesher);
		UE_LOG(LogVoxelStreaming, Log, TEXT("Using Cubic mesher (Greedy=%s, AO=%s, UVScale=%.2f, %d materials, NonOccluding: [%s])"),
			Configuration->bUseGreedyMeshing ? TEXT("true") : TEXT("false"),
			Configuration->bCalculateAO ? TEXT("true") : TEXT("false"),
			Configuration->UVScale, Materials.Num(), *Materials.DescribeNonOccluding());
	}

	// Cubic boundary geometry lies entirely in face planes (WM-C1): its edge and corner seams would
	// only schedule jobs that mesh nothing, so the registry tracks face seams alone.
	if (SeamRegistry.IsValid())
	{
		SeamRegistry->SetFaceSeamsOnly(Configuration->MeshingMode == EMeshingMode::Cubic);
	}
	// Clear pending mesh queue
	PendingMeshQueue.Empty();

	// Create edit manager
	EditManager = NewObject<UVoxelEditManager>(this);
	EditManager->Initialize(Configuration);

	// A world with an underground depth has a floor at its bounds' bottom: a player's edit under it is refused (D228).
	// A world at a depth of 0 gives the edit manager no floor.
	if (WorldMode.IsValid() && WorldMode->GetUndergroundDepth() > 0.0)
	{
		EditManager->SetWorldFloor(WorldMode->GetWorldBounds().MinZ);
	}

	// Subscribe to edit events - mark chunks dirty when edited
	EditManager->OnChunkEdited.AddUObject(this, &UVoxelChunkManager::HandleChunkEdited);

	UE_LOG(LogVoxelStreaming, Log, TEXT("VoxelEditManager created and initialized"));

	// Create collision manager if enabled
	if (Configuration->bGenerateCollision)
	{
		CollisionManager = NewObject<UVoxelCollisionManager>(this);
		CollisionManager->Initialize(Configuration, this);
		CollisionManager->SetCollisionRadius(Configuration->ViewDistance * 0.5f);
		CollisionManager->SetCollisionLODLevel(Configuration->CollisionLODLevel);

		CollisionManager->SetMaxAsyncCollisionTasks(Configuration->MaxAsyncCollisionTasks);

		UE_LOG(LogVoxelStreaming, Log, TEXT("VoxelCollisionManager created (Radius=%.0f, LOD=%d, MaxAsyncTasks=%d)"),
			Configuration->ViewDistance * 0.5f, Configuration->CollisionLODLevel, Configuration->MaxAsyncCollisionTasks);
	}

	// Create scatter manager if enabled
	if (Configuration->bEnableScatter)
	{
		ScatterManager = NewObject<UVoxelScatterManager>(this);
		ScatterManager->Initialize(Configuration, GetWorld());
		ScatterManager->SetScatterRadius(Configuration->ScatterRadius);
		ScatterManager->SetWorldSeed(static_cast<uint32>(Configuration->WorldSeed));
		// Give scatter the analytic world mode so surface extraction can classify points covered by
		// terrain in a neighboring chunk (cross-chunk cave floors / overhangs) as underground.
		ScatterManager->SetWorldMode(WorldMode);
		// The world's material table: the smooth terrain's points take the material the shader draws (its slope rock, G106).
		ScatterManager->SetMaterialTable(MaterialTable);
		// The chunk's conditioning, what generation layered onto it, so scatter's analytic surface is the
		// generated ground: the buried-chunk test's height on a heightmap (its XY footprint, world modes review G23), a
		// line's crossing at a planet chunk's upper face (the cap its box subtends, SP-B10). Complete, as the chunk's
		// generation request gathered it. The scatter manager is ours and dies with us; it asks on the game thread.
		ScatterManager->SetConditioningGatherer([this](const FBox& ChunkBox, FVoxelConditioning& Out)
		{
			FVector CapDirection;
			double CapAngle = 0.0;
			if (GetPlanetCapOfBox(ChunkBox, CapDirection, CapAngle))
			{
				GatherConditioningOnSphere(CapDirection, CapAngle, EVoxelConditioningGather::Complete, Out);
			}
			else
			{
				GatherConditioningForRegion(FBox2D(FVector2D(ChunkBox.Min.X, ChunkBox.Min.Y), FVector2D(ChunkBox.Max.X, ChunkBox.Max.Y)),
					EVoxelConditioningGather::Complete, Out);
			}
		});
		// The water levels over a chunk (the sea, and the lakes and river reaches there): complete, as its conditioning,
		// over the box a reader of the chunk's voxels needs (GatherWaterLevelsForChunkReader).
		ScatterManager->SetWaterGatherer([this](const FBox& ChunkBox)
		{
			return GatherWaterLevelsForChunkReader(ChunkBox);
		});
		// The cave entrances' store, so the voxels a chunk's extraction reads past its data carry the tunnels (null: none)
		ScatterManager->SetCaveEntrances(CaveEntrances);
		// The edit layers, so a heightmap chunk's extraction knows the voxel over its top layer, the chunk above's bottom
		// voxel with that chunk's edits applied (world modes review G26).
		ScatterManager->SetEditLayerSource([this](const FIntVector& ChunkCoord) -> const FChunkEditLayer*
		{
			return EditManager ? EditManager->GetEditLayer(ChunkCoord) : nullptr;
		});
		// A chunk handed off with every type out of range (it arrived at the window's front) is handed off again by the
		// scatter manager's distance pass once within the scatter horizon (world modes review G79), from its voxels as the
		// mesh submit hands them off.
		// A far-compressed chunk's snapshot is decoded on a worker first and the chunk asked for again on the next pass,
		// so the game thread never waits for the decode (G130: up to 8 decodes a pass, 5-10 ms frames on
		// SmoothTerrain_Island); the mesh submit's hand-off has its snapshot prefetched when the chunk is queued.
		ScatterManager->SetChunkHandOffRequester([this](const FIntVector& ChunkCoord) -> EVoxelScatterHandOff
		{
			FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
			if (!State || !State->Descriptor.HasVoxelDataAvailable()
				|| State->State == EChunkState::PendingUnload || State->State == EChunkState::Unloaded)
			{
				return EVoxelScatterHandOff::Gone;
			}
			if (State->Descriptor.IsCompact() && !(EditManager && EditManager->ChunkHasEdits(ChunkCoord)))
			{
				const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("scatter"));
				UE::Tasks::FTask Ready;
				GetVoxelSnapshot(ChunkCoord, *State, &Ready);
				if (Ready.IsValid())
				{
					return EVoxelScatterHandOff::Pending;
				}
			}
			HandOffChunkScatter(ChunkCoord, *State);
			return EVoxelScatterHandOff::HandedOff;
		});

		UE_LOG(LogVoxelStreaming, Log, TEXT("VoxelScatterManager created (Radius=%.0f)"),
			Configuration->ScatterRadius);
	}

	// Create water propagation system if the world has water: a sea now, or a lake or a river reach when one is added
	// (AddWaterBody, AddWaterBodySource: a world with the sea off and a lake floods a dig inside it too).
	EnsureWaterPropagation();

	bIsInitialized = true;

	// The hard boundary at the world's edge (WM-I5, D9), and the sea beyond it (WM-E1); a planet's sea surface (SP-E2)
	// and KillZ under it (SP-F5).
	RebuildWorldBoundary();
	RebuildFarOcean();
	RebuildFarField(CVarFarField.GetValueOnGameThread() != 0);
	RebuildPlanetOcean();
	ApplyPlanetKillZ();

	// Dump biome configuration for diagnostics
	if (Configuration->BiomeConfiguration)
	{
		Configuration->BiomeConfiguration->LogConfiguration();
	}

	UE_LOG(LogVoxelStreaming, Log, TEXT("ChunkManager initialized with config: VoxelSize=%.1f, ChunkSize=%d"),
		Configuration->VoxelSize, Configuration->ChunkSize);

	// The generated hydrology, before anything else registers: a hand-placed river meets a generated lake, and the POI
	// layer reads the generated bodies, only when the network is there first.
	StartHydrology();

	// The world has started and no generation request is built yet: whatever supplies terrain conditioning registers now
	// (the game's conditioner, the terrain line components), so the first chunks generate with it (G187).
	OnInitialized.Broadcast(*this);
}

void UVoxelChunkManager::HandleChunkEdited(const FIntVector& ChunkCoord, EEditSource Source, const FVector& EditCenter, float EditRadius)
{
	// The edit changed this chunk's LOGICAL voxel content, but it lives in the edit-manager
	// layer — the descriptor array is untouched, so nothing else advances ContentVersion.
	// Bump it before MarkChunkDirty so the seam registry restales against the NEW version and
	// the shared voxel-snapshot cache (seam jobs + async collision cooks key edit-merged
	// snapshots off ContentVersion) rebuilds instead of re-serving the pre-edit snapshot.
	if (FVoxelChunkState* EditedState = ChunkStates.Find(ChunkCoord))
	{
		EditedState->Descriptor.BumpContentVersion();
	}
	else
	{
		// Edit landed in an UNTRACKED chunk (e.g. building up into the all-air chunk above the
		// analytic streaming band). Force a streaming update so the edit-pinned load pass in
		// UpdateLoadDecisions picks it up this tick instead of waiting for viewer movement.
		bForceStreamingUpdate = true;
		// ... and a further viewer's ground window takes it in at once, where it is within its reach (G217).
		bGroundWindowsDirty = true;
	}

	// Mark the edited chunk dirty: it re-meshes and its seams restale (on its way to a mesh as well, G57).
	++MeshWorkStats.EditBroadcasts;
	const EChunkState EditedChunkState = GetChunkState(ChunkCoord);
	MeshWorkStats.EditedRemeshes += EditedChunkState == EChunkState::Loaded ? 1 : 0;
	MeshWorkStats.EditedOnTheWay += (EditedChunkState == EChunkState::PendingMeshing || EditedChunkState == EChunkState::Meshing) ? 1 : 0;
	MarkChunkDirty(ChunkCoord);
	if (CollisionManager)
	{
		CollisionManager->MarkChunkDirty(ChunkCoord);
	}
	if (ScatterManager)
	{
		// Handle scatter based on edit source
		if (Source == EEditSource::Player && EditRadius > 0.0f)
		{
			// Player edits: surgically remove scatter in the affected radius immediately, so it
			// disappears the same frame as the dig/build. Pad by half a VoxelSize so scatter on block
			// faces above/around the edit center is also cleared (block-face-snapped scatter sits at
			// the face center, 0.5*VoxelSize from the block center).
			//
			// A live player edit ONLY clears — it never re-extracts, so foliage never regrows or
			// reshuffles under the player while they edit. Correctness against the new terrain is
			// deferred to the chunk's next fresh generation (player leaves and returns / chunk reloads),
			// which reads edit-merged voxels at the scatter hand-off (see OnChunkMeshCompleted), so
			// regrown foliage lands on the edited surface instead of floating over holes.
			const float ScatterClearRadius = EditRadius + Configuration->VoxelSize * 0.6f;
			ScatterManager->ClearScatterInRadius(EditCenter, ScatterClearRadius);
		}
		else if (Source != EEditSource::Player)
		{
			// System / Editor edits (e.g. POI terraforming) re-extract the chunk so scatter matches the
			// new surface. RegenerateChunkScatter keeps the current instances rendered until the
			// re-extraction smoothly replaces them per type, so it adds no flash. The chunk's re-mesh
			// (MarkChunkDirty above) hands its edit-merged voxels to scatter.
			//
			// TODO(scatter-claims): a POI often wants foliage SUPPRESSED — either across its whole
			// claimed zone or just under a static-asset (building) footprint — rather than re-extracted.
			// Drive that from the claim covering the region once VoxelScatter consumes claims.
			ScatterManager->RegenerateChunkScatter(ChunkCoord);
			++EditScatterStats.Broadcasts;
			// The chunks whose extraction reads the voxels the edit changed here (G33), as far as the edit's bounds reach: on a
			// smooth heightmap the face neighbours whose facing layer it touched (G109), on a cubic one the chunk below, on a
			// planet the -X / -Y / -Z chunks (the six face neighbours missed a planet's edge and corner readers). Re-extracted
			// once each in the next tick (ProcessEditScatterReaders), so an edit across many chunks folds them.
			FIntVector EditMin, EditMax;
			const bool bBounds = EditManager->GetBroadcastEditBounds(EditMin, EditMax);
			TArray<FIntVector> Readers;
			ScatterManager->GetEditReaders(ChunkCoord, bBounds ? &EditMin : nullptr, bBounds ? &EditMax : nullptr, Readers);
			EditScatterReaderChunks.Append(Readers);
			EditScatterEditedChunks.Add(ChunkCoord);
		}
		// A zero-radius player edit has no sphere to clear. Undo broadcasts System (the restored voxels regenerate),
		// and redo the operation's own source, centre and radius (G60).
	}

	// Notify water propagation system of the edit. A network client floods nothing of its own: the server's flood is a
	// replicated operation and reaches it with the dig that let the water in (G273, D189).
	const UWorld* EditWorld = GetWorld();
	if (WaterPropagation && !(EditWorld && EditWorld->GetNetMode() == NM_Client))
	{
		WaterPropagation->OnChunkEdited(ChunkCoord, Source, EditCenter, EditRadius);
	}

	// The face neighbours re-cook their collision: a cook reads its 26 neighbours' voxels (G32). Their meshes read none of
	// the edited chunk's voxels (a chunk mesh is a function of its own; the boundary is in the edited chunk's seams,
	// restaled above), so they do not re-mesh (G56: re-meshing them was work for nothing since seam ownership). Their
	// scatter: a player edit's ClearScatterInRadius reaches every chunk within the edit radius; a system or editor edit
	// re-extracts the chunks whose extraction reads the edited voxels (G33, above).
	static const FIntVector NeighborOffsets[6] = {
		FIntVector(-1, 0, 0), FIntVector(1, 0, 0),
		FIntVector(0, -1, 0), FIntVector(0, 1, 0),
		FIntVector(0, 0, -1), FIntVector(0, 0, 1)
	};
	for (const FIntVector& Offset : NeighborOffsets)
	{
		const FIntVector NeighborCoord = ChunkCoord + Offset;
		if (CollisionManager && ChunkStates.Contains(NeighborCoord))
		{
			CollisionManager->MarkChunkDirty(NeighborCoord);
		}
	}

	// A collision cook reads the edge and corner neighbours' voxels too: re-cook those the edit reaches (G32).
	if (CollisionManager)
	{
		CollisionManager->MarkNeighborsDirtyForEdit(ChunkCoord, EditCenter, EditRadius);
	}
}

// ==================== Finding the manager ====================

namespace
{
	// The last manager Find returned (code review CR2): validated against the caller's world and the initialized
	// requirement on every hit, dropped by that manager's Shutdown.
	TWeakObjectPtr<UVoxelChunkManager> GLastFoundChunkManager;
}

FOnVoxelChunkManagerInitialized UVoxelChunkManager::OnInitialized;

UVoxelChunkManager* UVoxelChunkManager::Find(const UWorld* World, bool bRequireInitialized)
{
	if (!World)
	{
		return nullptr;
	}
	if (UVoxelChunkManager* Cached = GLastFoundChunkManager.Get())
	{
		if (Cached->GetWorld() == World && (!bRequireInitialized || Cached->IsInitialized()))
		{
			return Cached;
		}
	}
	GLastFoundChunkManager.Reset();
	for (TActorIterator<AActor> It(const_cast<UWorld*>(World)); It; ++It)
	{
		UVoxelChunkManager* Candidate = It->FindComponentByClass<UVoxelChunkManager>();
		if (Candidate && (!bRequireInitialized || Candidate->IsInitialized()))
		{
			GLastFoundChunkManager = Candidate;
			return Candidate;
		}
	}
	return nullptr;
}

TArray<UVoxelChunkManager*> UVoxelChunkManager::FindAll(const UWorld* World)
{
	TArray<UVoxelChunkManager*> Managers;
	if (!World)
	{
		return Managers;
	}
	for (TActorIterator<AActor> It(const_cast<UWorld*>(World)); It; ++It)
	{
		if (UVoxelChunkManager* Candidate = It->FindComponentByClass<UVoxelChunkManager>())
		{
			Managers.Add(Candidate);
		}
	}
	return Managers;
}

void UVoxelChunkManager::Shutdown()
{
	if (!bIsInitialized)
	{
		return;
	}
	if (GLastFoundChunkManager.Get() == this)
	{
		GLastFoundChunkManager.Reset();
	}

	// Clear water tile state
	WaterTiles.Reset();

	// Clear all chunks, water tiles, and seam meshes from renderer
	if (MeshRenderer)
	{
		MeshRenderer->ClearAllWaterTiles();
		MeshRenderer->ClearAllSeamMeshes();
		MeshRenderer->ClearAllChunks();
	}

	// Clear state
	ChunkStates.Empty();
	++ChunkStateVersion;
	NoteFarFieldChunksUnknown();
	BenchCounters.EverMeshed.Empty();
	LoadedChunkCoords.Empty();
	EditScatterReaderChunks.Empty();
	EditScatterEditedChunks.Empty();
	EditScatterStats = FEditScatterStats();
	MeshWorkStats = FMeshWorkStats();
	UniformSnapshotArrays.Empty();
	RecentlyEvictedSnapshots.Empty();
	FaceSlabsCache.Empty();
	UniformFaceSlabs.Empty();
	// Seam-ownership: drop all tracked seams/jobs alongside the chunk state they mirror, and
	// discard the async seam pipeline's transient state (in-flight results will no-op via the
	// weak manager pointer; late results drain harmlessly next session).
	if (SeamRegistry.IsValid())
	{
		SeamRegistry->Reset();
	}
	SeamJobsInFlight.Empty();
	VoxelSnapshotCache.Empty();
	SeamOwnerSlots.Empty();
	{
		FVoxelSeamTransitionHolds::FRelease Discarded; // the renderer is cleared above
		SeamHolds.ReleaseAll(Discarded);
	}
	SeamRedirtyAfterFlight.Empty();
	{
		FCompletedSeamMesh DiscardedSeamResult;
		while (CompletedSeamMeshQueue.Dequeue(DiscardedSeamResult)) {}
	}
	GenerationQueue.Empty();
	GenerationQueueSet.Empty();
	MeshingQueue.Empty();
	MeshingQueueSet.Empty();
	UnloadQueue.Empty();
	UnloadQueueSet.Empty();

	// The generation times' census and its columns' grounds belong to this world: a manager initialised again (the world
	// actor shuts down and initialises the same object) starts with none
	ResetGenerationTimeCensus();

	// Clear async generation state
	// Note: In-flight async tasks will safely no-op due to weak pointer check
	AsyncGenerationInProgress.Empty();
	{
		FAsyncGenerationResult DiscardedGenResult;
		while (CompletedGenerationQueue.Dequeue(DiscardedGenResult)) {}
	}
	{
		FFaceSummaryBuildResult DiscardedSummary;
		while (CompletedFaceSummaries.Dequeue(DiscardedSummary)) {}
		FaceSummaryBuildsInFlight.Empty();
	}

	// Clear async meshing state
	AsyncMeshingInProgress.Empty();
	PendingMeshQueue.Empty();
	{
		FAsyncMeshResult DiscardedMeshResult;
		while (CompletedMeshQueue.Dequeue(DiscardedMeshResult)) {}
	}

	// Far compression: encodes still running finish into the old queue, which is freed with the last
	// of them. The descriptors that carried their tickets are gone with ChunkStates.
	FarCompressResults = MakeShared<FFarCompressResultQueue, ESPMode::ThreadSafe>();
	FarCompressJobsInFlight = 0;

	// Reset streaming decision caching
	CachedViewerChunk = FIntVector(INT32_MAX, INT32_MAX, INT32_MAX);
	LastStreamingUpdatePosition = FVector(FLT_MAX, FLT_MAX, FLT_MAX);
	bForceStreamingUpdate = false;
	LODEvalSchedule.Reset();
	FurtherViewers.Reset();
	GroundLoadChunks.Reset();
	GroundKeepChunks.Reset();
	GroundWindowBuiltFor.Reset();
	GroundWindowBuiltFrame = 0;
	bGroundWindowsDirty = false;
	bFurtherViewersHandedOn = false;
	GroundChunksUnqueued = 0;
	GroundWindowRebuilds = 0;
	LastGroundWindowMs = 0.0f;

	// Clean up LOD strategy (we own it)
	if (LODStrategy)
	{
		delete LODStrategy;
		LODStrategy = nullptr;
	}

	// Chunk meshes, seam jobs, generations and collision cooks on workers hold raw pointers to the meshers and the noise
	// generator (G76, G104): wait for them before those go. Their results land in queues this Shutdown has emptied, or
	// no-op through the weak manager pointer.
	{
		const double WaitStart = FPlatformTime::Seconds();
		while (WorkerJobs->load() > 0 && FPlatformTime::Seconds() - WaitStart < 10.0)
		{
			FPlatformProcess::Sleep(0.001f);
		}
		const double Waited = FPlatformTime::Seconds() - WaitStart;
		if (WorkerJobs->load() > 0)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Shutdown: %d mesh, seam, generation, collision or cave entrance cell jobs still on workers after %.1f s; the meshers and the generator go regardless."), WorkerJobs->load(), Waited);
		}
		else if (Waited > 0.05)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("Shutdown: waited %.0f ms for the jobs on workers."), Waited * 1000.0);
		}
	}

	// The cave entrances' store goes with the world: a cell job still to come (only a test's held one) holds its own
	// reference and stores there; nothing here looks at it again
	CaveEntrances.Reset();
	CaveEntranceCellsInFlight.Reset();
	CaveEntranceStats.CellJobsInFlight = 0;

	// Shutdown and cleanup generation components
	if (Mesher)
	{
		Mesher->Shutdown();
		Mesher.Reset();
	}
	if (SeamMesher)
	{
		SeamMesher->Shutdown();
		SeamMesher.Reset();
	}

	// Drop any in-flight GPU readbacks before the generator's Shutdown (which flushes rendering commands
	// and frees the readback staging buffers). Clearing the map here only releases the tracking handles.
	PendingGPUReadbacks.Empty();
	GPUGeneratorPtr = nullptr;
	bUseGPUGenerationActive = false;

	if (NoiseGenerator)
	{
		NoiseGenerator->Shutdown();
		NoiseGenerator.Reset();
	}

	WorldMode.Reset();
	MaterialTable.Reset();
	WorldBoundary.Destroy();
	FarOcean.Destroy();
	DestroyFarField();
	PlanetOcean.Destroy();
	WaterBodyMeshes.Destroy();
	WaterBodiesToFinish.Reset();
	bWaterBodyMeshesGathered = false;
	bWaterBodyMeshesDirty = false;
	StopHydrology();

	// Clear pending mesh queue
	PendingMeshQueue.Empty();

	// Shutdown collision manager
	if (CollisionManager)
	{
		CollisionManager->Shutdown();
		CollisionManager = nullptr;
	}

	// Shutdown scatter manager
	if (ScatterManager)
	{
		ScatterManager->Shutdown();
		ScatterManager = nullptr;
	}

	// Shutdown water propagation (before edit manager since it depends on it)
	WaterPropagation = nullptr;
	WaterRepullQueue.Reset();
	WaterRepullSet.Reset();

	// Shutdown edit manager
	if (EditManager)
	{
		EditManager->Shutdown();
		EditManager = nullptr;
	}

	// Don't delete renderer - we don't own it
	MeshRenderer = nullptr;
	Configuration = nullptr;

	bIsInitialized = false;

	UE_LOG(LogVoxelStreaming, Log, TEXT("ChunkManager shutdown. Stats: Generated=%lld, Meshed=%lld, Unloaded=%lld"),
		TotalChunksGenerated, TotalChunksMeshed, TotalChunksUnloaded);
}

// ==================== Streaming Control ====================

void UVoxelChunkManager::SetStreamingEnabled(bool bEnabled)
{
	bStreamingEnabled = bEnabled;
	// A re-mesh begun while paused finishes in the streaming tick (its chunks are queued, in flight or pending, its seams dirty).
	PausedRemeshChunks.Reset();
	bPausedRemeshActive = false;
	bPausedSeamRebuild = false;

	if (bEnabled)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Chunk streaming enabled"));
	}
	else
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Chunk streaming disabled"));
	}
}

void UVoxelChunkManager::ForceStreamingUpdate()
{
	if (!bIsInitialized)
	{
		return;
	}

	// Set the force flag - TickComponent will handle the actual update
	// This ensures updates happen at the proper point in the frame sequence
	bForceStreamingUpdate = true;

	UE_LOG(LogVoxelStreaming, Log, TEXT("Force streaming update requested"));
}

// ==================== Chunk Requests ====================

void UVoxelChunkManager::MarkChunkDirty(const FIntVector& ChunkCoord)
{
	if (!bIsInitialized)
	{
		return;
	}

	if (FVoxelChunkState* State = ChunkStates.Find(ChunkCoord))
	{
		if (State->State == EChunkState::Loaded)
		{
			State->Descriptor.bIsDirty = true;

			// An explicit dirty (voxel edit / forced remesh) may have changed the
			// chunk's content — restale its incident seams. ContentVersion is bumped by the edit itself.
			if (SeamRegistry.IsValid())
			{
				SeamRegistry->UpdateChunkContent(ChunkCoord, State->Descriptor.ContentVersion);
			}

			// Add to meshing queue for remeshing with sorted insertion
			FChunkLODRequest Request;
			Request.ChunkCoord = ChunkCoord;
			Request.LODLevel = State->LODLevel;
			Request.Priority = 100.0f; // High priority for dirty chunks

			if (AddToMeshingQueue(Request, EVoxelRemeshReason::Dirty))
			{
				SetChunkState(ChunkCoord, EChunkState::PendingMeshing);
			}
		}
		else if (State->State == EChunkState::PendingMeshing || State->State == EChunkState::Meshing)
		{
			// On its way to a mesh (world modes review G57): its seams restale too, as a seam job reads the chunk's edit-merged
			// snapshot when it is dispatched. A queued mesh reads the edit layer when it is dispatched; a mesh on a worker was
			// built before this change, so the chunk re-meshes once it lands (OnChunkMeshingComplete).
			if (SeamRegistry.IsValid())
			{
				SeamRegistry->UpdateChunkContent(ChunkCoord, State->Descriptor.ContentVersion);
			}
			if (State->State == EChunkState::Meshing)
			{
				State->bRemeshAfterMeshing = true;
			}
		}
	}
}

int32 UVoxelChunkManager::RemeshAllLoadedChunks()
{
	if (!bIsInitialized)
	{
		return 0;
	}

	// MarkChunkDirty re-queues a Loaded chunk's interior, has a Meshing one re-mesh once its mesh lands, and restales
	// every seam each touches (the seam registry dirties them whatever the content version).
	const TArray<FIntVector> Loaded = LoadedChunkCoords.Array();
	for (const FIntVector& Coord : Loaded)
	{
		const EChunkState Before = GetChunkState(Coord);
		MarkChunkDirty(Coord);
		// G115: the paused tick launched none of these, so a re-mesh asked for with streaming paused (the scene held for an
		// A/B) changed nothing until the resume. They go to the paused tick's set; a chunk queued before (PendingMeshing,
		// usually a LOD change) does not, as its request is not an in-place one.
		if (!bStreamingEnabled && (Before == EChunkState::Loaded || Before == EChunkState::Meshing))
		{
			PausedRemeshChunks.Add(Coord);
		}
	}
	if (!bStreamingEnabled && Loaded.Num() > 0)
	{
		bPausedRemeshActive = true;
		bPausedSeamRebuild = true;
	}
	return Loaded.Num();
}

// ==================== Queries ====================

EChunkState UVoxelChunkManager::GetChunkState(const FIntVector& ChunkCoord) const
{
	if (const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord))
	{
		return State->State;
	}

	return EChunkState::Unloaded;
}

bool UVoxelChunkManager::IsChunkLoaded(const FIntVector& ChunkCoord) const
{
	return LoadedChunkCoords.Contains(ChunkCoord);
}

int32 UVoxelChunkManager::GetLoadedChunkCount() const
{
	return LoadedChunkCoords.Num();
}

void UVoxelChunkManager::GetLoadedChunks(TArray<FIntVector>& OutChunks) const
{
	OutChunks = LoadedChunkCoords.Array();
}

FIntVector UVoxelChunkManager::WorldToChunkCoord(const FVector& WorldPosition) const
{
	if (!Configuration)
	{
		return FIntVector::ZeroValue;
	}

	// Chunk keys are origin-relative: every chunk->world conversion in this class adds
	// Configuration->WorldOrigin, and GetGeneratedVoxelAt/UVoxelEditManager subtract it.
	// Skipping the subtraction here returned coords shifted by WorldOrigin/ChunkWorldSize
	// chunks on any world with a non-zero origin — callers keying HasCollision /
	// RequestCollision / MarkChunkDirty off this hit phantom chunks (~556 m off in the demo).
	const FVector RelativePos = WorldPosition - Configuration->WorldOrigin;
	return FVoxelCoordinates::WorldToChunk(RelativePos, Configuration->ChunkSize, Configuration->VoxelSize);
}

FVoxelData UVoxelChunkManager::GetGeneratedVoxelAt(const FVector& WorldPosition) const
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("point query"));
	if (!bIsInitialized || !Configuration)
	{
		return FVoxelData::Air();
	}

	const FVector RelativePos = WorldPosition - Configuration->WorldOrigin;
	const FIntVector ChunkCoord = FVoxelCoordinates::WorldToChunk(
		RelativePos, Configuration->ChunkSize, Configuration->VoxelSize);

	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || !State->Descriptor.HasVoxelDataAvailable())
	{
		return FVoxelData::Air();
	}

	const FIntVector LocalPos = FVoxelCoordinates::WorldToLocalVoxel(
		RelativePos, Configuration->ChunkSize, Configuration->VoxelSize);

	return State->Descriptor.GetVoxelResident(LocalPos);
}

namespace
{
	/**
	 * The chunk a run of edit-merged point reads resolved last: its state (null when it holds no voxel data) and its edit
	 * layer (null when it has no edits). A surface query reads a column of about 70 voxels in one or two chunks; with the
	 * chunk remembered each read costs no map lookup but the first in a chunk, where GetVoxelAt costs three (G73).
	 */
	struct FMergedVoxelReadCache
	{
		FIntVector Coord = FIntVector(TNumericLimits<int32>::Max());
		const FVoxelChunkState* State = nullptr;
		const FChunkEditLayer* Edits = nullptr;
	};

	/**
	 * One edit-merged voxel, as GetVoxelAt reads it: the chunk's voxel (lazily expanded) with the chunk's edit applied, air
	 * where no chunk holds data.
	 *
	 * @param ChunkStates   The chunk manager's chunks
	 * @param EditManager   Its edit manager (may be null)
	 * @param Config        Its configuration
	 * @param Cache         The last chunk resolved; reused while the reads stay in it
	 * @param WorldPosition The point read
	 * @return The voxel there
	 */
	FVoxelData ReadMergedVoxel(const TMap<FIntVector, FVoxelChunkState>& ChunkStates, const UVoxelEditManager* EditManager,
		const UVoxelWorldConfiguration& Config, FMergedVoxelReadCache& Cache, const FVector& WorldPosition)
	{
		const FVector RelativePos = WorldPosition - Config.WorldOrigin;
		const FIntVector ChunkCoord = FVoxelCoordinates::WorldToChunk(RelativePos, Config.ChunkSize, Config.VoxelSize);
		if (ChunkCoord != Cache.Coord)
		{
			Cache.Coord = ChunkCoord;
			const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
			Cache.State = State && State->Descriptor.HasVoxelDataAvailable() ? State : nullptr;
			const FChunkEditLayer* EditLayer = Cache.State && EditManager && EditManager->ChunkHasEdits(ChunkCoord)
				? EditManager->GetEditLayer(ChunkCoord) : nullptr;
			Cache.Edits = EditLayer && !EditLayer->IsEmpty() ? EditLayer : nullptr;
		}
		if (!Cache.State)
		{
			return FVoxelData::Air();
		}

		const FIntVector LocalPos = FVoxelCoordinates::WorldToLocalVoxel(RelativePos, Config.ChunkSize, Config.VoxelSize);
		FVoxelData Voxel = Cache.State->Descriptor.GetVoxelResident(LocalPos);

		// Apply the chunk's edit layer (same index convention as the descriptor / collision merge).
		if (Cache.Edits)
		{
			if (const FVoxelEdit* Edit = Cache.Edits->Edits.Find(Cache.State->Descriptor.GetVoxelIndex(LocalPos)))
			{
				Voxel = Edit->ApplyToProceduralData(Voxel);
			}
		}
		return Voxel;
	}
}

FVoxelData UVoxelChunkManager::GetVoxelAt(const FVector& WorldPosition) const
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("point query"));
	if (!bIsInitialized || !Configuration)
	{
		return FVoxelData::Air();
	}
	FMergedVoxelReadCache Cache;
	return ReadMergedVoxel(ChunkStates, EditManager, *Configuration, Cache, WorldPosition);
}

TSharedPtr<const TArray<FVoxelData>> UVoxelChunkManager::GetVoxelSnapshot(const FIntVector& ChunkCoord)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("snapshot"));
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!bIsInitialized || !State || !State->Descriptor.HasVoxelDataAvailable())
	{
		return nullptr;
	}
	return GetVoxelSnapshot(ChunkCoord, *State);
}

TSharedPtr<const TArray<FVoxelData>> UVoxelChunkManager::GetVoxelSnapshotNoWait(const FIntVector& ChunkCoord, UE::Tasks::FTask& OutReady)
{
	OutReady = UE::Tasks::FTask();
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("snapshot"));
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!bIsInitialized || !State || !State->Descriptor.HasVoxelDataAvailable())
	{
		return nullptr;
	}
	return GetVoxelSnapshot(ChunkCoord, *State, &OutReady);
}

bool UVoxelChunkManager::HasChunkVoxelData(const FIntVector& ChunkCoord) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	return State && State->Descriptor.HasVoxelDataAvailable();
}

int32 UVoxelChunkManager::GetChunkLODLevel(const FIntVector& ChunkCoord) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	return State ? State->LODLevel : INDEX_NONE;
}

bool UVoxelChunkManager::IsChunkFarCompressed(const FIntVector& ChunkCoord) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	return State && State->Descriptor.Residency == EVoxelDataResidency::Compressed;
}

bool UVoxelChunkManager::GetUniformVoxel(const FIntVector& ChunkCoord, FVoxelData& OutValue) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || State->Descriptor.Residency != EVoxelDataResidency::Uniform)
	{
		return false;
	}
	// Edits are kept beside the base voxels and merged into what readers get (GetVoxelSnapshot): an edited chunk is not
	// its uniform value.
	if (EditManager && EditManager->ChunkHasEdits(ChunkCoord))
	{
		return false;
	}
	OutValue = State->Descriptor.UniformValue;
	return true;
}

bool UVoxelChunkManager::IsChunkWaterSettled(const FIntVector& ChunkCoord) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	return State && State->bWaterSettled && State->Descriptor.HasVoxelDataAvailable();
}

bool UVoxelChunkManager::QueryEditMergedBlockSurface(double WorldX, double WorldY, float EstimateZ,
	float& OutHeight, FVector& OutNormal, float& OutSlopeDegrees, uint8& OutMaterialID, uint8& OutBiomeID) const
{
	const float VoxelSize = Configuration->VoxelSize;
	// The relief's ground can lie that far under or over the height: the window grows by the reach, as the smooth query's
	float ReliefBelow = 0.0f;
	float ReliefAbove = 0.0f;
	GetWorldMode()->GetReliefReach(ReliefBelow, ReliefAbove);
	const int32 Window = Configuration->ChunkSize + FMath::CeilToInt(FMath::Max(ReliefBelow, ReliefAbove) / VoxelSize);
	const FVector& Origin = Configuration->WorldOrigin;

	// The voxel trees' leaves are not ground: a canopy is walked under, so the surface under it is the ground's top.
	uint64 LeafMask[4] = { 0, 0, 0, 0 };
	if (Configuration->TreeMode != EVoxelTreeMode::HISM && Configuration->TreeDensity > 0.0f)
	{
		for (const FVoxelTreeTemplate& Template : Configuration->TreeTemplates)
		{
			LeafMask[Template.LeafMaterialID >> 6] |= uint64(1) << (Template.LeafMaterialID & 63);
		}
	}
	auto IsGround = [&LeafMask](const FVoxelData& Voxel)
	{
		return Voxel.IsSolid() && (LeafMask[Voxel.MaterialID >> 6] & (uint64(1) << (Voxel.MaterialID & 63))) == 0;
	};
	FMergedVoxelReadCache ReadCache;
	auto ReadVoxel = [this, &ReadCache](const FVector& P) { return ReadMergedVoxel(ChunkStates, EditManager, *Configuration, ReadCache, P); };

	// The block column containing (X, Y), read at its cells' centres so the position-to-voxel floor is unambiguous.
	const double CX = FVoxelBlockSurface::ColumnCorner(WorldX, Origin.X, VoxelSize) + 0.5 * VoxelSize;
	const double CY = FVoxelBlockSurface::ColumnCorner(WorldY, Origin.Y, VoxelSize) + 0.5 * VoxelSize;
	const int64 EstLayer = static_cast<int64>(FMath::FloorToDouble((static_cast<double>(EstimateZ) - Origin.Z) / VoxelSize));
	auto LayerCentre = [&Origin, VoxelSize](int64 Layer) { return Origin.Z + (static_cast<double>(Layer) + 0.5) * VoxelSize; };

	// Scan down from the top of the window (a chunk and the relief's reach, either way of the estimate) for the topmost
	// ground voxel with no ground above.
	bool bAboveGround = IsGround(ReadVoxel(FVector(CX, CY, LayerCentre(EstLayer + Window + 1))));
	int64 TopLayer = TNumericLimits<int64>::Lowest();
	FVoxelData TopVoxel;
	for (int64 Layer = EstLayer + Window; Layer >= EstLayer - Window; --Layer)
	{
		const FVoxelData Voxel = ReadVoxel(FVector(CX, CY, LayerCentre(Layer)));
		const bool bGround = IsGround(Voxel);
		if (bGround && !bAboveGround)
		{
			TopLayer = Layer;
			TopVoxel = Voxel;
			break;
		}
		bAboveGround = bGround;
	}
	if (TopLayer == TNumericLimits<int64>::Lowest())
	{
		return false;
	}

	OutHeight = static_cast<float>(FVoxelBlockSurface::LayerTop(TopLayer, Origin.Z, VoxelSize));
	OutMaterialID = TopVoxel.MaterialID;
	OutBiomeID = TopVoxel.BiomeID;

	// The terrain's slope from the edit-merged density gradient, sampled inside the top block (a block's own face is flat).
	auto Density = [&ReadVoxel](double X, double Y, double Z) -> float
	{
		return static_cast<float>(ReadVoxel(FVector(X, Y, Z)).Density);
	};
	const double Hz = LayerCentre(TopLayer);
	const float dX = Density(CX + VoxelSize, CY, Hz) - Density(CX - VoxelSize, CY, Hz);
	const float dY = Density(CX, CY + VoxelSize, Hz) - Density(CX, CY - VoxelSize, Hz);
	const float dZ = Density(CX, CY, Hz + VoxelSize) - Density(CX, CY, Hz - VoxelSize);
	OutNormal = FVector(-dX, -dY, -dZ).GetSafeNormal();
	if (OutNormal.IsNearlyZero())
	{
		OutNormal = FVector::UpVector;
	}
	else if (OutNormal.Z < 0.0f)
	{
		OutNormal = -OutNormal;
	}
	OutSlopeDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(OutNormal.Z), -1.0f, 1.0f)));
	return true;
}

bool UVoxelChunkManager::QueryEditMergedSurfacePoint(const FVector& WorldPos, FVoxelSurfaceSample& OutSample) const
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("surface query"));
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !Configuration || !WM)
	{
		return false;
	}

	if (WM->GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// Heightmap modes: the column at (X, Y) (the one edit-merged query, code review CR2, CM-21).
		const float VoxelSize = Configuration->VoxelSize;
		const int32 ChunkSize = Configuration->ChunkSize;
		if (VoxelSize <= 0.0f || ChunkSize <= 0)
		{
			return false;
		}

		// Estimate the surface Z from the generator, used only to locate the column window + the
		// near/far decision (whether the surface's chunk is loaded).
		const float EstZ = static_cast<float>(WM->GetSurfaceOnUpLine(FVector(WorldPos.X, WorldPos.Y, 0.0), Configuration->GetNoiseParams()).Position.Z);

		const FVector RelEst = FVector(WorldPos.X, WorldPos.Y, EstZ) - Configuration->WorldOrigin;
		const FIntVector EstChunk = FVoxelCoordinates::WorldToChunk(RelEst, ChunkSize, VoxelSize);
		if (!IsChunkLoaded(EstChunk))
		{
			return false; // far band — caller falls back to the generator
		}

		float Height = 0.0f;
		// A block world's surface is the block tops it draws, not the density isosurface under them (WM-C5).
		if (FVoxelBlockSurface::UsesBlockSurface(*Configuration))
		{
			if (!QueryEditMergedBlockSurface(WorldPos.X, WorldPos.Y, EstZ, Height, OutSample.Normal, OutSample.SlopeDegrees, OutSample.MaterialID, OutSample.BiomeID))
			{
				return false;
			}
		}
		else
		{
			// Vertical merged-voxel columns over a +/- one-chunk window around the estimate (covers dig-down / build-up that
			// shifts the surface off the analytic height), on the voxel grid: voxel g holds the density at
			// WorldOrigin + g * VoxelSize (where the generator samples it and the meshers place it), so each column is read
			// at its voxels' own sample points and the crossing lands where the mesh and the collision put it. A column read
			// from an off-grid Z or (X, Y) placed the surface up to a voxel above the mesh, more on a slope (G165). The
			// height at (X, Y) is the bilinear blend of the four grid columns around it, as the mesh between them is, and
			// the normal that blend's slope.
			// The relief's ground can lie that far under or over the height: the window grows by the reach, either way (the
			// larger of the two, which is the one under unless the world pulls the ground over the height steeper than 1)
			float ReliefBelow = 0.0f;
			float ReliefAbove = 0.0f;
			WM->GetReliefReach(ReliefBelow, ReliefAbove);
			const int32 Window = ChunkSize + FMath::CeilToInt(FMath::Max(ReliefBelow, ReliefAbove) / VoxelSize);
			const int32 Count = 2 * Window + 1;
			const FVector& Origin = Configuration->WorldOrigin;
			const double GridX = (WorldPos.X - Origin.X) / VoxelSize;
			const double GridY = (WorldPos.Y - Origin.Y) / VoxelSize;
			const int64 CellX = FMath::FloorToInt64(GridX);
			const int64 CellY = FMath::FloorToInt64(GridY);
			const double FracX = GridX - static_cast<double>(CellX);
			const double FracY = GridY - static_cast<double>(CellY);
			const int64 BaseK = FMath::FloorToInt64((static_cast<double>(EstZ) - Origin.Z) / VoxelSize) - Window;
			const float BaseZ = static_cast<float>(Origin.Z + static_cast<double>(BaseK) * VoxelSize);

			FMergedVoxelReadCache ReadCache;
			auto ReadVoxel = [this, &ReadCache](const FVector& P) { return ReadMergedVoxel(ChunkStates, EditManager, *Configuration, ReadCache, P); };
			TArray<FVoxelData> Column;
			Column.SetNumUninitialized(Count);
			// The top crossing of one grid column over the window's voxels [First, First + Num). Each voxel is read at its
			// cell's centre, so the cell lookup lands on that voxel whatever the rounding. Its top voxel is air when it
			// returns true with bTopIsAir.
			auto ExtractColumn = [&](int32 Corner, int32 First, int32 Num, float& OutHeight, uint8& OutMaterial, uint8& OutBiome, bool& bTopIsAir) -> bool
			{
				const double CX = Origin.X + (static_cast<double>(CellX + (Corner & 1)) + 0.5) * VoxelSize;
				const double CY = Origin.Y + (static_cast<double>(CellY + (Corner >> 1)) + 0.5) * VoxelSize;
				Column.SetNum(Num, EAllowShrinking::No);
				for (int32 i = 0; i < Num; ++i)
				{
					Column[i] = ReadVoxel(FVector(CX, CY, Origin.Z + (static_cast<double>(BaseK + First + i) + 0.5) * VoxelSize));
				}
				bTopIsAir = Column[Num - 1].IsAir();
				return FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Column, BaseZ + First * VoxelSize, VoxelSize, OutHeight, OutMaterial, OutBiome);
			};

			double Weights[4];
			int32 Nearest = 0;
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				Weights[Corner] = ((Corner & 1) ? FracX : 1.0 - FracX) * ((Corner >> 1) ? FracY : 1.0 - FracY);
				Nearest = Weights[Corner] > Weights[Nearest] ? Corner : Nearest;
			}

			// The nearest column over the whole window; the other three only a few voxels about its crossing (a column a
			// voxel away is within that unless the ground is a wall), over the whole window when their top crossing is not
			// in that short window. The full window for each cost a cold path search three times as much.
			constexpr int32 NeighbourReach = 4;
			double HeightSum = 0.0;
			double WeightSum = 0.0;
			double BestWeight = 0.0;
			double ColumnHeights[4] = {};
			int32 Found = 0;
			int32 NearestCrossing = INDEX_NONE;
			for (int32 Step = 0; Step < 4; ++Step)
			{
				const int32 Corner = (Nearest + Step) % 4;
				float ColumnHeight = 0.0f;
				uint8 ColumnMaterial = 0, ColumnBiome = 0;
				bool bTopIsAir = false;
				bool bHit = false;
				if (NearestCrossing != INDEX_NONE)
				{
					const int32 First = FMath::Max(0, NearestCrossing - NeighbourReach);
					const int32 Last = FMath::Min(Count - 1, NearestCrossing + NeighbourReach + 1);
					bHit = ExtractColumn(Corner, First, Last - First + 1, ColumnHeight, ColumnMaterial, ColumnBiome, bTopIsAir) && bTopIsAir;
				}
				if (!bHit)
				{
					bHit = ExtractColumn(Corner, 0, Count, ColumnHeight, ColumnMaterial, ColumnBiome, bTopIsAir);
				}
				if (!bHit)
				{
					continue; // no surface in this column's window: the others carry the height
				}
				if (Corner == Nearest)
				{
					NearestCrossing = FMath::Clamp(FMath::FloorToInt32((ColumnHeight - BaseZ) / VoxelSize), 0, Count - 1);
				}
				if (Weights[Corner] > BestWeight)
				{
					// The nearest column with a surface names the material and the biome.
					BestWeight = Weights[Corner];
					OutSample.MaterialID = ColumnMaterial;
					OutSample.BiomeID = ColumnBiome;
				}
				ColumnHeights[Corner] = ColumnHeight;
				++Found;
				HeightSum += Weights[Corner] * ColumnHeight;
				WeightSum += Weights[Corner];
			}
			if (WeightSum <= 0.0)
			{
				return false;
			}
			Height = static_cast<float>(HeightSum / WeightSum);

			if (Found == 4)
			{
				// The normal of the blended height: its slope over the cell, the mesh's own between the four columns.
				const double SlopeX = ((1.0 - FracY) * (ColumnHeights[1] - ColumnHeights[0]) + FracY * (ColumnHeights[3] - ColumnHeights[2])) / VoxelSize;
				const double SlopeY = ((1.0 - FracX) * (ColumnHeights[2] - ColumnHeights[0]) + FracX * (ColumnHeights[3] - ColumnHeights[1])) / VoxelSize;
				OutSample.Normal = FVector(-SlopeX, -SlopeY, 1.0).GetSafeNormal();
			}
			else
			{
				// A column without a surface in the window (the loaded area's edge, a hole): the edit-merged density
				// gradient, central differences at the surface.
				auto Density = [&ReadVoxel](double X, double Y, double Z) -> float
				{
					return static_cast<float>(ReadVoxel(FVector(X, Y, Z)).Density);
				};
				const float Step = VoxelSize;
				const float Hz = Height;
				const float dX = Density(WorldPos.X + Step, WorldPos.Y, Hz) - Density(WorldPos.X - Step, WorldPos.Y, Hz);
				const float dY = Density(WorldPos.X, WorldPos.Y + Step, Hz) - Density(WorldPos.X, WorldPos.Y - Step, Hz);
				const float dZ = Density(WorldPos.X, WorldPos.Y, Hz + Step) - Density(WorldPos.X, WorldPos.Y, Hz - Step);

				// Density increases into the solid; the outward surface normal is the negated gradient.
				OutSample.Normal = FVector(-dX, -dY, -dZ).GetSafeNormal();
				if (OutSample.Normal.IsNearlyZero())
				{
					OutSample.Normal = FVector::UpVector;
				}
				else if (OutSample.Normal.Z < 0.0f)
				{
					OutSample.Normal = -OutSample.Normal; // keep it up-facing for a top surface
				}
			}

			OutSample.SlopeDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(static_cast<float>(OutSample.Normal.Z), -1.0f, 1.0f)));
		}
		OutSample.Position = FVector(WorldPos.X, WorldPos.Y, Height);
		OutSample.Up = FVector::UpVector;
		OutSample.Altitude = WM->GetAltitude(OutSample.Position);
		return true;
	}

	const float VoxelSize = Configuration->VoxelSize;
	const int32 ChunkSize = Configuration->ChunkSize;
	if (VoxelSize <= 0.0f || ChunkSize <= 0)
	{
		return false;
	}

	// The generated surface along the direction (the analytic one with the conditioning zones there, SP-B10) locates the
	// line and makes the near/far decision, as the analytic height does for the column.
	const FVector& Origin = Configuration->WorldOrigin;
	const FVector EstimatePosition = GetGeneratedSurfacePoint(WorldPos);
	const FVector Up = WM->GetUpVector(EstimatePosition);
	if (!IsChunkLoaded(FVoxelCoordinates::WorldToChunk(EstimatePosition - Origin, ChunkSize, VoxelSize)))
	{
		return false;
	}

	// A digital line of edit-merged voxels along local up through the estimate's voxel, one chunk either side (covers
	// dig-down / build-up). Voxel I's density sample sits at Origin + I * VoxelSize; read it from inside its cell.
	const FVector RelVoxel = (EstimatePosition - Origin) / VoxelSize;
	const FIntVector Start(FMath::FloorToInt32(RelVoxel.X), FMath::FloorToInt32(RelVoxel.Y), FMath::FloorToInt32(RelVoxel.Z));
	const FVoxelDigitalLine Line = FVoxelDigitalLine::Make(Up);
	const int32 Window = ChunkSize;
	const int32 Count = 2 * Window + 1;
	FMergedVoxelReadCache ReadCache;
	TArray<FIntVector, TInlineAllocator<160>> Indices;
	TArray<FVoxelData, TInlineAllocator<160>> Voxels;
	Indices.SetNumUninitialized(Count);
	Voxels.SetNumUninitialized(Count);
	for (int32 i = 0; i < Count; ++i)
	{
		Indices[i] = Line.Step(Start, i - Window);
		Voxels[i] = ReadMergedVoxel(ChunkStates, EditManager, *Configuration, ReadCache, Origin + (FVector(Indices[i]) + FVector(0.5)) * VoxelSize);
	}

	// Coarse, from the top down: the highest solid voxel with air above it along the line (ExtractSurfaceFromColumn's
	// rule), one voxel read per step.
	int32 Found = INDEX_NONE;
	for (int32 i = Count - 2; i >= 0; --i)
	{
		if (Voxels[i].IsSolid() && Voxels[i + 1].IsAir())
		{
			Found = i;
			break;
		}
	}
	if (Found == INDEX_NONE)
	{
		return false;
	}

	// Fine: the trilinear edit-merged density on the true up-line through the queried direction, around the coarse
	// crossing. The digital line strays up to a voxel sideways, which on a slope moves the crossing; the up-line does not.
	auto VoxelDensity = [this, &ReadCache, &Origin, VoxelSize](const FIntVector& I) -> float
	{
		return static_cast<float>(ReadMergedVoxel(ChunkStates, EditManager, *Configuration, ReadCache, Origin + (FVector(I) + FVector(0.5)) * VoxelSize).Density);
	};
	auto Trilinear = [&VoxelDensity, &Origin, VoxelSize](const FVector& P) -> float
	{
		const FVector F = (P - Origin) / VoxelSize;
		const FIntVector I0(FMath::FloorToInt32(F.X), FMath::FloorToInt32(F.Y), FMath::FloorToInt32(F.Z));
		const FVector T = F - FVector(I0);
		float Result = 0.0f;
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FIntVector O(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1);
			const double W = (O.X ? T.X : 1.0 - T.X) * (O.Y ? T.Y : 1.0 - T.Y) * (O.Z ? T.Z : 1.0 - T.Z);
			Result += static_cast<float>(W) * VoxelDensity(I0 + O);
		}
		return Result;
	};
	const float Iso = static_cast<float>(VOXEL_SURFACE_THRESHOLD);
	const double TopT = FVector::DotProduct(Origin + FVector(Indices[Found + 1]) * VoxelSize - EstimatePosition, Up) + 1.5 * VoxelSize;
	const double BottomT = FVector::DotProduct(Origin + FVector(Indices[Found]) * VoxelSize - EstimatePosition, Up) - 1.5 * VoxelSize;
	const double Step = 0.25 * VoxelSize;
	double HitT = TNumericLimits<double>::Max();
	float AboveDensity = Trilinear(EstimatePosition + Up * TopT);
	for (double T = TopT - Step; T >= BottomT && AboveDensity < Iso; T -= Step)
	{
		const float Density = Trilinear(EstimatePosition + Up * T);
		if (Density >= Iso)
		{
			HitT = T + Step * (Density - Iso) / FMath::Max(Density - AboveDensity, KINDA_SMALL_NUMBER);
			break;
		}
		AboveDensity = Density;
	}
	if (HitT == TNumericLimits<double>::Max())
	{
		// The fine walk found no crossing (an edge case of the bracket): keep the coarse crossing, put on the up-line.
		const float D0 = static_cast<float>(Voxels[Found].Density);
		const float D1 = static_cast<float>(Voxels[Found + 1].Density);
		const float Denom = D1 - D0;
		const float T = FMath::Abs(Denom) > KINDA_SMALL_NUMBER ? FMath::Clamp((Iso - D0) / Denom, 0.0f, 1.0f) : 0.5f;
		const FVector Crossing = Origin + FMath::Lerp(FVector(Indices[Found]), FVector(Indices[Found + 1]), static_cast<double>(T)) * VoxelSize;
		HitT = FVector::DotProduct(Crossing - EstimatePosition, Up);
	}

	OutSample.Position = EstimatePosition + Up * HitT;
	OutSample.Up = Up;
	OutSample.MaterialID = Voxels[Found].MaterialID;
	OutSample.BiomeID = Voxels[Found].BiomeID;

	// The normal from the trilinear edit-merged density gradient at the surface (central differences half a voxel either
	// side on the world axes), turned toward local up for a top surface.
	const FVector& P = OutSample.Position;
	const double H = 0.5 * VoxelSize;
	const FVector Gradient(
		Trilinear(P + FVector(H, 0.0, 0.0)) - Trilinear(P - FVector(H, 0.0, 0.0)),
		Trilinear(P + FVector(0.0, H, 0.0)) - Trilinear(P - FVector(0.0, H, 0.0)),
		Trilinear(P + FVector(0.0, 0.0, H)) - Trilinear(P - FVector(0.0, 0.0, H)));
	OutSample.Normal = (-Gradient).GetSafeNormal();
	if (OutSample.Normal.IsNearlyZero())
	{
		OutSample.Normal = Up;
	}
	else if (FVector::DotProduct(OutSample.Normal, Up) < 0.0)
	{
		OutSample.Normal = -OutSample.Normal;
	}
	OutSample.SlopeDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(OutSample.Normal, Up), -1.0, 1.0)));
	OutSample.Altitude = WM->GetAltitude(OutSample.Position);
	return true;
}

FVector UVoxelChunkManager::GetChunkLocalUp(const FIntVector& ChunkCoord) const
{
	if (!WorldMode || !Configuration || Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return FVector::UpVector;
	}
	const double ChunkWorldSize = static_cast<double>(Configuration->ChunkSize) * Configuration->VoxelSize;
	return WorldMode->GetUpVector(Configuration->WorldOrigin + (FVector(ChunkCoord) + FVector(0.5)) * ChunkWorldSize);
}

bool UVoxelChunkManager::HasGeneratedRelief() const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	// The world mode carries the relief on a plane or an island, block worlds included (D435)
	if (!bIsInitialized || !WM || !Configuration || !WM->GetRelief3D())
	{
		return false;
	}
#if !UE_BUILD_SHIPPING
	// The measurement switch: the readers answer with the height, for a before-and-after in one editor
	if (CVarReliefReadersOnHeight.GetValueOnAnyThread() != 0)
	{
		return false;
	}
#endif
	return true;
}

FVector UVoxelChunkManager::GetGeneratedSurfacePoint(const FVector& WorldPos) const
{
	// On a world with the relief the generated ground's surface is the relief's top (D223), on blocks the made top (D435);
	// elsewhere the height, bit for bit
	if (HasGeneratedRelief())
	{
		return FVector(WorldPos.X, WorldPos.Y, GetGeneratedReliefTop(WorldPos.X, WorldPos.Y).Z);
	}
	return GetGeneratedHeightPoint(WorldPos);
}

FVoxelReliefTop UVoxelChunkManager::GetGeneratedReliefTop(double WorldX, double WorldY) const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!HasGeneratedRelief())
	{
		// The height's form: the generated height, amplitude 0 and the height's normal
		FVoxelReliefTop Top;
		const FVector HeightPoint = GetGeneratedHeightPoint(FVector(WorldX, WorldY, 0.0));
		Top.Z = static_cast<float>(HeightPoint.Z);
		Top.Height = Top.Z;
		if (!bIsInitialized || !WM || !Configuration)
		{
			return Top;
		}
		if (WM->GetWorldModeType() == EWorldMode::SphericalPlanet)
		{
			Top.Normal = FVector3f(WM->GetUpVector(HeightPoint));
		}
		else if (!FVoxelBlockSurface::UsesBlockSurface(*Configuration))
		{
			// Central differences of the generated heights one voxel either way, as the relief's top takes them where its
			// amplitude is 0; a block world's top face is level and keeps the up
			const double Step = Configuration->VoxelSize;
			const float DHDX = (GetGeneratedColumnHeight(WorldX + Step, WorldY) - GetGeneratedColumnHeight(WorldX - Step, WorldY)) / static_cast<float>(2.0 * Step);
			const float DHDY = (GetGeneratedColumnHeight(WorldX, WorldY + Step) - GetGeneratedColumnHeight(WorldX, WorldY - Step)) / static_cast<float>(2.0 * Step);
			Top.Normal = FVector3f(-DHDX, -DHDY, 1.0f).GetSafeNormal();
		}
		return Top;
	}

	// The conditioning over the column and the columns one voxel either way: the slope weight and the height's normal read
	// the generated heights there, and a zone or a line that reaches a neighbour column but not this one shapes them in the
	// chunk. The water bodies within the relief's water margin of the column, as a reader of a chunk's voxels gathers them:
	// a narrower gather gives the column an amplitude its chunk does not have. A block world's column is read at its corner,
	// where its chunk samples it, so both are gathered there.
	const bool bBlocks = FVoxelBlockSurface::UsesBlockSurface(*Configuration);
	const FVector& Origin = Configuration->WorldOrigin;
	const FVector2D Column = bBlocks
		? FVector2D(FVoxelBlockSurface::ColumnCorner(WorldX, Origin.X, Configuration->VoxelSize),
			FVoxelBlockSurface::ColumnCorner(WorldY, Origin.Y, Configuration->VoxelSize))
		: FVector2D(WorldX, WorldY);
	FVoxelConditioning Conditioning;
	if (!ConditioningSources.IsEmpty())
	{
		const FVector2D Reach(Configuration->VoxelSize, Configuration->VoxelSize);
		GatherConditioningForRegion(FBox2D(Column - Reach, Column + Reach), EVoxelConditioningGather::Complete, Conditioning);
	}
	const FVector Point(Column, 0.0);
	const FVoxelWaterLevels Water = GatherWaterLevelsForChunkReader(FBox(Point, Point));
	if (bBlocks)
	{
		// The position, not its corner: a corner found again from itself can round to the column beside it. Without the
		// relief's normal, which costs the column four more heights: a block's top face is level, the normal is the up
		FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefBlockTopNoNormal(*WM, WorldX, WorldY, Configuration->VoxelSize, Configuration->GetNoiseParams(),
			!Conditioning.IsEmpty() ? &Conditioning : nullptr, Water, Origin.X, Origin.Y, Origin.Z);
		Top.Normal = FVector3f::UpVector;
		return Top;
	}
	// The voxel grid's Z origin is the configuration's, the chunks' own: the top lies in the grid cell their voxels cross in
	return FVoxelSurfaceQuery::GetReliefTop(*WM, WorldX, WorldY, Configuration->VoxelSize, Configuration->GetNoiseParams(),
		!Conditioning.IsEmpty() ? &Conditioning : nullptr, Water, Origin.Z);
}

bool UVoxelChunkManager::IsUnderGeneratedGround(const FVector& WorldPos) const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !WM || !Configuration)
	{
		return false;
	}
	const float VoxelSize = Configuration->VoxelSize;
	FVector At = WorldPos;
	if (FVoxelBlockSurface::UsesBlockSurface(*Configuration))
	{
		// A block world: a point anywhere in a block is in the voxel at the block's lower corner on the grid
		const FVector& Origin = Configuration->WorldOrigin;
		At = FVector(FVoxelBlockSurface::ColumnCorner(WorldPos.X, Origin.X, VoxelSize), FVoxelBlockSurface::ColumnCorner(WorldPos.Y, Origin.Y, VoxelSize),
			FVoxelBlockSurface::ColumnCorner(WorldPos.Z, Origin.Z, VoxelSize));
	}
	// The conditioning and the water there, as a reader of a chunk's voxels gathers them
	FVoxelConditioning Conditioning;
	if (!ConditioningSources.IsEmpty())
	{
		if (WM->GetWorldModeType() == EWorldMode::SphericalPlanet)
		{
			const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*WM);
			GatherConditioningOnSphere(FSphericalPlanetWorldMode::GetDirectionFromCenter(At, Planet.GetPlanetParams().PlanetCenter), 0.0,
				EVoxelConditioningGather::Complete, Conditioning);
		}
		else
		{
			// The column and the columns one voxel either way: the voxel's steep-face divisor and the relief's slope weight
			// read the generated heights there, which a zone or a line reaching only a neighbour column shapes in the chunk
			const FVector2D Reach(VoxelSize, VoxelSize);
			GatherConditioningForRegion(FBox2D(FVector2D(At.X, At.Y) - Reach, FVector2D(At.X, At.Y) + Reach), EVoxelConditioningGather::Complete, Conditioning);
		}
	}
	const FVoxelWaterLevels Water = GatherWaterLevelsForChunkReader(FBox(At, At));
	const UVoxelCaveConfiguration* Caves = Configuration->bEnableCaves ? Configuration->CaveConfiguration.Get() : nullptr;
	// The cave entrances' tubes where their cells are stored (a reader computes no cell; null without entrances)
	const FVoxelData Voxel = FVoxelSurfaceQuery::GenerateVoxelAt(*WM, At, VoxelSize, Configuration->GetNoiseParams(),
		!Conditioning.IsEmpty() ? &Conditioning : nullptr, Caves, Water, Configuration->bEnableBiomes, -1, nullptr, 0.0f, CaveEntrances.Get());
	return Voxel.IsSolid();
}

FVector UVoxelChunkManager::GetGeneratedHeightPoint(const FVector& WorldPos) const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !WM || !Configuration)
	{
		return WorldPos;
	}
	if (WM->GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// A block world (WM-C5, KC6): the top of the topmost block the generator makes in the block column containing (X, Y),
		// from the height sampled where the generator samples it, the column's lower corner.
		if (FVoxelBlockSurface::UsesBlockSurface(*Configuration))
		{
			const FVector& Origin = Configuration->WorldOrigin;
			const float VoxelSize = Configuration->VoxelSize;
			const float ColumnHeight = GetGeneratedColumnHeight(
				FVoxelBlockSurface::ColumnCorner(WorldPos.X, Origin.X, VoxelSize), FVoxelBlockSurface::ColumnCorner(WorldPos.Y, Origin.Y, VoxelSize));
			return FVector(WorldPos.X, WorldPos.Y, static_cast<float>(FVoxelBlockSurface::BlockTopForHeight(ColumnHeight, Origin.Z, VoxelSize)));
		}
		return FVector(WorldPos.X, WorldPos.Y, GetGeneratedColumnHeight(WorldPos.X, WorldPos.Y));
	}
	// A planet: the natural surface along the direction, with the planet conditioning there (SP-B10).
	if (!ConditioningSources.IsEmpty())
	{
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*WM);
		const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
		const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Params.PlanetCenter);
		FVoxelConditioning Conditioning;
		GatherConditioningOnSphere(Direction, 0.0, EVoxelConditioningGather::Complete, Conditioning);
		if (!Conditioning.IsEmpty())
		{
			return Params.PlanetCenter + Direction * (Params.PlanetRadius + Planet.GetConditionedTerrainAltitude(Direction, Configuration->GetNoiseParams(), Conditioning));
		}
	}
	return WM->GetSurfacePoint(WorldPos, Configuration->GetNoiseParams()).Position;
}

UVoxelMaterialAtlas* UVoxelChunkManager::GetMaterialAtlas() const
{
	return MeshRenderer ? MeshRenderer->GetMaterialAtlas() : nullptr;
}

const FVoxelMaterialTable& UVoxelChunkManager::GetMaterialTable() const
{
	return MaterialTable.IsValid() ? *MaterialTable : FVoxelMaterialTable::Defaults();
}

// ==================== Internal Update Methods ====================

FLODQueryContext UVoxelChunkManager::BuildQueryContext() const
{
	FLODQueryContext Context;
	bool bFoundViewer = false;
	FString ViewerSource = TEXT("None");

	// Benchmark override: drive streaming from a fixed, script-controlled position so a run is
	// reproducible (and identical in headless and PIE). Bypasses the camera/viewport entirely.
	if (bBenchmarkViewActive)
	{
		Context.ViewerPosition = BenchmarkViewPosition;
		Context.ViewerForward = FVector::ForwardVector;
		Context.FieldOfView = 90.0f;
		if (Configuration)
		{
			Context.WorldOrigin = Configuration->WorldOrigin;
			Context.WorldMode = Configuration->WorldMode;
			Context.MaxChunksToUnloadPerFrame = Configuration->MaxChunksToUnloadPerFrame;
		}
		Context.bFarFieldActive = FarField.IsValid();
		return Context;
	}

	// Get viewer state from player controller
	if (UWorld* World = GetWorld())
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			FVector Location;
			FRotator Rotation;
			PC->GetPlayerViewPoint(Location, Rotation);
			ViewerSource = TEXT("GetPlayerViewPoint");

			// Check if we got a valid position (not at origin when player is elsewhere)
			if (PC->GetPawn())
			{
				// Use pawn location if available - more reliable than GetPlayerViewPoint in some cases
				Location = PC->GetPawn()->GetActorLocation();
				Rotation = PC->GetControlRotation();
				ViewerSource = TEXT("Pawn");
			}

			Context.ViewerPosition = Location;
			Context.ViewerForward = Rotation.Vector();
			bFoundViewer = true;

			if (PC->PlayerCameraManager)
			{
				Context.FieldOfView = PC->PlayerCameraManager->GetFOVAngle();
				// Camera manager has most accurate view location
				Context.ViewerPosition = PC->PlayerCameraManager->GetCameraLocation();
				Context.ViewerForward = PC->PlayerCameraManager->GetCameraRotation().Vector();
				ViewerSource = TEXT("CameraManager");
			}
		}

		// A game world with no player yet (a dedicated server before its first player joins, a test world) streams around
		// where its players will spawn: on a planet the configuration's spawn point over the datum (the generated ground
		// there would be a surface query each tick), in the heightmap modes the origin, as GetSpawnPosition. Not the
		// editor's camera, which stood wherever it was left: a quarter of the planet away on PlanetTest (G224).
		if (!bFoundViewer && World->IsGameWorld() && Configuration)
		{
			const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
			Context.ViewerPosition = bPlanet ? Configuration->GetPlanetSpawnPosition() : Configuration->WorldOrigin;
			Context.ViewerForward = FVector::ForwardVector;
			bFoundViewer = true;
			ViewerSource = TEXT("SpawnPosition");
		}

#if WITH_EDITOR
		// The editor's own world (the preview) streams around the level viewport's camera.
		if (!bFoundViewer)
		{
			if (GEditor)
			{
				for (FLevelEditorViewportClient* ViewportClient : GEditor->GetLevelViewportClients())
				{
					if (ViewportClient && ViewportClient->IsPerspective())
					{
						Context.ViewerPosition = ViewportClient->GetViewLocation();
						Context.ViewerForward = ViewportClient->GetViewRotation().Vector();
						Context.FieldOfView = ViewportClient->ViewFOV;
						bFoundViewer = true;
						ViewerSource = TEXT("EditorViewport");
						break;
					}
				}
			}
		}
#endif
	}

	// Fallback: If no viewer found, use the owning actor's location
	if (!bFoundViewer)
	{
		if (AActor* Owner = GetOwner())
		{
			Context.ViewerPosition = Owner->GetActorLocation();
			Context.ViewerForward = Owner->GetActorForwardVector();
			ViewerSource = TEXT("OwnerActor");
			bFoundViewer = true;
		}
	}

	// Debug: Log viewer source and position periodically
	static int32 ContextDebugCounter = 0;
	if (++ContextDebugCounter % 180 == 0)  // Every 3 seconds at 60fps
	{
		UE_LOG(LogVoxelStreaming, Verbose, TEXT("BuildQueryContext: Source=%s, Pos=(%.0f, %.0f, %.0f), Found=%s"),
			*ViewerSource, Context.ViewerPosition.X, Context.ViewerPosition.Y, Context.ViewerPosition.Z,
			bFoundViewer ? TEXT("Yes") : TEXT("No"));
	}

	// Configuration values
	if (Configuration)
	{
		Context.WorldOrigin = Configuration->WorldOrigin;
		Context.WorldMode = Configuration->WorldMode;
		Context.MaxChunksToUnloadPerFrame = Configuration->MaxChunksToUnloadPerFrame;
	}
	// The cut-over applies only with a far field (WM-MP2, D38; every mode since G78).
	Context.bFarFieldActive = FarField.IsValid();

	return Context;
}

FLODQueryContext UVoxelChunkManager::BuildStreamingContext() const
{
	FLODQueryContext Context = BuildQueryContext();
	// Under the camera by this tick's lead, along the local down the prefetch found there (WM-MP3: every world mode).
	ViewerPolicy.ApplyLead(Context);
	return Context;
}

// ==================== Further viewers and their ground windows (G217) ====================

void UVoxelChunkManager::SetFurtherViewerOverride(bool bActive, const TArray<FVector>& Positions)
{
	bFurtherViewerOverride = bActive;
	FurtherViewerOverride = bActive ? Positions : TArray<FVector>();
}

void UVoxelChunkManager::GatherFurtherViewers(TArray<FVoxelFurtherViewer>& OutViewers) const
{
	OutViewers.Reset();
	if (CVarStreamGroundWindows.GetValueOnGameThread() == 0)
	{
		return;
	}
	if (bFurtherViewerOverride)
	{
		for (const FVector& Position : FurtherViewerOverride)
		{
			OutViewers.Add({ Position, FVector::ZeroVector });
		}
		return;
	}
	// A fixed view (the bench's, a test's) reads no player: its run is the same with players in the world or without.
	const UWorld* World = GetWorld();
	if (bBenchmarkViewActive || !World)
	{
		return;
	}
	// Every player's pawn but the first player's, whose camera the streaming follows (BuildQueryContext) and whose pawn
	// the collision shell centres on. A player with no pawn (not spawned yet, dead and not respawned) is no viewer. A
	// client's world and a standalone game's hold their own player alone.
	const APlayerController* First = World->GetFirstPlayerController();
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (!PC || PC == First)
		{
			continue;
		}
		if (const APawn* Pawn = PC->GetPawn())
		{
			OutViewers.Add({ Pawn->GetActorLocation(), Pawn->GetVelocity() });
		}
	}
}

float UVoxelChunkManager::GetNearestViewerDistance(const FVector& Point, float StreamingViewerDistance) const
{
	float Distance = StreamingViewerDistance;
	for (const FVoxelFurtherViewer& Viewer : FurtherViewers)
	{
		Distance = FMath::Min(Distance, static_cast<float>(FVector::Dist(Point, Viewer.Position)));
	}
	return Distance;
}

void UVoxelChunkManager::UpdateGroundWindows(const FLODQueryContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateGroundWindows);
	GatherFurtherViewers(FurtherViewers);

	// The collision shell and the scatter follow the same viewers (the hand-over is skipped while there never were any).
	if (FurtherViewers.Num() > 0 || bFurtherViewersHandedOn)
	{
		TArray<FVoxelCollisionFocus> Foci;
		TArray<FVector> Positions;
		Foci.Reserve(FurtherViewers.Num());
		Positions.Reserve(FurtherViewers.Num());
		for (const FVoxelFurtherViewer& Viewer : FurtherViewers)
		{
			Foci.Add({ Viewer.Position, Viewer.Velocity });
			Positions.Add(Viewer.Position);
		}
		if (CollisionManager)
		{
			CollisionManager->SetFurtherFoci(Foci);
		}
		if (ScatterManager)
		{
			ScatterManager->SetFurtherViewers(Positions);
		}
		bFurtherViewersHandedOn = FurtherViewers.Num() > 0;
	}

	// A ground window is what a collision shell cooks from: none without further viewers, a strategy or collision.
	if (FurtherViewers.Num() == 0 || !LODStrategy || !Configuration || !CollisionManager || !Configuration->bGenerateCollision)
	{
		if (GroundKeepChunks.Num() > 0 || GroundWindowBuiltFor.Num() > 0 || GroundLoadChunks.Num() > 0)
		{
			// The last further viewer left: its chunks are the strategy's to unload from the next decision on.
			GroundLoadChunks.Reset();
			GroundKeepChunks.Reset();
			GroundWindowBuiltFor.Reset();
		}
		GroundChunksUnqueued = 0;
		bGroundWindowsDirty = false;
		LastGroundWindowMs = 0.0f;
		return;
	}

	const double StartTime = FPlatformTime::Seconds();
	const float ChunkWorldSize = Configuration->GetChunkWorldSize();

	// Work the windows out again when a viewer came or left, moved an eighth of a chunk from where its window was built
	// or changed its shell's radius by as much (its speed's lead), when an edit reached a chunk nobody tracks, and once a
	// second (60 ticks). Nothing is kept per player: the sets are this list's, replaced whole.
	const float Step = GroundWindowStepChunks * ChunkWorldSize;
	TArray<float, TInlineAllocator<8>> Radii;
	bool bRebuild = bGroundWindowsDirty || FurtherViewers.Num() != GroundWindowBuiltFor.Num() || CurrentFrame - GroundWindowBuiltFrame >= 60;
	for (int32 Index = 0; Index < FurtherViewers.Num(); ++Index)
	{
		Radii.Add(CollisionManager->GetFocusRadius(FurtherViewers[Index].Velocity));
		if (!bRebuild)
		{
			const FVector4& Built = GroundWindowBuiltFor[Index];
			bRebuild = FVector::Dist(FurtherViewers[Index].Position, FVector(Built.X, Built.Y, Built.Z)) > Step
				|| FMath::Abs(Radii[Index] - static_cast<float>(Built.W)) > Step;
		}
	}

	auto ChunkCentreOf = [this, ChunkWorldSize](const FIntVector& Coord)
	{
		return Configuration->WorldOrigin + FVector(Coord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
	};

	if (bRebuild)
	{
		GroundLoadChunks.Reset();
		GroundKeepChunks.Reset();
		GroundWindowBuiltFor.Reset();
		TArray<FIntVector> EditedChunks;
		if (EditManager)
		{
			EditManager->GetEditedChunkCoords(EditedChunks);
		}
		TSet<FIntVector> LoadSet;
		TArray<FIntVector> Chunks;
		auto AddLoad = [this, &LoadSet](const FIntVector& Coord)
		{
			bool bAlready = false;
			LoadSet.Add(Coord, &bAlready);
			if (!bAlready)
			{
				GroundLoadChunks.Add(Coord);
			}
		};
		for (int32 Index = 0; Index < FurtherViewers.Num(); ++Index)
		{
			const FVoxelFurtherViewer& Viewer = FurtherViewers[Index];
			// The strategy's window for a viewer standing there: this world's origin and mode, no lead, no frustum.
			FLODQueryContext ViewerContext = Context;
			ViewerContext.ViewerPosition = Viewer.Position;
			ViewerContext.ViewerForward = FVector::ForwardVector;
			ViewerContext.ViewerLead = 0.0;
			ViewerContext.FrustumPlanes.Reset();

			// The shell cooks the loaded chunks whose centre lies within its radius, each with its 26 neighbours' voxels:
			// a chunk's diagonal (1.73 widths) past the radius, an eighth of a chunk for the viewer's move and another for
			// its radius's change before the next rebuild. A chunk more is kept, so a viewer pacing at an edge reloads nothing.
			const float LoadReach = Radii[Index] + GroundWindowMarginChunks * ChunkWorldSize;
			const float KeepReach = LoadReach + ChunkWorldSize;
			Chunks.Reset();
			LODStrategy->GetWindowChunksAround(ViewerContext, LoadReach, /*bKeep=*/false, Chunks);
			for (const FIntVector& Coord : Chunks)
			{
				AddLoad(Coord);
			}
			Chunks.Reset();
			LODStrategy->GetWindowChunksAround(ViewerContext, KeepReach, /*bKeep=*/true, Chunks);
			GroundKeepChunks.Append(Chunks);

			// The edited chunks within reach, wherever the analytic window puts them (a dungeon's stamp under the slab, a
			// build over it), as the streaming viewer's edit pins (UpdateLoadDecisions).
			for (const FIntVector& Coord : EditedChunks)
			{
				const float Horizon = LODStrategy->GetStreamingHorizon(ChunkCentreOf(Coord), Viewer.Position);
				if (Horizon <= KeepReach)
				{
					GroundKeepChunks.Add(Coord);
					if (Horizon <= LoadReach)
					{
						AddLoad(Coord);
					}
				}
			}
			GroundWindowBuiltFor.Add(FVector4(Viewer.Position, Radii[Index]));
		}
		GroundKeepChunks.Append(GroundLoadChunks);
		GroundWindowBuiltFrame = CurrentFrame;
		bGroundWindowsDirty = false;
		++GroundWindowRebuilds;
	}

	// The load pass: every chunk of the windows that is not tracked goes to the generation queue, nearest its viewer
	// first, as the streaming viewer's requests do (the same per-tick cap). After a rebuild, while the cap left some
	// over, and twice a second (a failed generation leaves its chunk untracked).
	if (bRebuild || GroundChunksUnqueued > 0 || CurrentFrame % 30 == 0)
	{
		const int32 MaxChunksToAddPerFrame = ResolveMaxLoadPerFrame() * 4;
		int32 ChunksAdded = 0;
		GroundChunksUnqueued = 0;
		for (const FIntVector& Coord : GroundLoadChunks)
		{
			const EChunkState CurrentState = GetChunkState(Coord);
			if (CurrentState == EChunkState::PendingUnload)
			{
				if (LoadedChunkCoords.Contains(Coord))
				{
					// Queued to unload before the window reached it: it stays, with its mesh and its collision.
					RemoveFromUnloadQueue(Coord);
					SetChunkState(Coord, EChunkState::Loaded);
				}
				else
				{
					++GroundChunksUnqueued; // never meshed (the stale cull): it unloads, and the next pass asks again
				}
				continue;
			}
			if (CurrentState != EChunkState::Unloaded)
			{
				continue;
			}
			if (ChunksAdded >= MaxChunksToAddPerFrame)
			{
				++GroundChunksUnqueued;
				continue;
			}
			const FVector ChunkCenter = ChunkCentreOf(Coord);
			FChunkLODRequest Request;
			Request.ChunkCoord = Coord;
			// Its mesh's LOD is the streaming viewer's business (far from it: the coarsest); the voxels and the collision
			// cooked from them are full detail whatever it is.
			Request.LODLevel = LODStrategy->GetLODForChunk(Coord, Context);
			Request.Priority = 1.0f / FMath::Max(
				GetNearestViewerDistance(ChunkCenter, static_cast<float>(FVector::Dist(ChunkCenter, Context.ViewerPosition))), 1.0f);

			FVoxelChunkState& State = GetOrCreateChunkState(Coord);
			State.LODLevel = Request.LODLevel;
			State.Priority = Request.Priority;
			if (AddToGenerationQueue(Request))
			{
				SetChunkState(Coord, EChunkState::PendingGeneration);
				++ChunksAdded;
			}
		}
	}
	LastGroundWindowMs = VoxelTickTiming::MsSince(StartTime);
}

FVoxelStreamingBacklog UVoxelChunkManager::GetStreamingBacklog() const
{
	FVoxelStreamingBacklog Out;
	Out.Generation = GetPendingGenerationCount() + GetAsyncGenerationInProgressCount();
	Out.Meshing = GetPendingMeshingCount() + GetAsyncMeshingInProgressCount();
	Out.Uploads = GetPendingMeshUploadCount();
	Out.Seams = GetSeamJobsInFlightCount();
	Out.FarField = GetFarFieldStats().BuildsPending;
	Out.Water = WaterBodiesToFinish.Num() + WaterRepullQueue.Num()
		+ (UsesWaterTiles() ? WaterTiles.GetNumQueued() : 0)
		+ (WaterPropagation && WaterPropagation->HasPendingWork() ? 1 : 0)
		+ (HydrologyNetwork.IsValid() && (bHydrologyBodiesArrived || HydrologyNetwork->HasWorkInHand()) ? 1 : 0);
	if (ScatterManager)
	{
		Out.Scatter = ScatterManager->GetOutstandingWorkCount();
		if (const UVoxelScatterRenderer* Renderer = ScatterManager->GetScatterRenderer())
		{
			Out.Scatter += Renderer->GetPendingDefinitionLoadCount();
			Out.ScatterWrites = Renderer->GetPendingHISMWriteCount() + Renderer->GetPendingInstanceAddCount();
		}
	}
	return Out;
}

void UVoxelChunkManager::GetViewersReport(TArray<FString>& OutLines) const
{
	OutLines.Reset();
	if (!bIsInitialized || !Configuration)
	{
		return;
	}
	int32 Loaded = 0;
	int32 OnTheWay = 0;
	for (const FIntVector& Coord : GroundLoadChunks)
	{
		const EChunkState State = GetChunkState(Coord);
		Loaded += State == EChunkState::Loaded ? 1 : 0;
		OnTheWay += (State != EChunkState::Loaded && State != EChunkState::Unloaded) ? 1 : 0;
	}
	OutLines.Add(FString::Printf(
		TEXT("streaming viewer (%.0f, %.0f, %.0f), %d chunks loaded; further viewers %d (voxel.Stream.GroundWindows %d); ground windows: %d chunks to load (%d loaded, %d on the way), %d kept, worked out %lld times, last tick %.3f ms"),
		CurrentViewerPosition.X, CurrentViewerPosition.Y, CurrentViewerPosition.Z, LoadedChunkCoords.Num(), FurtherViewers.Num(),
		CVarStreamGroundWindows.GetValueOnGameThread(), GroundLoadChunks.Num(), Loaded, OnTheWay, GroundKeepChunks.Num(), GroundWindowRebuilds,
		LastGroundWindowMs));
	for (int32 Index = 0; Index < FurtherViewers.Num(); ++Index)
	{
		const FVoxelFurtherViewer& Viewer = FurtherViewers[Index];
		const FIntVector Under = WorldToChunkCoord(Viewer.Position - GetUpVectorAt(Viewer.Position) * 50.0);
		const float Radius = CollisionManager ? CollisionManager->GetFocusRadius(Viewer.Velocity) : 0.0f;
		OutLines.Add(FString::Printf(
			TEXT("further viewer %d at (%.0f, %.0f, %.0f), speed %.0f: shell radius %.0f, window reach %.0f; the chunk under it (%d, %d, %d) loaded %d, collision %d"),
			Index + 1, Viewer.Position.X, Viewer.Position.Y, Viewer.Position.Z, Viewer.Velocity.Size(), Radius,
			Radius + GroundWindowMarginChunks * Configuration->GetChunkWorldSize(), Under.X, Under.Y, Under.Z, IsChunkLoaded(Under) ? 1 : 0,
			CollisionManager && CollisionManager->HasCollision(Under) ? 1 : 0));
	}
}

void UVoxelChunkManager::ApplyDescentPrefetch(FLODQueryContext& Context, float DeltaTime)
{
	const double LeadSeconds = CVarStreamDescentLead.GetValueOnGameThread();
	if (!Configuration || !WorldMode || LeadSeconds <= 0.0)
	{
		ViewerPolicy.DisablePrefetch();
		return;
	}

	// Local up at the camera and its height along it: on a planet the direction from the centre and the distance to it;
	// on a heightmap world +Z and Z (world modes review WM-MP3: the prefetch in every world mode).
	FVoxelDescentPrefetchInput Input;
	Input.bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
	Input.Centre = Configuration->WorldOrigin;
	Input.ChunkWorldSize = Configuration->GetChunkWorldSize();
	Input.LeadSeconds = LeadSeconds;
	Input.MinDescentSpeed = CVarStreamDescentMinSpeed.GetValueOnGameThread();
	// Ahead of the camera along local down by what it covers in LeadSeconds, stopping two chunks over the surface under it
	// (the generated terrain under the camera: along its direction on a planet, at its (X, Y) on a heightmap world; or the
	// sea where that is higher): the near window's layers stay over the ground.
	ViewerPolicy.ApplyDescentPrefetch(Context, DeltaTime, Input, [this](const FVector& Up, const FVector& Camera)
	{
		return GetDescentPrefetchGround(Up, Camera);
	});
}

double UVoxelChunkManager::GetDescentPrefetchGround(const FVector& Up, const FVector& Camera) const
{
	if (!Configuration || !WorldMode)
	{
		return 0.0;
	}
	double SurfaceHeight;
	if (Configuration->WorldMode == EWorldMode::SphericalPlanet)
	{
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*WorldMode);
		SurfaceHeight = Configuration->WorldRadius + static_cast<double>(Planet.GetTerrainAltitude(Up, Configuration->GetNoiseParams()));
	}
	else
	{
		// The height, raised by the relief's reach above where the generated rung reads the relief: the prefetch stops over the
		// highest ground the column can hold with no walk of the relief per tick (D233).
		SurfaceHeight = GetGeneratedHeightPoint(FVector(Camera.X, Camera.Y, 0.0)).Z;
		if (HasGeneratedRelief())
		{
			float ReachBelow = 0.0f, ReachAbove = 0.0f;
			WorldMode->GetReliefReach(ReachBelow, ReachAbove);
			SurfaceHeight += ReachAbove;
			if (IsBlockSurface())
			{
				// A block solid at the reach has its top face up to a voxel over it
				SurfaceHeight += Configuration->VoxelSize;
			}
		}
	}
	// The water over the camera's column where it lies higher (a level is a height in the same terms as SurfaceHeight:
	// the distance from the centre on a planet, world Z otherwise).
	FVoxelWaterSample Water;
	if (SampleWater(Camera, Water))
	{
		SurfaceHeight = FMath::Max(SurfaceHeight, Water.SurfaceLevel);
	}
	return SurfaceHeight;
}

bool UVoxelChunkManager::IsVoxelWindowSuspended() const
{
	return LODStrategy && LODStrategy->IsWindowSuspended();
}

void UVoxelChunkManager::UpdateLoadDecisions(const FLODQueryContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateLoadDecisions);
	if (!LODStrategy)
	{
		return;
	}

	// Get chunks to load (expensive operation - iterates visible area)
	TArray<FChunkLODRequest> ChunksToLoad;
	LODStrategy->GetChunksToLoad(ChunksToLoad, LoadedChunkCoords, Context);

	// Limit how many chunks we add per frame to prevent overwhelming the queue
	// Use a higher limit to ensure view distance fills in reasonable time
	const int32 MaxChunksToAddPerFrame = ResolveMaxLoadPerFrame() * 4;
	int32 ChunksAddedThisFrame = 0;
	int32 ChunksRemaining = 0;

	// Debug: Log streaming decisions periodically
	static int32 DebugFrameCounter = 0;
	if (++DebugFrameCounter % 60 == 0)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Streaming: Viewer at (%.0f, %.0f, %.0f), ChunksToLoad=%d, Loaded=%d, GenQueue=%d, MeshQueue=%d"),
			Context.ViewerPosition.X, Context.ViewerPosition.Y, Context.ViewerPosition.Z,
			ChunksToLoad.Num(), LoadedChunkCoords.Num(), GenerationQueue.Num(), MeshingQueue.Num());
	}

	// Add to generation queue with sorted insertion (O(1) duplicate check, O(log n) insert)
	for (const FChunkLODRequest& Request : ChunksToLoad)
	{
		const EChunkState CurrentState = GetChunkState(Request.ChunkCoord);

		if (CurrentState == EChunkState::Unloaded)
		{
			// Respect per-frame limit to prevent overwhelming the queue
			if (ChunksAddedThisFrame >= MaxChunksToAddPerFrame)
			{
				++ChunksRemaining;
				continue;  // Count remaining but don't add yet
			}

			FVoxelChunkState& State = GetOrCreateChunkState(Request.ChunkCoord);
			State.LODLevel = Request.LODLevel;
			State.Priority = Request.Priority;

			if (AddToGenerationQueue(Request))
			{
				SetChunkState(Request.ChunkCoord, EChunkState::PendingGeneration);
				++ChunksAddedThisFrame;
			}
		}
	}

	// Edit-pinned loading: chunks whose only content is EDITS are invisible to the LOD strategy —
	// its vertical range and surface-slab culls derive from the ANALYTIC terrain, so a chunk holding
	// a player build above the surface band never qualifies on its own. Left unloaded, its edits
	// never generate/mesh and its incident seams can't schedule (participant not resident): build
	// tops get cut off flat at the chunk boundary. Pin-load every edited chunk within the LOAD
	// radius (the view edge) — pinning out to the unload radius loaded an edited chunk on its own
	// beyond the rest of the terrain (R23e). UpdateUnloadDecisions keeps a pinned chunk resident out
	// to the unload radius, so the 1.0-1.2x band is hysteresis, as for every other chunk. None above
	// a planet's voxel cut-over, where the window holds nothing (WM-BP10): the edits stay in their
	// layers and load with the window when it resumes.
	if (EditManager && !LODStrategy->IsWindowSuspended())
	{
		TArray<FIntVector> EditedChunks;
		EditManager->GetEditedChunkCoords(EditedChunks);
		if (EditedChunks.Num() > 0)
		{
			const float LoadDistance = LODStrategy->GetLoadDistance();
			const float PinDistance = (LoadDistance > 0.0f) ? LoadDistance : LODStrategy->GetUnloadDistance();
			const float ChunkWorldSize = Configuration->GetChunkWorldSize();
			for (const FIntVector& Coord : EditedChunks)
			{
				if (GetChunkState(Coord) != EChunkState::Unloaded)
				{
					continue;
				}
				const FVector ChunkCenter = Configuration->WorldOrigin
					+ FVector(Coord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
				const float PinCandidateDistance = LODStrategy->GetStreamingHorizon(ChunkCenter, Context.ViewerPosition);
				if (PinCandidateDistance > PinDistance)
				{
					continue; // Too far — re-pins automatically when the viewer returns.
				}
				if (ChunksAddedThisFrame >= MaxChunksToAddPerFrame)
				{
					++ChunksRemaining;
					continue;
				}

				FChunkLODRequest Request;
				Request.ChunkCoord = Coord;
				Request.LODLevel = LODStrategy->GetLODForChunk(Coord, Context);
				Request.Priority = 900.0f; // The player is actively building here — near-dirty priority.

				FVoxelChunkState& State = GetOrCreateChunkState(Coord);
				State.LODLevel = Request.LODLevel;
				State.Priority = Request.Priority;

				if (AddToGenerationQueue(Request))
				{
					SetChunkState(Coord, EChunkState::PendingGeneration);
					++ChunksAddedThisFrame;
					UE_LOG(LogVoxelStreaming, Log, TEXT("Edit-pinned chunk (%d,%d,%d) queued for load at %.0f uu (pin radius %.0f; outside analytic streaming bounds)"),
						Coord.X, Coord.Y, Coord.Z, PinCandidateDistance, PinDistance);
				}
			}
		}
	}

	// If we hit the limit and there are still chunks to add, force an update next frame
	if (ChunksRemaining > 0)
	{
		bForceStreamingUpdate = true;
		UE_LOG(LogVoxelStreaming, Verbose, TEXT("Streaming: %d chunks remaining, will continue next frame"), ChunksRemaining);
	}
}

void UVoxelChunkManager::UpdateUnloadDecisions(const FLODQueryContext& Context)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateUnloadDecisions);
	if (!LODStrategy)
	{
		return;
	}

	// Every out-of-range chunk, farthest first (cheap operation - just iterates loaded chunks).
	TArray<FIntVector> Candidates;
	LODStrategy->GetChunksToUnload(Candidates, LoadedChunkCoords, Context);
	if (Candidates.Num() == 0)
	{
		return;
	}

	// Veto first, cap second (R23d): a candidate this manager refuses must not use up the per-frame
	// budget, or a few refused chunks early in the loaded set's stable order would stop every later
	// chunk from ever unloading.
	const float EditPinDistance = LODStrategy->GetUnloadDistance();
	const float ChunkWorldSize = Configuration ? Configuration->GetChunkWorldSize() : 0.0f;
	// Above a planet's voxel cut-over (WM-BP10) edited chunks unload too: their edits stay in the edit layers.
	const bool bWindowSuspended = LODStrategy->IsWindowSuspended();
	auto CanUnload = [this, &Context, EditPinDistance, ChunkWorldSize, bWindowSuspended](const FIntVector& ChunkCoord) -> bool
	{
		// In a further viewer's ground window (G217): the strategy judges by the streaming viewer alone, and a server's
		// other players keep the ground under them whatever its window and its cut-over say. First: every chunk of a
		// ground window far from the streaming viewer is a candidate each tick.
		if (GroundKeepChunks.Contains(ChunkCoord))
		{
			return false;
		}

		// Only settled chunks unload here: anything mid-pipeline finishes first, and PendingUnload
		// chunks are already queued.
		if (GetChunkState(ChunkCoord) != EChunkState::Loaded)
		{
			return false;
		}

		// Edit-pinned: the strategy's analytic culls (vertical band / surface slab) would evict a
		// chunk that exists only because of its edit layer, immediately undoing the edit-pinned
		// load in UpdateLoadDecisions — the two would flap load/unload forever. Keep edited chunks
		// resident until they leave the distance-based unload radius.
		if (!bWindowSuspended && EditManager && ChunkWorldSize > 0.0f && EditManager->ChunkHasEdits(ChunkCoord))
		{
			const FVector ChunkCenter = Configuration->WorldOrigin
				+ FVector(ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
			if (LODStrategy->GetStreamingHorizon(ChunkCenter, Context.ViewerPosition) <= EditPinDistance)
			{
				return false;
			}
		}
		return true;
	};

	TArray<FIntVector> ChunksToUnload;
	IVoxelLODStrategy::SelectUnloadCandidates(Candidates, CanUnload, Context.MaxChunksToUnloadPerFrame, ChunksToUnload);

	// Add to unload queue with O(1) duplicate check
	for (const FIntVector& ChunkCoord : ChunksToUnload)
	{
		if (AddToUnloadQueue(ChunkCoord))
		{
			SetChunkState(ChunkCoord, EChunkState::PendingUnload);
		}
	}
}

void UVoxelChunkManager::ProcessGenerationQueue(float TimeSliceMS)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessGenerationQueue);
	if (GenerationQueue.Num() == 0 || !NoiseGenerator || !Configuration)
	{
		return;
	}

	// Throttle: limit concurrent async generation tasks
	if (AsyncGenerationInProgress.Num() >= EffectiveMaxAsyncGenerationTasks)
	{
		return;
	}

	const int32 MaxChunks = ResolveMaxLoadPerFrame();
	int32 ProcessedCount = 0;

	// Requests for a chunk that still owns an in-flight generation slot, re-queued after the loop.
	// Dropping them (the old behaviour) left the chunk in PendingGeneration with no queue entry for
	// good. Unloads and the stuck-job watchdog release the slot, so this should not occur; it is a
	// guard, bounded per frame so a queue of such requests cannot spin.
	// On a world with cave entrances a request whose chunk's cells are not all stored is put back with them too (its state
	// left PendingGeneration, not counted against the frame's chunks): a chunk never generates before the tunnels that can
	// reach it are known, whatever the order the chunks come in. Without a store this test is false and nothing else runs.
	TArray<FChunkLODRequest> DeferredInFlight;
	constexpr int32 MaxDeferredInFlight = 48;
	const bool bHoldForCaveEntrances = CaveEntrances.IsValid();

	while (GenerationQueue.Num() > 0 && ProcessedCount < MaxChunks && DeferredInFlight.Num() < MaxDeferredInFlight &&
	       AsyncGenerationInProgress.Num() < EffectiveMaxAsyncGenerationTasks)
	{
		// Skip chunks already being generated asynchronously
		if (AsyncGenerationInProgress.Contains(GenerationQueue.Last().ChunkCoord))
		{
			const FChunkLODRequest InFlightRequest = GenerationQueue.Last();
			GenerationQueueSet.Remove(InFlightRequest.ChunkCoord);
			GenerationQueue.Pop(EAllowShrinking::No);
			if (GetChunkState(InFlightRequest.ChunkCoord) == EChunkState::PendingGeneration)
			{
				DeferredInFlight.Add(InFlightRequest);
			}
			continue;
		}

		// Get highest priority chunk (at back) and remove from queue and tracking set
		FChunkLODRequest Request = GenerationQueue.Last();
		GenerationQueue.Pop(EAllowShrinking::No);
		GenerationQueueSet.Remove(Request.ChunkCoord);

		// Skip if state changed
		if (GetChunkState(Request.ChunkCoord) != EChunkState::PendingGeneration)
		{
			continue;
		}

		// The cave entrance cells in the chunk's reach not all stored: their jobs are asked for (the nearest chunks' first,
		// in the queue's order) and the request waits, without blocking the ones behind it whose cells are stored
		if (bHoldForCaveEntrances && !RequestCaveEntranceCells(GetCaveEntranceHoldBox(Request.ChunkCoord)))
		{
			DeferredInFlight.Add(Request);
			++CaveEntranceStats.RequestsHeld;
			continue;
		}

		// Mark as generating
		SetChunkState(Request.ChunkCoord, EChunkState::Generating);

		FVoxelNoiseGenerationRequest GenRequest;
		BuildChunkGenerationRequest(Request.ChunkCoord, Request.LODLevel, GenRequest);

		// Launch async generation on thread pool
		LaunchAsyncGeneration(Request, MoveTemp(GenRequest));

		++ProcessedCount;
	}

	for (const FChunkLODRequest& Deferred : DeferredInFlight)
	{
		AddToGenerationQueue(Deferred);
	}
}

void UVoxelChunkManager::BuildChunkGenerationRequest(const FIntVector& ChunkCoord, int32 LODLevel, FVoxelNoiseGenerationRequest& OutRequest) const
{
	OutRequest.ChunkCoord = ChunkCoord;
	// Force LOD 0 when LOD system is disabled (defense-in-depth)
	OutRequest.LODLevel = (Configuration->IsLODEnabled()) ? LODLevel : 0;
	OutRequest.ChunkSize = Configuration->ChunkSize;
	OutRequest.VoxelSize = Configuration->VoxelSize;
	OutRequest.NoiseParams = Configuration->GetNoiseParams();
	// World mode, origin, terrain params, the island / planet params and the floor, from the one builder (WM-A1); the
	// floor from this world mode's bounds (D228)
	FVoxelWorldModeFactory::FillGenerationRequest(*Configuration, OutRequest, WorldMode.Get());
	// The valleys: the world mode's network, so the generators and the analytic surface read the same tiles
	OutRequest.Valleys = WorldMode.IsValid() ? WorldMode->GetValleyNetwork() : nullptr;

	// Biome configuration (contains biome definitions, blend settings, height rules)
	OutRequest.bEnableBiomes = Configuration->bEnableBiomes;
	OutRequest.BiomeConfiguration = Configuration->BiomeConfiguration;

	// Cave parameters
	OutRequest.bEnableCaves = Configuration->bEnableCaves;
	OutRequest.CaveConfiguration = Configuration->CaveConfiguration;
	// The cave entrances' store (null without entrances): the generators build the chunk's tube rows from it, its cells
	// stored before the request was built (the queue's hold, or EnsureCaveEntranceCells)
	OutRequest.CaveEntrances = CaveEntrances;

	// The water over this chunk: the levels' range over the chunk's bounds, which the request copies as one level (the
	// range is uniform with the sea alone; the per-column form comes with lakes). A level is world Z on a heightmap
	// world and the distance from the centre on a planet, so each mode fills its own field.
	const FVoxelWaterLevels WaterLevels = GetWaterLevels();
	const FBox ChunkBox = GetChunkWorldBox(ChunkCoord);
	const FVoxelWaterLevelRange Water = WaterLevels.GetRange(ChunkBox);
	OutRequest.bEnableWaterLevel = Water.bAny;
	OutRequest.WaterLevel = WaterLevels.IsRadial() ? 0.0f : static_cast<float>(Water.GetLevel());
	OutRequest.WaterRadius = WaterLevels.IsRadial() ? Water.GetLevel() : 0.0;

	// Where a lake or a river reach may reach the chunk one level does not hold over it: the request carries the water
	// levels gathered over the chunk (complete, as its conditioning) and the generators build its water columns from
	// them, a level per column or per down-line (the hydrology plan's section 5.4). Every other chunk, and every chunk of
	// a world with no body, keeps the one level above and builds nothing.
	// On a world with the 3D relief the box grows by the relief's water margin in X and Y: the relief returns over that
	// distance from a body (FVoxelChunkReliefColumns), so a chunk near a body carries it though its own water is uniform.
	OutRequest.WaterBodies.Reset();
	if (!WaterBodySources.IsEmpty())
	{
		const FVoxelRelief3DParams* Relief = WorldMode.IsValid() ? WorldMode->GetRelief3D() : nullptr;
		const FBox BodiesBox = FVoxelRelief3D::GrowWaterGatherBox(ChunkBox, Relief);
		FVoxelWaterLevels Gathered = Relief ? GatherWaterLevels(BodiesBox, EVoxelConditioningGather::Complete) : GatherWaterLevelsForChunk(ChunkCoord);
		if (!Gathered.GetRange(BodiesBox).bUniform)
		{
			OutRequest.WaterBodies = MakeShared<const FVoxelWaterLevels>(MoveTemp(Gathered));
			++WaterColumnRequests;
		}
	}

	// The terrain conditioning over this chunk (Phase 6c: flatten under POIs/claims, level along lines)
	GatherConditioningForChunk(ChunkCoord, OutRequest.Conditioning);
	if (OutRequest.Conditioning.Lines.Num() > 0)
	{
		++LineConditionedRequests;
	}
	++GenerationRequestsBuilt;
}

void UVoxelChunkManager::MakeCaveEntranceContext(const FIntPoint& Cell, const FVoxelCaveEntranceSettings& Settings, FVoxelCaveEntranceContext& Out) const
{
	Out = FVoxelCaveEntranceContext();
	if (!bIsInitialized || !Configuration || !WorldMode.IsValid())
	{
		// No world: sanitised for the context's default voxel size; with no world mode the cell has no site
		Out.Settings = Settings.Sanitized(Out.VoxelSize);
		return;
	}
	Out.WorldMode = WorldMode;
	Out.Noise = Configuration->GetNoiseParams();
	Out.VoxelSize = Configuration->VoxelSize;
	Out.bEnableBiomes = Configuration->bEnableBiomes;
	Out.Caves = Configuration->bEnableCaves ? Configuration->CaveConfiguration.Get() : nullptr;
	Out.Settings = Settings.Sanitized(Configuration->VoxelSize);
	// The voxel grid's origin is the configuration's: the rule reads the grid's voxels, and GetGeneratedReliefTop passes its Z
	Out.GridOrigin = Configuration->WorldOrigin;
	Out.FloorZ = WorldMode->GetWorldBounds().MinZ;

	// The conditioning and the water over the cell's gather bounds, complete, through the world's whole height: every column
	// the cell's rule reads lies inside. The water's box grows as the 3D relief asks, as a chunk's request grows it
	const FBox2D Bounds = FVoxelCaveEntrances::GetCellGatherBounds(Out.Settings, Out.VoxelSize, Cell);
	const FBox Box(FVector(Bounds.Min.X, Bounds.Min.Y, -UE_LARGE_WORLD_MAX), FVector(Bounds.Max.X, Bounds.Max.Y, UE_LARGE_WORLD_MAX));
	GatherConditioning(Box, EVoxelConditioningGather::Complete, Out.Conditioning);
	Out.Water = GatherWaterLevels(FVoxelRelief3D::GrowWaterGatherBox(Box, WorldMode->GetRelief3D()), EVoxelConditioningGather::Complete);
}

void UVoxelChunkManager::GetGenerationRequestForChunk(const FIntVector& ChunkCoord, FVoxelNoiseGenerationRequest& OutRequest) const
{
	if (CaveEntrances.IsValid())
	{
		EnsureCaveEntranceCells(GetCaveEntranceHoldBox(ChunkCoord));
	}
	BuildChunkGenerationRequest(ChunkCoord, 0, OutRequest);
}

FBox UVoxelChunkManager::GetCaveEntranceHoldBox(const FIntVector& ChunkCoord) const
{
	const FBox Box = GetChunkWorldBox(ChunkCoord).ExpandBy(Configuration ? 2.0 * Configuration->VoxelSize : 0.0);
	if (!HasVoxelTrees())
	{
		return Box;
	}
	const double Reach = GetTreeSourceReach();
	return Box.ExpandBy(FVector(Reach, Reach, 0.0));
}

void UVoxelChunkManager::UpdateCaveEntranceCellJobs()
{
	CaveEntranceJobsStartedThisTick = 0;
	if (!CaveEntrances.IsValid())
	{
		return;
	}
	// A job is over when the store holds its cell: nothing waits on a job, and a manager that has shut down never looks
	for (auto It = CaveEntranceCellsInFlight.CreateIterator(); It; ++It)
	{
		if (CaveEntrances->FindCell(*It).IsValid())
		{
			It.RemoveCurrent();
			++CaveEntranceStats.CellsStored;
		}
	}
	CaveEntranceStats.CellJobsInFlight = CaveEntranceCellsInFlight.Num();
}

bool UVoxelChunkManager::RequestCaveEntranceCells(const FBox& Box)
{
	if (!CaveEntrances.IsValid())
	{
		return true;
	}
	TArray<FIntPoint> Cells;
	CaveEntrances->GetCellsInReach(Box, Cells);
	const int32 PerTick = FMath::Max(1, CVarCaveEntranceCellsPerFrame.GetValueOnGameThread());
	const int32 MaxJobs = FMath::Max(1, CVarCaveEntranceMaxCellJobs.GetValueOnGameThread());
	bool bReady = true;
	for (const FIntPoint& Cell : Cells)
	{
		if (CaveEntrances->FindCell(Cell).IsValid())
		{
			continue;
		}
		bReady = false;
		if (CaveEntranceCellsInFlight.Contains(Cell))
		{
			continue;
		}
		if (CaveEntranceJobsStartedThisTick >= PerTick || CaveEntranceCellsInFlight.Num() >= MaxJobs)
		{
			break;
		}
		if (!StartCaveEntranceCellJob(Cell))
		{
			break;
		}
	}
	return bReady;
}

bool UVoxelChunkManager::CanMakeCaveEntranceCells() const
{
	if (CaveEntrances.IsValid() && bIsInitialized && Configuration && WorldMode.IsValid())
	{
		return true;
	}
	if (CaveEntrances.IsValid() && !bWarnedCaveEntranceCells)
	{
		bWarnedCaveEntranceCells = true;
		UE_LOG(LogVoxelStreaming, Warning, TEXT("Cave entrances: a cell was asked for with no world to compute it in (configuration or world mode missing); it is left uncomputed (logged once a store)"));
	}
	return false;
}

bool UVoxelChunkManager::StartCaveEntranceCellJob(const FIntPoint& Cell)
{
	if (!CanMakeCaveEntranceCells())
	{
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	FVoxelCaveEntranceContext Context;
	// The store's own settings, not the asset's: a cell is computed with the settings its store was made with
	MakeCaveEntranceContext(Cell, CaveEntrances->GetSettings(), Context);
	const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
	CaveEntranceStats.ContextMsMax = FMath::Max(CaveEntranceStats.ContextMsMax, Ms);
	CaveEntranceStats.ContextMsTotal += Ms;

	CaveEntranceCellsInFlight.Add(Cell);
	++CaveEntranceJobsStartedThisTick;
	++CaveEntranceStats.CellJobsStarted;
	CaveEntranceStats.CellJobsInFlight = CaveEntranceCellsInFlight.Num();
	CaveEntranceStats.MaxCellJobsInFlight = FMath::Max(CaveEntranceStats.MaxCellJobsInFlight, CaveEntranceStats.CellJobsInFlight);

	const TSharedRef<const FVoxelCaveEntrances> Store = CaveEntrances.ToSharedRef();
#if WITH_DEV_AUTOMATION_TESTS
	if (bCaveEntranceJobsHeldForTest)
	{
		HeldCaveEntranceJobs.Add([Jobs = WorkerJobs, Store, Cell, Context = MoveTemp(Context)]() mutable
		{
			VoxelChunkManagerCaveEntrances::Launch(Jobs, Store, Cell, MoveTemp(Context));
		});
		return true;
	}
#endif
	VoxelChunkManagerCaveEntrances::Launch(WorkerJobs, Store, Cell, MoveTemp(Context));
	return true;
}

void UVoxelChunkManager::ComputeCaveEntranceCellsHere(const TArray<FIntPoint>& Cells) const
{
	if (!CanMakeCaveEntranceCells())
	{
		return;
	}
	for (const FIntPoint& Cell : Cells)
	{
		if (CaveEntrances->FindCell(Cell).IsValid())
		{
			continue;
		}
		FVoxelCaveEntranceContext Context;
		// The store's own settings, as the cell jobs take them
		MakeCaveEntranceContext(Cell, CaveEntrances->GetSettings(), Context);
		CaveEntrances->StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Cell));
		++CaveEntranceStats.CellsComputedHere;
	}
}

void UVoxelChunkManager::EnsureCaveEntranceCells(const FBox& Box) const
{
	if (!CaveEntrances.IsValid())
	{
		return;
	}
	TArray<FIntPoint> Cells;
	CaveEntrances->GetCellsInReach(Box, Cells);
	ComputeCaveEntranceCellsHere(Cells);
}

void UVoxelChunkManager::ListCaveEntrances(const FBox2D& Bounds, TArray<FVoxelCaveEntranceSite>& Out) const
{
	Out.Reset();
	if (!CaveEntrances.IsValid() || !Bounds.bIsValid)
	{
		return;
	}
	// A site's mouth lies in its own cell: the cells meeting the bounds, by Y then X
	const FVoxelCaveEntranceSettings& Settings = CaveEntrances->GetSettings();
	const FIntPoint Low = FVoxelCaveEntrances::CellAt(Settings, Bounds.Min.X, Bounds.Min.Y);
	const FIntPoint High = FVoxelCaveEntrances::CellAt(Settings, Bounds.Max.X, Bounds.Max.Y);
	TArray<FIntPoint> Cells;
	for (int32 Y = Low.Y; Y <= High.Y; ++Y)
	{
		for (int32 X = Low.X; X <= High.X; ++X)
		{
			Cells.Add(FIntPoint(X, Y));
		}
	}
	ComputeCaveEntranceCellsHere(Cells);
	CaveEntrances->ListSites(Bounds, Out);
}

FVoxelCaveEntranceStats UVoxelChunkManager::GetCaveEntranceStats() const
{
	return CaveEntranceStats;
}

#if WITH_DEV_AUTOMATION_TESTS
void UVoxelChunkManager::SetCaveEntranceJobsHeldForTest(bool bHeld)
{
	bCaveEntranceJobsHeldForTest = bHeld;
	if (!bHeld)
	{
		TArray<TUniqueFunction<void()>> Release = MoveTemp(HeldCaveEntranceJobs);
		HeldCaveEntranceJobs.Reset();
		for (TUniqueFunction<void()>& Launch : Release)
		{
			Launch();
		}
	}
}
#endif

// ==================== World Bounds and Local Frame (WM-A2) ====================

bool UVoxelChunkManager::IsInsideWorld(double WorldX, double WorldY) const
{
	return WorldMode ? WorldMode->IsInsideWorld(WorldX, WorldY) : true;
}

FVoxelWorldBounds UVoxelChunkManager::GetWorldBounds() const
{
	return WorldMode ? WorldMode->GetWorldBounds() : FVoxelWorldBounds();
}

FVector UVoxelChunkManager::GetUpVectorAt(const FVector& WorldPos) const
{
	return WorldMode ? WorldMode->GetUpVector(WorldPos) : FVector::UpVector;
}

float UVoxelChunkManager::GetAltitudeAt(const FVector& WorldPos) const
{
	return WorldMode ? WorldMode->GetAltitude(WorldPos) : static_cast<float>(WorldPos.Z);
}

FVoxelSurfaceCoord UVoxelChunkManager::WorldToSurface(const FVector& WorldPos) const
{
	return WorldMode ? WorldMode->WorldToSurface(WorldPos) : FVoxelSurfaceCoord(0, FVector2D(WorldPos.X, WorldPos.Y));
}

FVector UVoxelChunkManager::SurfaceToWorld(const FVoxelSurfaceCoord& Coord, float Altitude) const
{
	return WorldMode ? WorldMode->SurfaceToWorld(Coord, Altitude) : FVector(Coord.UV.X, Coord.UV.Y, Altitude);
}

FVoxelTerrainSurfacePoint UVoxelChunkManager::GetSurfacePointAt(const FVector& WorldPos) const
{
	if (!WorldMode || !Configuration)
	{
		FVoxelTerrainSurfacePoint Point;
		Point.Position = WorldPos;
		return Point;
	}
	return WorldMode->GetSurfacePoint(WorldPos, Configuration->GetNoiseParams());
}

bool UVoxelChunkManager::IsBlockSurface() const
{
	return Configuration && FVoxelBlockSurface::UsesBlockSurface(*Configuration);
}

float UVoxelChunkManager::SnapToBlockTop(float Height) const
{
	if (!IsBlockSurface())
	{
		return Height;
	}
	return static_cast<float>(FVoxelBlockSurface::BlockTopForHeight(Height, Configuration->WorldOrigin.Z, Configuration->VoxelSize));
}

bool UVoxelChunkManager::HasVoxelTrees() const
{
	// The same gate as the generation request's tree injection.
	return bIsInitialized && Configuration && WorldMode
		&& Configuration->WorldMode != EWorldMode::SphericalPlanet
		&& Configuration->MeshingMode == EMeshingMode::Cubic
		&& Configuration->TreeMode != EVoxelTreeMode::HISM
		&& Configuration->TreeTemplates.Num() > 0
		&& Configuration->TreeDensity > 0.0f;
}

FVector UVoxelChunkManager::GlobalVoxelToWorldCentre(const FIntVector& GlobalVoxel) const
{
	return FVoxelTreeQuery::GlobalVoxelToWorldCentre(Configuration, GlobalVoxel);
}

bool UVoxelChunkManager::FindVoxelTreeAt(const FVector& WorldPos, FVoxelTreeInstance& OutTree) const
{
	if (!HasVoxelTrees())
	{
		return false;
	}
	FVoxelConditioning TreeConditioning;
	GatherTreeConditioning(FBox2D(FVector2D(WorldPos.X, WorldPos.Y), FVector2D(WorldPos.X, WorldPos.Y)), TreeConditioning);
	const FBox2D TreeRegion(FVector2D(WorldPos.X, WorldPos.Y), FVector2D(WorldPos.X, WorldPos.Y));
	FVoxelTreeClearings TreeClearings;
	GatherTreeClearings(TreeRegion, TreeClearings);
	const TSharedPtr<const FVoxelWaterLevels> TreeWater = GatherTreeWater(TreeRegion);
	return FVoxelTreeQuery::FindAt(*Configuration, *WorldMode, TreeWater.IsValid() ? *TreeWater : GetWaterLevels(), WorldPos,
		[this](const FVector& P) { return GetVoxelAt(P); }, OutTree, &TreeConditioning, &TreeClearings);
}

double UVoxelChunkManager::GetTreeSourceReach() const
{
	return (FVoxelTreeInjector::GetSourceChunkRadius(Configuration->TreeTemplates, Configuration->ChunkSize) + 1)
		* static_cast<double>(Configuration->GetChunkWorldSize());
}

void UVoxelChunkManager::GatherTreeClearings(const FBox2D& Region, FVoxelTreeClearings& Out) const
{
	Out = FVoxelTreeClearings();
	if (!CaveEntrances.IsValid() || !Configuration)
	{
		return;
	}
	Out.Radius = CaveEntrances->GetSettings().ClearRadius;
	CaveEntrances->GatherClearSegments(Region.ExpandBy(GetTreeSourceReach()), Out.Segments);
}

void UVoxelChunkManager::GatherTreeConditioning(const FBox2D& Region, FVoxelConditioning& Out) const
{
	Out.Reset();
	if (!Configuration)
	{
		return;
	}
	// A tree is planted in the chunk its base lies in, and the readers compute the trees of the chunks around the one
	// they ask about: the lines and the zones over all of those (G206: the zones too, so a tree on a pad stands on it).
	GatherConditioningForRegion(Region.ExpandBy(GetTreeSourceReach()), EVoxelConditioningGather::Complete, Out);
}

TSharedPtr<const FVoxelWaterLevels> UVoxelChunkManager::GatherTreeWater(const FBox2D& Region) const
{
	const FVoxelRelief3DParams* Relief = WorldMode.IsValid() ? WorldMode->GetRelief3D() : nullptr;
	if (!Configuration || (!Relief && WaterBodySources.IsEmpty()))
	{
		return nullptr;
	}
	// The chunks a tree may be planted in around the region, as GatherTreeConditioning: each tree is tested against the
	// level over its own column, so the levels must hold over every source chunk. On a world with the 3D relief (D435) the
	// trees root at the made top, whose amplitude reads the sea and every body within the relief's water margin of the
	// column: the box is grown by the margin and the levels are given with the sea alone too.
	const FBox2D Grown = Region.ExpandBy(GetTreeSourceReach());
	const FBox Columns(FVector(Grown.Min.X, Grown.Min.Y, -UE_LARGE_WORLD_MAX), FVector(Grown.Max.X, Grown.Max.Y, UE_LARGE_WORLD_MAX));
	FVoxelWaterLevels Levels = GatherWaterLevels(FVoxelRelief3D::GrowWaterGatherBox(Columns, Relief), EVoxelConditioningGather::Complete);
	if (!Relief && Levels.IsSeaAlone())
	{
		return nullptr;
	}
	return MakeShared<const FVoxelWaterLevels>(MoveTemp(Levels));
}

void UVoxelChunkManager::FindVoxelTreesNear(const FVector& WorldPos, float Radius, TArray<FVoxelTreeInstance>& OutTrees) const
{
	OutTrees.Reset();
	if (!HasVoxelTrees())
	{
		return;
	}
	FVoxelConditioning TreeConditioning;
	GatherTreeConditioning(FBox2D(FVector2D(WorldPos.X - Radius, WorldPos.Y - Radius), FVector2D(WorldPos.X + Radius, WorldPos.Y + Radius)), TreeConditioning);
	FVoxelTreeClearings TreeClearings;
	GatherTreeClearings(FBox2D(FVector2D(WorldPos.X - Radius, WorldPos.Y - Radius), FVector2D(WorldPos.X + Radius, WorldPos.Y + Radius)), TreeClearings);
	const TSharedPtr<const FVoxelWaterLevels> TreeWater = GatherTreeWater(
		FBox2D(FVector2D(WorldPos.X - Radius, WorldPos.Y - Radius), FVector2D(WorldPos.X + Radius, WorldPos.Y + Radius)));
	FVoxelTreeQuery::FindNear(*Configuration, *WorldMode, TreeWater.IsValid() ? *TreeWater : GetWaterLevels(), WorldPos, Radius,
		[this](const FVector& P) { return GetVoxelAt(P); }, OutTrees, &TreeConditioning, &TreeClearings);
}

int32 UVoxelChunkManager::ComputePlantedVoxelTrees(const FIntPoint& ChunkColumn, TArray<FVoxelTreeInstance>& OutTrees) const
{
	OutTrees.Reset();
	if (!HasVoxelTrees())
	{
		return 0;
	}
	const FIntVector Chunk(ChunkColumn.X, ChunkColumn.Y, 0);
	const FBox ChunkBox = GetChunkWorldBox(Chunk);
	const FBox2D Region(FVector2D(ChunkBox.Min.X, ChunkBox.Min.Y), FVector2D(ChunkBox.Max.X, ChunkBox.Max.Y));
	FVoxelConditioning TreeConditioning;
	GatherTreeConditioning(Region, TreeConditioning);
	FVoxelTreeClearings TreeClearings;
	GatherTreeClearings(Region, TreeClearings);
	const TSharedPtr<const FVoxelWaterLevels> TreeWaterOver = GatherTreeWater(Region);
	const FVoxelWaterLevelRange TreeWater = GetWaterLevels().GetRange(ChunkBox);
	TArray<FIntVector> Positions;
	TArray<int32> Templates;
	TArray<uint32> Seeds;
	FVoxelTreeInjector::ComputeTreePositionsForChunk(Chunk, Configuration->ChunkSize, Configuration->VoxelSize, Configuration->WorldOrigin, Configuration->WorldSeed,
		Configuration->GetNoiseParams(), *WorldMode, Configuration->TreeDensity, Configuration->TreeTemplates, Configuration->BiomeConfiguration,
		TreeWater.bAny, static_cast<float>(TreeWater.GetLevel()), Positions, Templates, Seeds, &TreeConditioning, TreeWaterOver.Get(), &TreeClearings);
	for (int32 Index = 0; Index < Positions.Num(); ++Index)
	{
		OutTrees.Add({ Positions[Index], Templates[Index], Seeds[Index] });
	}
	return FVoxelTreeInjector::CountDrawnPositions(Chunk, Configuration->WorldSeed, Configuration->TreeDensity);
}

void UVoxelChunkManager::GetVoxelTreeBlocks(const FVoxelTreeInstance& Tree, TArray<FVoxelTreeVoxel>& OutBlocks) const
{
	OutBlocks.Reset();
	if (!Configuration)
	{
		return;
	}
	FVoxelTreeQuery::GetBlocks(*Configuration, Tree, [this](const FVector& P) { return GetVoxelAt(P); }, OutBlocks);
}

int32 UVoxelChunkManager::FellVoxelTree(const FVoxelTreeInstance& Tree, bool bKeepStump)
{
	if (!EditManager || !Tree.IsValid())
	{
		return 0;
	}
	TArray<FVoxelTreeVoxel> Blocks;
	GetVoxelTreeBlocks(Tree, Blocks);
	// Felling is gameplay, as chopping a scatter tree is: it stays out of the undo history (as POI stamps and the flood do).
	EditManager->BeginEditOperation(TEXT("Fell voxel tree"), /*bAddToUndoHistory=*/false);
	int32 Removed = 0;
	for (const FVoxelTreeVoxel& Block : Blocks)
	{
		if (bKeepStump && Block.bTrunk && Block.GlobalVoxel.Z == Tree.BaseVoxel.Z)
		{
			continue;
		}
		EditManager->ApplyEdit(GlobalVoxelToWorldCentre(Block.GlobalVoxel), FVoxelData::Air(), EEditMode::Set);
		++Removed;
	}
	EditManager->EndEditOperation();
	return Removed;
}

FVector UVoxelChunkManager::GetSpawnPosition() const
{
	if (!Configuration)
	{
		return FVector::ZeroVector;
	}
	if (!WorldMode || Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return Configuration->WorldOrigin;
	}
	// The configuration's point gives the direction; the terrain along it is the generated one, a POI's pad included (SP-B11,
	// SP-B10).
	const FVector Surface = GetGeneratedSurfacePoint(Configuration->GetPlanetSpawnPosition());
	return Surface + GetUpVectorAt(Surface) * Configuration->PlanetSpawnAltitude;
}

FVoxelWaterLevels UVoxelChunkManager::GetWaterLevels() const
{
	// The one builder (the water plan's W2), from the configuration as it is now: the sea is its one body.
	return Configuration ? FVoxelWaterLevels::FromConfig(*Configuration) : FVoxelWaterLevels();
}

FVoxelSeaSurface UVoxelChunkManager::GetSeaSurface() const
{
	return GetWaterLevels().GetSea();
}

float UVoxelChunkManager::GetSeaDepthAt(const FVector& WorldPos) const
{
	// The sample's depth: FVoxelWaterSample::NoWaterDepth (-1e9) where there is no water.
	return static_cast<float>(GetWaterLevels().GetDepth(WorldPos));
}

// ==================== Lakes and river reaches (the hydrology plan's H1) ====================

void UVoxelChunkManager::AddWaterBody(const FVoxelWaterBody& Body)
{
	const bool bLake = Body.Kind == EVoxelWaterBodyKind::Lake && Body.Lake.IsValid() && Body.Lake->NumCells() > 0;
	const bool bReach = Body.Kind == EVoxelWaterBodyKind::Reach && Body.Reach.IsValid() && Body.Reach->NumSegments() > 0;
	if ((!bLake && !bReach) || Body.Id == FVoxelWaterBody::SeaId)
	{
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("AddWaterBody: body %u was not added: a body is a lake with a footprint or a river reach with a segment, and its id is not the sea's (0)."),
			Body.Id);
		return;
	}
	NoteConditioningSourceRegistered(TEXT("A water body"));
	WaterBodySources.AddBody(Body);
	EnsureWaterPropagation();

	const bool bRadial = bLake ? Body.Lake->IsRadial() : Body.Reach->IsRadial();
	if (bLake)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Added %s water body %u: a lake at level %.0f over %d cells of %.0f uu; %d total."),
			bRadial ? TEXT("planet") : TEXT("heightmap"), Body.Id, Body.Level, Body.Lake->NumCells(), Body.Lake->GetCellSize(), WaterBodySources.GetBodies().Num());
	}
	else
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Added %s water body %u: a river reach of %d segments, surface %.0f down to %.0f, footprint to %.0f uu, speed %.0f uu/s; %d total."),
			bRadial ? TEXT("planet") : TEXT("heightmap"), Body.Id, Body.Reach->NumSegments(), Body.Reach->GetMaxLevel(), Body.Reach->GetMinLevel(),
			Body.Reach->GetReach(), Body.Reach->GetFlowSpeed(), WaterBodySources.GetBodies().Num());
	}

	const bool bPlanet = Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet;
	if (Configuration && bRadial != bPlanet)
	{
		// A body of the other kind is kept but never applies (each kind's gather skips the other).
		UE_LOG(LogVoxelStreaming, Warning, TEXT("AddWaterBody: a %s body in a %s world has no effect (a planet body's footprint is on the sphere: FVoxelWaterLake::MakeOnSphere, a radial FVoxelWaterReach)."),
			bRadial ? TEXT("planet") : TEXT("heightmap"), bPlanet ? TEXT("planet") : TEXT("heightmap"));
		return;
	}

	// Where the body reaches: its cap on a planet, its footprint's box on a heightmap world.
	if (bPlanet)
	{
		FVector CapDirection;
		double CapAngle = 0.0;
		const double PlanetRadius = FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetRadius;
		if (bLake ? Body.Lake->GetCap(CapDirection, CapAngle) : Body.Reach->GetPolyline().GetCap(PlanetRadius, Body.Reach->GetReach(), CapDirection, CapAngle))
		{
			NotifyWaterBodiesChangedOnSphere(CapDirection, CapAngle);
		}
	}
	else
	{
		const FBox2D Bounds = bLake ? Body.Lake->GetBounds2D() : Body.Reach->GetPolyline().GetBounds2D(Body.Reach->GetReach());
		if (Bounds.bIsValid)
		{
			NotifyWaterBodiesChanged(Bounds);
		}
	}
}

void UVoxelChunkManager::AddWaterBodySource(IVoxelWaterBodySource* Source)
{
	if (!Source)
	{
		return;
	}
	NoteConditioningSourceRegistered(TEXT("A water body source"));
	WaterBodySources.AddSource(Source);
	EnsureWaterPropagation();
	// A source's bodies may lie anywhere.
	BroadcastWaterBodiesChanged(FVoxelConditioningRegion::Everywhere());
}

void UVoxelChunkManager::RemoveWaterBodySource(IVoxelWaterBodySource* Source)
{
	const int32 Before = WaterBodySources.NumSources();
	WaterBodySources.RemoveSource(Source);
	if (WaterBodySources.NumSources() != Before)
	{
		BroadcastWaterBodiesChanged(FVoxelConditioningRegion::Everywhere());
	}
}

TSharedPtr<const IVoxelWaterBodySource, ESPMode::ThreadSafe> UVoxelChunkManager::GetThreadSafeWaterBodySource() const
{
	return HydrologyNetwork;
}

void UVoxelChunkManager::StartHydrology()
{
	if (!Configuration || !WorldMode.IsValid())
	{
		return;
	}
	if (!FVoxelHydrology::IsEnabled(*Configuration))
	{
		return;
	}
	const FVoxelHydrologyGround Ground = FVoxelHydrologyGround::FromConfig(*Configuration, WorldMode.ToSharedRef());
	HydrologyNetwork = MakeShared<FVoxelHydrologyNetwork, ESPMode::ThreadSafe>(Ground, Configuration->HydrologyConfiguration->Settings, Configuration->ViewDistance);
	AddWaterBodySource(HydrologyNetwork.Get());
	AddTerrainConditioner(HydrologyNetwork.Get());

	// Where the world will first stream: the level's player starts; with none, the world's origin (where a game mode
	// puts a player that finds no start); and a pawn that stands already. The bodies within the warm-up's radius of
	// each are worked out now, in parallel, so no chunk's request and no spawn search waits for one. A place is a
	// column: world X and Y, or on a planet the direction from its centre.
	TArray<FVector> Centres;
	// A position deep inside a planet names no direction on it (a level's player start at the planet's centre): no start.
	const auto AddCentre = [this, &Ground, &Centres](const FVector& Location)
	{
		if (!Ground.bRadial || FVector::Dist(Location, Ground.PlanetCenter) > 0.5 * Ground.PlanetRadius)
		{
			Centres.AddUnique(HydrologyNetwork->GetPlaceOf(Location));
		}
	};
	if (const UWorld* World = GetWorld())
	{
		for (TActorIterator<APlayerStart> It(World); It; ++It)
		{
			AddCentre(It->GetActorLocation());
		}
		for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
		{
			if (const APlayerController* Controller = It->Get())
			{
				if (const APawn* Pawn = Controller->GetPawn())
				{
					AddCentre(Pawn->GetActorLocation());
				}
			}
		}
	}
	if (Ground.bRadial)
	{
		// A planet streams first around its spawn position (the configuration's: the point over the datum, which asks
		// no generated ground and so no body before the warm-up).
		AddCentre(Configuration->GetPlanetSpawnPosition());
	}
	if (Centres.Num() == 0)
	{
		Centres.Add(HydrologyNetwork->GetPlaceOf(FVector::ZeroVector));
	}
	const double Start = FPlatformTime::Seconds();
	const double Radius = HydrologyNetwork->GetWarmUpRadius();
	const int32 Worked = HydrologyNetwork->WarmUpAround(Centres, Radius, /*bWait=*/true);
	const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
	const FVoxelHydrologyStats Stats = HydrologyNetwork->GetStats();
	const FVoxelHydrologySettings& Settings = HydrologyNetwork->GetSettings();
	UE_LOG(LogVoxelStreaming, Log,
		TEXT("Hydrology: on (version %d, settings %08X: a cell of %d voxels, a spring every %d cells, rivers of %.0f to %.0f uu). %d tile(s) worked out around %d start(s) within %.0f uu in %.1f ms: %d spring(s), %d river(s) in %d system(s) (%d refused) with %d river reach(es), %d lake(s) kept of %d hollow(s)."),
		FVoxelHydrology::Version, Configuration->HydrologyConfiguration->Settings.GetGenerationHash(), Settings.CellVoxels, Settings.SpringSpacingCells,
		Settings.MinRiverLength, Settings.MaxRiverLength, Worked, Centres.Num(), Radius, Ms,
		Stats.Springs, Stats.Rivers, Stats.Systems, Stats.RefusedSystems, Stats.Reaches, Stats.KeptLakes, Stats.Lakes);
}

void UVoxelChunkManager::StopHydrology()
{
	if (HydrologyNetwork.IsValid())
	{
		HydrologyNetwork->Shutdown();
		WaterBodySources.RemoveSource(HydrologyNetwork.Get());
		ConditioningSources.RemoveConditioner(HydrologyNetwork.Get());
		HydrologyNetwork.Reset();
	}
	HydrologyWarmedAt.Reset();
	HydrologyWarmedFrame = 0;
	bHydrologyBodiesArrived = false;
	HydrologyMeshesFrame = 0;
}

void UVoxelChunkManager::UpdateHydrology()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateHydrology);
	if (!HydrologyNetwork.IsValid())
	{
		return;
	}
	HydrologyNetwork->MarkStarted();
	// The viewers: the streaming viewer and a server's further ones, each by its place (its column; a planet: its direction).
	TArray<FVector, TInlineAllocator<4>> Centres;
	Centres.Add(HydrologyNetwork->GetPlaceOf(CurrentViewerPosition));
	for (const FVoxelFurtherViewer& Viewer : FurtherViewers)
	{
		Centres.Add(HydrologyNetwork->GetPlaceOf(Viewer.Position));
	}
	const double PlaceScale = HydrologyNetwork->GetGround().bRadial ? HydrologyNetwork->GetGround().PlanetRadius : 1.0;
	// Asked again when a viewer has moved a quarter of a tile, when the viewers changed, and every few seconds (the
	// queue is not kept across a tile that was dropped from the cache).
	const double Step = 0.25 * HydrologyNetwork->GetSettings().TileCells * HydrologyNetwork->GetSettings().CellVoxels * FMath::Max(static_cast<double>(Configuration->VoxelSize), 1.0);
	bool bAsk = HydrologyWarmedAt.Num() != Centres.Num() || CurrentFrame - HydrologyWarmedFrame >= 300;
	for (int32 Index = 0; Index < Centres.Num() && !bAsk; ++Index)
	{
		bAsk = PlaceScale * FVector::Distance(Centres[Index], HydrologyWarmedAt[Index]) > Step;
	}
	if (bAsk)
	{
		HydrologyWarmedAt = TArray<FVector>(Centres);
		HydrologyWarmedFrame = CurrentFrame;
		// The near disc first: what the chunks' requests ask for. Then the far one, for what draws far away.
		HydrologyNetwork->WarmUpAround(Centres, HydrologyNetwork->GetWarmUpRadius(), /*bWait=*/false);
		HydrologyNetwork->WarmUpAround(Centres, HydrologyNetwork->GetFarRadius(), /*bWait=*/false);
	}

	// A tile that arrived with a body after a reader had taken what was at hand there: the far field's patches and the
	// map's tiles draw again. What asks for every body (a chunk's request, a point, scatter) was answered whole when
	// it asked, so nothing it kept is dropped.
	TArray<FVoxelConditioningRegion> Arrived;
	HydrologyNetwork->TakeAnnouncements(Arrived);
	for (const FVoxelConditioningRegion& Region : Arrived)
	{
		if (FarField)
		{
			FVoxelFarFieldRegion FarRegion;
			FarRegion.bCap = Region.bCap;
			FarRegion.Direction = Region.Direction;
			FarRegion.AngularRadius = Region.AngularRadius;
			FarRegion.Box = Region.Box;
			FarField->InvalidateRegion(FarRegion);
		}
		OnWaterBodiesChanged.Broadcast(Region);
		BroadcastTerrainConditioningChanged(Region);
	}
	// The drawn bodies are gathered over a distance wider than a gather may queue: again when tiles arrived with
	// bodies, and no more often than twice a second while they keep arriving.
	bHydrologyBodiesArrived |= HydrologyNetwork->TakeBodiesArrived();
	if (bHydrologyBodiesArrived && CurrentFrame - HydrologyMeshesFrame >= 30)
	{
		bHydrologyBodiesArrived = false;
		HydrologyMeshesFrame = CurrentFrame;
		bWaterBodyMeshesDirty = true;
	}
}

void UVoxelChunkManager::BroadcastWaterBodiesChanged(const FVoxelConditioningRegion& Region)
{
	// What was kept from the water levels: the point gather's snapshots, the readers of the chunks' water columns and
	// the LOD window's column slabs.
	WaterPointCache.Reset();
	ChunkWaterReaders.Reset();
	LastChunkWaterReader = INDEX_NONE;
	// The drawn bodies are gathered again on the next tick.
	bWaterBodyMeshesDirty = true;
	if (LODStrategy)
	{
		LODStrategy->NotifyWaterChanged();
	}
	OnWaterBodiesChanged.Broadcast(Region);
}

void UVoxelChunkManager::NotifyWaterBodiesChanged(const FBox2D& Region)
{
	if (FarField && Region.bIsValid && !(Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet))
	{
		// The far field's patches there are built again with the water over them (the underwater materials).
		FVoxelFarFieldRegion FarRegion;
		FarRegion.Box = Region;
		FarField->InvalidateRegion(FarRegion);
	}
	BroadcastWaterBodiesChanged(FVoxelConditioningRegion::OfBox(Region));
}

void UVoxelChunkManager::NotifyWaterBodiesChangedOnSphere(const FVector& Direction, double AngularRadius)
{
	if (FarField && Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet)
	{
		FVoxelFarFieldRegion FarRegion;
		FarRegion.bCap = true;
		FarRegion.Direction = Direction.GetSafeNormal();
		FarRegion.AngularRadius = AngularRadius;
		FarField->InvalidateRegion(FarRegion);
	}
	BroadcastWaterBodiesChanged(FVoxelConditioningRegion::OfCap(Direction, AngularRadius));
}

FVoxelWaterLevels UVoxelChunkManager::GatherWaterLevels(const FBox& Box, EVoxelConditioningGather Need) const
{
	const FVoxelWaterLevels Sea = GetWaterLevels();
	if (WaterBodySources.IsEmpty() || !Configuration)
	{
		return Sea;
	}
	++WaterGatherStats.BoxGathers;
	// The bodies whose footprints may reach the box's columns: on a planet the cap the box subtends
	// (GetPlanetCapOfBox), on a heightmap world its XY region.
	TArray<FVoxelWaterBody> Bodies;
	FVector CapDirection;
	double CapAngle = 0.0;
	if (GetPlanetCapOfBox(Box, CapDirection, CapAngle))
	{
		WaterBodySources.GatherOnSphere(CapDirection, CapAngle, Sea.GetFrame().DatumRadius, Need, Bodies);
	}
	else
	{
		WaterBodySources.GatherForRegion(FBox2D(FVector2D(Box.Min.X, Box.Min.Y), FVector2D(Box.Max.X, Box.Max.Y)), Need, Bodies);
	}
	return FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), Box, MoveTemp(Bodies));
}

FVoxelWaterLevels UVoxelChunkManager::GatherWaterLevelsOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need) const
{
	const FVoxelWaterLevels Sea = GetWaterLevels();
	if (WaterBodySources.IsEmpty() || !Configuration || Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return Sea;
	}
	++WaterGatherStats.BoxGathers;
	TArray<FVoxelWaterBody> Bodies;
	WaterBodySources.GatherOnSphere(Direction, AngularRadius, Sea.GetFrame().DatumRadius, Need, Bodies);
	// The bounds the snapshot holds over: a box around the cap on the datum sphere, or the world for a cap past a quarter turn.
	const FVoxelWaterFrame& Frame = Sea.GetFrame();
	const FBox Bounds = AngularRadius >= UE_DOUBLE_HALF_PI ? FVoxelWaterLevels::WholeWorld()
		: FBox::BuildAABB(Frame.Center + Direction.GetSafeNormal() * Frame.DatumRadius, FVector(Frame.DatumRadius * (FMath::Sin(AngularRadius) + 1.0 - FMath::Cos(AngularRadius))));
	return FVoxelWaterLevels::Make(Sea.GetSea(), Frame, Bounds, MoveTemp(Bodies));
}

FVoxelWaterLevels UVoxelChunkManager::GatherWaterLevelsForChunk(const FIntVector& ChunkCoord) const
{
	return GatherWaterLevels(GetChunkWorldBox(ChunkCoord), EVoxelConditioningGather::Complete);
}

FVoxelWaterLevels UVoxelChunkManager::GatherWaterLevelsForChunkReader(const FBox& ChunkBox) const
{
	// Two voxels: an extraction tests points on the chunk's faces and reads the voxels past them
	const FBox PointsBox = ChunkBox.ExpandBy(2.0 * (Configuration ? Configuration->VoxelSize : 100.0f));
	// On a relief world, and by the relief's water margin: the keep weight at each of those points reads the bodies within
	// the margin of it, as the generation requests of the chunk and its neighbours gathered them; no relief, no growth
	const FVoxelRelief3DParams* Relief = WorldMode.IsValid() ? WorldMode->GetRelief3D() : nullptr;
	return GatherWaterLevels(FVoxelRelief3D::GrowWaterGatherBox(PointsBox, Relief), EVoxelConditioningGather::Complete);
}

FVoxelWaterLevelRange UVoxelChunkManager::GetWaterRange(const FBox& Box, EVoxelConditioningGather Need) const
{
	if (WaterBodySources.IsEmpty())
	{
		return GetWaterLevels().GetRange(Box);
	}
	// A planet's reader that takes what is at hand over a wide box (the LOD window's near disk, at every update): where
	// every source gives its levels' range without listing its bodies (a world with generated ponds and brooks holds
	// thousands), the range is the sea's and the hand-placed bodies' with the sources' levels over it.
	FVector CapDirection;
	double CapAngle = 0.0;
	if (Need == EVoxelConditioningGather::Ready && WaterBodySources.NumSources() > 0 && GetPlanetCapOfBox(Box, CapDirection, CapAngle))
	{
		bool bAny = false;
		double MinLevel = 0.0, MaxLevel = 0.0;
		if (WaterBodySources.GetSourcesLevelRangeAtHandOnSphere(CapDirection, CapAngle, bAny, MinLevel, MaxLevel))
		{
			const FVoxelWaterLevels Sea = GetWaterLevels();
			TArray<FVoxelWaterBody> Placed;
			for (const FVoxelWaterBody& Body : WaterBodySources.GetBodies())
			{
				if (Body.MeetsCap(CapDirection, CapAngle, Sea.GetFrame().DatumRadius))
				{
					Placed.Add(Body);
				}
			}
			FVoxelWaterLevelRange Range = FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), Box, MoveTemp(Placed)).GetRange(Box);
			if (bAny)
			{
				Range.MinLevel = Range.bAny ? FMath::Min(Range.MinLevel, MinLevel) : MinLevel;
				Range.MaxLevel = Range.bAny ? FMath::Max(Range.MaxLevel, MaxLevel) : MaxLevel;
				Range.bAny = true;
				Range.bUniform = false;
			}
			return Range;
		}
	}
	return GatherWaterLevels(Box, Need).GetRange(Box);
}

const FVoxelWaterLevels& UVoxelChunkManager::FindOrGatherWaterAt(const FVector& WorldPos) const
{
	// The place: a cell a chunk across. On a heightmap world a column of the world (the bodies are gathered by XY); on a
	// planet a cube, whose cap the gather takes.
	const double CellSize = FMath::Max(static_cast<double>(Configuration->GetChunkWorldSize()), 1.0);
	const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
	const FIntVector Cell(FMath::FloorToInt32(WorldPos.X / CellSize), FMath::FloorToInt32(WorldPos.Y / CellSize),
		bPlanet ? FMath::FloorToInt32(WorldPos.Z / CellSize) : 0);
	++WaterGatherStats.PointSamples;
	++WaterPointClock;
	int32 Oldest = 0;
	for (int32 Index = 0; Index < WaterPointCache.Num(); ++Index)
	{
		FWaterPointSnapshot& Kept = WaterPointCache[Index];
		if (Kept.Cell == Cell)
		{
			Kept.LastUsed = WaterPointClock;
			return Kept.Levels;
		}
		if (Kept.LastUsed < WaterPointCache[Oldest].LastUsed)
		{
			Oldest = Index;
		}
	}
	++WaterGatherStats.PointGathers;
	const FVector Min(Cell.X * CellSize, Cell.Y * CellSize, bPlanet ? Cell.Z * CellSize : -UE_LARGE_WORLD_MAX);
	const FVector Max(Min.X + CellSize, Min.Y + CellSize, bPlanet ? Min.Z + CellSize : UE_LARGE_WORLD_MAX);
	// Gathered before a slot is taken: a source answers a complete gather from its own data and must not ask for water,
	// but the slots are not held across its call either way.
	FVoxelWaterLevels Gathered = GatherWaterLevels(FBox(Min, Max), EVoxelConditioningGather::Complete);
	FWaterPointSnapshot& Slot = (WaterPointCache.Num() < WaterPointCacheSize || !WaterPointCache.IsValidIndex(Oldest))
		? WaterPointCache.AddDefaulted_GetRef() : WaterPointCache[Oldest];
	Slot.Cell = Cell;
	Slot.Levels = MoveTemp(Gathered);
	Slot.LastUsed = WaterPointClock;
	return Slot.Levels;
}

FVoxelWaterLevels UVoxelChunkManager::GatherWaterLevelsAt(const FVector& WorldPos) const
{
	if (WaterBodySources.IsEmpty() || !Configuration)
	{
		return GetWaterLevels();
	}
	return FindOrGatherWaterAt(WorldPos);
}

bool UVoxelChunkManager::SampleWater(const FVector& WorldPos, FVoxelWaterSample& Out) const
{
	// The sea alone: its own arithmetic, as before the hydrology plan.
	if (WaterBodySources.IsEmpty() || !Configuration)
	{
		return GetWaterLevels().Sample(WorldPos, Out);
	}
	return FindOrGatherWaterAt(WorldPos).Sample(WorldPos, Out);
}

double UVoxelChunkManager::GetWaterDepth(const FVector& WorldPos) const
{
	if (WaterBodySources.IsEmpty() || !Configuration)
	{
		return GetWaterLevels().GetDepth(WorldPos);
	}
	return FindOrGatherWaterAt(WorldPos).GetDepth(WorldPos);
}

float UVoxelChunkManager::GetWaterDepthAt(const FVector& WorldPos) const
{
	return static_cast<float>(GetWaterDepth(WorldPos));
}

void UVoxelChunkManager::EnsureWaterPropagation()
{
	if (WaterPropagation || !Configuration || !EditManager)
	{
		return;
	}
	const FVoxelWaterLevels WaterLevels = GetWaterLevels();
	if (WaterLevels.HasWater() || HasWaterBodies())
	{
		WaterPropagation = NewObject<UVoxelWaterPropagation>(this);
		WaterPropagation->Initialize(this, EditManager, WaterLevels);
	}
}

FVoxelChunkWaterReader* UVoxelChunkManager::FindChunkWaterReader(const FIntVector& ChunkCoord) const
{
	if (WaterBodySources.IsEmpty() || !Configuration)
	{
		return nullptr;
	}
	++ChunkWaterReaderClock;
	// The chunk asked last, first: a flood asks voxel after voxel of one chunk.
	if (ChunkWaterReaders.IsValidIndex(LastChunkWaterReader) && ChunkWaterReaders[LastChunkWaterReader].Chunk == ChunkCoord)
	{
		ChunkWaterReaders[LastChunkWaterReader].LastUsed = ChunkWaterReaderClock;
		return ChunkWaterReaders[LastChunkWaterReader].Reader.Get();
	}
	int32 Oldest = 0;
	for (int32 Index = 0; Index < ChunkWaterReaders.Num(); ++Index)
	{
		FChunkWaterReaderSlot& Kept = ChunkWaterReaders[Index];
		if (Kept.Chunk == ChunkCoord)
		{
			Kept.LastUsed = ChunkWaterReaderClock;
			LastChunkWaterReader = Index;
			return Kept.Reader.Get();
		}
		if (Kept.LastUsed < ChunkWaterReaders[Oldest].LastUsed)
		{
			Oldest = Index;
		}
	}

	// The water over the chunk's own box: a reader where one level does not hold over it, none where it does. This is
	// the request's gather and test on a world without the 3D relief (BuildChunkGenerationRequest). On a relief world the
	// request gathers over the box grown by the relief's water margin, so it can carry the bodies for a chunk whose own
	// water is uniform; that chunk gets no reader here, and the one level answers for each of its own columns as the
	// request's rows do.
	TSharedPtr<FVoxelChunkWaterReader> Reader;
	FVoxelWaterLevels Gathered = GatherWaterLevelsForChunk(ChunkCoord);
	if (!Gathered.GetRange(GetChunkWorldBox(ChunkCoord)).bUniform)
	{
		const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
		const FVoxelWaterFrame& WaterFrame = Gathered.GetFrame();
		Reader = MakeShared<FVoxelChunkWaterReader>(Gathered, FVoxelChunkWaterFrame::Make(ChunkCoord, Configuration->ChunkSize,
			Configuration->VoxelSize, Configuration->WorldOrigin, bPlanet, WaterFrame.Center, WaterFrame.DatumRadius));
		++WaterGatherStats.ChunkReaders;
	}
	const int32 SlotIndex = (ChunkWaterReaders.Num() < ChunkWaterReaderCacheSize || !ChunkWaterReaders.IsValidIndex(Oldest))
		? ChunkWaterReaders.AddDefaulted() : Oldest;
	FChunkWaterReaderSlot& Slot = ChunkWaterReaders[SlotIndex];
	Slot.Chunk = ChunkCoord;
	Slot.Reader = MoveTemp(Reader);
	Slot.LastUsed = ChunkWaterReaderClock;
	LastChunkWaterReader = SlotIndex;
	return Slot.Reader.Get();
}

bool UVoxelChunkManager::IsVoxelUnderWater(const FIntVector& ChunkCoord, const FIntVector& Local) const
{
	if (!Configuration)
	{
		return false;
	}
	if (FVoxelChunkWaterReader* Reader = FindChunkWaterReader(ChunkCoord))
	{
		return Reader->IsVoxelUnder(Local);
	}
	// One level over the chunk: the sea's own test at the voxel's sample point, in world space (G19).
	return GetWaterLevels().IsUnder(Configuration->WorldOrigin
		+ FVector(ChunkCoord * Configuration->ChunkSize + Local) * Configuration->VoxelSize);
}

FBox UVoxelChunkManager::GetChunkWorldBox(const FIntVector& ChunkCoord) const
{
	if (!Configuration)
	{
		return FBox(ForceInit);
	}
	const double ChunkWorldSize = Configuration->GetChunkWorldSize();
	const FVector ChunkOrigin = Configuration->WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize;
	return FBox(ChunkOrigin, ChunkOrigin + FVector(ChunkWorldSize));
}

double UVoxelChunkManager::ComputePlanetKillZ(double CurrentKillZ, const FVoxelWorldBounds& Bounds, double Margin)
{
	if (Bounds.Shape != EVoxelWorldBoundsShape::Shell)
	{
		return CurrentKillZ;
	}
	// The world reaches up to the orbit ceiling (spherical Phase 6): KillZ goes below that, not below the terrain.
	const double Reach = FMath::Max(Bounds.OrbitRadius, static_cast<double>(Bounds.OuterRadius));
	const double Below = Bounds.Center.Z - Reach - FMath::Max(Margin, 0.0);
	return FMath::Min(CurrentKillZ, Below);
}

void UVoxelChunkManager::ApplyPlanetKillZ()
{
	UWorld* World = GetWorld();
	AWorldSettings* Settings = World ? World->GetWorldSettings() : nullptr;
	if (!Settings || !WorldMode || !Configuration || Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return;
	}
	// The engine's KillZ is a Z plane: a planet bigger than it reaches would lose its southern hemisphere to it, and a pawn
	// flying over that hemisphere would die at any altitude. Below the orbit ceiling it never touches the planet or the
	// space around it, and bodies that leave the world along world -Z are still removed.
	const FVoxelWorldBounds Bounds = WorldMode->GetWorldBounds();
	const double NewKillZ = ComputePlanetKillZ(Settings->KillZ, Bounds, Configuration->GetChunkWorldSize());
	if (NewKillZ < Settings->KillZ)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("Planet: KillZ moved from %.0f to %.0f, below the planet's world (centre Z %.0f, orbit radius %.0f)."),
			Settings->KillZ, NewKillZ, Bounds.Center.Z, Bounds.OrbitRadius);
		Settings->KillZ = static_cast<float>(NewKillZ);
	}
}

FVoxelWorldFingerprint UVoxelChunkManager::GetWorldFingerprint() const
{
	return Configuration ? FVoxelWorldModeFactory::MakeFingerprint(*Configuration) : FVoxelWorldFingerprint();
}

double UVoxelChunkManager::GetDistanceToWorldEdge(double WorldX, double WorldY) const
{
	return WorldMode ? WorldMode->GetWorldBounds().GetDistanceToEdgeXY(WorldX, WorldY) : TNumericLimits<double>::Max();
}

// ==================== World Boundary (WM-I5) ====================

void UVoxelChunkManager::RebuildWorldBoundary()
{
	WorldBoundary.Destroy();

	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	if (!Configuration || !WorldMode || !World || !World->IsGameWorld() || !Owner || !Configuration->bWorldBoundary)
	{
		return;
	}
	WorldBoundary.Build(Owner, GetBoundaryWallBounds(*WorldMode), Configuration->GetChunkWorldSize(),
		CVarWorldBoundary.GetValueOnGameThread() != 0);
}

FVoxelWorldBounds UVoxelChunkManager::GetBoundaryWallBounds(const IVoxelWorldMode& WorldMode)
{
	// The walls stand on the lowest ground's bound, as they did before a world could go deeper (D228)
	FVoxelWorldBounds Bounds = WorldMode.GetWorldBounds();
	Bounds.MinZ = static_cast<float>(WorldMode.GetSurfaceMinZ());
	return Bounds;
}

void UVoxelChunkManager::SetWorldBoundaryCollisionEnabled(bool bEnabled)
{
	WorldBoundary.SetCollisionEnabled(bEnabled);
}

// ==================== Far Ocean (WM-E1) ====================

uint8 UVoxelChunkManager::ResolveFarSeabedMaterial(const FIslandBowlParams& Island) const
{
	// The material generation gives the seabed a little past the edge, the most common one around the island: the
	// same surface pipeline as the map and scatter (FVoxelSurfaceQuery).
	if (!Configuration)
	{
		return 0;
	}
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Configuration->BiomeConfiguration);
	const float Distance = FMath::Clamp(Island.SeabedSlopeWidth * 0.5f, 500.0f, 20000.0f);
	TMap<uint8, int32> Votes;
	constexpr int32 Samples = 48;
	for (int32 i = 0; i < Samples; ++i)
	{
		const float Angle = UE_TWO_PI * (i + 0.5f) / Samples;
		const FVector2D Dir(FMath::Cos(Angle), FMath::Sin(Angle));
		// Out from the centre to the footprint's edge (a rectangle's too: its larger-axis distance grows along the ray).
		float Edge = Island.GetTotalExtent();
		if (Island.Shape == EIslandShape::Rectangle)
		{
			const float SX = FMath::Abs(Dir.X) > KINDA_SMALL_NUMBER ? Island.GetTotalExtentX() / FMath::Abs(Dir.X) : TNumericLimits<float>::Max();
			const float SY = FMath::Abs(Dir.Y) > KINDA_SMALL_NUMBER ? Island.GetTotalExtentY() / FMath::Abs(Dir.Y) : TNumericLimits<float>::Max();
			Edge = FMath::Min(SX, SY);
		}
		const FVector2D P = FVector2D(Island.CenterX, Island.CenterY) + Dir * (Edge + Distance);
		const float Height = FIslandBowlWorldMode::GetSeabedHeight(
			FIslandBowlWorldMode::GetDistancePastEdge(P.X, P.Y, Island), Island);
		uint8 Material = 0;
		if (Configuration->bEnableBiomes && Snapshot.bIsValid)
		{
			uint8 Biome = 0;
			// The water over the seabed sample (an island's sea is a plane: its level is a world Z).
			FVoxelWaterSample Water;
			const bool bWater = SampleWater(FVector(P.X, P.Y, Height), Water);
			FVoxelSurfaceQuery::QuerySurfaceConditions(P.X, P.Y, Height, Configuration->VoxelSize, Snapshot,
				Configuration->GetNoiseParams().Seed, bWater, static_cast<float>(Water.SurfaceLevel), Material, Biome);
		}
		else if (WorldMode)
		{
			Material = WorldMode->GetMaterialAtDepth(FVector(P.X, P.Y, Height), Height, 0.0f);
		}
		++Votes.FindOrAdd(Material);
	}
	uint8 Best = 0;
	int32 BestVotes = -1;
	for (const TPair<uint8, int32>& Vote : Votes)
	{
		if (Vote.Value > BestVotes)
		{
			Best = Vote.Key;
			BestVotes = Vote.Value;
		}
	}
	return Best;
}

void UVoxelChunkManager::RebuildFarOcean()
{
	FarOcean.Destroy();

	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	// Visual only: a dedicated server draws nothing.
	if (!Configuration || !WorldMode || !World || !World->IsGameWorld() || !Owner || World->GetNetMode() == NM_DedicatedServer
		|| Configuration->WorldMode != EWorldMode::IslandBowl || !Configuration->bIslandFarOcean)
	{
		return;
	}
	const FVoxelWorldBounds Bounds = WorldMode->GetWorldBounds();
	if (Bounds.Shape != EVoxelWorldBoundsShape::Circle && Bounds.Shape != EVoxelWorldBoundsShape::Rectangle)
	{
		return;
	}
	const double StartTime = FPlatformTime::Seconds();
	const FIslandBowlParams Island = FVoxelWorldModeFactory::MakeIslandParams(*Configuration);
	FVoxelFarOceanSettings FarOceanSettings;
	FarOceanSettings.Bounds = Bounds;
	FarOceanSettings.GridOrigin = FVector2D(Configuration->WorldOrigin.X, Configuration->WorldOrigin.Y);
	FarOceanSettings.ColumnSize = Configuration->GetChunkWorldSize();
	FarOceanSettings.VoxelSize = Configuration->VoxelSize;
	// The far ocean draws the sea body itself: its plane, where FVoxelWaterMesher puts the water tiles.
	const FVoxelSeaSurface Sea = GetWaterLevels().GetSea();
	FarOceanSettings.WaterZ = Sea.PlaneZ;
	FarOceanSettings.OuterDistance = Configuration->IslandFarOceanDistance;
	FarOceanSettings.SeabedSlopeWidth = Island.SeabedSlopeWidth;
	// Half a voxel under the profile: the voxel seabed past the edge is the profile itself (no noise there), which
	// Marching Cubes and Dual Contouring follow within a few uu, so the drawn seabed stays hidden wherever the real one
	// is loaded and shows where it is not. Kept small because the loaded seabed shadows it along its edge in a strip
	// about this wide (1.5 voxels drew a dark line there).
	FarOceanSettings.SeabedOffset = 0.5 * Configuration->VoxelSize;
	FarOceanSettings.SeabedHeight = [Island](double Distance)
	{
		return static_cast<double>(FIslandBowlWorldMode::GetSeabedHeight(static_cast<float>(Distance), Island));
	};
	FarOceanSettings.SeabedMaterialID = ResolveFarSeabedMaterial(Island);

	// The water needs the water tiles' material (without it the world actor draws its fallback plane).
	const bool bWater = Sea.bEnabled && Configuration->WaterMeshMaterial;
	FarOcean.Build(Owner, FarOceanSettings, MeshRenderer ? MeshRenderer->GetSurfaceMaterial() : nullptr,
		bWater ? Configuration->WaterMeshMaterial.Get() : nullptr, CVarFarOcean.GetValueOnGameThread() != 0, CurrentViewerPosition,
		StartTime);
}

void UVoxelChunkManager::SetFarOceanVisible(bool bVisible)
{
	FarOcean.SetVisible(bVisible);
}

// ==================== Planet Ocean (spherical SP-E2) ====================

void UVoxelChunkManager::RebuildPlanetOcean()
{
	PlanetOcean.Destroy();

	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	// Visual only: a dedicated server draws nothing. The shell is the sea body itself: a sphere at the sea's radius.
	const FVoxelSeaSurface Sea = GetWaterLevels().GetSea();
	if (!Configuration || !World || !World->IsGameWorld() || !Owner || World->GetNetMode() == NM_DedicatedServer
		|| Configuration->WorldMode != EWorldMode::SphericalPlanet || !Sea.bEnabled)
	{
		return;
	}
	if (!Configuration->WaterMeshMaterial)
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("Planet ocean: not drawn, the configuration has no WaterMeshMaterial."));
		return;
	}
	const FVoxelPlanetOceanSettings& PlanetOceanSettings = PlanetOcean.GetSettings();
	if (FVoxelFarField::ShouldDrawSea(Sea.Radius, PlanetOceanSettings.MaxSag, PlanetOceanSettings.MinSegments,
		PlanetOceanSettings.MaxSegments))
	{
		// At scale the shell's quads sag past its budget (G40: up to 3,189 uu on a 1,000 km planet, its vertices floats of
		// size R): the far field's sea patches draw the sea instead, and no shell is built (with voxel.World.FarField 0,
		// a development switch, a big planet has no sea: code review CR1, D-CR13).
		UE_LOG(LogVoxelStreaming, Log, TEXT("Planet ocean: drawn by the far field (radius %.0f: the shell would sag %.0f uu at its %d quads a face edge)."),
			Sea.Radius, FVoxelPlanetOcean::MeasureMaxSag(Sea.Radius,
				FVoxelPlanetOcean::ChooseSegments(Sea.Radius, PlanetOceanSettings.MaxSag, PlanetOceanSettings.MinSegments,
					PlanetOceanSettings.MaxSegments)), PlanetOceanSettings.MaxSegments);
		return;
	}
	FVoxelPlanetOceanSettings Settings;
	Settings.Center = Configuration->WorldOrigin; // the planet centre (FVoxelWorldModeFactory::MakePlanetParams)
	Settings.Radius = Sea.Radius;
	Settings.VoxelSize = Configuration->VoxelSize;
	PlanetOcean.Build(Owner, Settings, Configuration->WaterMeshMaterial, CVarPlanetOcean.GetValueOnGameThread() != 0,
		CurrentViewerPosition);
}

void UVoxelChunkManager::SetPlanetOceanVisible(bool bVisible)
{
	PlanetOcean.SetVisible(bVisible);
}

// ==================== Lakes and river reaches drawn (the hydrology plan's H3) ====================

void UVoxelChunkManager::SetWaterBodyMeshesVisible(bool bVisible)
{
	WaterBodyMeshes.SetVisible(bVisible);
}

void UVoxelChunkManager::UpdateWaterBodyMeshes()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateWaterBodyMeshes);
	// The sea alone: nothing to draw here (the tiles, the far seas and the shell draw the sea).
	if (WaterBodySources.IsEmpty())
	{
		if (WaterBodyMeshes.Num() > 0)
		{
			WaterBodyMeshes.Destroy();
			WaterBodiesToFinish.Reset();
		}
		return;
	}
	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	// Visual only: a dedicated server draws nothing; and no water is drawn without a material for it.
	UMaterialInterface* LakeMaterial = Configuration ? Configuration->WaterMeshMaterial.Get() : nullptr;
	UMaterialInterface* RiverMaterial = Configuration ? Configuration->RiverMeshMaterial.Get() : nullptr;
	if (!Configuration || !World || !Owner || !(LakeMaterial || RiverMaterial)
		|| !DrawsWaterBodies(World->IsGameWorld(), World->GetNetMode() == NM_DedicatedServer))
	{
		if (WaterBodyMeshes.Num() > 0)
		{
			WaterBodyMeshes.Destroy();
			WaterBodiesToFinish.Reset();
			bWaterBodyMeshesGathered = false;
		}
		return;
	}

	// How far out a body is drawn: as far as the far field draws the ground it lies in (a road's band shows that far).
	double Reach = FMath::Max(static_cast<double>(VoxelSettings::Resolve(CVarFarFieldDistance, Configuration->FarFieldDistance)),
		4.0 * Configuration->GetChunkWorldSize());
	// A world that generates hydrology has thousands of bodies within that distance, most of them brooks under a pixel
	// wide: there a generated lake and a generated river reach are drawn out to the hydrology settings' own distances.
	// A body placed by hand is drawn as far as in any world.
	const double PlacedReach = Reach;
	double LakeReach = Reach;
	double RiverReach = Reach;
	if (HydrologyNetwork.IsValid())
	{
		LakeReach = FMath::Min(Reach, static_cast<double>(HydrologyNetwork->GetSettings().LakeDrawDistance));
		RiverReach = FMath::Min(Reach, static_cast<double>(HydrologyNetwork->GetSettings().ReachDrawDistance));
		// A valley river asks for its own distance (FVoxelWaterBody::DrawDistance): the gather reaches it
		const double ValleyReach = FMath::Min(Reach, static_cast<double>(HydrologyNetwork->GetSettings().ValleyRiverDrawDistance));
		Reach = FMath::Max3(LakeReach, RiverReach, WorldMode.IsValid() && WorldMode->GetValleyNetwork().IsValid() ? ValleyReach : 0.0);
	}
	const bool bMovedFar = bWaterBodyMeshesGathered
		&& FVector::DistSquared(CurrentViewerPosition, WaterBodyMeshGatherPosition) > FMath::Square(FMath::Min(LakeReach, RiverReach) / 8.0);
	if (!bWaterBodyMeshesDirty && bWaterBodyMeshesGathered && !bMovedFar && WaterBodiesToFinish.Num() > 0)
	{
		// The last gather's bodies not built yet (the tick budget ran out, G282): the same list again, the nearest first.
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWaterBody_Finish);
		const FVoxelWaterBodyMeshOwner::FUpdateResult Result = WaterBodyMeshes.Update(Owner, WaterBodiesToFinish, GetWaterLevels().GetFrame(),
			Configuration->VoxelSize, LakeMaterial ? LakeMaterial : RiverMaterial, RiverMaterial, CVarWaterBodyMeshes.GetValueOnGameThread() != 0,
			CurrentCameraPosition, &TickBudget);
		if (Result.Pending == 0)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("Water body meshes: %d drawn, the last %d of the gather built (%d quads)"),
				WaterBodyMeshes.Num(), Result.Built, WaterBodyMeshes.GetNumQuads());
			WaterBodiesToFinish.Reset();
		}
	}
	else if (bWaterBodyMeshesDirty || !bWaterBodyMeshesGathered || bMovedFar)
	{
		const double StartTime = FPlatformTime::Seconds();
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWaterBody_GatherAndUpdate);
		const FVoxelWaterFrame Frame = GetWaterLevels().GetFrame();
		// The bodies at hand within the reach: a source that works one out later announces it, and they are gathered again.
		TArray<FVoxelWaterBody> Bodies;
		if (Frame.bRadial)
		{
			const FVector Direction = Frame.UpAt(CurrentViewerPosition);
			WaterBodySources.GatherOnSphere(Direction, FMath::Min(Reach / FMath::Max(Frame.DatumRadius, 1.0), UE_DOUBLE_PI), Frame.DatumRadius,
				EVoxelConditioningGather::Ready, Bodies);
		}
		else
		{
			const FVector2D Viewer(CurrentViewerPosition.X, CurrentViewerPosition.Y);
			WaterBodySources.GatherForRegion(FBox2D(Viewer - FVector2D(Reach), Viewer + FVector2D(Reach)), EVoxelConditioningGather::Ready, Bodies);
		}
		if (HydrologyNetwork.IsValid())
		{
			// Each generated kind out to its own distance, by the body's bounds; the bodies placed by hand (the world's
			// own list: a river's and a lake's actors) out to the far field's, the nearer ones gathered above already.
			const FVector2D Viewer(CurrentViewerPosition.X, CurrentViewerPosition.Y);
			TSet<uint32> Placed;
			for (const FVoxelWaterBody& Body : WaterBodySources.GetBodies())
			{
				Placed.Add(Body.Id);
			}
			Bodies.RemoveAll([&](const FVoxelWaterBody& Body)
			{
				if (Placed.Contains(Body.Id))
				{
					return false;
				}
				const double Limit = Body.DrawDistance > 0.0f ? FMath::Min(Reach, static_cast<double>(Body.DrawDistance))
					: Body.Kind == EVoxelWaterBodyKind::Reach ? RiverReach : LakeReach;
				if (Frame.bRadial)
				{
					// A planet body's bounds are a box round its water in the world: the straight distance to it.
					return Body.Bounds.ComputeSquaredDistanceToPoint(CurrentViewerPosition) > FMath::Square(Limit);
				}
				const FBox2D Bounds(FVector2D(Body.Bounds.Min.X, Body.Bounds.Min.Y), FVector2D(Body.Bounds.Max.X, Body.Bounds.Max.Y));
				return Bounds.ComputeSquaredDistanceToPoint(Viewer) > FMath::Square(Limit);
			});
			const FBox2D PlacedRegion(Viewer - FVector2D(PlacedReach), Viewer + FVector2D(PlacedReach));
			const FVector PlacedDirection = Frame.UpAt(CurrentViewerPosition);
			const double PlacedAngle = FMath::Min(PlacedReach / FMath::Max(Frame.DatumRadius, 1.0), UE_DOUBLE_PI);
			for (const FVoxelWaterBody& Body : WaterBodySources.GetBodies())
			{
				if (Frame.bRadial ? Body.MeetsCap(PlacedDirection, PlacedAngle, Frame.DatumRadius) : Body.MeetsRegion(PlacedRegion))
				{
					Bodies.Add(Body); // a second copy of a near one goes with the ids below
				}
			}
		}
		// Each body once, by id (a body may come from the static list and from a source's answer).
		Bodies.StableSort([](const FVoxelWaterBody& A, const FVoxelWaterBody& B) { return A.Id < B.Id; });
		for (int32 Index = Bodies.Num() - 1; Index > 0; --Index)
		{
			if (Bodies[Index].Id == Bodies[Index - 1].Id)
			{
				Bodies.RemoveAt(Index);
			}
		}
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWaterBody_Owner);
		const FVoxelWaterBodyMeshOwner::FUpdateResult Result = WaterBodyMeshes.Update(Owner, Bodies, Frame, Configuration->VoxelSize,
			LakeMaterial ? LakeMaterial : RiverMaterial, RiverMaterial, CVarWaterBodyMeshes.GetValueOnGameThread() != 0, CurrentCameraPosition,
			&TickBudget);
		// Some left for the next ticks (G282): kept to hand over again.
		WaterBodiesToFinish.Reset();
		if (Result.Pending > 0)
		{
			WaterBodiesToFinish = MoveTemp(Bodies);
		}
		bWaterBodyMeshesDirty = false;
		bWaterBodyMeshesGathered = true;
		WaterBodyMeshGatherPosition = CurrentViewerPosition;
		if (Result.Built > 0 || Result.Removed > 0)
		{
			UE_LOG(LogVoxelStreaming, Log,
				TEXT("Water body meshes: %d drawn (%d built, %d removed, %d kept, %d to build in the next ticks; %d quads) within %.0f uu of the viewer, in %.2f ms"),
				WaterBodyMeshes.Num(), Result.Built, Result.Removed, Result.Kept, Result.Pending, WaterBodyMeshes.GetNumQuads(), Reach,
				(FPlatformTime::Seconds() - StartTime) * 1000.0);
		}
	}
	// Whether the view is under a body is the camera's place, not the streaming viewer's (which runs ahead of a
	// descending camera), as with the far field's sea.
	WaterBodyMeshes.UpdateUndersides(CurrentCameraPosition);
}

// ==================== The far field (spherical Phase 6 WM-BP9; every world mode since MP3) ====================

void UVoxelChunkManager::RebuildFarField(bool bEnabled)
{
	DestroyFarField();

	UWorld* World = GetWorld();
	AActor* Owner = GetOwner();
	// Visual only: a dedicated server draws nothing.
	if (!bEnabled || !Configuration || !WorldMode || !World || !World->IsGameWorld() || !Owner || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
	const bool bHeightmap = Configuration->WorldMode == EWorldMode::InfinitePlane || Configuration->WorldMode == EWorldMode::IslandBowl;
	if (!bPlanet && !bHeightmap)
	{
		return;
	}
	const FVoxelWaterLevels WaterLevels = GetWaterLevels();
	TSharedPtr<const FVoxelFarFieldSurface> Surface = FVoxelFarFieldSurface::Make(*Configuration, WorldMode, WaterLevels);
	// The far field's sea sections are the sea body's own geometry.
	const FVoxelSeaSurface& Sea = WaterLevels.GetSea();
	if (!Surface.IsValid())
	{
		return;
	}

	FVoxelFarFieldSettings Settings;
	Settings.GridOrigin = Configuration->WorldOrigin;
	Settings.ChunkWorldSize = Configuration->GetChunkWorldSize();
	Settings.VoxelSize = Configuration->VoxelSize;
	// Quads along a patch's edge (16: an edge patch's error stays a fraction of the sink on the review planets, and the
	// procedural mesh components hold about 200 bytes a vertex, CPU and GPU copies).
	Settings.PatchQuads = static_cast<int32>(FMath::RoundUpToPowerOfTwo(static_cast<uint32>(FMath::Clamp(VoxelSettings::Resolve(CVarFarFieldQuads, Configuration->FarFieldPatchQuads), 4, 64))));
	// A voxel under the analytic surface: the voxel surface (which DC and MC follow within a few uu) hides it wherever a
	// chunk is drawn over it.
	Settings.Sink = Configuration->VoxelSize;
	Settings.SeaMargin = 2.0 * Configuration->VoxelSize;
	if (bPlanet)
	{
		const FSphericalPlanetWorldMode& Planet = Surface->GetPlanet();
		const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
		Settings.Center = Params.PlanetCenter;
		Settings.Radius = Params.PlanetRadius;
		// The terrain's real bounds within the configured shell (terrain past it is cut off), as the streaming window's (WM-BP8).
		float MinAltitude = 0.0f;
		float MaxAltitude = 0.0f;
		FSphericalPlanetWorldMode::GetDisplacementBounds(Planet.GetTerrainParams(), &Planet.GetBiomeSnapshot(), MinAltitude, MaxAltitude);
		Settings.MinAltitude = FMath::Max(MinAltitude, -Params.MaxTerrainDepth);
		Settings.MaxAltitude = FMath::Min(MaxAltitude, Params.MaxTerrainHeight);
		// The sea is the far field's only at scale, where the sea sphere would sag past its budget (G40); the small planet
		// keeps its shell.
		const FVoxelPlanetOceanSettings OceanDefaults;
		Settings.bSea = Sea.bEnabled && Configuration->WaterMeshMaterial
			&& FVoxelFarField::ShouldDrawSea(Sea.Radius, OceanDefaults.MaxSag, OceanDefaults.MinSegments, OceanDefaults.MaxSegments);
		Settings.SeaRadius = Sea.Radius;
		Settings.EdgeLevel = FVoxelFarFieldSettings::ComputeEdgeLevel(Settings.Radius, Settings.ChunkWorldSize);
		// Zones (POI pads, a few chunks across) only for patches up to 32 chunks in radius: past that they do not show, and a
		// wide cap would ask the POI system for every POI in it (G37).
		Settings.ZoneGatherMax = 32.0 * Settings.ChunkWorldSize / FMath::Max(Settings.Radius, 1.0);
	}
	else
	{
		// A heightmap world (world modes review WM-MP1, D36): root tiles of RootChunks chunks on the chunk grid, split down
		// to one chunk column at the voxel window's edge, out to FarDistance from the camera (and an island's bounds).
		Settings.bHeightmap = true;
		Settings.FarDistance = FMath::Max(0.0f, VoxelSettings::Resolve(CVarFarFieldDistance, Configuration->FarFieldDistance));
		Settings.Bounds = WorldMode->GetWorldBounds();
		const int32 RootChunksCVar = VoxelSettings::Resolve(CVarFarFieldRootChunks, Configuration->FarFieldRootChunks);
		if (RootChunksCVar > 0)
		{
			Settings.RootChunks = static_cast<int32>(FMath::RoundUpToPowerOfTwo(static_cast<uint32>(FMath::Clamp(RootChunksCVar, 4, 4096))));
		}
		else
		{
			const double Reach = Settings.FarDistance > 0.0 ? Settings.FarDistance
				: (Settings.Bounds.IsBounded() ? FMath::Max(Settings.Bounds.HalfExtent.X, Settings.Bounds.HalfExtent.Y) : 2.0e6);
			Settings.RootChunks = FVoxelFarFieldSettings::ComputeHeightmapRootChunks(Reach, Settings.ChunkWorldSize);
		}
		// The lowest ground, not the bounds' minimum: a world's underground depth (D228) leaves the far field's heights
		const FVoxelWorldBounds HeightBounds = WorldMode->GetWorldBounds();
		Settings.MinAltitude = static_cast<float>(WorldMode->GetSurfaceMinZ());
		Settings.MaxAltitude = HeightBounds.MaxZ;
		// The sea at its plane wherever the terrain dips near or under it, as the water tiles draw it over the streamed
		// columns (D37: an island's far ocean keeps its open sea past the bounds and its seabed; its grid water and floor
		// inside the bounds are the far field's now).
		Settings.bSea = Sea.bEnabled && Configuration->WaterMeshMaterial;
		Settings.SeaZ = Sea.PlaneZ;
		Settings.EdgeLevel = FVoxelFarFieldSettings::ComputeHeightmapEdgeLevel(Settings.RootChunks);
		// Zones for patches up to 64 chunks across (a root tile of 64 included): the gather is a box query over the zones.
		Settings.ZoneGatherMax = 64.0 * Settings.ChunkWorldSize + 1.0;
	}

	FarField = MakeUnique<FVoxelFarField>();
	// No chunk change was recorded without it: its first update tests every cover (G293).
	NoteFarFieldChunksUnknown();
	FarField->Initialize(Settings, Surface);
	FarField->SetMaxBuildsInFlight(VoxelSettings::Resolve(CVarFarFieldMaxBuilds, Configuration->FarFieldMaxBuilds));
	// The cut-over is in force only with a far field (D38, every mode since G78): told now, not at the next Update.
	if (LODStrategy)
	{
		LODStrategy->SetFarFieldActive(true);
	}
	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);
	// A build's conditioning: a cap's on the sphere, a box's in the plane (the region is the patch's footprint,
	// FVoxelFarFieldFrame). Ready: a patch's region is too wide to wait for a line; it is rebuilt when one arrives.
	FarField->SetConditioningGatherer([WeakThis](const FVoxelFarFieldRegion& Region, FVoxelConditioning& Out)
	{
		if (const UVoxelChunkManager* Manager = WeakThis.Get())
		{
			if (Region.bCap)
			{
				Manager->GatherConditioningOnSphere(Region.Direction, Region.AngularRadius, EVoxelConditioningGather::Ready, Out);
			}
			else
			{
				Manager->GatherConditioningForRegion(Region.Box, EVoxelConditioningGather::Ready, Out);
			}
		}
	});
	// A build's water levels over its patch, where the world has a lake or a river reach: with what is at hand, as its
	// conditioning.
	FarField->SetWaterGatherer([WeakThis](const FVoxelFarFieldRegion& Region)
	{
		const UVoxelChunkManager* Manager = WeakThis.Get();
		if (!Manager || !Manager->HasWaterBodies())
		{
			return FVoxelWaterLevels();
		}
		if (Region.bCap)
		{
			return Manager->GatherWaterLevelsOnSphere(Region.Direction, Region.AngularRadius, EVoxelConditioningGather::Ready);
		}
		return Manager->GatherWaterLevels(FBox(FVector(Region.Box.Min.X, Region.Box.Min.Y, -UE_LARGE_WORLD_MAX),
			FVector(Region.Box.Max.X, Region.Box.Max.Y, UE_LARGE_WORLD_MAX)), EVoxelConditioningGather::Ready);
	});
	FarField->SetWaterTileQuery([WeakThis](const FIntPoint& Column)
	{
		const UVoxelChunkManager* Manager = WeakThis.Get();
		return Manager && Manager->HasWaterTile(Column);
	});
	FarFieldStats = FVoxelFarFieldStats();
	FarFieldStats.bActive = true;
	FarFieldStats.bDrawsSea = Settings.bSea;
	FarFieldPresenter.ResetUnderside();
	FarFieldGroundViewer = FVector(TNumericLimits<double>::Max());

	if (bPlanet)
	{
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("Far field: radius %.0f, %d quads a patch, band level %d (patches %.0f uu across near the voxel window), drawn %.0f uu under the surface, altitudes %.0f to %.0f, sea %s"),
			Settings.Radius, Settings.PatchQuads, Settings.EdgeLevel, Settings.GetPatchArc(Settings.EdgeLevel), Settings.Sink,
			Settings.MinAltitude, Settings.MaxAltitude,
			Settings.bSea ? *FString::Printf(TEXT("drawn by the far field (radius %.0f)"), Settings.SeaRadius)
				: (Sea.bEnabled ? TEXT("drawn by the ocean shell") : TEXT("off")));
	}
	else
	{
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("Far field (heightmap): root tiles of %d chunks (%.0f uu), %d quads a patch, band level %d (patches %.0f uu across near the voxel window), out to %.0f uu from the camera%s, drawn %.0f uu under the surface, heights %.0f to %.0f, sea %s%s"),
			Settings.RootChunks, Settings.GetRootTileSize(), Settings.PatchQuads, Settings.EdgeLevel, Settings.GetPatchArc(Settings.EdgeLevel),
			Settings.FarDistance, Settings.Bounds.IsBounded() ? TEXT(" and within the world's bounds") : TEXT(""), Settings.Sink,
			Settings.MinAltitude, Settings.MaxAltitude,
			Settings.bSea ? *FString::Printf(TEXT("drawn by the far field at Z %.0f"), Settings.SeaZ) : TEXT("off"),
			Surface->bBlockSurface ? TEXT("; block tops (cubic)") : TEXT(""));
	}
}

void UVoxelChunkManager::DestroyFarField()
{
	FarFieldPresenter.Destroy();
	FarField.Reset();
	FarFieldStats = FVoxelFarFieldStats();
	if (LODStrategy)
	{
		LODStrategy->SetFarFieldActive(false);
	}
}

bool UVoxelChunkManager::DoesFarFieldDrawSea() const
{
	return FarField.IsValid() && FarField->GetSettings().bSea;
}

UVoxelFarFieldPatchComponent* UVoxelChunkManager::GetFarFieldComponent(uint64 PackedPatchKey) const
{
	return FarFieldPresenter.Find(PackedPatchKey);
}

void UVoxelChunkManager::SetFarFieldEnabled(bool bEnabled)
{
	DestroyFarField();
	RebuildFarField(bEnabled);
	UE_LOG(LogVoxelStreaming, Log, TEXT("Far field %s"), FarField ? TEXT("on") : TEXT("off"));
}

bool UVoxelChunkManager::IsChunkDrawnForFarField(const FIntVector& ChunkCoord) const
{
	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State)
	{
		return false;
	}
	switch (State->State)
	{
	case EChunkState::Loaded:
	case EChunkState::PendingUnload:
		return true;
	case EChunkState::PendingMeshing:
	case EChunkState::Meshing:
		// Re-meshing (an LOD change, an edit): its old mesh is still drawn. A chunk loaded before is drawn as it was, also
		// with an empty mesh the renderer holds nothing for (VP4: such a chunk under an edge patch uncovered the patch for its
		// re-mesh, and the patch's ancestor flashed over the terrain).
		return LoadedChunkCoords.Contains(ChunkCoord) || (MeshRenderer && MeshRenderer->IsChunkLoaded(ChunkCoord));
	default:
		return false;
	}
}

void UVoxelChunkManager::UpdateFarFieldForViewer(const FVector& ViewerPosition, float FieldOfView)
{
	if (FarField)
	{
		UpdateFarField(ViewerPosition, ViewerPosition, FieldOfView);
	}
}

bool UVoxelChunkManager::UpdateFarFieldForCamera(const FVector& CameraPosition, float FieldOfView)
{
	if (!FarField || !Configuration || !bFarFieldHasLastCamera)
	{
		return false;
	}
	// Up to a chunk a frame the tick's selection holds (its hysteresis covers the motion); more is a cut, as the far field
	// itself tells one from motion (VP4's horizon rule).
	if (FVector::DistSquared(CameraPosition, FarFieldLastCamera) <= FMath::Square(FarField->GetSettings().ChunkWorldSize))
	{
		return false;
	}
	// The window has not moved yet (the next tick moves it): the hole stays where its chunks are. The frame's figures
	// cover both updates.
	const float TickUpdateMs = FarFieldStats.UpdateMs;
	const int32 TickPatchesBuilt = FarFieldStats.PatchesBuilt;
	UpdateFarField(CameraPosition, FarFieldLastViewer, FieldOfView);
	FarFieldStats.UpdateMs += TickUpdateMs;
	FarFieldStats.PatchesBuilt += TickPatchesBuilt;
	FarFieldStats.CameraUpdates = ++FarFieldCameraUpdates;
	return true;
}

void UVoxelChunkManager::TickAfterCameraUpdate()
{
	if (!bIsInitialized || !bStreamingEnabled || bBenchmarkViewActive)
	{
		return;
	}
	// The camera the tick read (BuildQueryContext), now updated for this frame.
	const UWorld* World = GetWorld();
	const APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (!PC || !PC->PlayerCameraManager)
	{
		return;
	}
	const FVector Camera = PC->PlayerCameraManager->GetCameraLocation();
	// After a cut (VP F4.3, WM-MP4): the tick (TG_PrePhysics) read the camera before the camera managers updated, so the
	// frame of a teleport would draw the far field and stream for the frame before's camera.
	if (FarField)
	{
		UpdateFarFieldForCamera(Camera, PC->PlayerCameraManager->GetFOVAngle());
	}
	UpdateStreamingForCamera(Camera);
}

bool UVoxelChunkManager::UpdateStreamingForCamera(const FVector& CameraPosition)
{
	if (!Configuration || !LODStrategy)
	{
		return false;
	}
	// Up to a chunk a frame the tick's decisions hold; more is a cut (a teleport, a respawn, a switch of view target), whose
	// frame would otherwise stream for the camera of the frame before (world modes review WM-MP4).
	if (FVector::DistSquared(CameraPosition, CurrentCameraPosition) <= FMath::Square(Configuration->GetChunkWorldSize()))
	{
		return false;
	}
	FLODQueryContext Context = BuildQueryContext();
	if (FVector::DistSquared(Context.ViewerPosition, CurrentCameraPosition) <= FMath::Square(Configuration->GetChunkWorldSize()))
	{
		return false; // the context reads another viewer than the camera manager (the editor viewport, the owner)
	}
	// The camera is the streaming viewer for this pass: the prefetch's speed starts over after a jump (ApplyDescentPrefetch).
	CurrentCameraPosition = Context.ViewerPosition;
	CurrentViewerPosition = Context.ViewerPosition;
	ViewerPolicy.RestartAt(Context.ViewerPosition);
	if (MeshRenderer)
	{
		MeshRenderer->SetViewerPosition(CurrentCameraPosition);
	}

	// The tick's streaming decisions again, for this camera: the strategy's view, the load and unload decisions, the queues'
	// order, and the first generation launches, so the chunks under the new position are on their way in this frame.
	LODStrategy->Update(Context, 0.0f);
	const FIntVector ViewerChunk = WorldToChunkCoord(Context.ViewerPosition);
	UpdateLoadDecisions(Context);
	CachedViewerChunk = ViewerChunk;
	LastStreamingUpdatePosition = Context.ViewerPosition;
	UpdateUnloadDecisions(Context);
	ReprioritizeQueues(Context);
	const float TimeSlice = Configuration->StreamingTimeSliceMS;
	ProcessGenerationQueue(TimeSlice * 0.4f);
	++CameraCutUpdates;
	UE_LOG(LogVoxelStreaming, Verbose, TEXT("Streaming updated for the frame's camera after a cut (WM-MP4): viewer chunk (%d, %d, %d), %d generations pending, %d in flight."),
		ViewerChunk.X, ViewerChunk.Y, ViewerChunk.Z, GenerationQueue.Num(), AsyncGenerationInProgress.Num());
	return true;
}

void UVoxelChunkManager::UpdateFarField(const FVector& CameraPosition, const FVector& ViewerPosition, float FieldOfView)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_UpdateFarField);
	if (!FarField || !Configuration)
	{
		return;
	}
	const double StartTime = FPlatformTime::Seconds();
	const FVoxelFarFieldSettings& Settings = FarField->GetSettings();
	UWorld* World = GetWorld();
	FarFieldLastCamera = CameraPosition;
	FarFieldLastViewer = ViewerPosition;
	bFarFieldHasLastCamera = true;

	// The camera measures the error and the horizon; the streaming viewer (under it while it descends, WM-BP10) is the
	// voxel window's centre. Both lie on one up-line, so the hole's centre is the same ground point.
	FVoxelFarFieldView View;
	View.Camera = CameraPosition;
	View.Viewer = ViewerPosition;
	// Pixels per radian from the game viewport's width and the horizontal field of view.
	double ViewportWidth = 1920.0;
	if (const UGameViewportClient* Viewport = World ? World->GetGameViewport() : nullptr)
	{
		FVector2D Size;
		Viewport->GetViewportSize(Size);
		if (Size.X > 1.0)
		{
			ViewportWidth = Size.X;
		}
	}
	const double FieldOfViewRadians = FMath::DegreesToRadians(FMath::Clamp(FieldOfView > 0.0f ? static_cast<double>(FieldOfView) : 90.0, 5.0, 170.0));
	View.PixelsPerRadian = ViewportWidth / (2.0 * FMath::Tan(FieldOfViewRadians * 0.5));
	View.MaxScreenError = FMath::Max(0.25f, VoxelSettings::Resolve(CVarFarFieldError, Configuration->FarFieldScreenError));
	const float HeightmapError = VoxelSettings::Resolve(CVarFarFieldHeightmapError, Configuration->FarFieldHeightmapScreenError);
	if (Settings.bHeightmap && HeightmapError > 0.0f)
	{
		View.MaxScreenError = FMath::Max(0.25f, HeightmapError);
	}
	// The viewer's ground point, as the LOD strategy measures the window's horizons on it (GetPlanetGroundRadius: the
	// analytic terrain along the viewer's direction, no zones). One sample when the viewer moves. A heightmap world
	// measures its distances on the XY plane (WM-MP1).
	if (!Settings.bHeightmap && FVector::DistSquared(ViewerPosition, FarFieldGroundViewer) > 1.0)
	{
		const FVector Direction = (ViewerPosition - Settings.Center).GetSafeNormal();
		const FSphericalPlanetWorldMode* Planet = WorldMode.IsValid() && WorldMode->GetWorldModeType() == EWorldMode::SphericalPlanet
			? static_cast<const FSphericalPlanetWorldMode*>(WorldMode.Get()) : nullptr;
		FarFieldGroundRadius = Settings.Radius + (Planet && !Direction.IsNearlyZero()
			? static_cast<double>(Planet->GetTerrainAltitude(Direction, Configuration->GetNoiseParams())) : 0.0);
		FarFieldGroundViewer = ViewerPosition;
	}
	View.GroundRadius = FarFieldGroundRadius;
	// Within the unload distance of the ground point (plus a chunk's reach past its centre) the window may hold chunks;
	// edge patches reaching past three quarters of the load distance are built while covered, ready for when their
	// chunks unload.
	const double HalfDiagonal = 0.5 * UE_DOUBLE_SQRT_3 * Settings.ChunkWorldSize;
	const double LoadDistance = LODStrategy ? LODStrategy->GetLoadDistance() : Configuration->ViewDistance;
	const double UnloadDistance = LODStrategy ? LODStrategy->GetUnloadDistance() : Configuration->ViewDistance * 1.2;
	// Above the voxel cut-over (WM-BP10) the window empties: once it holds no chunk there is no hole to cut, and the far
	// field refines by its error alone (the band's forced splits would build edge patches for a window that is empty).
	const bool bNoWindow = IsVoxelWindowSuspended() && LoadedChunkCoords.Num() == 0;
	View.EdgeRadius = bNoWindow ? 0.0 : UnloadDistance + HalfDiagonal;
	View.PrebuildRadius = bNoWindow ? 0.0 : 0.75 * LoadDistance;
	View.Time = FPlatformTime::Seconds();
	// A new chunk fades in over the patch under it (the appearance fade, R24 P3): hide the patch once it has.
	static IConsoleVariable* FadeDuration = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.MeshFade.Duration"));
	View.HideDelay = FMath::Max(0.0f, VoxelSettings::IsOverridden(FadeDuration) ? FadeDuration->GetFloat() : UVoxelWorldsSettings::Get().MeshFadeDuration) + 0.1;
	View.ChunkStateVersion = ChunkStateVersion;
	// The build launches gather on the game thread: within what is left of the tick (G282).
	View.Budget = &TickBudget;
	// G293: an update that would change nothing is skipped, and the covered tests run over the chunks that changed.
	const bool bIncremental = CVarFarFieldIncremental.GetValueOnGameThread() != 0;
	View.bSkipUnchanged = bIncremental;
	View.bSkipSettledSubtrees = bIncremental && CVarFarFieldSubtreeSkip.GetValueOnGameThread() != 0;
	View.ChangedChunks = bIncremental && !bFarFieldChangesUnknown ? &FarFieldChangedChunks : nullptr;
	View.bCheck = CVarFarFieldCheck.GetValueOnGameThread() != 0;

	FarField->SetMaxBuildsInFlight(VoxelSettings::Resolve(CVarFarFieldMaxBuilds, Configuration->FarFieldMaxBuilds));
	FVoxelFarFieldChanges Changes;
	const double SelectStart = FPlatformTime::Seconds();
	FarField->Update(View, [this](const FIntVector& Coord) { return IsChunkDrawnForFarField(Coord); }, Changes);
	const double ApplyStart = FPlatformTime::Seconds();
	// The changes it read are its now (a skipped update reads none: the chunk states have not changed since the last one).
	if (!FarField->WasLastUpdateSkipped())
	{
		FarFieldChangedChunks.Reset();
		bFarFieldChangesUnknown = false;
	}

	// Apply: components go with their patches, are (re)filled when a patch is built, and show what the selection drew.
	AActor* Owner = GetOwner();
	UMaterialInterface* TerrainMaterial = MeshRenderer ? MeshRenderer->GetSurfaceMaterial() : nullptr;
	UMaterialInterface* WaterMaterial = Configuration->WaterMeshMaterial.Get();
	const bool bUnderSea = Settings.bSea && FarField->GetFrame().IsUnderSea(CameraPosition);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_Present);
		FarFieldPresenter.Apply(*FarField, Changes, Owner, TerrainMaterial, WaterMaterial, bUnderSea, &TickBudget);
	}

	// Figures for the bench and vox.Planet.
	FVoxelFarFieldStats& Stats = FarFieldStats;
	Stats.SelectMs = static_cast<float>((ApplyStart - SelectStart) * 1000.0);
	Stats.ApplyMs = static_cast<float>((FPlatformTime::Seconds() - ApplyStart) * 1000.0);
	Stats.CoveredTests = FarField->GetCoveredTests();
	Stats.CoveredChunkLookups = FarField->GetCoveredChunkLookups();
	Stats.bSkipped = FarField->WasLastUpdateSkipped();
	Stats.CoveredKept = FarField->GetCoveredKept();
	Stats.SkippedUpdates = FarField->GetSkippedUpdates();
	Stats.CheckSkipDifferences = FarField->GetSkipDifferences();
	Stats.CheckCoveredDifferences = FarField->GetCoveredDifferences();
	Stats.CheckSkips = FarField->GetSkipChecks();
	Stats.CheckCovered = FarField->GetCoveredChecks();
	Stats.SubtreesSkipped = FarField->GetSubtreesSkipped();
	Stats.PatchesSkipped = FarField->GetPatchesSkipped();
	Stats.CheckSubtreeSkips = FarField->GetSubtreeSkipChecks();
	Stats.CheckSubtreeDifferences = FarField->GetSubtreeSkipDifferences();
	Stats.bActive = true;
	Stats.bDrawsSea = Settings.bSea;
	Stats.Patches = FarField->GetPatchCount();
	Stats.DrawnPatches = FarField->GetDrawnPatchCount();
	if (bIncremental)
	{
		// Counted by the update's own pass over the patches (G293), and unchanged by a skipped one.
		Stats.DrawnTerrain = FarField->GetDrawnTerrainCount();
		Stats.DrawnSea = FarField->GetDrawnSeaCount();
		Stats.HiddenEdge = FarField->GetHiddenEdgeCount();
	}
	else
	{
		Stats.DrawnTerrain = 0;
		Stats.DrawnSea = 0;
		Stats.HiddenEdge = 0;
		FarField->ForEachPatch([&Stats, &Settings](const FVoxelFarField::FPatchState& Patch)
		{
			Stats.DrawnTerrain += Patch.bDrawTerrain ? 1 : 0;
			Stats.DrawnSea += Patch.bDrawSea ? 1 : 0;
			Stats.HiddenEdge += (Patch.Key.Level >= Settings.EdgeLevel && !Patch.bDrawTerrain && Patch.bCovered) ? 1 : 0;
		});
	}
	Stats.PatchesBuilt = FarField->ConsumeBuiltCount();
	Stats.BuildsPending = FarField->GetBuildsPending();
	Stats.TotalBuilt = FarField->GetTotalBuilt();
	Stats.BuildMsMean = Stats.TotalBuilt > 0 ? static_cast<float>(FarField->GetTotalBuildMs() / Stats.TotalBuilt) : 0.0f;
	Stats.Components = FarFieldPresenter.Num();
	Stats.MemoryMB = static_cast<float>((FarField->GetMeshMemoryBytes() + FarFieldPresenter.GetMemoryBytes())
		/ (1024.0 * 1024.0));
	Stats.StandIns = FarField->GetStandInCount();
	Stats.StandInMinLevel = FarField->GetStandInMinLevel();
	Stats.TotalStandIns = FarField->GetTotalStandIns();
	Stats.StandInUpdates = FarField->GetStandInUpdates();
	Stats.CameraUpdates = FarFieldCameraUpdates;
	Stats.UpdateMs = static_cast<float>((FPlatformTime::Seconds() - StartTime) * 1000.0);

	// What stood in over the voxel window this update, and why (VP4).
	if (CVarFarFieldTrace.GetValueOnGameThread() != 0 && Stats.StandIns > 0)
	{
		FIntVector Undrawn;
		FString UndrawnText = TEXT("none");
		if (FarField->GetUndrawnChunk(Undrawn))
		{
			const FVoxelChunkState* State = ChunkStates.Find(Undrawn);
			UndrawnText = FString::Printf(TEXT("%s state %d, renderer %d, loaded before %d"), *Undrawn.ToString(),
				State ? static_cast<int32>(State->State) : -1, MeshRenderer && MeshRenderer->IsChunkLoaded(Undrawn) ? 1 : 0,
				LoadedChunkCoords.Contains(Undrawn) ? 1 : 0);
		}
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.FarFieldTrace: frame %llu (dumping %d): %d stand-in(s) over the window, coarsest level %d (band %d); band patches not ready: %d covered, %d uncovered; a chunk not drawn under one: %s"),
			static_cast<uint64>(GFrameCounter), GIsDumpingMovie, Stats.StandIns, Stats.StandInMinLevel, Settings.EdgeLevel,
			FarField->GetUnreadyEdgeCount(true), FarField->GetUnreadyEdgeCount(false), *UndrawnText);
	}
}

FString UVoxelChunkManager::GetFarFieldDebugString() const
{
	if (!FarField)
	{
		return TEXT("no far field (a cubic planet or no world mode, voxel.World.FarField 0, or not a game world)");
	}
	const FVoxelFarFieldStats& Stats = FarFieldStats;
	const FVoxelFarFieldSettings& Settings = FarField->GetSettings();
	int32 RootsBuilt = 0;
	const int32 Roots = FarField->GetRoots().Num();
	for (const uint64 Key : FarField->GetRoots())
	{
		const FVoxelFarField::FPatchState* Root = FarField->FindPatch(Key);
		RootsBuilt += Root && Root->bResident ? 1 : 0;
	}
	return FString::Printf(TEXT("%spatches=%d drawn=%d (terrain %d, sea %d) hidden by the voxel window=%d components=%d builds pending=%d built=%lld (%.2f ms each) update %.2f ms, %.1f MB; band level %d (%.0f uu), sink %.0f, sea %s; stand-ins over the window %lld in %lld updates; roots built %d of %d; updates for the frame's camera after a cut %lld; skipped %lld (G293); checked skips %lld and kept covers %lld, differences: skip %lld, covered %lld; the last walk skipped %d settled subtree(s) of %d patch(es) (G304), checked %lld, differences %lld"),
		Settings.bHeightmap ? *FString::Printf(TEXT("heightmap (root tiles of %d chunks, out to %.0f uu) "), Settings.RootChunks, Settings.FarDistance) : TEXT(""),
		Stats.Patches, Stats.DrawnPatches, Stats.DrawnTerrain, Stats.DrawnSea, Stats.HiddenEdge, Stats.Components, Stats.BuildsPending,
		Stats.TotalBuilt, Stats.BuildMsMean, Stats.UpdateMs, Stats.MemoryMB, Settings.EdgeLevel, Settings.GetPatchArc(Settings.EdgeLevel),
		Settings.Sink, Settings.bSea ? TEXT("far field") : (Settings.bHeightmap ? TEXT("tiles / far ocean / none") : TEXT("ocean shell / none")),
		Stats.TotalStandIns, Stats.StandInUpdates, RootsBuilt, Roots, FarFieldCameraUpdates, Stats.SkippedUpdates,
		Stats.CheckSkips, Stats.CheckCovered, Stats.CheckSkipDifferences, Stats.CheckCoveredDifferences,
		Stats.SubtreesSkipped, Stats.PatchesSkipped, Stats.CheckSubtreeSkips, Stats.CheckSubtreeDifferences);
}

FString UVoxelChunkManager::GetFarOceanDebugString() const
{
	return FarOcean.Describe();
}

void UVoxelChunkManager::NoteConditioningSourceRegistered(const TCHAR* What)
{
	// On a world with cave entrances a cell's context (its conditioning and water) is gathered before any request is built
	// (the first requests wait for their cells), and the stored cell is kept for the world's life: a cell job started or
	// a cell computed on the calling thread makes the source late too. Without a store this is the request count alone.
	const int64 CellsGathered = CaveEntrances.IsValid() ? CaveEntranceStats.CellJobsStarted + CaveEntranceStats.CellsComputedHere : 0;
	if (GenerationRequestsBuilt == 0 && CellsGathered == 0)
	{
		return;
	}
	++LateConditioningSources;
	RequestsBeforeLastLateSource = GenerationRequestsBuilt;
	if (CellsGathered == 0)
	{
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("%s was registered after this world had built %lld generation request(s): the chunks requested before it generated without it and are not generated again (they keep the natural terrain until they unload and load). Register conditioning and water bodies on UVoxelChunkManager::OnInitialized, before the first tick."),
			What, GenerationRequestsBuilt);
		return;
	}
	UE_LOG(LogVoxelStreaming, Warning,
		TEXT("%s was registered after this world had built %lld generation request(s) and gathered %lld cave entrance cell(s): the chunks requested before it generated without it and are not generated again (they keep the natural terrain until they unload and load), and the cave entrance cells gathered before it do not know it and are kept for the world's life (a mouth or a tunnel may stand in it). Register conditioning and water bodies on UVoxelChunkManager::OnInitialized, before the first tick."),
		What, GenerationRequestsBuilt, CellsGathered);
}

void UVoxelChunkManager::AddTerrainConditioner(IVoxelTerrainConditioner* InConditioner)
{
	if (!InConditioner)
	{
		return;
	}
	const int32 Before = ConditioningSources.NumConditioners();
	ConditioningSources.AddConditioner(InConditioner);
	if (ConditioningSources.NumConditioners() == Before)
	{
		return;
	}
	NoteConditioningSourceRegistered(TEXT("A terrain conditioner"));
	// A conditioner's zones and lines may lie anywhere.
	BroadcastTerrainConditioningChanged(FVoxelConditioningRegion::Everywhere());
}

void UVoxelChunkManager::RemoveTerrainConditioner(IVoxelTerrainConditioner* InConditioner)
{
	const int32 Before = ConditioningSources.NumConditioners();
	ConditioningSources.RemoveConditioner(InConditioner);
	if (ConditioningSources.NumConditioners() != Before)
	{
		BroadcastTerrainConditioningChanged(FVoxelConditioningRegion::Everywhere());
	}
}

void UVoxelChunkManager::BroadcastTerrainConditioningChanged(const FVoxelConditioningRegion& Region)
{
	OnTerrainConditioningChanged.Broadcast();
	OnTerrainConditioningChangedIn.Broadcast(Region);
}

void UVoxelChunkManager::AddConditioningZone(const FVoxelConditioningZone& Zone)
{
	NoteConditioningSourceRegistered(TEXT("A conditioning zone"));
	ConditioningSources.AddZone(Zone);
	if (FarField)
	{
		// The far field's patches narrow enough to take conditioning rebuild with it (their old meshes draw until then).
		FarField->InvalidateRegion(FarField->GetFrame().RegionOfZone(Zone));
	}
	if (Zone.IsRadial())
	{
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("Added planet conditioning zone toward %s inner=%.0f falloff=%.0f target altitude=%.0f strength=%.2f; %d total."),
			*Zone.Direction.ToCompactString(), Zone.InnerRadius, Zone.FalloffWidth, Zone.TargetHeight, Zone.Strength, ConditioningSources.NumZones());
	}
	else
	{
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("Added terrain conditioning zone at (%.0f,%.0f) inner=%.0f falloff=%.0f target=%.0f strength=%.2f; %d total."),
			Zone.Center.X, Zone.Center.Y, Zone.InnerRadius, Zone.FalloffWidth, Zone.TargetHeight, Zone.Strength, ConditioningSources.NumZones());
	}
	// A zone of the other kind is kept but never applies (each kind's gather and blend skip the other).
	const bool bPlanet = Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet;
	if (Configuration && Zone.IsRadial() != bPlanet)
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("AddConditioningZone: a %s zone in a %s world has no effect (planet zones need a Direction, FVoxelConditioningZone::MakeRadial)."),
			Zone.IsRadial() ? TEXT("planet") : TEXT("heightmap"), bPlanet ? TEXT("planet") : TEXT("heightmap"));
	}
	// Where the zone reaches: its cap on a planet, its box on a heightmap world (a zone of the other kind reaches nothing).
	if (bPlanet)
	{
		BroadcastTerrainConditioningChanged(Zone.IsRadial()
			? FVoxelConditioningRegion::OfCap(Zone.Direction, Zone.GetAngularRadius(FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetRadius))
			: FVoxelConditioningRegion::OfCap(FVector::UpVector, -1.0));
	}
	else
	{
		BroadcastTerrainConditioningChanged(FVoxelConditioningRegion::OfBox(Zone.IsRadial() ? FBox2D(ForceInit) : Zone.GetBounds2D()));
	}
}

void UVoxelChunkManager::AddConditioningLine(const FVoxelConditioningLineParams& Line)
{
	AddConditioningLine(FVoxelConditioningLine::Make(Line));
}

void UVoxelChunkManager::AddConditioningLine(const FVoxelConditioningLineRef& Line, bool bLogWarnings)
{
	NoteConditioningSourceRegistered(TEXT("A conditioning line"));
	ConditioningSources.AddLine(Line);
	const bool bPlanet = Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet;
	const double PlanetRadius = bPlanet ? FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetRadius : 0.0;

	// The far field's patches narrow enough to take conditioning rebuild with the line (their old meshes draw until
	// then), and the readers that cache analytic heights hear of it.
	if (Line->IsRadial())
	{
		FVector CapDirection;
		double CapAngle = 0.0;
		if (bPlanet && Line->GetCap(PlanetRadius, CapDirection, CapAngle))
		{
			NotifyTerrainConditioningChangedOnSphere(CapDirection, CapAngle);
		}
	}
	else
	{
		const FBox2D Bounds = Line->GetBounds2D();
		if (!bPlanet && Bounds.bIsValid)
		{
			NotifyTerrainConditioningChanged(Bounds);
		}
	}

	UE_LOG(LogVoxelStreaming, Log,
		TEXT("Added %s conditioning line %lld: %d segments, falloff=%.0f strength=%.2f blend=%s reach=%.0f; band material %d (half width %.0f, %.0f voxels deep), caves under %.0f voxels, clear half width %.0f; %d total."),
		Line->IsRadial() ? TEXT("planet") : TEXT("terrain"), Line->GetId(), Line->NumSegments(), Line->GetFalloffWidth(), Line->GetStrength(),
		*UEnum::GetDisplayValueAsText(Line->GetBlend()).ToString(), Line->GetReach(),
		Line->GetSurface().BandMaterialID, Line->GetSurface().BandHalfWidth, Line->GetSurface().HasBand() ? Line->GetSurface().BandDepth : 0.0f,
		Line->GetSurface().MinCaveDepth, Line->GetSurface().ClearHalfWidth, ConditioningSources.NumLines());

	if (!Configuration)
	{
		return;
	}
	// A line of the other kind is kept but never applies (each kind's gather and blend skip the other).
	if (Line->IsRadial() != bPlanet)
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("AddConditioningLine: a %s line in a %s world has no effect (planet lines carry directions, FVoxelConditioningLineParams::bRadial)."),
			Line->IsRadial() ? TEXT("planet") : TEXT("heightmap"), bPlanet ? TEXT("planet") : TEXT("heightmap"));
		return;
	}

	// The limits a line must respect (TERRAIN_LINES_PLAN.md section 4.1), checked where it is made: warned about, not
	// enforced.
	if (bLogWarnings)
	{
		for (const FString& Warning : GetConditioningLineWarnings(*Line))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("AddConditioningLine: line %lld: %s."), Line->GetId(), *Warning);
		}
	}
}

TArray<FString> UVoxelChunkManager::GetConditioningLineWarnings(const FVoxelConditioningLine& Line) const
{
	if (!Configuration)
	{
		return TArray<FString>();
	}
	const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
	const double PlanetRadius = bPlanet ? FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetRadius : 0.0;
	// The cut and fill cap is half a chunk, a third of the 1.5 chunks the LOD strategy's surface slab allows conditioning
	// (it does not look at lines).
	FVoxelConditioningLineLimits Limits;
	Limits.VoxelSize = Configuration->VoxelSize;
	Limits.bBlockWorld = FVoxelBlockSurface::UsesBlockSurface(*Configuration);
	Limits.PlanetRadius = PlanetRadius;
	Limits.MaxCutFill = 0.5f * Configuration->ChunkSize * Configuration->VoxelSize;
	if (const IVoxelWorldMode* WM = GetWorldMode())
	{
		const FVoxelNoiseParams NoiseParams = Configuration->GetNoiseParams();
		if (bPlanet)
		{
			const FSphericalPlanetWorldMode* Planet = static_cast<const FSphericalPlanetWorldMode*>(WM);
			Limits.NaturalHeight = [Planet, NoiseParams](const FVector& Direction)
			{
				return Planet->GetTerrainAltitude(Direction, NoiseParams);
			};
		}
		else
		{
			Limits.NaturalHeight = [WM, NoiseParams](const FVector& Position)
			{
				return static_cast<float>(WM->GetSurfaceOnUpLine(FVector(Position.X, Position.Y, 0.0), NoiseParams).Position.Z);
			};
		}
	}
	return Line.GetWarnings(Limits);
}

void UVoxelChunkManager::NotifyTerrainConditioningChanged(const FBox2D& Region)
{
	if (FarField && Region.bIsValid && !(Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet))
	{
		FVoxelFarFieldRegion FarRegion;
		FarRegion.Box = Region;
		FarField->InvalidateRegion(FarRegion);
	}
	BroadcastTerrainConditioningChanged(FVoxelConditioningRegion::OfBox(Region));
}

void UVoxelChunkManager::NotifyTerrainConditioningChangedOnSphere(const FVector& Direction, double AngularRadius)
{
	if (FarField && Configuration && Configuration->WorldMode == EWorldMode::SphericalPlanet)
	{
		FVoxelFarFieldRegion FarRegion;
		FarRegion.bCap = true;
		FarRegion.Direction = Direction.GetSafeNormal();
		FarRegion.AngularRadius = AngularRadius;
		FarField->InvalidateRegion(FarRegion);
	}
	BroadcastTerrainConditioningChanged(FVoxelConditioningRegion::OfCap(Direction, AngularRadius));
}

void UVoxelChunkManager::GatherConditioningForChunk(const FIntVector& ChunkCoord, FVoxelConditioning& Out) const
{
	if (ConditioningSources.IsEmpty() || !Configuration)
	{
		return;
	}

	// Chunk XY footprint in world space (chunks cover the same area at every LOD).
	const float ChunkWorldSize = Configuration->ChunkSize * Configuration->VoxelSize;
	const FVector ChunkOrigin = Configuration->WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize;

	// A planet (spherical SP-B10): the cap the chunk's box subtends from the centre.
	if (Configuration->WorldMode == EWorldMode::SphericalPlanet)
	{
		FVector CapDirection;
		double CapAngle = 0.0;
		if (GetPlanetCapOfBox(FBox(ChunkOrigin, ChunkOrigin + FVector(ChunkWorldSize)), CapDirection, CapAngle))
		{
			GatherConditioningOnSphere(CapDirection, CapAngle, EVoxelConditioningGather::Complete, Out);
		}
		return;
	}

	FBox2D ChunkRegion(
		FVector2D(ChunkOrigin.X, ChunkOrigin.Y),
		FVector2D(ChunkOrigin.X + ChunkWorldSize, ChunkOrigin.Y + ChunkWorldSize));
	if (WorldMode.IsValid() && (WorldMode->UsesSlopeCorrectedDensity() || WorldMode->GetRelief3D() != nullptr))
	{
		// The steep-face density and the 3D relief read the height one voxel outside the chunk (FVoxelColumnHeights' margin
		// columns): the zones and lines that reach only those columns are the chunk's too. Only with one of them: a world with
		// neither gathers the set it had.
		ChunkRegion = ChunkRegion.ExpandBy(Configuration->VoxelSize);
	}

	GatherConditioningForRegion(ChunkRegion, EVoxelConditioningGather::Complete, Out);
}

bool UVoxelChunkManager::GetPlanetCapOfBox(const FBox& Box, FVector& OutDirection, double& OutAngle) const
{
	if (!Configuration || Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return false;
	}
	const FVector Center = FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetCenter;
	const FVector Offset = Box.GetCenter() - Center;
	const double Distance = Offset.Size();
	const double HalfDiagonal = Box.GetExtent().Size();
	OutDirection = Distance > UE_KINDA_SMALL_NUMBER ? Offset / Distance : FVector::UpVector;
	OutAngle = Distance <= HalfDiagonal ? UE_DOUBLE_PI : FMath::Asin(HalfDiagonal / Distance);
	return true;
}

void UVoxelChunkManager::GatherConditioning(const FBox& Box, EVoxelConditioningGather Need, FVoxelConditioning& Out) const
{
	// The conditioning a world box's terrain takes, in any mode (code review CR2, CM-20): on a planet the cap the box
	// subtends (GetPlanetCapOfBox), on a heightmap world its XY region.
	FVector CapDirection;
	double CapAngle = 0.0;
	if (GetPlanetCapOfBox(Box, CapDirection, CapAngle))
	{
		GatherConditioningOnSphere(CapDirection, CapAngle, Need, Out);
		return;
	}
	GatherConditioningForRegion(FBox2D(FVector2D(Box.Min.X, Box.Min.Y), FVector2D(Box.Max.X, Box.Max.Y)), Need, Out);
}

void UVoxelChunkManager::GatherConditioningOnSphere(const FVector& Direction, double AngularRadius, EVoxelConditioningGather Need,
	FVoxelConditioning& Out) const
{
	if (ConditioningSources.IsEmpty() || !Configuration
		|| Configuration->WorldMode != EWorldMode::SphericalPlanet)
	{
		return;
	}
	ConditioningSources.GatherOnSphere(Direction, AngularRadius, FVoxelWorldModeFactory::MakePlanetParams(*Configuration).PlanetRadius, Need, Out);
}

void UVoxelChunkManager::GatherConditioningForRegion(const FBox2D& Region, EVoxelConditioningGather Need, FVoxelConditioning& Out) const
{
	ConditioningSources.GatherForRegion(Region, Need, Out);
}

void UVoxelChunkManager::GatherConditioningForPoint(double WorldX, double WorldY, FVoxelConditioning& Out) const
{
	// A degenerate (point) region: zone bounds that contain (X,Y) intersect it. FBox2D::Intersect is
	// inclusive on the boundary, so a point exactly on a zone's outer edge (weight 0) is harmless.
	const FVector2D P(WorldX, WorldY);
	GatherConditioningForRegion(FBox2D(P, P), EVoxelConditioningGather::Complete, Out);
}

float UVoxelChunkManager::GetGeneratedColumnHeight(double WorldX, double WorldY) const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !WM || !Configuration)
	{
		return 0.0f;
	}

	// The generated rung (FVoxelSurfaceQuery::GetGeneratedSurface): base terrain + continentalness (the world mode carries
	// the biome context set at init) with the terrain conditioning there (POI / claim flatten) layered on exactly as
	// generation does.
	FVoxelConditioning Conditioning;
	if (!ConditioningSources.IsEmpty())
	{
		GatherConditioningForPoint(WorldX, WorldY, Conditioning);
	}
	return static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(*WM, FVector(WorldX, WorldY, 0.0), Configuration->GetNoiseParams(),
		!Conditioning.IsEmpty() ? &Conditioning : nullptr).Position.Z);
}

bool UVoxelChunkManager::QuerySurfacePoint(const FVector& WorldPos, EVoxelSurfaceLayer Layer, FVoxelSurfaceSample& OutSample) const
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !Configuration || !WM)
	{
		return false;
	}
	if (Layer == EVoxelSurfaceLayer::EditMerged)
	{
		return QueryEditMergedSurfacePoint(WorldPos, OutSample);
	}

	// The generated rung stands on the relief's top where the world has the relief (D233); the natural rung and a world with no
	// relief keep the height. HasGeneratedRelief is false on a planet and with voxel.Relief.ReadersOnHeight at 1.
	const bool bReliefTop = Layer == EVoxelSurfaceLayer::Generated && HasGeneratedRelief();
	if (bReliefTop && IsBlockSurface())
	{
		SampleReliefBlockTop(WorldPos, OutSample);
		return true;
	}

	// The generated rung's conditioning, gathered for the place as GetGeneratedSurfacePoint gathers it.
	FVoxelConditioning Conditioning;
	if (bReliefTop)
	{
		// The columns one voxel either way as well as the column (as GetGeneratedReliefTop gathers them): the slope weight and
		// the normal read the generated heights there, and a zone or a line that reaches a neighbour but not this column
		// shapes them in the chunk
		if (!ConditioningSources.IsEmpty())
		{
			const FVector2D Reach(Configuration->VoxelSize, Configuration->VoxelSize);
			GatherConditioningForRegion(FBox2D(FVector2D(WorldPos.X, WorldPos.Y) - Reach, FVector2D(WorldPos.X, WorldPos.Y) + Reach),
				EVoxelConditioningGather::Complete, Conditioning);
		}
	}
	else if (Layer == EVoxelSurfaceLayer::Generated && !ConditioningSources.IsEmpty())
	{
		if (WM->GetWorldModeType() == EWorldMode::SphericalPlanet)
		{
			const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*WM);
			GatherConditioningOnSphere(FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Planet.GetPlanetParams().PlanetCenter), 0.0,
				EVoxelConditioningGather::Complete, Conditioning);
		}
		else
		{
			GatherConditioningForPoint(WorldPos.X, WorldPos.Y, Conditioning);
		}
	}
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Configuration->BiomeConfiguration);
	if (bReliefTop)
	{
		// The water bodies within the relief's water margin of the column, as a reader of a chunk's voxels gathers them (a
		// narrower gather gives the column an amplitude its chunk does not have); the grid's Z origin is the chunks' own
		const FVector Point(WorldPos.X, WorldPos.Y, 0.0);
		OutSample = FVoxelSurfaceQuery::SampleSurfacePoint(*WM, WorldPos, Configuration->VoxelSize, Configuration->GetNoiseParams(), Snapshot,
			GatherWaterLevelsForChunkReader(FBox(Point, Point)), !Conditioning.IsEmpty() ? &Conditioning : nullptr,
			TOptional<double>(Configuration->WorldOrigin.Z));
		return true;
	}
	OutSample = FVoxelSurfaceQuery::SampleSurfacePoint(*WM, WorldPos, Configuration->VoxelSize, Configuration->GetNoiseParams(), Snapshot,
		GatherWaterLevelsAt(WorldPos), !Conditioning.IsEmpty() ? &Conditioning : nullptr);
	if (Layer == EVoxelSurfaceLayer::Generated && IsBlockSurface())
	{
		// A block world's generated surface is the block top GetGeneratedSurfacePoint gives (sampled at the column's corner).
		OutSample.Position.Z = GetGeneratedSurfacePoint(WorldPos).Z;
		OutSample.Altitude = WM->GetAltitude(OutSample.Position);
	}
	return true;
}

void UVoxelChunkManager::SampleReliefBlockTop(const FVector& WorldPos, FVoxelSurfaceSample& OutSample) const
{
	const IVoxelWorldMode& WM = *GetWorldMode();
	const FVector& Origin = Configuration->WorldOrigin;
	const float VoxelSize = Configuration->VoxelSize;
	const FVoxelReliefTop Top = GetGeneratedReliefTop(WorldPos.X, WorldPos.Y);
	OutSample = FVoxelSurfaceSample();
	OutSample.Position = FVector(WorldPos.X, WorldPos.Y, Top.Z);
	OutSample.Normal = FVector::UpVector;
	OutSample.Altitude = WM.GetAltitude(OutSample.Position);

	// The conditions at the top block's own voxel, so every point of the block has them, and the surface's own layer (depth
	// 0), as every surface sample; a ravine's wall reads its depth from the column's height, as generation does (D240)
	const FVector Voxel(FVoxelBlockSurface::ColumnCorner(WorldPos.X, Origin.X, VoxelSize),
		FVoxelBlockSurface::ColumnCorner(WorldPos.Y, Origin.Y, VoxelSize), static_cast<double>(Top.Z) - VoxelSize);
	const float X = static_cast<float>(Voxel.X), Y = static_cast<float>(Voxel.Y);
	FVoxelConditioning Conditioning;
	if (!ConditioningSources.IsEmpty())
	{
		GatherConditioningForPoint(Voxel.X, Voxel.Y, Conditioning);
	}
	FVoxelWaterSample Over;
	const bool bWater = GatherWaterLevelsAt(Voxel).Sample(Voxel, Over);
	const TSharedPtr<const FVoxelValleyNetwork> Ravines = FVoxelSurfaceQuery::GetRavineNetwork(WM);
	FVoxelSurfaceQuery::QuerySurfaceConditions(X, Y, static_cast<float>(Voxel.Z), VoxelSize,
		FVoxelBiomeSnapshot::FromConfig(Configuration->BiomeConfiguration), Configuration->GetNoiseParams().Seed,
		bWater, static_cast<float>(Over.SurfaceLevel), OutSample.MaterialID, OutSample.BiomeID,
		!Conditioning.IsEmpty() ? &Conditioning : nullptr, 0.0f,
		Ravines.IsValid() ? FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Ravines, X, Y, Top.Height, VoxelSize) : 0.0f);
}

bool UVoxelChunkManager::GetClimateAt(const FVector& WorldPos, FVoxelClimateSample& OutSample) const
{
	OutSample = FVoxelClimateSample();
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!bIsInitialized || !Configuration || !WM)
	{
		return false;
	}
	// The generated rung's conditioning, as QuerySurfacePoint gathers it: the climate's surface is the conditioned one.
	FVoxelConditioning Conditioning;
	if (!ConditioningSources.IsEmpty())
	{
		if (WM->GetWorldModeType() == EWorldMode::SphericalPlanet)
		{
			const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(*WM);
			GatherConditioningOnSphere(FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Planet.GetPlanetParams().PlanetCenter), 0.0,
				EVoxelConditioningGather::Complete, Conditioning);
		}
		else
		{
			GatherConditioningForPoint(WorldPos.X, WorldPos.Y, Conditioning);
		}
	}
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Configuration->BiomeConfiguration);
	return FVoxelSurfaceQuery::QueryClimateAt(*WM, WorldPos, Configuration->GetNoiseParams(), Snapshot, !Conditioning.IsEmpty() ? &Conditioning : nullptr, OutSample);
}

void UVoxelChunkManager::LaunchAsyncGeneration(const FChunkLODRequest& Request, FVoxelNoiseGenerationRequest GenRequest)
{
	// Mark as in-progress (stamped: the serial travels with the result, see FAsyncJobStamp)
	const uint32 DispatchSerial = StampAsyncDispatch(AsyncGenerationInProgress, Request.ChunkCoord);

	// The generator is the chunk manager's TUniquePtr: the task counts itself in WorkerJobs, which Shutdown waits for
	// before the generator goes (G104)
	IVoxelNoiseGenerator* GeneratorPtr = NoiseGenerator.Get();
	const FIntVector ChunkCoord = Request.ChunkCoord;

	// GPU generation path: dispatch on the render thread + async readback (no thread-pool worker, no
	// stall). The readback is polled each frame in ProcessPendingGPUReadbacks, where CPU post-passes
	// (tree injection) run before the result is handed to the shared completion queue.
	if (bUseGPUGenerationActive && GPUGeneratorPtr)
	{
		FVoxelGenerationHandle Handle = GPUGeneratorPtr->BeginGenerateChunkGPU(GenRequest);
		if (Handle.IsValid())
		{
			FPendingGPUGeneration Pending;
			Pending.Handle = Handle;
			Pending.GenRequest = MoveTemp(GenRequest);
			Pending.DispatchSerial = DispatchSerial;
			PendingGPUReadbacks.Add(ChunkCoord, MoveTemp(Pending));
		}
		else
		{
			// Dispatch failed (generator not initialized) — report failure via the normal completion queue
			// so ProcessCompletedAsyncGenerations clears in-progress tracking and resets the chunk state.
			FAsyncGenerationResult FailResult;
			FailResult.ChunkCoord = ChunkCoord;
			FailResult.bSuccess = false;
			FailResult.DispatchSerial = DispatchSerial;
			CompletedGenerationQueue.Enqueue(MoveTemp(FailResult));
		}
		return;
	}

	// Tree injection captures (value copies for thread safety). Voxel trees are a heightmap feature (cubic, which planets
	// do not use: spherical SD3, SP-B9).
	const bool bInjectTrees = Configuration &&
		Configuration->WorldMode != EWorldMode::SphericalPlanet &&
		Configuration->MeshingMode == EMeshingMode::Cubic &&
		Configuration->TreeMode != EVoxelTreeMode::HISM &&
		Configuration->TreeTemplates.Num() > 0 &&
		Configuration->TreeDensity > 0.0f;
	TArray<FVoxelTreeTemplate> CapturedTreeTemplates;
	float CapturedTreeDensity = 0.0f;
	int32 CapturedWorldSeed = 0;
	FVector CapturedWorldOrigin = FVector::ZeroVector;
	FVoxelNoiseParams CapturedNoiseParams;
	TSharedPtr<IVoxelWorldMode> CapturedWorldMode; // shared: lives as long as the task (G104)
	UVoxelBiomeConfiguration* CapturedBiomeConfig = nullptr;
	bool CapturedEnableWaterLevel = false;
	float CapturedWaterLevel = 0.0f;
	// The conditioning over the chunk and the chunks its trees may be planted in (the request's own set covers the chunk alone).
	FVoxelConditioning TreeConditioning;
	// The water levels over the same chunks where a lake or a river reach lies there, and on a relief world always (null: the sea's scalar below).
	TSharedPtr<const FVoxelWaterLevels> TreeWaterOver;
	// The cave entrances' clearings over the same chunks: the cells they come from were stored before this chunk's turn.
	FVoxelTreeClearings TreeClearings;

	if (bInjectTrees)
	{
		const FBox TreeBox = GetChunkWorldBox(ChunkCoord);
		GatherTreeConditioning(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)), TreeConditioning);
		TreeWaterOver = GatherTreeWater(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)));
		GatherTreeClearings(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)), TreeClearings);
		CapturedTreeTemplates = Configuration->TreeTemplates;
		CapturedTreeDensity = Configuration->TreeDensity;
		CapturedWorldSeed = Configuration->WorldSeed;
		CapturedWorldOrigin = Configuration->WorldOrigin;
		CapturedNoiseParams = Configuration->GetNoiseParams();
		CapturedWorldMode = WorldMode;
		CapturedBiomeConfig = Configuration->BiomeConfiguration;
		// The water the trees stay out of: the levels' range over the chunk (trees are a heightmap feature, so the
		// level is a world Z).
		const FVoxelWaterLevelRange TreeWater = GetWaterLevels().GetRange(GetChunkWorldBox(ChunkCoord));
		CapturedEnableWaterLevel = TreeWater.bAny;
		CapturedWaterLevel = static_cast<float>(TreeWater.GetLevel());
	}

	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);
	// The water pull's face summary is built with the voxels, on this worker (G307), and with it the water tile's column
	// mask for a chunk under its tile's level (F3), which the mesh submit then reads instead of scanning the voxels.
	const bool bBuildFaceSummary = CVarWaterFaceSummary.GetValueOnGameThread() != 0;
	const bool bWithWetColumns = bBuildFaceSummary && WantsWetColumns(ChunkCoord);

	Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, GeneratorPtr, GenRequest = MoveTemp(GenRequest), ChunkCoord, DispatchSerial,
		bInjectTrees, bBuildFaceSummary, bWithWetColumns, CapturedTreeTemplates = MoveTemp(CapturedTreeTemplates),
		CapturedTreeDensity, CapturedWorldSeed, CapturedWorldOrigin,
		CapturedNoiseParams, CapturedWorldMode,
		CapturedBiomeConfig, CapturedEnableWaterLevel, CapturedWaterLevel, TreeConditioning = MoveTemp(TreeConditioning), TreeWaterOver,
		TreeClearings = MoveTemp(TreeClearings)]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_Generate);
		// Generate voxel data on background thread
		TArray<FVoxelData> VoxelData;
		const bool bSuccess = GeneratorPtr->GenerateChunkCPU(GenRequest, VoxelData);

		// Inject voxel trees (runs on same thread pool worker, before enqueue)
		if (bSuccess && bInjectTrees && CapturedWorldMode)
		{
			FVoxelTreeInjector::InjectTrees(
				ChunkCoord,
				GenRequest.ChunkSize,
				GenRequest.VoxelSize,
				CapturedWorldOrigin,
				CapturedWorldSeed,
				CapturedTreeTemplates,
				CapturedNoiseParams,
				*CapturedWorldMode,
				CapturedTreeDensity,
				CapturedBiomeConfig,
				CapturedEnableWaterLevel,
				CapturedWaterLevel,
				VoxelData,
				&TreeConditioning, TreeWaterOver.Get(), &TreeClearings);
		}

		// Queue result for game thread
		if (UVoxelChunkManager* This = WeakThis.Get())
		{
			FAsyncGenerationResult Result;
			Result.ChunkCoord = ChunkCoord;
			Result.bSuccess = bSuccess;
			Result.DispatchSerial = DispatchSerial;
			if (bSuccess)
			{
				// Uniform (G67): the scan stops at the first voxel that differs, so it costs a surface chunk nothing.
				Result.bUniform = FChunkDescriptor::ComputeUniformValue(VoxelData, Result.UniformValue);
				if (bBuildFaceSummary)
				{
					Result.FaceSummary = VoxelChunkManagerFaceSummary::BuildGenerated(VoxelData, GenRequest.ChunkSize, Result.bUniform,
						Result.UniformValue, bWithWetColumns);
				}
				Result.VoxelData = MoveTemp(VoxelData);
			}
			Result.CompletedSeconds = FPlatformTime::Seconds();
			This->CompletedGenerationQueue.Enqueue(MoveTemp(Result));
		}
	});
}

void UVoxelChunkManager::ProcessCompletedAsyncGenerations(FVoxelTimingStats& Timing)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessCompletedAsyncGenerations);
	int32 ProcessedCount = 0;
	const int32 MaxProcessPerFrame = 8;

	double StoreSeconds = 0.0;
	double NotifySeconds = 0.0;
	double CollapseSeconds = 0.0;
	double WaitMaxSeconds = 0.0;
	int32 UniformCount = 0;
	ApplyMeshQueueSecondsThisTick = 0.0;
	ApplySeamsSecondsThisTick = 0.0;
	ApplyCollArrivalSecondsThisTick = 0.0;
	ApplyBroadcastSecondsThisTick = 0.0;

	// Bounded drain: results beyond this tick's budget stay queued (see VoxelDrainBounded).
	VoxelDrainBounded(CompletedGenerationQueue, MaxProcessPerFrame, [&](FAsyncGenerationResult& Result) -> bool
	{
		// Only the dispatch that owns the chunk's in-flight slot may complete it; this also removes
		// the slot. A superseded result (unloaded chunk, watchdog re-queue) is discarded.
		double DispatchedAtSeconds = 0.0;
		if (!AcceptAsyncResult(AsyncGenerationInProgress, Result.ChunkCoord, Result.DispatchSerial, WorstGenerationAsyncSeconds, &DispatchedAtSeconds))
		{
			UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) async generation discarded - superseded dispatch"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
			return false;
		}

		// Check if chunk is still in valid state
		const EChunkState CurrentState = GetChunkState(Result.ChunkCoord);
		if (CurrentState != EChunkState::Generating)
		{
			UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) async generation discarded - state changed to %d"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z, static_cast<int32>(CurrentState));
			return false;
		}

		if (Result.bSuccess)
		{
			// Store voxel data in chunk state
			FVoxelChunkState* State = ChunkStates.Find(Result.ChunkCoord);
			if (State)
			{
				double T0 = FPlatformTime::Seconds();
				if (Result.CompletedSeconds > 0.0)
				{
					WaitMaxSeconds = FMath::Max(WaitMaxSeconds, T0 - Result.CompletedSeconds);
				}
				State->GenerationCompleteSeconds = Result.CompletedSeconds;
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_Store);
					State->Descriptor.SetResidentVoxelData(MoveTemp(Result.VoxelData), MoveTemp(Result.FaceSummary));
				}
				// A uniform chunk is collapsed now rather than after far compression's idle wait (G67): its readers take
				// the shared uniform snapshot (G69) and point queries its value, so nothing expands it again.
				if (Result.bUniform)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_Collapse);
					const double C0 = FPlatformTime::Seconds();
					if (State->Descriptor.CollapseToUniform(Result.UniformValue))
					{
						++UniformAtGenerationCount;
						++UniformCount;
					}
					CollapseSeconds += FPlatformTime::Seconds() - C0;
				}
				// The water pull's face summary (G307), where the generation did not build it (a GPU readback's voxels).
				if (!State->Descriptor.FaceSummary.IsValid() && CVarWaterFaceSummary.GetValueOnGameThread() != 0)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_FaceSummaryLaunch);
					LaunchFaceSummaryBuild(Result.ChunkCoord, *State, WantsWetColumns(Result.ChunkCoord));
				}
				double T1 = FPlatformTime::Seconds();
				OnChunkGenerationComplete(Result.ChunkCoord);
				NotifySeconds += FPlatformTime::Seconds() - T1;
				StoreSeconds += T1 - T0;
#if !UE_BUILD_SHIPPING
				// The generation times' census: the dispatch's stamp to the result's, both taken already (the CPU worker's end, the
				// GPU readback's landing); at 0 this test is all it costs. After the store's span is summed, so the record's
				// surface query is not counted as store time (the adaptive throttle reads it)
				if (CVarStreamGenTimes.GetValueOnGameThread() != 0)
				{
					RecordGenerationTime(Result.ChunkCoord, Result.CompletedSeconds - DispatchedAtSeconds);
				}
#endif
			}
		}
		else
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d) async generation failed"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);

			FVoxelChunkState* State = ChunkStates.Find(Result.ChunkCoord);
			if (State)
			{
				State->Descriptor.ClearVoxelData();
			}
			SetChunkState(Result.ChunkCoord, EChunkState::Unloaded);
		}

		++ProcessedCount;
		return true;
	});

	Timing.GenStoreMs = static_cast<float>(StoreSeconds * 1000.0);
	Timing.GenNotifyMs = static_cast<float>(NotifySeconds * 1000.0);
	Timing.GenApplyCount = ProcessedCount;
	Timing.GenCollapseMs = static_cast<float>(CollapseSeconds * 1000.0);
	Timing.GenUniformCount = UniformCount;
	Timing.GenMeshQueueMs = static_cast<float>(ApplyMeshQueueSecondsThisTick * 1000.0);
	Timing.GenSeamsMs = static_cast<float>(ApplySeamsSecondsThisTick * 1000.0);
	Timing.GenCollArrivalMs = static_cast<float>(ApplyCollArrivalSecondsThisTick * 1000.0);
	Timing.GenBroadcastMs = static_cast<float>(ApplyBroadcastSecondsThisTick * 1000.0);
	Timing.GenApplyLeft = CompletedGenerationQueue.IsEmpty() ? 0 : 1;
	Timing.GenWaitMaxMs = static_cast<float>(WaitMaxSeconds * 1000.0);
}

void UVoxelChunkManager::ProcessPendingGPUReadbacks()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessPendingGPUReadbacks);
	if (PendingGPUReadbacks.Num() == 0 || !GPUGeneratorPtr)
	{
		return;
	}

	// Poll each in-flight GPU readback. The water/underground post-passes run on the GPU inside the
	// generation graph (AddVoxelPostPassDispatches), so readbacks arrive as finished voxel data;
	// results feed the SAME CompletedGenerationQueue as the CPU path, so
	// ProcessCompletedAsyncGenerations applies the state check + storage uniformly and clears
	// AsyncGenerationInProgress. Only cubic-mode tree injection still needs CPU work, and it runs
	// on a thread-pool worker — never here: dispatches complete in batches, and per-chunk volume
	// work on the game thread stacked into 20-35ms generation spikes during traversal.
	TArray<FIntVector> Finished;
	// The readbacks that landed this tick, handed on after the loop (G67: their uniformity scans run together).
	struct FReadyReadback
	{
		FIntVector Coord;
		FVoxelNoiseGenerationRequest GenRequest;
		TArray<FVoxelData> VoxelData;
		uint32 DispatchSerial = 0;
		bool bUniform = false;
		FVoxelData UniformValue;
	};
	TArray<FReadyReadback> Ready;
	for (TPair<FIntVector, FPendingGPUGeneration>& Pair : PendingGPUReadbacks)
	{
		const FIntVector ChunkCoord = Pair.Key;
		FPendingGPUGeneration& Pending = Pair.Value;

		TArray<FVoxelData> VoxelData;
		const EVoxelGPUReadbackStatus Status = GPUGeneratorPtr->PollGenerateChunkGPU(Pending.Handle, VoxelData);
		if (Status == EVoxelGPUReadbackStatus::Pending)
		{
			continue;
		}

		const int32 ExpectedVoxels = Pending.GenRequest.ChunkSize * Pending.GenRequest.ChunkSize * Pending.GenRequest.ChunkSize;

		if (Status == EVoxelGPUReadbackStatus::Ready && VoxelData.Num() == ExpectedVoxels)
		{
			FReadyReadback& Landed = Ready.AddDefaulted_GetRef();
			Landed.Coord = ChunkCoord;
			Landed.GenRequest = MoveTemp(Pending.GenRequest);
			Landed.VoxelData = MoveTemp(VoxelData);
			Landed.DispatchSerial = Pending.DispatchSerial;
		}
		else
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d) GPU generation failed (status=%d, voxels=%d/%d)"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, static_cast<int32>(Status), VoxelData.Num(), ExpectedVoxels);
			FAsyncGenerationResult FailResult;
			FailResult.ChunkCoord = ChunkCoord;
			FailResult.bSuccess = false;
			FailResult.DispatchSerial = Pending.DispatchSerial;
			CompletedGenerationQueue.Enqueue(MoveTemp(FailResult));
		}

		GPUGeneratorPtr->ReleaseHandle(Pending.Handle);
		Finished.Add(ChunkCoord);
	}

	for (const FIntVector& ChunkCoord : Finished)
	{
		PendingGPUReadbacks.Remove(ChunkCoord);
	}

	// Uniform (G67): scanned here, as the readbacks land, so each result is stored this tick and frees its generation slot (a
	// worker hop held the slot for another tick and slowed generation). The chunks that landed together are scanned across
	// workers, so the game thread waits for about the slowest one, not their sum: a fully uniform chunk reads its whole
	// megabyte, a chunk with any surface stops at its first block that differs. The tree injector scans after injecting.
	// The water pull's face summary (G307) is not built here, where the game thread waits: about 0.2 ms a 64-voxel chunk from
	// memory (the X faces read a cache line a voxel), so a worker builds it once the voxels are stored (LaunchFaceSummaryBuild).
	if (Ready.Num() > 0 && !WillInjectTreesAfterReadback())
	{
		ParallelFor(Ready.Num(), [&Ready](int32 Index)
		{
			FReadyReadback& Landed = Ready[Index];
			Landed.bUniform = FChunkDescriptor::ComputeUniformValue(Landed.VoxelData, Landed.UniformValue);
		});
	}
	for (FReadyReadback& Landed : Ready)
	{
		LaunchPostReadbackProcessing(Landed.Coord, MoveTemp(Landed.GenRequest), MoveTemp(Landed.VoxelData), Landed.DispatchSerial,
			Landed.bUniform, Landed.UniformValue);
	}
}

bool UVoxelChunkManager::WillInjectTreesAfterReadback() const
{
	// Voxel trees are a heightmap feature (cubic, which planets do not use: spherical SD3, SP-B9).
	return Configuration && WorldMode.IsValid() &&
		Configuration->WorldMode != EWorldMode::SphericalPlanet &&
		Configuration->MeshingMode == EMeshingMode::Cubic &&
		Configuration->TreeMode != EVoxelTreeMode::HISM &&
		Configuration->TreeTemplates.Num() > 0 &&
		Configuration->TreeDensity > 0.0f;
}

void UVoxelChunkManager::LaunchPostReadbackProcessing(const FIntVector& ChunkCoord, FVoxelNoiseGenerationRequest GenRequest, TArray<FVoxelData> VoxelData, uint32 DispatchSerial,
	bool bUniform, const FVoxelData& UniformValue)
{
	// The water/underground post-passes already ran on the GPU (AddVoxelPostPassDispatches), so the
	// readback data is finished except for cubic-mode voxel-tree injection. Without trees there is
	// nothing left to compute — enqueue directly and skip the worker hop. Never on a planet (SP-B9).
	if (!WillInjectTreesAfterReadback())
	{
		FAsyncGenerationResult Result;
		Result.ChunkCoord = ChunkCoord;
		Result.bSuccess = true;
		// Uniform (G67): scanned as the readbacks landed (ProcessPendingGPUReadbacks). The face summary (G307) is built on a
		// worker once the voxels are stored (LaunchFaceSummaryBuild).
		Result.bUniform = bUniform;
		Result.UniformValue = UniformValue;
		Result.VoxelData = MoveTemp(VoxelData);
		Result.DispatchSerial = DispatchSerial;
		Result.CompletedSeconds = FPlatformTime::Seconds();
		CompletedGenerationQueue.Enqueue(MoveTemp(Result));
		return;
	}

	// Tree injection captures (value copies for thread safety — same pattern as LaunchAsyncGeneration)
	TArray<FVoxelTreeTemplate> CapturedTreeTemplates = Configuration->TreeTemplates;
	const float CapturedTreeDensity = Configuration->TreeDensity;
	const int32 CapturedWorldSeed = Configuration->WorldSeed;
	const FVector CapturedWorldOrigin = Configuration->WorldOrigin;
	const FVoxelNoiseParams CapturedNoiseParams = Configuration->GetNoiseParams();
	const TSharedPtr<IVoxelWorldMode> CapturedWorldMode = WorldMode; // shared: lives as long as the task (G104)
	UVoxelBiomeConfiguration* CapturedBiomeConfig = Configuration->BiomeConfiguration;
	// The water the trees stay out of: the levels' range over the chunk (a world Z: trees are a heightmap feature).
	const FVoxelWaterLevelRange TreeWater = GetWaterLevels().GetRange(GetChunkWorldBox(ChunkCoord));
	const bool CapturedEnableWaterLevel = TreeWater.bAny;
	const float CapturedWaterLevel = static_cast<float>(TreeWater.GetLevel());
	// The lines over the chunk and the chunks its trees may be planted in (the request's own set covers the chunk alone).
	FVoxelConditioning TreeConditioning;
	const FBox TreeBox = GetChunkWorldBox(ChunkCoord);
	GatherTreeConditioning(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)), TreeConditioning);
	// The water levels over the same chunks where a lake or a river reach lies there, and on a relief world always (null: the sea's scalar above).
	const TSharedPtr<const FVoxelWaterLevels> TreeWaterOver = GatherTreeWater(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)));
	// The cave entrances' clearings over the same chunks: the cells they come from were stored before this chunk's turn.
	FVoxelTreeClearings TreeClearings;
	GatherTreeClearings(FBox2D(FVector2D(TreeBox.Min.X, TreeBox.Min.Y), FVector2D(TreeBox.Max.X, TreeBox.Max.Y)), TreeClearings);

	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);
	const bool bBuildFaceSummary = CVarWaterFaceSummary.GetValueOnGameThread() != 0;
	const bool bWithWetColumns = bBuildFaceSummary && WantsWetColumns(ChunkCoord); // F3, as LaunchAsyncGeneration

	Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, ChunkCoord, DispatchSerial, bBuildFaceSummary, bWithWetColumns,
		GenRequest = MoveTemp(GenRequest), VoxelData = MoveTemp(VoxelData),
		CapturedTreeTemplates = MoveTemp(CapturedTreeTemplates),
		CapturedTreeDensity, CapturedWorldSeed, CapturedWorldOrigin,
		CapturedNoiseParams, CapturedWorldMode,
		CapturedBiomeConfig, CapturedEnableWaterLevel, CapturedWaterLevel, TreeConditioning = MoveTemp(TreeConditioning), TreeWaterOver,
		TreeClearings = MoveTemp(TreeClearings)]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_InjectTrees);
		FVoxelTreeInjector::InjectTrees(
			ChunkCoord,
			GenRequest.ChunkSize,
			GenRequest.VoxelSize,
			CapturedWorldOrigin,
			CapturedWorldSeed,
			CapturedTreeTemplates,
			CapturedNoiseParams,
			*CapturedWorldMode,
			CapturedTreeDensity,
			CapturedBiomeConfig,
			CapturedEnableWaterLevel,
			CapturedWaterLevel,
			VoxelData,
			&TreeConditioning, TreeWaterOver.Get(), &TreeClearings);

		if (UVoxelChunkManager* This = WeakThis.Get())
		{
			FAsyncGenerationResult Result;
			Result.ChunkCoord = ChunkCoord;
			Result.bSuccess = true;
			Result.bUniform = FChunkDescriptor::ComputeUniformValue(VoxelData, Result.UniformValue);
			if (bBuildFaceSummary)
			{
				Result.FaceSummary = VoxelChunkManagerFaceSummary::BuildGenerated(VoxelData, GenRequest.ChunkSize, Result.bUniform,
					Result.UniformValue, bWithWetColumns);
			}
			Result.VoxelData = MoveTemp(VoxelData);
			Result.DispatchSerial = DispatchSerial;
			Result.CompletedSeconds = FPlatformTime::Seconds();
			This->CompletedGenerationQueue.Enqueue(MoveTemp(Result));
		}
	});
}

void UVoxelChunkManager::ProcessMeshingQueue(float TimeSliceMS, FVoxelTimingStats& Timing)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessMeshingQueue);
	if (MeshingQueue.Num() == 0 || !Mesher || !Configuration)
	{
		return;
	}

	// Throttle if too many async tasks in flight or pending queue is full
	if (AsyncMeshingInProgress.Num() >= EffectiveMaxAsyncMeshTasks)
	{
		return;
	}
	if (PendingMeshQueue.Num() >= EffectiveMaxPendingMeshes)
	{
		return;
	}

	// Per-launch cost attribution (reported via the benchmark CSV)
	double SnapshotSeconds = 0.0;
	double DispatchSeconds = 0.0;

	// Cap new mesh dispatches per frame — the mesh-consumer drain rate. Each GPU dispatch builds
	// an RDG graph + uploads ~150KB + 4 compute passes, so a very high cap can stall the render
	// thread at frame sync; the in-flight cap (EffectiveMaxAsyncMeshTasks) also bounds pipeline
	// depth. This was hardcoded to min(MaxChunksToLoadPerFrame, 2), which A/B showed was far too
	// conservative (2->6 cut post-traverse drain ~2.5x and peak backlog ~35% at zero frame cost at
	// moderate traversal). Now config-driven (MaxMeshDispatchPerFrame, default 6) with a runtime
	// override (voxel.Stream.MaxMeshDispatchPerFrame, 0 = use config).
	const int32 CvarMeshDispatch = CVarStreamMaxMeshDispatch.GetValueOnGameThread();
	const int32 MaxNewDispatches = (CvarMeshDispatch > 0)
		? FMath::Clamp(CvarMeshDispatch, 1, 32)
		: FMath::Max(1, Configuration->MaxMeshDispatchPerFrame);
	int32 ProcessedCount = 0;

	// Chunks whose previous mesh job is still on a worker. They stay PendingMeshing and are re-queued
	// after the loop so they retry next frame. Examined bounds per-frame work so a queue full of them
	// can't spin the whole queue every frame.
	TArray<FChunkLODRequest> DeferredThisFrame;
	int32 Examined = 0;
	const int32 MaxExamined = MaxNewDispatches + 48;

	while (MeshingQueue.Num() > 0 && ProcessedCount < MaxNewDispatches &&
	       Examined < MaxExamined &&
	       AsyncMeshingInProgress.Num() < EffectiveMaxAsyncMeshTasks &&
	       PendingMeshQueue.Num() < EffectiveMaxPendingMeshes)
	{
		++Examined;

		// Skip chunks already being meshed asynchronously. A chunk waiting to mesh (PendingMeshing)
		// keeps its request for a later frame instead of losing it: dropping it left the chunk in
		// PendingMeshing with no queue entry, so it never meshed again (R23). Unloads and the
		// stuck-job watchdog release the slot, so the wait is bounded.
		if (AsyncMeshingInProgress.Contains(MeshingQueue.Last().ChunkCoord))
		{
			const FChunkLODRequest InFlightRequest = MeshingQueue.Last();
			MeshingQueueSet.Remove(InFlightRequest.ChunkCoord);
			MeshingQueue.Pop(EAllowShrinking::No);
			if (GetChunkState(InFlightRequest.ChunkCoord) == EChunkState::PendingMeshing)
			{
				DeferredThisFrame.Add(InFlightRequest);
			}
			continue;
		}

		// Get highest priority chunk (at back) and remove from queue and tracking set
		FChunkLODRequest Request = MeshingQueue.Last();
		MeshingQueue.Pop(EAllowShrinking::No);
		MeshingQueueSet.Remove(Request.ChunkCoord);

		// Skip if state changed
		if (GetChunkState(Request.ChunkCoord) != EChunkState::PendingMeshing)
		{
			continue;
		}

		// Stale-cull: the viewer may have moved far past this chunk while it waited in the mesh
		// backlog. If it is now beyond the unload horizon it would be deleted the instant it
		// finished meshing -- so skip the wasted mesh job and route it straight to unload, freeing
		// the pipeline for chunks the viewer still needs. Safe: only drops chunks that the standard
		// distance-unload would remove on arrival anyway.
		if (IsChunkBeyondUnloadDistance(Request.ChunkCoord))
		{
			if (AddToUnloadQueue(Request.ChunkCoord))
			{
				SetChunkState(Request.ChunkCoord, EChunkState::PendingUnload);
			}
			continue;
		}

		// Get chunk state for voxel data
		FVoxelChunkState* State = ChunkStates.Find(Request.ChunkCoord);
		if (!State || !State->Descriptor.HasVoxelDataAvailable())
		{
			// No voxel data available - skip
			continue;
		}

		// Mark as meshing (the request reads the edit layer below, so it has every edit made so far: G57)
		SetChunkState(Request.ChunkCoord, EChunkState::Meshing);
		State->bRemeshAfterMeshing = false;

		// Build meshing request
		double SubT0 = FPlatformTime::Seconds();
		FVoxelMeshingRequest MeshRequest;
		MeshRequest.ChunkCoord = Request.ChunkCoord;
		// Force LOD 0 when LOD system is disabled (defense-in-depth)
		MeshRequest.LODLevel = (Configuration->IsLODEnabled()) ? Request.LODLevel : 0;
		MeshRequest.ChunkSize = Configuration->ChunkSize;
		MeshRequest.VoxelSize = Configuration->VoxelSize;
		MeshRequest.WorldOrigin = Configuration->WorldOrigin;
		MeshRequest.LocalUp = GetChunkLocalUp(Request.ChunkCoord);
		// A far-compressed chunk without edits meshes from its snapshot (decoded on a worker, usually prefetched when the
		// chunk was queued), copied into the request on the mesh worker (G65); edits merge here, so a chunk with edits
		// (rarely compressed) reads its array as before.
		TSharedPtr<const TArray<FVoxelData>> DeferredVoxels;
		UE::Tasks::FTask DeferredDecode;
		if (State->Descriptor.IsCompact() && !(EditManager && EditManager->ChunkHasEdits(Request.ChunkCoord)))
		{
			const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("chunk mesh"));
			DeferredVoxels = GetVoxelSnapshot(Request.ChunkCoord, *State, &DeferredDecode);
		}
		else
		{
			const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("chunk mesh"));
			MeshRequest.VoxelData = State->Descriptor.GetVoxelDataForRead();
		}

		// Merge edit layer if present
		if (EditManager && EditManager->ChunkHasEdits(Request.ChunkCoord))
		{
			const FChunkEditLayer* EditLayer = EditManager->GetEditLayer(Request.ChunkCoord);
			if (EditLayer && !EditLayer->IsEmpty())
			{
				for (const auto& EditPair : EditLayer->Edits)
				{
					const int32 Index = EditPair.Key;
					const FVoxelEdit& Edit = EditPair.Value;
					if (MeshRequest.VoxelData.IsValidIndex(Index))
					{
						// Apply edit relative to procedural data using edit mode and delta
						const FVoxelData& ProceduralData = MeshRequest.VoxelData[Index];
						MeshRequest.VoxelData[Index] = Edit.ApplyToProceduralData(ProceduralData);
					}
				}
				State->Descriptor.bHasEdits = true;

				UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) merged %d edits from edit layer"),
					Request.ChunkCoord.X, Request.ChunkCoord.Y, Request.ChunkCoord.Z, EditLayer->GetEditCount());
			}
		}
		double SubT1 = FPlatformTime::Seconds();
		SnapshotSeconds += SubT1 - SubT0;

		// Seam ownership: a chunk mesh is the Interior domain, a pure function of the chunk's own voxels, so
		// it never waits for a neighbour and never re-meshes when one arrives. Boundary geometry comes from
		// the single-owner seam jobs (TickSeamScheduler). The request deliberately carries no neighbour data.
		MeshRequest.MeshCellDomain = EVoxelMeshCellDomain::Interior;

		// Benchmark thrash: a mesh job for a chunk that already had a mesh is churn. Counted here, where the
		// job is launched, and attributed to the reason the chunk was queued for (G5).
		if (bBenchmarkViewActive)
		{
			EVoxelRemeshReason QueuedReason = EVoxelRemeshReason::Other;
			BenchCounters.QueuedRemeshReason.RemoveAndCopyValue(Request.ChunkCoord, QueuedReason);
			if (BenchCounters.EverMeshed.Contains(Request.ChunkCoord))
			{
				++BenchCounters.RemeshCount;
				++BenchCounters.RemeshByReason[static_cast<int32>(QueuedReason)];
			}
		}

		// Launch async mesh generation instead of blocking. Move the request — it carries the
		// full chunk volume + neighbor slices (~1.3MB at 64^3); copying it into the by-value
		// parameter was a per-launch game-thread cost.
		const double DispatchT0 = FPlatformTime::Seconds();
		LaunchAsyncMeshGeneration(Request, MoveTemp(MeshRequest), MoveTemp(DeferredVoxels), MoveTemp(DeferredDecode));
		DispatchSeconds += FPlatformTime::Seconds() - DispatchT0;

		++ProcessedCount;
	}

	// Re-queue chunks whose previous mesh job was still in flight. They are still in PendingMeshing state.
	for (const FChunkLODRequest& Deferred : DeferredThisFrame)
	{
		AddToMeshingQueue(Deferred);
	}

	Timing.MeshSnapshotMs = static_cast<float>(SnapshotSeconds * 1000.0);
	Timing.MeshDispatchMs = static_cast<float>(DispatchSeconds * 1000.0);
	Timing.MeshLaunchCount = ProcessedCount;
}

IVoxelMesher* UVoxelChunkManager::EnsureSeamMesher()
{
	if (!SeamMesher.IsValid())
	{
		// Match the configured meshing mode: seam geometry must terminate exactly on the
		// interior meshes, which requires the same algorithm family AND the same config
		// (iso level + QEF parameters for DC; transvoxel/morph settings for MC).
		if (Configuration && Configuration->MeshingMode == EMeshingMode::MarchingCubes)
		{
			SeamMesher = MakeUnique<FVoxelCPUMarchingCubesMesher>();
		}
		else if (Configuration && Configuration->MeshingMode == EMeshingMode::Cubic)
		{
			SeamMesher = MakeUnique<FVoxelCPUCubicMesher>();
		}
		else
		{
			SeamMesher = MakeUnique<FVoxelCPUDualContourMesher>();
		}
		SeamMesher->Initialize();
		SeamMesher->SetConfig(Mesher->GetConfig());
	}
	return SeamMesher.Get();
}

void UVoxelChunkManager::LaunchAsyncMeshGeneration(const FChunkLODRequest& Request, FVoxelMeshingRequest MeshRequest,
	TSharedPtr<const TArray<FVoxelData>> DeferredVoxels, UE::Tasks::FTask DeferredDecode)
{
	// Mark as in-progress (stamped: the serial travels with the result, see FAsyncJobStamp)
	const uint32 DispatchSerial = StampAsyncDispatch(AsyncMeshingInProgress, Request.ChunkCoord);
	++MeshWorkStats.ChunkMeshJobs;

	// Capture mesher pointer (it's a TUniquePtr, so we need raw pointer for lambda)
	IVoxelMesher* MesherPtr = Mesher.Get();
	const FIntVector ChunkCoord = Request.ChunkCoord;
	const int32 LODLevel = Request.LODLevel;
	// The renderer's vertices made on the worker (G294), where a renderer takes them, never on a dedicated server (it
	// draws nothing; its renderer converts at the submit as before)
	const UWorld* World = GetWorld();
	const bool bPrepareRenderVertices = CVarMeshPrepareRenderVertices.GetValueOnGameThread() != 0 && MeshRenderer
		&& MeshRenderer->TakesPreparedVertices() && !IsRunningDedicatedServer() && !(World && World->GetNetMode() == NM_DedicatedServer);

	// Use a weak pointer to safely check if ChunkManager is still valid
	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);

	// Dispatch to a thread-pool worker
	Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, MesherPtr, MeshRequest = MoveTemp(MeshRequest), ChunkCoord, LODLevel, DispatchSerial,
		DeferredVoxels = MoveTemp(DeferredVoxels), DeferredDecode = MoveTemp(DeferredDecode), bPrepareRenderVertices]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_Mesh);
		// Generate mesh on background thread
		FChunkMeshData MeshData;
		const double WorkerStart = FPlatformTime::Seconds();
		TakeDeferredMeshVoxels(DeferredVoxels, DeferredDecode, MeshRequest.VoxelData);
		const bool bSuccess = MesherPtr->GenerateMeshCPU(MeshRequest, MeshData);
		const double WorkerMs = (FPlatformTime::Seconds() - WorkerStart) * 1000.0;
		// The mesh's fitted Lumen cards (G116), here rather than at the upload on the game thread
		if (bSuccess)
		{
			MeshData.PrebuiltLumenCards = PrebuildVoxelChunkMeshCards(MeshData);
			// The renderer's vertices and bounds, here rather than at the submit on the game thread (G294); the attributes
			// they came from go (the cards above were their last reader). A result superseded or discarded before its
			// submit frees them with the rest of its mesh.
			if (bPrepareRenderVertices && MeshData.IsValid())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_PrepareRenderVertices);
				MeshData.PrepareRenderVertices(/*bDropConverted*/ true);
			}
		}

		// Queue result for game thread (thread-safe MPSC queue)
		if (UVoxelChunkManager* This = WeakThis.Get())
		{
			FAsyncMeshResult Result;
			Result.ChunkCoord = ChunkCoord;
			Result.LODLevel = LODLevel;
			Result.bSuccess = bSuccess;
			Result.DispatchSerial = DispatchSerial;
			Result.WorkerMs = WorkerMs;
			if (bSuccess)
			{
				Result.MeshData = MoveTemp(MeshData);
			}
			This->CompletedMeshQueue.Enqueue(MoveTemp(Result));
		}
	});
}

void UVoxelChunkManager::ProcessCompletedAsyncMeshes()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessCompletedAsyncMeshes);
	const int32 MaxProcessPerFrame = 8; // Limit how many we process to spread render uploads

	// Bounded drain: results beyond this tick's budget stay queued. The old
	// `while (Dequeue(Result) && Count < Max)` popped the 9th result and dropped it, stranding its
	// chunk in Meshing for the session (R23b; the demo allows 16 async meshes in flight).
	VoxelDrainBounded(CompletedMeshQueue, MaxProcessPerFrame, [this](FAsyncMeshResult& Result) -> bool
	{
		// The worker time counts a superseded result too: the work was done.
		MeshWorkStats.ChunkMeshWorkerMs += Result.WorkerMs;
		// Only the dispatch that owns the chunk's in-flight slot may complete it; this also removes
		// the slot. A superseded result (unloaded chunk, watchdog re-queue) is discarded.
		if (!AcceptAsyncResult(AsyncMeshingInProgress, Result.ChunkCoord, Result.DispatchSerial, WorstMeshAsyncSeconds))
		{
			UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) async mesh discarded - superseded dispatch"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
			return false;
		}

		// Check if chunk is still in a valid state (might have been unloaded while meshing)
		const EChunkState CurrentState = GetChunkState(Result.ChunkCoord);
		if (CurrentState != EChunkState::Meshing)
		{
			// State changed while we were meshing. Route through PendingMeshQueue instead of
			// submitting directly to the renderer — this ensures OnChunkMeshingComplete handles
			// all mesh submissions, maintaining proper state tracking, LoadedChunkCoords, and
			// neighbor remesh cascades.
			if (Result.bSuccess && CurrentState != EChunkState::PendingUnload &&
				CurrentState != EChunkState::Unloaded)
			{
				// Deduplicate: remove any existing pending entry for this chunk coord
				for (int32 i = PendingMeshQueue.Num() - 1; i >= 0; --i)
				{
					if (PendingMeshQueue[i].ChunkCoord == Result.ChunkCoord)
					{
						PendingMeshQueue.RemoveAtSwap(i, EAllowShrinking::No);
						break;
					}
				}

				// Queue through normal path so OnChunkMeshingComplete processes it
				FPendingMeshData PendingMesh;
				PendingMesh.ChunkCoord = Result.ChunkCoord;
				PendingMesh.LODLevel = Result.LODLevel;
				PendingMesh.MeshData = MoveTemp(Result.MeshData);
				PendingMeshQueue.Add(MoveTemp(PendingMesh));

				UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) mesh queued despite state change to %d"),
					Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z, static_cast<int32>(CurrentState));
			}
			else
			{
				UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) async mesh discarded - state changed to %d"),
					Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z, static_cast<int32>(CurrentState));
			}
			return false;
		}

		if (Result.bSuccess)
		{
			// Deduplicate: remove stale pending entry for same chunk coord
			for (int32 i = PendingMeshQueue.Num() - 1; i >= 0; --i)
			{
				if (PendingMeshQueue[i].ChunkCoord == Result.ChunkCoord)
				{
					PendingMeshQueue.RemoveAtSwap(i, EAllowShrinking::No);
					break;
				}
			}

			// Store mesh in pending queue (will be submitted later, throttled)
			FPendingMeshData PendingMesh;
			PendingMesh.ChunkCoord = Result.ChunkCoord;
			PendingMesh.LODLevel = Result.LODLevel;
			PendingMesh.MeshData = MoveTemp(Result.MeshData);
			PendingMeshQueue.Add(MoveTemp(PendingMesh));
		}
		else
		{
			// Meshing failed - reset to PendingMeshing to retry
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d) async meshing failed"),
				Result.ChunkCoord.X, Result.ChunkCoord.Y, Result.ChunkCoord.Z);
			SetChunkState(Result.ChunkCoord, EChunkState::PendingMeshing);
		}

		return true;
	});
}

// ==================== In-flight async job tracking (R23c) ====================

uint32 UVoxelChunkManager::StampAsyncDispatch(TMap<FIntVector, FAsyncJobStamp>& InFlight, const FIntVector& ChunkCoord)
{
	FAsyncJobStamp& Stamp = InFlight.FindOrAdd(ChunkCoord);
	Stamp.DispatchedAtSeconds = FPlatformTime::Seconds();
	Stamp.DispatchFrame = CurrentFrame;
	Stamp.Serial = NextAsyncJobSerial++;
	if (NextAsyncJobSerial == 0)
	{
		NextAsyncJobSerial = 1; // 0 is never issued
	}
	return Stamp.Serial;
}

bool UVoxelChunkManager::AcceptAsyncResult(TMap<FIntVector, FAsyncJobStamp>& InFlight, const FIntVector& ChunkCoord, uint32 Serial, double& WorstSeconds,
	double* OutDispatchedAtSeconds)
{
	const FAsyncJobStamp* Stamp = InFlight.Find(ChunkCoord);
	if (!Stamp || Stamp->Serial != Serial)
	{
		return false;
	}
	WorstSeconds = FMath::Max(WorstSeconds, FPlatformTime::Seconds() - Stamp->DispatchedAtSeconds);
	if (OutDispatchedAtSeconds)
	{
		*OutDispatchedAtSeconds = Stamp->DispatchedAtSeconds;
	}
	InFlight.Remove(ChunkCoord);
	return true;
}

// ==================== The generation times' census (voxel.Stream.GenTimes) ====================

void UVoxelChunkManager::FGenerationTimeCensus::FBucket::Add(double Ms)
{
	MinMs = Count == 0 ? Ms : FMath::Min(MinMs, Ms);
	MaxMs = Count == 0 ? Ms : FMath::Max(MaxMs, Ms);
	TotalMs += Ms;
	++Count;
	if (Samples.Num() < SampleCap)
	{
		Samples.Add(static_cast<float>(Ms));
	}
	else
	{
		Samples[NextSample] = static_cast<float>(Ms);
		NextSample = (NextSample + 1) % SampleCap;
	}
}

double UVoxelChunkManager::FGenerationTimeCensus::FBucket::GetPercentile(double Share) const
{
	if (Samples.Num() == 0)
	{
		return 0.0;
	}
	TArray<float> Sorted = Samples;
	Sorted.Sort();
	// The nearest rank: the smallest kept time with at least Share of the kept times at or under it (the 90th percentile
	// of 10 times is the 9th, not the greatest)
	return Sorted[FMath::Clamp(FMath::CeilToInt32(Share * Sorted.Num()) - 1, 0, Sorted.Num() - 1)];
}

int32 UVoxelChunkManager::FGenerationTimeCensus::GetDepthClass(double DepthMetres)
{
	if (DepthMetres < 0.0)
	{
		return 0;
	}
	return DepthMetres < 50.0 ? 1 : DepthMetres < 100.0 ? 2 : DepthMetres < 200.0 ? 3 : 4;
}

const TCHAR* UVoxelChunkManager::FGenerationTimeCensus::GetDepthClassName(int32 DepthClass)
{
	static const TCHAR* const Names[NumDepthClasses] = { TEXT("above"), TEXT("0-50"), TEXT("50-100"), TEXT("100-200"), TEXT("200+") };
	return DepthClass >= 0 && DepthClass < NumDepthClasses ? Names[DepthClass] : TEXT("?");
}

const TCHAR* UVoxelChunkManager::FGenerationTimeCensus::GetGeneratorName(int32 Generator)
{
	return Generator == 1 ? TEXT("GPU") : TEXT("CPU");
}

int64 UVoxelChunkManager::FGenerationTimeCensus::GetTotalCount() const
{
	int64 Total = 0;
	for (int32 Generator = 0; Generator < NumGenerators; ++Generator)
	{
		for (int32 DepthClass = 0; DepthClass < NumDepthClasses; ++DepthClass)
		{
			Total += Buckets[Generator][DepthClass].Count;
		}
	}
	return Total;
}

void UVoxelChunkManager::FGenerationTimeCensus::Reset()
{
	for (int32 Generator = 0; Generator < NumGenerators; ++Generator)
	{
		for (int32 DepthClass = 0; DepthClass < NumDepthClasses; ++DepthClass)
		{
			Buckets[Generator][DepthClass] = FBucket();
		}
	}
}

void UVoxelChunkManager::ResetGenerationTimeCensus()
{
	GenerationTimeCensus.Reset();
	GenerationTimeGroundByColumn.Reset();
}

void UVoxelChunkManager::RecordGenerationTime(const FIntVector& ChunkCoord, double Seconds)
{
	const IVoxelWorldMode* WM = GetWorldMode();
	if (!WM || !Configuration)
	{
		return;
	}
	// The chunk's centre against the generated ground of its column: on a heightmap world one surface query a chunk column
	// (every chunk of the column has the same centre X and Y), on a planet one a chunk, along its centre's own up
	const FVector Centre = GetChunkWorldBox(ChunkCoord).GetCenter();
	// A failed surface query (the manager not initialised) leaves the depth at 0: the record falls in the 0-50 m class,
	// and on a heightmap world the column is not cached, so its ground is asked again next time
	double DepthUU = 0.0;
	if (WM->GetWorldModeType() == EWorldMode::SphericalPlanet)
	{
		FVoxelSurfaceSample Sample;
		if (QuerySurfacePoint(Centre, EVoxelSurfaceLayer::Generated, Sample))
		{
			DepthUU = static_cast<double>(WM->GetAltitude(Sample.Position)) - WM->GetAltitude(Centre);
		}
	}
	else
	{
		const FIntPoint Column(ChunkCoord.X, ChunkCoord.Y);
		const double* Ground = GenerationTimeGroundByColumn.Find(Column);
		if (!Ground)
		{
			FVoxelSurfaceSample Sample;
			if (QuerySurfacePoint(Centre, EVoxelSurfaceLayer::Generated, Sample))
			{
				// Bounded: a long play's columns are let go past this many, and worked out again when they come back
				if (GenerationTimeGroundByColumn.Num() >= 16384)
				{
					GenerationTimeGroundByColumn.Reset();
				}
				Ground = &GenerationTimeGroundByColumn.Add(Column, Sample.Position.Z);
			}
		}
		DepthUU = Ground ? *Ground - Centre.Z : 0.0;
	}
	const int32 Generator = bUseGPUGenerationActive && GPUGeneratorPtr ? 1 : 0;
	GenerationTimeCensus.Buckets[Generator][FGenerationTimeCensus::GetDepthClass(DepthUU / 100.0)].Add(Seconds * 1000.0);
}

void UVoxelChunkManager::CancelInFlightGeneration(const FIntVector& ChunkCoord)
{
	AsyncGenerationInProgress.Remove(ChunkCoord);
	// A GPU dispatch also holds a readback handle polled each tick; release it so the poll stops
	// (ReleaseHandle is safe while the render thread still holds the result: it is shared).
	if (FPendingGPUGeneration* Pending = PendingGPUReadbacks.Find(ChunkCoord))
	{
		if (GPUGeneratorPtr)
		{
			GPUGeneratorPtr->ReleaseHandle(Pending->Handle);
		}
		PendingGPUReadbacks.Remove(ChunkCoord);
	}
}

void UVoxelChunkManager::CancelInFlightMesh(const FIntVector& ChunkCoord)
{
	AsyncMeshingInProgress.Remove(ChunkCoord);
}

void UVoxelChunkManager::CheckStuckAsyncJobs()
{
	const float StuckSeconds = CVarStreamMeshStuckSeconds.GetValueOnGameThread();
	if (StuckSeconds <= 0.0f)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	// Wall time alone would flag every in-flight job after a PIE pause or a debugger break (the
	// manager did not tick, results sat in the queue); a stranded job also misses many ticks.
	constexpr int64 MinStuckTicks = 60;
	auto IsStuck = [this, Now, StuckSeconds](const FAsyncJobStamp& Stamp, double& OutAge)
	{
		OutAge = Now - Stamp.DispatchedAtSeconds;
		return OutAge > StuckSeconds && (CurrentFrame - Stamp.DispatchFrame) >= MinStuckTicks;
	};

	// Meshing: give the slot back and send the chunk round again. A late result for the old
	// dispatch is rejected by its serial.
	TArray<TPair<FIntVector, double>> Stuck;
	for (const TPair<FIntVector, FAsyncJobStamp>& Pair : AsyncMeshingInProgress)
	{
		double Age = 0.0;
		if (IsStuck(Pair.Value, Age))
		{
			Stuck.Emplace(Pair.Key, Age);
		}
	}
	for (const TPair<FIntVector, double>& Entry : Stuck)
	{
		const FIntVector& ChunkCoord = Entry.Key;
		CancelInFlightMesh(ChunkCoord);
		++TotalStuckMeshRequeues;

		FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
		const bool bRequeue = State && State->State == EChunkState::Meshing;
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("Chunk (%d,%d,%d) async mesh in flight %.1f s (> voxel.Stream.MeshStuckSeconds %.1f): slot released%s"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Entry.Value, StuckSeconds,
			bRequeue ? TEXT(", re-queued for meshing") : TEXT(""));
		if (bRequeue)
		{
			FChunkLODRequest Request;
			Request.ChunkCoord = ChunkCoord;
			Request.LODLevel = State->LODLevel;
			Request.Priority = 80.0f; // the invisible-chunk safety-net tier
			SetChunkState(ChunkCoord, EChunkState::PendingMeshing);
			AddToMeshingQueue(Request);
		}
	}

	// Generation: same treatment (a lost GPU readback would otherwise hold the chunk in Generating).
	Stuck.Reset();
	for (const TPair<FIntVector, FAsyncJobStamp>& Pair : AsyncGenerationInProgress)
	{
		double Age = 0.0;
		if (IsStuck(Pair.Value, Age))
		{
			Stuck.Emplace(Pair.Key, Age);
		}
	}
	for (const TPair<FIntVector, double>& Entry : Stuck)
	{
		const FIntVector& ChunkCoord = Entry.Key;
		CancelInFlightGeneration(ChunkCoord);
		++TotalStuckGenerationRequeues;

		FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
		const bool bRequeue = State && State->State == EChunkState::Generating;
		UE_LOG(LogVoxelStreaming, Warning,
			TEXT("Chunk (%d,%d,%d) async generation in flight %.1f s (> voxel.Stream.MeshStuckSeconds %.1f): slot released%s"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Entry.Value, StuckSeconds,
			bRequeue ? TEXT(", re-queued for generation") : TEXT(""));
		if (bRequeue)
		{
			FChunkLODRequest Request;
			Request.ChunkCoord = ChunkCoord;
			Request.LODLevel = State->LODLevel;
			Request.Priority = State->Priority;
			SetChunkState(ChunkCoord, EChunkState::PendingGeneration);
			AddToGenerationQueue(Request);
		}
	}
}

bool UVoxelChunkManager::IsChunkBeyondUnloadDistance(const FIntVector& ChunkCoord) const
{
	if (!LODStrategy || !Configuration)
	{
		return false;
	}
	// A further viewer's ground chunk is in range whatever the streaming viewer's distance and cut-over (G217).
	if (GroundKeepChunks.Contains(ChunkCoord))
	{
		return false;
	}
	// Above a planet's voxel cut-over (WM-BP10) every chunk is: the window holds nothing.
	if (LODStrategy->IsWindowSuspended())
	{
		return true;
	}
	const float UnloadDist = LODStrategy->GetUnloadDistance();
	if (UnloadDist <= 0.0f)
	{
		return false; // strategy defines no unload horizon -> never stale-cull
	}
	const FBox Bounds = FVoxelCoordinates::ChunkToWorldBounds(
		ChunkCoord, Configuration->ChunkSize, Configuration->VoxelSize);
	const FVector ChunkCenter = Bounds.GetCenter() + Configuration->WorldOrigin;
	return LODStrategy->GetStreamingHorizon(ChunkCenter, CurrentViewerPosition) > UnloadDist;
}

void UVoxelChunkManager::ProcessUnloadQueue(int32 MaxChunks)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessUnloadQueue);
	int32 ProcessedCount = 0;

	while (UnloadQueue.Num() > 0 && ProcessedCount < MaxChunks)
	{
		// Remove from queue and tracking set (pop from back for O(1))
		FIntVector ChunkCoord = UnloadQueue.Last();
		UnloadQueue.Pop(EAllowShrinking::No);
		UnloadQueueSet.Remove(ChunkCoord);

		// Skip if state changed
		if (GetChunkState(ChunkCoord) != EChunkState::PendingUnload)
		{
			// Unload cancelled (chunk needed again) — drop the pending stamp, don't count as lag.
			if (bBenchmarkViewActive) { BenchCounters.UnloadEnqueueTimeSeconds.Remove(ChunkCoord); }
			continue;
		}

		// Benchmark: record unload latency (enqueue -> actual unload) = the lazy-deletion lag.
		if (bBenchmarkViewActive)
		{
			if (const double* EnqueueTime = BenchCounters.UnloadEnqueueTimeSeconds.Find(ChunkCoord))
			{
				const double LagMs = (FPlatformTime::Seconds() - *EnqueueTime) * 1000.0;
				BenchCounters.UnloadLagSumMs += LagMs;
				BenchCounters.UnloadLagMaxMs = FMath::Max(BenchCounters.UnloadLagMaxMs, LagMs);
				++BenchCounters.UnloadLagCount;
				// Distance form of the lazy-deletion decision: how far the viewer is from the
				// chunk when it is finally unloaded (large == chunks linger past the active radius).
				if (Configuration)
				{
					const FBox LocalBounds = FVoxelCoordinates::ChunkToWorldBounds(
						ChunkCoord, Configuration->ChunkSize, Configuration->VoxelSize);
					const FVector ChunkCenter = LocalBounds.GetCenter() + Configuration->WorldOrigin;
					const double DistUU = FVector::Dist(BenchmarkViewPosition, ChunkCenter);
					BenchCounters.UnloadDistSumUU += DistUU;
					BenchCounters.UnloadDistMaxUU = FMath::Max(BenchCounters.UnloadDistMaxUU, DistUU);
				}
				BenchCounters.UnloadEnqueueTimeSeconds.Remove(ChunkCoord);
			}
			// A chunk loaded again later meshes for the first time again: not a re-mesh. Without this a
			// route that revisits terrain counted every reload as thrash (the I9 soak's lap 2, §13.10).
			// (BenchCounters.EverMeshed drops it in RemoveChunkState.)
			BenchCounters.QueuedRemeshReason.Remove(ChunkCoord);
		}

		// Remove from renderer
		if (MeshRenderer)
		{
			MeshRenderer->RemoveChunk(ChunkCoord);
			NoteFarFieldChunkChanged(ChunkCoord);
			// Seam-ownership: drop this chunk's owned seam buckets with it — SeamSlots 0-2 (faces
			// +X/+Y/+Z), 3-5 (edges parallel to X/Y/Z), 6 (corner). Cheap no-ops when absent.
			for (uint8 SeamSlot = 0; SeamSlot <= 6; ++SeamSlot)
			{
				MeshRenderer->RemoveSeamMesh(ChunkCoord, SeamSlot);
			}
		}
		// Drop the chunk's shared seam snapshot and its stored slot meshes with it
		// (workers holding snapshot refs stay safe).
		SnapshotCounters.RemovedOnUnload += VoxelSnapshotCache.Remove(ChunkCoord);
		FaceSlabsCache.Remove(ChunkCoord);
		SeamOwnerSlots.Remove(ChunkCoord);

		// Remove from loaded set
		LoadedChunkCoords.Remove(ChunkCoord);
		NoteFarFieldChunkChanged(ChunkCoord);

		// Remove water tile contribution before state is cleared
		if (UsesWaterTiles())
		{
			RemoveWaterTileContribution(ChunkCoord);
		}

		// Notify scatter manager
		if (ScatterManager)
		{
			ScatterManager->OnChunkUnloaded(ChunkCoord);
		}

		// Remove state tracking
		RemoveChunkState(ChunkCoord);

		// Fire event
		OnChunkUnloaded.Broadcast(ChunkCoord);

		++TotalChunksUnloaded;
		++ProcessedCount;

		UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d, %d, %d) unloaded"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
	}
}

int32 UVoxelChunkManager::EvaluateLODLevelChanges(const FLODQueryContext& Context, int32& OutQueued, bool& OutCapReached)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_EvaluateLODLevelChanges);
	OutQueued = 0;
	OutCapReached = false;

	if (!LODStrategy || !MeshRenderer)
	{
		return 0;
	}

	if (Configuration && !Configuration->IsLODEnabled())
	{
		return 0;
	}

	// Use effective (adaptive) throttle value as a true per-frame cap
	// This is how many LOD remeshes we can QUEUE THIS FRAME, regardless of total pending
	const int32 MaxLODRemeshThisFrame = EffectiveMaxLODRemeshPerFrame;

	// Track chunks that need remeshing due to LOD level changes
	struct FLODRemeshCandidate
	{
		FIntVector ChunkCoord;
		int32 NewLODLevel;
		float Distance;
		bool bIsUpgrade;
	};
	TArray<FLODRemeshCandidate> RemeshCandidates;

	for (const FIntVector& ChunkCoord : LoadedChunkCoords)
	{
		const int32 NewLODLevel = LODStrategy->GetLODForChunk(ChunkCoord, Context);

		if (FVoxelChunkState* State = ChunkStates.Find(ChunkCoord))
		{
			if (State->LODLevel != NewLODLevel)
			{
				const float ChunkWorldSize = Configuration ? Configuration->GetChunkWorldSize() : 3200.0f;
				const FVector WorldOrigin = Configuration ? Configuration->WorldOrigin : FVector::ZeroVector;
				const FVector ChunkCenter = WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
				const float Distance = FVector::Dist(ChunkCenter, Context.ViewerPosition);

				FLODRemeshCandidate Candidate;
				Candidate.ChunkCoord = ChunkCoord;
				Candidate.NewLODLevel = NewLODLevel;
				Candidate.Distance = Distance;
				Candidate.bIsUpgrade = NewLODLevel < State->LODLevel;

				RemeshCandidates.Add(Candidate);
			}
		}
	}

	// Sort: upgrades first, then closer chunks first
	RemeshCandidates.Sort([](const FLODRemeshCandidate& A, const FLODRemeshCandidate& B)
	{
		if (A.bIsUpgrade != B.bIsUpgrade)
		{
			return A.bIsUpgrade;
		}
		return A.Distance < B.Distance;
	});

	// Queue limited number of remeshes per frame (true per-frame cap, not limited by existing pending)
	int32 QueuedThisFrame = 0;

	for (const FLODRemeshCandidate& Candidate : RemeshCandidates)
	{
		if (QueuedThisFrame >= MaxLODRemeshThisFrame)
		{
			// Candidates left over: the schedule evaluates again next tick instead of waiting for the
			// viewer to move (KI12). A cap of 0 disables LOD re-meshing, so it leaves nothing "over".
			OutCapReached = MaxLODRemeshThisFrame > 0;
			break;
		}

		if (FVoxelChunkState* State = ChunkStates.Find(Candidate.ChunkCoord))
		{
			if (State->State == EChunkState::Loaded)
			{
				State->LODLevel = Candidate.NewLODLevel;

				FChunkLODRequest Request;
				Request.ChunkCoord = Candidate.ChunkCoord;
				Request.LODLevel = Candidate.NewLODLevel;
				Request.Priority = (Candidate.bIsUpgrade ? 100.0f : 50.0f) + (10000.0f / FMath::Max(Candidate.Distance, 1.0f));

				if (AddToMeshingQueue(Request, EVoxelRemeshReason::LODTransition))
				{
					SetChunkState(Candidate.ChunkCoord, EChunkState::PendingMeshing);
					++QueuedThisFrame;

					UE_LOG(LogVoxelStreaming, Verbose, TEXT("Queued chunk (%d,%d,%d) for LOD %s: %d (dist=%.0f)"),
						Candidate.ChunkCoord.X, Candidate.ChunkCoord.Y, Candidate.ChunkCoord.Z,
						Candidate.bIsUpgrade ? TEXT("upgrade") : TEXT("downgrade"),
						Candidate.NewLODLevel, Candidate.Distance);
				}
			}
		}
	}

	// NOTE: face-neighbour re-meshing on an LOD change is handled in OnChunkMeshingComplete, AFTER
	// the chunk's new mesh exists (so neighbours read the updated MeshedLODLevel). A second pass
	// used to run HERE, at the LOD decision, before the chunk had re-meshed — so neighbours
	// re-meshed against the stale rendered LOD and were redone post-mesh anyway. That premature
	// cascade was pure churn (~the bulk of the LOD-transition thrash) and is removed.
	// A line a frame that queues one, at Verbose (G319); the same counts are the bench's LODCand and LODQueued columns.
	if (QueuedThisFrame > 0)
	{
		UE_LOG(LogVoxelStreaming, Verbose, TEXT("LOD level changes: %d candidates, queued %d/%d this frame"),
			RemeshCandidates.Num(), QueuedThisFrame, MaxLODRemeshThisFrame);
	}

	OutQueued = QueuedThisFrame;
	return RemeshCandidates.Num();
}

void UVoxelChunkManager::GetBenchLoadedByLayer(TMap<int32, int32>& OutByLayer) const
{
	OutByLayer.Reset();
	for (const FIntVector& ChunkCoord : LoadedChunkCoords)
	{
		++OutByLayer.FindOrAdd(ChunkCoord.Z);
	}
}

double UVoxelChunkManager::GetSurfaceOrSeaLevel(const FVector& WorldPos, bool& bOutSea) const
{
	bOutSea = false;
	// The water over the position's column: its surface level is in the terms this function returns (world Z on a
	// heightmap world, the distance from the centre on a planet).
	const FVoxelWaterLevels WaterLevels = GetWaterLevels();
	FVoxelWaterSample Water;
	const bool bWater = SampleWater(WorldPos, Water);
	if (GetWorldBounds().Shape != EVoxelWorldBoundsShape::Shell)
	{
		// A heightmap world (WM-MP11): the generated ground's Z at (X, Y), or the water's surface where higher.
		const double Ground = GetGeneratedSurfacePoint(FVector(WorldPos.X, WorldPos.Y, 0.0)).Z;
		bOutSea = bWater && !WaterLevels.IsRadial() && Water.SurfaceLevel > Ground;
		return bOutSea ? Water.SurfaceLevel : Ground;
	}
	const FVector Centre = GetWorldBounds().Center;
	const double Ground = FVector::Dist(GetGeneratedSurfacePoint(WorldPos), Centre);
	bOutSea = bWater && WaterLevels.IsRadial() && Water.SurfaceLevel > Ground;
	return bOutSea ? Water.SurfaceLevel : Ground;
}

void UVoxelChunkManager::GetWorldReport(const FVoxelWorldReportNotes& Notes, TArray<FString>& OutLines) const
{
	OutLines.Reset();
	if (!Configuration)
	{
		return;
	}
	const FVoxelWorldBounds Bounds = GetWorldBounds();
	const FVoxelSeaSurface Sea = GetWaterLevels().GetSea();
	const AWorldSettings* Settings = GetWorld() ? GetWorld()->GetWorldSettings() : nullptr;
	const bool bPlanet = Bounds.Shape == EVoxelWorldBoundsShape::Shell;
	if (bPlanet)
	{
		OutLines.Add(FString::Printf(
			TEXT("centre %s, radius %.0f, shell %.0f to %.0f, sea %s, KillZ %.0f, orbit radius %.0f (%.2f R over the datum), ocean shell %s"),
			*Bounds.Center.ToCompactString(), Configuration->WorldRadius, Bounds.InnerRadius, Bounds.OuterRadius,
			Sea.bEnabled ? *FString::Printf(TEXT("radius %.0f"), Sea.Radius) : TEXT("off"), Settings ? Settings->KillZ : 0.f,
			Bounds.OrbitRadius, (Bounds.OrbitRadius - Configuration->WorldRadius) / FMath::Max(1.0, static_cast<double>(Configuration->WorldRadius)),
			HasPlanetOcean() ? (IsPlanetOceanUndersideShown() ? TEXT("drawn (from under the sea)") : TEXT("drawn"))
				: (DoesFarFieldDrawSea() ? TEXT("none (the far field draws the sea)") : TEXT("none"))));
	}
	else
	{
		const TCHAR* Shape = Bounds.Shape == EVoxelWorldBoundsShape::Circle ? TEXT("circle") : (Bounds.Shape == EVoxelWorldBoundsShape::Rectangle ? TEXT("rectangle")
			: (Bounds.Shape == EVoxelWorldBoundsShape::Unbounded ? TEXT("unbounded") : TEXT("shell")));
		OutLines.Add(FString::Printf(
			TEXT("%s world (%s), bounds %s centre %s half extent (%.0f, %.0f) outer radius %.0f, terrain Z %.0f to %.0f, sea %s, KillZ %.0f, far ocean %s"),
			*UEnum::GetDisplayValueAsText(Configuration->WorldMode).ToString(), *UEnum::GetDisplayValueAsText(Configuration->MeshingMode).ToString(), Shape,
			*Bounds.Center.ToCompactString(), Bounds.HalfExtent.X, Bounds.HalfExtent.Y, Bounds.OuterRadius, Bounds.MinZ, Bounds.MaxZ,
			Sea.bEnabled ? *FString::Printf(TEXT("at Z %.0f"), Sea.PlaneZ) : TEXT("off"), Settings ? Settings->KillZ : 0.f,
			HasFarOcean() ? *GetFarOceanDebugString() : TEXT("none")));
	}

	// The voxel window's reach from the streaming viewer, and the far field (spherical Phase 6, WM-BP2; WM-MP1, WM-MP11).
	const FVoxelResidencySnapshot Residency = GetResidencySnapshot();
	FString ByLOD;
	for (int32 LOD = 0; LOD < Residency.ByLOD.Num(); ++LOD)
	{
		ByLOD += FString::Printf(TEXT("%s%d"), LOD == 0 ? TEXT("") : TEXT("/"), Residency.ByLOD[LOD]);
	}
	int32 LowLayer = 0, HighLayer = 0;
	bool bFirst = true;
	for (const TPair<int32, int32>& Layer : Residency.ByLayer)
	{
		LowLayer = bFirst ? Layer.Key : FMath::Min(LowLayer, Layer.Key);
		HighLayer = bFirst ? Layer.Key : FMath::Max(HighLayer, Layer.Key);
		bFirst = false;
	}
	const FVoxelFarFieldStats Far = GetFarFieldStats();
	if (bPlanet)
	{
		OutLines.Add(FString::Printf(
			TEXT("streaming viewer at altitude %.0f%s; voxel window %d chunks (%d ready, LOD %s), radial layers %d to %d, ")
			TEXT("reach %.0f (from the ground point under the viewer %.0f), chunk altitudes %.0f to %.0f, view distance %.0f; far field %s"),
			Residency.ViewerAltitude, *Notes.Viewer, Residency.Tracked, Residency.Ready,
			ByLOD.IsEmpty() ? TEXT("-") : *ByLOD, LowLayer, HighLayer, Residency.MaxDistance, Residency.MaxGroundDistance,
			Residency.MinChunkAltitude, Residency.MaxChunkAltitude, Configuration->ViewDistance,
			Far.bActive ? *FString::Printf(TEXT("%d of %d patches drawn (terrain %d, sea %d), %d hidden by the voxel window, %d builds pending, %lld built (%.2f ms each), %.2f ms, %.1f MB%s"),
				Far.DrawnPatches, Far.Patches, Far.DrawnTerrain, Far.DrawnSea, Far.HiddenEdge, Far.BuildsPending,
				Far.TotalBuilt, Far.BuildMsMean, Far.UpdateMs, Far.MemoryMB, Far.bDrawsSea ? TEXT(", with the sea") : TEXT(""))
				: TEXT("none (voxel.World.FarField 0: nothing is drawn past the voxel window but the sea)")));
	}
	else
	{
		OutLines.Add(FString::Printf(
			TEXT("streaming viewer %s at Z %.0f%s; voxel window %d chunks (%d ready, LOD %s), chunk layers %d to %d, reach %.0f (%.0f along the ground), ")
			TEXT("chunk Z %.0f to %.0f, view distance %.0f; far field %s"),
			*Residency.Viewer.ToCompactString(), Residency.Viewer.Z, *Notes.Viewer, Residency.Tracked, Residency.Ready,
			ByLOD.IsEmpty() ? TEXT("-") : *ByLOD, LowLayer, HighLayer, Residency.MaxDistance, Residency.MaxGroundDistance,
			Residency.MinChunkAltitude, Residency.MaxChunkAltitude, Configuration->ViewDistance,
			Far.bActive ? *FString::Printf(TEXT("%d of %d patches drawn (terrain %d, sea %d), %d hidden by the voxel window, %d builds pending, %lld built (%.2f ms each), %.2f ms, %.1f MB%s; %s"),
				Far.DrawnPatches, Far.Patches, Far.DrawnTerrain, Far.DrawnSea, Far.HiddenEdge, Far.BuildsPending,
				Far.TotalBuilt, Far.BuildMsMean, Far.UpdateMs, Far.MemoryMB, Far.bDrawsSea ? TEXT(", with the sea") : TEXT(""),
				*GetFarFieldDebugString())
				: TEXT("none (voxel.World.FarField 0: nothing is drawn past the voxel window)")));
	}

	// The terrain conditioning: what was added to the manager, and what a gather finds over the voxel window (the lines
	// at hand: a report computes none).
	if (!ConditioningSources.IsEmpty())
	{
		int32 StaticSegments = 0;
		for (const FVoxelConditioningLineRef& Line : ConditioningSources.GetLines())
		{
			StaticSegments += Line->NumSegments();
		}
		FVoxelConditioning Window;
		if (bPlanet)
		{
			const FSphericalPlanetParams Params = FVoxelWorldModeFactory::MakePlanetParams(*Configuration);
			GatherConditioningOnSphere(FSphericalPlanetWorldMode::GetDirectionFromCenter(Residency.Viewer, Params.PlanetCenter),
				Configuration->ViewDistance / FMath::Max(Params.PlanetRadius, 1.0), EVoxelConditioningGather::Ready, Window);
		}
		else
		{
			const FVector2D Viewer(Residency.Viewer.X, Residency.Viewer.Y);
			const FVector2D Reach(Configuration->ViewDistance, Configuration->ViewDistance);
			GatherConditioningForRegion(FBox2D(Viewer - Reach, Viewer + Reach), EVoxelConditioningGather::Ready, Window);
		}
		int32 WindowSegments = 0;
		for (const FVoxelConditioningLineRef& Line : Window.Lines)
		{
			WindowSegments += Line->NumSegments();
		}
		OutLines.Add(FString::Printf(
			TEXT("conditioning: %d zones and %d lines (%d segments) added to the world%s; within the view distance of the streaming viewer %d zones and %d lines (%d segments); %lld generation requests carried a line; %s"),
			ConditioningSources.NumZones(), ConditioningSources.NumLines(), StaticSegments,
			ConditioningSources.NumConditioners() > 0 ? TEXT(", and a conditioner") : TEXT(""),
			Window.Zones.Num(), Window.Lines.Num(), WindowSegments, LineConditionedRequests,
			LateConditioningSources == 0 ? TEXT("every source registered before the first generation request")
				: *FString::Printf(TEXT("%d source(s) REGISTERED LATE, the last after %lld generation requests (those chunks generated without it)"),
					LateConditioningSources, RequestsBeforeLastLateSource)));
	}
	else
	{
		OutLines.Add(TEXT("conditioning: none (no zone, no line, no conditioner)"));
	}

	// Orbit and back (spherical Phase 6, WM-BP10; on heightmap worlds WM-MP2): the cut-over and the descent prefetch.
	OutLines.Add(FString::Printf(
		TEXT("voxel window %s: the streaming viewer %.0f over the terrain or sea under it (cut-over %s), %.0f under the camera (the descent prefetch)%s"),
		Residency.bWindowSuspended ? (bPlanet ? TEXT("SUSPENDED (the far field draws the planet)") : TEXT("SUSPENDED (the far field draws the world)")) : TEXT("active"),
		Residency.ViewerSurfaceAltitude,
		Residency.CutoverAltitude > 0.0 ? *FString::Printf(TEXT("%.0f, resumes below %.0f"), Residency.CutoverAltitude, Residency.CutoverResumeAltitude)
			: (bPlanet ? TEXT("off: no far field (G78)") : TEXT("off: no far field")),
		Residency.StreamingLead, *Notes.Cutover));
}

FVoxelResidencySnapshot UVoxelChunkManager::GetResidencySnapshot() const
{
	FVoxelResidencySnapshot Out;
	Out.Viewer = CurrentViewerPosition;
	Out.Camera = CurrentCameraPosition;
	Out.StreamingLead = ViewerPolicy.GetLead();
	if (LODStrategy)
	{
		Out.bWindowSuspended = LODStrategy->IsWindowSuspended();
		Out.CutoverAltitude = LODStrategy->GetCutoverAltitude();
		Out.CutoverResumeAltitude = Out.CutoverAltitude * FDistanceBandLODStrategy::CutoverResumeFraction;
		Out.ViewerSurfaceAltitude = LODStrategy->GetViewerSurfaceAltitude();
	}
	if (!Configuration || !WorldMode)
	{
		return Out;
	}
	const bool bPlanet = Configuration->WorldMode == EWorldMode::SphericalPlanet;
	Out.bRadialLayers = bPlanet;
	const double ChunkWorld = Configuration->GetChunkWorldSize();
	const FVector Centre = Configuration->WorldOrigin;
	const double Radius = Configuration->WorldRadius;
	auto AltitudeOf = [&](const FVector& P) { return bPlanet ? FVector::Dist(P, Centre) - Radius : P.Z - Centre.Z; };
	Out.ViewerAltitude = AltitudeOf(Out.Viewer);
	// From the viewer's ground point as the strategy's horizons are measured (a planet: along the ground from the terrain
	// under the viewer, WM-BP8; heightmap worlds: 2D distances from its XY).
	auto GroundDistanceOf = [&](const FVector& ChunkCentre) -> double
	{
		if (LODStrategy)
		{
			return LODStrategy->GetStreamingHorizon(ChunkCentre, Out.Viewer);
		}
		return bPlanet ? FVector::Dist(ChunkCentre, Centre + (Out.Viewer - Centre).GetSafeNormal() * Radius) : FVector::Dist2D(ChunkCentre, Out.Viewer);
	};

	bool bFirst = true;
	for (const FIntVector& Coord : LoadedChunkCoords)
	{
		++Out.Tracked;
		if (const FVoxelChunkState* State = ChunkStates.Find(Coord); State && State->State == EChunkState::Loaded)
		{
			++Out.Ready;
			const int32 LOD = FMath::Max(0, State->LODLevel);
			if (Out.ByLOD.Num() <= LOD)
			{
				Out.ByLOD.SetNumZeroed(LOD + 1);
			}
			++Out.ByLOD[LOD];
		}
		const FVector ChunkCentre = WorldMode->ChunkCoordToWorld(Coord, Configuration->ChunkSize, Configuration->VoxelSize, 0)
			+ FVector(0.5 * ChunkWorld);
		const double Altitude = AltitudeOf(ChunkCentre);
		++Out.ByLayer.FindOrAdd(bPlanet ? FMath::FloorToInt32(Altitude / ChunkWorld) : Coord.Z);
		Out.MaxDistance = FMath::Max(Out.MaxDistance, FVector::Dist(ChunkCentre, Out.Viewer));
		Out.MaxGroundDistance = FMath::Max(Out.MaxGroundDistance, GroundDistanceOf(ChunkCentre));
		Out.MinChunkAltitude = bFirst ? Altitude : FMath::Min(Out.MinChunkAltitude, Altitude);
		Out.MaxChunkAltitude = bFirst ? Altitude : FMath::Max(Out.MaxChunkAltitude, Altitude);
		bFirst = false;
	}
	return Out;
}

void UVoxelChunkManager::GetBenchLODBacklog(int32& OutStale, int32& OutStaleNear) const
{
	OutStale = 0;
	OutStaleNear = 0;
	if (!LODStrategy || (Configuration && !Configuration->IsLODEnabled()))
	{
		return;
	}

	const FLODQueryContext Context = BuildStreamingContext();
	for (const FIntVector& ChunkCoord : LoadedChunkCoords)
	{
		const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
		if (!State || State->State != EChunkState::Loaded)
		{
			continue; // queued or in flight: its LOD is already on its way
		}
		const int32 TargetLOD = LODStrategy->GetLODForChunk(ChunkCoord, Context);
		if (State->LODLevel != TargetLOD)
		{
			++OutStale;
			if (TargetLOD == 0)
			{
				++OutStaleNear;
			}
		}
	}
}

// ==================== Chunk State Management ====================

FVoxelChunkState& UVoxelChunkManager::GetOrCreateChunkState(const FIntVector& ChunkCoord)
{
	if (FVoxelChunkState* Existing = ChunkStates.Find(ChunkCoord))
	{
		return *Existing;
	}

	FVoxelChunkState NewState(ChunkCoord);
	NewState.Descriptor.ChunkSize = Configuration ? Configuration->ChunkSize : VOXEL_DEFAULT_CHUNK_SIZE;

	return ChunkStates.Add(ChunkCoord, MoveTemp(NewState));
}

void UVoxelChunkManager::SetChunkState(const FIntVector& ChunkCoord, EChunkState NewState)
{
	if (FVoxelChunkState* State = ChunkStates.Find(ChunkCoord))
	{
		State->State = NewState;
		State->Descriptor.State = NewState;
		State->LastStateChangeFrame = CurrentFrame;
		++ChunkStateVersion;
		NoteFarFieldChunkChanged(ChunkCoord);
	}
}

void UVoxelChunkManager::RemoveChunkState(const FIntVector& ChunkCoord)
{
	ChunkStates.Remove(ChunkCoord);
	++ChunkStateVersion;
	NoteFarFieldChunkChanged(ChunkCoord);
	// Its next mesh, after a reload, is a first mesh again (G14).
	BenchCounters.EverMeshed.Remove(ChunkCoord);
	// Release any in-flight generation / mesh slot: its result belongs to the residency that just
	// ended and is rejected on arrival (serial mismatch), so a reload dispatches fresh work instead
	// of waiting on — or being completed by — the old job.
	CancelInFlightGeneration(ChunkCoord);
	CancelInFlightMesh(ChunkCoord);
	// A departed chunk cannot finish an LOD transition (R24). Drop any hold request it left in the
	// renderer (its meshes are gone) and stop waiting for seams it participates in.
	if (MeshRenderer && (SeamHolds.IsChunkHeld(ChunkCoord) || SeamHolds.IsSeamOwnerHeld(ChunkCoord)))
	{
		MeshRenderer->SetChunkFadeHold(ChunkCoord, false);
		MeshRenderer->SetSeamFadeHold(ChunkCoord, false);
	}
	SeamHolds.OnChunkRemoved(ChunkCoord);
	// This chunk's voxel data is gone — restale/prune its incident seams.
	if (SeamRegistry.IsValid())
	{
		SeamRegistry->UnregisterChunk(ChunkCoord);
	}
}

void UVoxelChunkManager::TickSeamScheduler()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_TickSeamScheduler);
	if (!SeamRegistry.IsValid())
	{
		return;
	}

	// Snapshot-cache age sweep: entries are only useful while a chunk's seam wave dispatches;
	// drop anything unused for ~2s. Workers keep in-flight data alive via their own refs, so
	// eviction is always safe. Bounds the cache to the active streaming front (tens of MB peak).
	++SeamTickCounter;
	if ((SeamTickCounter & 63) == 0)
	{
		SweepSnapshotCaches();
	}

	// Instrumentation: the frame time this tick runs in, so cap sweeps can see their frame cost.
	if (const UWorld* World = GetWorld())
	{
		const double FrameMs = World->GetDeltaSeconds() * 1000.0;
		SeamFrameMsAccum += FrameMs;
		SeamFrameMsMax = FMath::Max(SeamFrameMsMax, FrameMs);
		++SeamFrameTicks;
	}

	// Drain finished async seam meshes first — frees in-flight slots for this tick's dispatches.
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_ProcessCompleted);
		ProcessCompletedSeamMeshes();
	}

	// Enable/debug flags were synced early in TickComponent so this tick's generation/meshing
	// completions already registered into the registry. Here we only schedule + process.
	// Move dirty+all-resident seams into the priority-sorted job queue (near-viewer first), then run
	// the job processor. Both are budget-capped so the per-tick cost stays bounded.
	const FIntVector ViewerChunk = WorldToChunkCoord(CurrentViewerPosition);
	const int32 NearRadius = FMath::Max(0, CVarSeamNearChunkRadius.GetValueOnGameThread());
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_Schedule);
		SeamRegistry->ScheduleReadySeams(ViewerChunk, NearRadius, FMath::Max(0, CVarSeamMaxSchedulePerTick.GetValueOnGameThread()));
	}

	const int32 MaxJobs = FMath::Max(0, CVarSeamMaxJobsPerTick.GetValueOnGameThread());
	// Pop jobs (bounded by the free in-flight slots) and run the mode-matched seam mesher on the
	// worker pool.
	const int32 FreeSlots = FMath::Max(1, CVarSeamMaxInFlight.GetValueOnGameThread()) - SeamJobsInFlight.Num();
	const int32 DrainBudget = (MaxJobs > 0) ? FMath::Min(MaxJobs, FreeSlots) : FreeSlots;
	// Ticks on which the per-tick drain (in-flight cap minus what is still on workers) could not
	// empty the queue — i.e. the cap, not job supply, bounded throughput. Seam jobs finish within
	// a frame (worker p50 ~0.2 ms), so "no free slot" never happens; the cap binds as 8 jobs/tick.
	if (SeamRegistry->GetJobQueueDepth() > DrainBudget)
	{
		++SeamSlotStarvedTicks;
	}
	if (DrainBudget > 0)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_Dispatch);
		TArray<FVoxelSeamJob> Jobs;
		SeamRegistry->DrainSeamJobs(Jobs, DrainBudget);
		for (const FVoxelSeamJob& Job : Jobs)
		{
			DispatchSeamJob(Job);
		}
	}

	// Release LOD transitions whose seams have all landed (results were submitted at the top
	// of this tick, deferred buckets just below), or that hit the hold cap (R24). Everything released here
	// starts fading on one clock.
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_FlushBuckets);
		FlushDueSeamBuckets();
	}
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_HoldReleases);
		FVoxelSeamTransitionHolds::FRelease Released;
		const double HoldSeconds = FMath::Max(0, CVarSeamHoldMs.GetValueOnGameThread()) / 1000.0;
		SeamHolds.CollectReleases(SeamRegistry->NowSeconds(), HoldSeconds, Released);
		ApplySeamHoldReleases(Released);
	}

	// Latency instrumentation readout (see CVarSeamLogLatency). Taken AFTER drain so this tick's
	// completions are included in the interval counters.
	const int32 LogEvery = CVarSeamLogLatency.GetValueOnGameThread();
	if (LogEvery > 0 && (SeamTickCounter % LogEvery) == 0)
	{
		const FVoxelSeamLatencyStats L = SeamRegistry->TakeLatencyStats(ViewerChunk, NearRadius);
		const float T = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f;
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("[SeamLat] t=%.1f dirty=%d nearDirty=%d | examined=%d notResident=%d inFlight=%d scheduled=%d completed=%d")
			TEXT(" | nearSched n=%d p50=%.1f p95=%.1f max=%.1f | farSched n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | nearScan n=%d p50=%.1f p95=%.1f max=%.1f | farScan n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | nearE2E n=%d p50=%.1f p95=%.1f max=%.1f | nearReadyDone n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | nearPostSched n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | jobQ=%d inFlight=%d peak=%d/%d capped=%d resched1s=%d dropInFlight=%d dropPart=%d rejectDeparted=%d")
			TEXT(" | nearQueue n=%d p50=%.1f p95=%.1f max=%.1f | nearAsync n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | nearWorker n=%d p50=%.1f p95=%.1f max=%.1f")
			TEXT(" | submit n=%d ticks=%d avgMs=%.2f maxMs=%.2f | frame avgMs=%.2f maxMs=%.2f caps=%d/%d")
			TEXT(" | lodHold groups=%d avgMs=%.1f maxMs=%.1f timeouts=%d leftPending=%d open=%d pending=%d | bucketDefer n=%d open=%d"),
			T, L.DirtyCount, L.NearDirtyCount,
			L.Examined, L.RequeuedNotResident, L.RequeuedInFlight, L.Scheduled, L.Completed,
			L.NearScheduleN, L.NearScheduleP50Ms, L.NearScheduleP95Ms, L.NearScheduleMaxMs,
			L.FarScheduleN, L.FarScheduleP50Ms, L.FarScheduleP95Ms, L.FarScheduleMaxMs,
			L.NearScanN, L.NearScanP50Ms, L.NearScanP95Ms, L.NearScanMaxMs,
			L.FarScanN, L.FarScanP50Ms, L.FarScanP95Ms, L.FarScanMaxMs,
			L.NearEndToEndN, L.NearEndToEndP50Ms, L.NearEndToEndP95Ms, L.NearEndToEndMaxMs,
			L.NearReadyToDoneN, L.NearReadyToDoneP50Ms, L.NearReadyToDoneP95Ms, L.NearReadyToDoneMaxMs,
			L.NearPostScheduleN, L.NearPostScheduleP50Ms, L.NearPostScheduleP95Ms, L.NearPostScheduleMaxMs,
			L.JobQueueDepth, SeamJobsInFlight.Num(), SeamInFlightPeak, CVarSeamMaxInFlight.GetValueOnGameThread(), SeamSlotStarvedTicks,
			L.RescheduledWithin1s, L.DroppedInFlight, L.DroppedParticipant, L.RejectedDepartedOwner,
			L.NearQueueN, L.NearQueueP50Ms, L.NearQueueP95Ms, L.NearQueueMaxMs,
			L.NearAsyncN, L.NearAsyncP50Ms, L.NearAsyncP95Ms, L.NearAsyncMaxMs,
			L.NearWorkerN, L.NearWorkerP50Ms, L.NearWorkerP95Ms, L.NearWorkerMaxMs,
			SeamSubmitCount, SeamSubmitTicks, (SeamSubmitTicks > 0) ? SeamSubmitMsAccum / SeamSubmitTicks : 0.0, SeamSubmitMsMax,
			(SeamFrameTicks > 0) ? SeamFrameMsAccum / SeamFrameTicks : 0.0, SeamFrameMsMax,
			CVarSeamMaxInFlight.GetValueOnGameThread(), CVarSeamMaxSubmitsPerTick.GetValueOnGameThread(),
			SeamHoldGroupsInterval, (SeamHoldGroupsInterval > 0) ? SeamHoldSecondsSumInterval * 1000.0 / SeamHoldGroupsInterval : 0.0,
			SeamHoldSecondsMaxInterval * 1000.0, SeamHoldTimeoutsInterval, SeamHoldLeftPendingInterval,
			SeamHolds.NumGroups(), SeamHolds.NumPendingSeams(),
			SeamBucketDeferralsInterval, SeamHolds.NumDeferredBuckets());
		SeamInFlightPeak = SeamJobsInFlight.Num();
		SeamSlotStarvedTicks = 0;
		SeamSubmitMsAccum = SeamSubmitMsMax = 0.0;
		SeamSubmitTicks = SeamSubmitCount = 0;
		SeamFrameMsAccum = SeamFrameMsMax = 0.0;
		SeamFrameTicks = 0;
		SeamHoldGroupsInterval = SeamHoldTimeoutsInterval = SeamHoldLeftPendingInterval = 0;
		SeamBucketDeferralsInterval = 0;
		SeamHoldSecondsSumInterval = SeamHoldSecondsMaxInterval = 0.0;
	}
}

// ==================== Coordinated LOD transitions (R24) ====================

bool UVoxelChunkManager::ShouldHoldForSeams(const FIntVector& ChunkCoord, int32 PreviousMeshedLOD, int32 NewLOD, const FChunkMeshData& NewMesh) const
{
	if (!MeshRenderer || !SeamRegistry.IsValid() || CVarSeamHoldMs.GetValueOnGameThread() <= 0 || !NewMesh.IsValid())
	{
		return false;
	}
	// An LOD change of a chunk that is on screen: the interior crossfades from its old mesh and every
	// incident seam is rebuilt for the new LOD. Edits (same LOD) never hold — a dig must show at once.
	if (MeshRenderer->IsChunkLoaded(ChunkCoord))
	{
		return PreviousMeshedLOD >= 0 && PreviousMeshedLOD != NewLOD;
	}
	// A first appearance that the renderer fades in (R24 P3, beyond voxel.MeshFade.AppearMinDistance):
	// it stays invisible until its ready seams land, then fades in with them. Near the viewer a new
	// chunk appears at once and never waits.
	return CVarAppearHold.GetValueOnGameThread() != 0 && MeshRenderer->WillFadeInChunk(ChunkCoord);
}

void UVoxelChunkManager::BeginSeamHold(const FIntVector& ChunkCoord)
{
	// The LOD change or first mesh (UpdateChunkRenderedLOD) just dirtied every incident seam; the
	// buildable ones are rebuilt within a few ticks. Seams with an absent participant cannot land, so
	// they are not waited for, and one whose participant has no mesh yet is abandoned at dispatch.
	TArray<FVoxelSeamKey> Rebuilding;
	SeamRegistry->GetReadyIncidentSeams(ChunkCoord, Rebuilding);
	SeamHolds.BeginTransition(ChunkCoord, Rebuilding, SeamRegistry->NowSeconds());
}

void UVoxelChunkManager::ApplySeamHoldReleases(const FVoxelSeamTransitionHolds::FRelease& Release)
{
	if (MeshRenderer)
	{
		for (const FIntVector& Chunk : Release.Chunks)
		{
			MeshRenderer->SetChunkFadeHold(Chunk, false);
		}
		for (const FIntVector& Owner : Release.SeamOwners)
		{
			MeshRenderer->SetSeamFadeHold(Owner, false);
		}
	}

	SeamHoldGroupsInterval += Release.HoldSeconds.Num();
	TotalSeamHoldGroups += Release.HoldSeconds.Num();
	SeamHoldTimeoutsInterval += Release.TimedOut;
	TotalSeamHoldTimeouts += Release.TimedOut;
	SeamHoldLeftPendingInterval += Release.SeamsLeftPending;
	for (const float Seconds : Release.HoldSeconds)
	{
		SeamHoldSecondsSumInterval += Seconds;
		SeamHoldSecondsMaxInterval = FMath::Max(SeamHoldSecondsMaxInterval, static_cast<double>(Seconds));
		SeamHoldSecondsMaxLifetime = FMath::Max(SeamHoldSecondsMaxLifetime, static_cast<double>(Seconds));
	}
}

void UVoxelChunkManager::FinishSeamJob(const FVoxelSeamKey& Key, bool bAbandoned)
{
	if (SeamRegistry.IsValid())
	{
		SeamRegistry->NotifySeamJobFinished(Key);
		if (SeamRedirtyAfterFlight.Remove(Key) > 0)
		{
			SeamRegistry->RedirtySeam(Key);
		}
	}
	if (bAbandoned)
	{
		SeamHolds.OnSeamAbandoned(Key);
	}
}

void UVoxelChunkManager::DispatchSeamJob(const FVoxelSeamJob& Job)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("seam job"));
	// Face (2 participants), edge (4) and corner (8) seams, at one LOD or several.
	const int32 ExpectedParticipants =
		(Job.Key.Type == EVoxelSeamType::Face) ? 2 :
		(Job.Key.Type == EVoxelSeamType::Edge) ? 4 :
		(Job.Key.Type == EVoxelSeamType::Corner) ? 8 : -1;
	if (ExpectedParticipants < 0 || Job.Participants.Num() != ExpectedParticipants)
	{
		SeamRegistry->RecordSeamJobDropped(/*bOlderJobInFlight*/ false);
		FinishSeamJob(Job.Key, /*bAbandoned*/ true);
		return;
	}
	if (SeamJobsInFlight.Contains(Job.Key))
	{
		// An older build of this seam is still on a worker. The registry keeps a seam scheduled until
		// its job finishes, so this only happens after a registry reset; rebuild the seam once the
		// older job lands rather than leaving its geometry stale (see [SeamLat] dropInFlight).
		SeamRegistry->RecordSeamJobDropped(/*bOlderJobInFlight*/ true);
		SeamRedirtyAfterFlight.Add(Job.Key);
		return;
	}
	if (!SeamRegistry->IsResidencyCurrent(Job.Key.Owner, Job.OwnerResidencyEpoch))
	{
		// The owner left (or left and reloaded) while the job waited in the queue. Its result could
		// never be applied (ProcessCompletedSeamMeshes rejects it), and a reload's RegisterChunk has
		// already re-dirtied the seam for the new residency.
		SeamRegistry->RecordSeamJobDropped(/*bOlderJobInFlight*/ false);
		FinishSeamJob(Job.Key, /*bAbandoned*/ true);
		return;
	}

	// Gather live states: every participant must have voxel data.
	FVoxelChunkState* States[8] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
	for (int32 i = 0; i < ExpectedParticipants; ++i)
	{
		States[i] = ChunkStates.Find(Job.Participants[i].Coord);
		if (!States[i] || !States[i]->Descriptor.HasVoxelDataAvailable())
		{
			SeamRegistry->RecordSeamJobDropped(/*bOlderJobInFlight*/ false);
			FinishSeamJob(Job.Key, /*bAbandoned*/ true);
			return; // a participant vanished between schedule and drain; the unregister path re-dirties
		}
	}
	// Every participant needs a rendered mesh. Participants may differ in LOD: the mixed-LOD
	// meshers stitch across resolutions; the same-LOD fast paths run when uniform.
	int32 MinParticipantLOD = TNumericLimits<int32>::Max();
	for (int32 i = 0; i < ExpectedParticipants; ++i)
	{
		if (States[i]->MeshedLODLevel < 0)
		{
			SeamRegistry->RecordSeamJobDropped(/*bOlderJobInFlight*/ false);
			FinishSeamJob(Job.Key, /*bAbandoned*/ true);
			return;
		}
		MinParticipantLOD = FMath::Min(MinParticipantLOD, States[i]->MeshedLODLevel);
	}
	// Participant snapshots: a far-compressed participant's is decoded by a worker task, which the job waits for on its
	// own worker (G65).
	TArray<UE::Tasks::FTask> SnapshotDecodes;
	auto TakeSnapshot = [this, &Job, &States, &SnapshotDecodes](int32 Participant)
	{
		UE::Tasks::FTask Decode;
		TSharedPtr<const TArray<FVoxelData>> Snapshot = GetVoxelSnapshot(Job.Participants[Participant].Coord, *States[Participant], &Decode);
		if (Decode.IsValid())
		{
			SnapshotDecodes.Add(MoveTemp(Decode));
		}
		return Snapshot;
	};
	const int32 SharedLOD = States[0]->MeshedLODLevel;

	// Worker dispatch mirrors the chunk-mesh CPU path: raw mesher pointer + weak manager for the
	// result enqueue. The seam meshers read only the request + Config (thread-safe). Voxel data
	// is attached as SHARED snapshots (built at most once per chunk content version) — dispatch
	// itself no longer copies voxel arrays. Seam jobs ALWAYS run on the CPU via the dedicated
	// SeamMesher (mode-matched: CPU DC, CPU MC or CPU cubic) — a GPU main mesher cannot serve them.
	IVoxelMesher* SeamMesherPtr = EnsureSeamMesher();
	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);
	const FVoxelSeamKey Key = Job.Key;
	++MeshWorkStats.SeamJobs;
	const double DispatchedAt = SeamRegistry->NowSeconds(); // same clock as the job's schedule stamp
	// The seam's render vertices and box made on its worker (F1), by the chunk mesh jobs' rule (G294): where the renderer
	// takes them, never on a dedicated server (it draws nothing; its renderer converts the bucket at the submit as before).
	// The attributes stay: the bucket's stale-card refit reads the normals, and a bucket whose slots are not all prepared
	// alike is merged from them and converted at the submit (MergeVoxelSeamSlots)
	const UWorld* SeamWorld = GetWorld();
	const bool bPrepareSeamVertices = CVarSeamPrepareRenderVertices.GetValueOnGameThread() != 0 && MeshRenderer
		&& MeshRenderer->TakesPreparedVertices() && !IsRunningDedicatedServer() && !(SeamWorld && SeamWorld->GetNetMode() == NM_DedicatedServer);

	if (Job.Key.Type == EVoxelSeamType::Face)
	{
		FVoxelFaceSeamRequest SeamRequest;
		SeamRequest.OwnerChunkCoord = Key.Owner;
		SeamRequest.Axis = Key.Axis;
		SeamRequest.LODLevel = States[0]->MeshedLODLevel;
		SeamRequest.LODLevelB = States[1]->MeshedLODLevel; // may differ (P2c mixed-LOD path)
		SeamRequest.ChunkSize = Configuration->ChunkSize;
		SeamRequest.VoxelSize = Configuration->VoxelSize;
		SeamRequest.WorldOrigin = Configuration->WorldOrigin;
		SeamRequest.LocalUp = GetChunkLocalUp(Key.Owner);
		SeamRequest.VoxelDataA = TakeSnapshot(0);
		SeamRequest.VoxelDataB = TakeSnapshot(1);

		const int32 FaceLODLevel = FMath::Min(States[0]->MeshedLODLevel, States[1]->MeshedLODLevel);
		SeamJobsInFlight.Add(Job.Key);
		SeamInFlightPeak = FMath::Max(SeamInFlightPeak, SeamJobsInFlight.Num());
		Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, SeamMesherPtr, SeamRequest = MoveTemp(SeamRequest), Key, LODLevel = FaceLODLevel, DirtiedAt = Job.DirtiedAtSeconds, ReadyAt = Job.ReadyAtSeconds, ScheduledAt = Job.ScheduledAtSeconds, DispatchedAt, OwnerEpoch = Job.OwnerResidencyEpoch, SnapshotDecodes, bPrepareSeamVertices]() mutable
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_SeamFace);
			WaitForSnapshotDecodes(SnapshotDecodes);
			FChunkMeshData MeshData;
			const double WorkerStart = FPlatformTime::Seconds();
			const bool bSuccess = SeamMesherPtr->GenerateFaceSeamMeshCPU(SeamRequest, MeshData);
			const double WorkerMs = (FPlatformTime::Seconds() - WorkerStart) * 1000.0;
			if (bSuccess)
			{
				MeshData.PrebuiltLumenCards = PrebuildVoxelChunkMeshCards(MeshData); // G116: the seam's fitted cards, merged per bucket
				// The renderer's vertices and box, here rather than at the bucket's submit on the game thread (F1); kept with the
				// attributes, which a refit and a fallback merge read. A result dropped before its submit frees them with its mesh
				if (bPrepareSeamVertices && MeshData.IsValid())
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_PrepareSeamVertices);
					MeshData.PrepareRenderVertices(/*bDropConverted*/ false);
				}
			}
			if (UVoxelChunkManager* This = WeakThis.Get())
			{
				FCompletedSeamMesh Result;
				Result.Key = Key;
				Result.LODLevel = LODLevel;
				Result.bSuccess = bSuccess;
				Result.DirtiedAtSeconds = DirtiedAt;
				Result.ReadyAtSeconds = ReadyAt;
				Result.ScheduledAtSeconds = ScheduledAt;
				Result.DispatchedAtSeconds = DispatchedAt;
				Result.WorkerMs = WorkerMs;
				Result.OwnerResidencyEpoch = OwnerEpoch;
				if (bSuccess)
				{
					Result.MeshData = MoveTemp(MeshData);
				}
				This->CompletedSeamMeshQueue.Enqueue(MoveTemp(Result));
			}
		});
	}
	else if (Job.Key.Type == EVoxelSeamType::Edge)
	{
		FVoxelEdgeSeamRequest SeamRequest;
		SeamRequest.OwnerChunkCoord = Key.Owner;
		SeamRequest.EdgeAxis = Key.Axis;
		SeamRequest.LODLevel = SharedLOD;
		SeamRequest.ChunkSize = Configuration->ChunkSize;
		SeamRequest.VoxelSize = Configuration->VoxelSize;
		SeamRequest.WorldOrigin = Configuration->WorldOrigin;
		SeamRequest.LocalUp = GetChunkLocalUp(Key.Owner);
		// Registry participant order [Owner, +PerpA, +PerpB, +PerpA+PerpB] (ascending perps)
		// matches the request's quadrant order [(0,0),(1,0),(0,1),(1,1)] by construction.
		for (int32 i = 0; i < 4; ++i)
		{
			SeamRequest.LODLevels[i] = States[i]->MeshedLODLevel; // may differ (P2d mixed path)
			SeamRequest.VoxelData[i] = TakeSnapshot(i);
		}

		SeamJobsInFlight.Add(Job.Key);
		SeamInFlightPeak = FMath::Max(SeamInFlightPeak, SeamJobsInFlight.Num());
		Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, SeamMesherPtr, SeamRequest = MoveTemp(SeamRequest), Key, LODLevel = MinParticipantLOD, DirtiedAt = Job.DirtiedAtSeconds, ReadyAt = Job.ReadyAtSeconds, ScheduledAt = Job.ScheduledAtSeconds, DispatchedAt, OwnerEpoch = Job.OwnerResidencyEpoch, SnapshotDecodes, bPrepareSeamVertices]() mutable
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_SeamEdge);
			WaitForSnapshotDecodes(SnapshotDecodes);
			FChunkMeshData MeshData;
			const double WorkerStart = FPlatformTime::Seconds();
			const bool bSuccess = SeamMesherPtr->GenerateEdgeSeamMeshCPU(SeamRequest, MeshData);
			const double WorkerMs = (FPlatformTime::Seconds() - WorkerStart) * 1000.0;
			if (bSuccess)
			{
				MeshData.PrebuiltLumenCards = PrebuildVoxelChunkMeshCards(MeshData); // G116: the seam's fitted cards, merged per bucket
				// The renderer's vertices and box, here rather than at the bucket's submit on the game thread (F1); kept with the
				// attributes, which a refit and a fallback merge read. A result dropped before its submit frees them with its mesh
				if (bPrepareSeamVertices && MeshData.IsValid())
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_PrepareSeamVertices);
					MeshData.PrepareRenderVertices(/*bDropConverted*/ false);
				}
			}
			if (UVoxelChunkManager* This = WeakThis.Get())
			{
				FCompletedSeamMesh Result;
				Result.Key = Key;
				Result.LODLevel = LODLevel;
				Result.bSuccess = bSuccess;
				Result.DirtiedAtSeconds = DirtiedAt;
				Result.ReadyAtSeconds = ReadyAt;
				Result.ScheduledAtSeconds = ScheduledAt;
				Result.DispatchedAtSeconds = DispatchedAt;
				Result.WorkerMs = WorkerMs;
				Result.OwnerResidencyEpoch = OwnerEpoch;
				if (bSuccess)
				{
					Result.MeshData = MoveTemp(MeshData);
				}
				This->CompletedSeamMeshQueue.Enqueue(MoveTemp(Result));
			}
		});
	}
	else // EVoxelSeamType::Corner
	{
		FVoxelCornerSeamRequest SeamRequest;
		SeamRequest.OwnerChunkCoord = Key.Owner;
		SeamRequest.LODLevel = SharedLOD;
		SeamRequest.ChunkSize = Configuration->ChunkSize;
		SeamRequest.VoxelSize = Configuration->VoxelSize;
		SeamRequest.WorldOrigin = Configuration->WorldOrigin;
		SeamRequest.LocalUp = GetChunkLocalUp(Key.Owner);
		// Registry participant order (X innermost: i + j*2 + k*4) matches the request's octant
		// order dx + dy*2 + dz*4 by construction.
		for (int32 i = 0; i < 8; ++i)
		{
			SeamRequest.LODLevels[i] = States[i]->MeshedLODLevel; // may differ (P2d mixed path)
			SeamRequest.VoxelData[i] = TakeSnapshot(i);
		}

		SeamJobsInFlight.Add(Job.Key);
		SeamInFlightPeak = FMath::Max(SeamInFlightPeak, SeamJobsInFlight.Num());
		Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, SeamMesherPtr, SeamRequest = MoveTemp(SeamRequest), Key, LODLevel = MinParticipantLOD, DirtiedAt = Job.DirtiedAtSeconds, ReadyAt = Job.ReadyAtSeconds, ScheduledAt = Job.ScheduledAtSeconds, DispatchedAt, OwnerEpoch = Job.OwnerResidencyEpoch, SnapshotDecodes, bPrepareSeamVertices]() mutable
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_SeamCorner);
			WaitForSnapshotDecodes(SnapshotDecodes);
			FChunkMeshData MeshData;
			const double WorkerStart = FPlatformTime::Seconds();
			const bool bSuccess = SeamMesherPtr->GenerateCornerSeamMeshCPU(SeamRequest, MeshData);
			const double WorkerMs = (FPlatformTime::Seconds() - WorkerStart) * 1000.0;
			if (bSuccess)
			{
				MeshData.PrebuiltLumenCards = PrebuildVoxelChunkMeshCards(MeshData); // G116: the seam's fitted cards, merged per bucket
				// The renderer's vertices and box, here rather than at the bucket's submit on the game thread (F1); kept with the
				// attributes, which a refit and a fallback merge read. A result dropped before its submit frees them with its mesh
				if (bPrepareSeamVertices && MeshData.IsValid())
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_PrepareSeamVertices);
					MeshData.PrepareRenderVertices(/*bDropConverted*/ false);
				}
			}
			if (UVoxelChunkManager* This = WeakThis.Get())
			{
				FCompletedSeamMesh Result;
				Result.Key = Key;
				Result.LODLevel = LODLevel;
				Result.bSuccess = bSuccess;
				Result.DirtiedAtSeconds = DirtiedAt;
				Result.ReadyAtSeconds = ReadyAt;
				Result.ScheduledAtSeconds = ScheduledAt;
				Result.DispatchedAtSeconds = DispatchedAt;
				Result.WorkerMs = WorkerMs;
				Result.OwnerResidencyEpoch = OwnerEpoch;
				if (bSuccess)
				{
					Result.MeshData = MoveTemp(MeshData);
				}
				This->CompletedSeamMeshQueue.Enqueue(MoveTemp(Result));
			}
		});
	}
}

void UVoxelChunkManager::ProcessCompletedSeamMeshes()
{
	// Budget the per-tick submits: each one converts vertices on the game thread and enqueues a
	// render command. Leftovers keep their in-flight slots, so dispatch backpressures naturally
	// and the work spreads across ticks instead of spiking the traverse frame.
	const int32 MaxSeamSubmitsPerTick = FMath::Max(1, CVarSeamMaxSubmitsPerTick.GetValueOnGameThread());
	int32 Processed = 0;
	const double SubmitStart = FPlatformTime::Seconds();

	VoxelDrainBounded(CompletedSeamMeshQueue, MaxSeamSubmitsPerTick, [&](FCompletedSeamMesh& Result) -> bool
	{
		++Processed;
		SeamJobsInFlight.Remove(Result.Key);
		MeshWorkStats.SeamWorkerMs += Result.WorkerMs;

		if (!MeshRenderer)
		{
			FinishSeamJob(Result.Key, /*bAbandoned*/ true);
			return true;
		}
		// R23a: a result applies only to the owner residency it was scheduled against. A job
		// dispatched just before its owner unloaded completes afterwards; without this check the
		// FindOrAdd below recreated the owner's slot entry and submitted a bucket for a chunk that no
		// longer exists. The unload had already removed the owner's buckets, so nothing ever removed
		// that one: seam strips floating over empty terrain after a teleport. The epoch also rejects
		// a result from an EARLIER residency of an owner that has since reloaded; that reload's
		// RegisterChunk re-dirtied every incident seam, so the new residency rebuilds them.
		if (!SeamRegistry.IsValid() || !SeamRegistry->IsResidencyCurrent(Result.Key.Owner, Result.OwnerResidencyEpoch))
		{
			if (SeamRegistry.IsValid())
			{
				SeamRegistry->RecordSeamResultRejected();
			}
			UE_LOG(LogVoxelStreaming, Verbose, TEXT("Seam result %s rejected: owner left while the job was in flight"), *Result.Key.ToString());
			FinishSeamJob(Result.Key, /*bAbandoned*/ true);
			return true;
		}
		if (!Result.bSuccess)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Seam job %s failed to mesh"), *Result.Key.ToString());
			FinishSeamJob(Result.Key, /*bAbandoned*/ true);
			return true;
		}

		// Latency instrumentation: this is the moment the seam's geometry becomes visible, so
		// report dirty->completed for the near tier (near-ness judged against the viewer NOW).
		if (SeamRegistry.IsValid())
		{
			const bool bNear = FVoxelSeamRegistry::IsNearViewer(
				Result.Key.Owner, WorldToChunkCoord(CurrentViewerPosition),
				FMath::Max(0, CVarSeamNearChunkRadius.GetValueOnGameThread()));
			SeamRegistry->RecordSeamCompleted(Result.DirtiedAtSeconds, Result.ReadyAtSeconds, Result.ScheduledAtSeconds, bNear,
				Result.DispatchedAtSeconds, Result.WorkerMs);
		}

		// Store the slot mesh, then submit ONE merged bucket per owner. Per-slot render buckets
		// (up to 7/chunk) exhausted the scene proxy's per-frame batch cap on near geometry, so
		// far seams never drew ("seams vanish at distance"). Merging is a cheap strip concat;
		// an all-empty merge removes the bucket. Slot: 0-2 face +X/+Y/+Z, 3-5 edge, 6 corner.
		const uint8 SeamSlot =
			(Result.Key.Type == EVoxelSeamType::Face) ? Result.Key.Axis :
			(Result.Key.Type == EVoxelSeamType::Edge) ? static_cast<uint8>(3 + Result.Key.Axis) : static_cast<uint8>(6);
		FSeamOwnerSlots& OwnerSlots = SeamOwnerSlots.FindOrAdd(Result.Key.Owner);
		OwnerSlots.Slots[SeamSlot] = MoveTemp(Result.MeshData); // may be empty = seam dissolved
		OwnerSlots.SlotLOD[SeamSlot] = Result.LODLevel;

		// The bucket crossfades from the one it replaces (R24). If an LOD transition is waiting for
		// this seam (or already holds this owner's bucket), the submit holds the new bucket at alpha 0
		// so it fades in with the interior it meets when the transition releases.
		SeamHolds.OnSeamResult(Result.Key);

		// A bucket still fading from an earlier submit would lose the mesh it fades out of if replaced
		// now (one retained generation), snapping the other slots' transitions to their end state. Its
		// slots are stored; submit the merged bucket once that fade ends (FlushDueSeamBuckets), which
		// also folds any further results that land meanwhile into the same swap.
		const float FadeRemaining = MeshRenderer->GetSeamFadeRemainingSeconds(Result.Key.Owner);
		if (FadeRemaining > 0.0f || SeamHolds.IsBucketDeferred(Result.Key.Owner))
		{
			SeamHolds.DeferBucket(Result.Key.Owner, SeamRegistry->NowSeconds() + FadeRemaining);
			++SeamBucketDeferralsInterval;
		}
		else
		{
			SubmitSeamOwnerBucket(Result.Key.Owner);
		}
		if (bBenchmarkViewActive)
		{
			++BenchCounters.SeamJobsCompleted;
		}
		FinishSeamJob(Result.Key, /*bAbandoned*/ false);
		return true;
	});

	// Instrumentation: the game-thread cost of this tick's submits (only ticks that submitted).
	if (Processed > 0)
	{
		const double Ms = (FPlatformTime::Seconds() - SubmitStart) * 1000.0;
		SeamSubmitMsAccum += Ms;
		SeamSubmitMsMax = FMath::Max(SeamSubmitMsMax, Ms);
		++SeamSubmitTicks;
		SeamSubmitCount += Processed;
	}
}

bool MergeVoxelSeamSlots(TConstArrayView<FChunkMeshData*> Slots, bool bUsePrepared, FChunkMeshData& OutMerged)
{
	bool bPrepared = false;

	// The prepared path (F1): only when concatenating the slots' own conversions gives the conversion of their
	// concatenation byte for byte. The conversion decides each attribute once for the whole mesh (present when its array
	// is at least one a vertex), so a merged mesh with an attribute on some slots and not on others would convert those
	// slots differently from their own conversion: every valid slot must have it full-size or every one lack it. The
	// blends need only each slot full-size or empty: the merge pads a slot without them with zeros, and a slot converted
	// without them writes 0 (a slot with a part of them would keep that part merged but not in its own conversion)
	if (bUsePrepared)
	{
		bool bAllPrepared = true;
		int32 ValidSlots = 0;
		int32 WithNormals = 0, WithUVs = 0, WithColors = 0;
		for (const FChunkMeshData* SlotPtr : Slots)
		{
			if (!SlotPtr || !SlotPtr->IsValid())
			{
				continue;
			}
			const FChunkMeshData& SlotMesh = *SlotPtr;
			const int32 NumVerts = SlotMesh.Positions.Num();
			++ValidSlots;
			bAllPrepared = bAllPrepared && SlotMesh.HasRenderVertices() && SlotMesh.RenderBounds.IsValid;
			// An array that is neither full-size nor empty has no alike counterpart: it fails both counts below
			const auto Count = [NumVerts](int32 Num, int32& Full) -> bool
			{
				Full += (Num == NumVerts) ? 1 : 0;
				return Num == NumVerts || Num == 0;
			};
			bAllPrepared = Count(SlotMesh.Normals.Num(), WithNormals) && bAllPrepared;
			bAllPrepared = Count(SlotMesh.UVs.Num(), WithUVs) && bAllPrepared;
			bAllPrepared = Count(SlotMesh.Colors.Num(), WithColors) && bAllPrepared;
			bAllPrepared = bAllPrepared && (SlotMesh.MaterialBlends.Num() == NumVerts || SlotMesh.MaterialBlends.Num() == 0);
		}
		const auto Alike = [ValidSlots](int32 Full) { return Full == 0 || Full == ValidSlots; };
		bPrepared = ValidSlots > 0 && bAllPrepared && Alike(WithNormals) && Alike(WithUVs) && Alike(WithColors);
	}

	if (bPrepared)
	{
		// The positions (the merged mesh's validity and counts read them) and the render vertices, one copy each a slot;
		// the box the union of the slots' boxes in slot order, which equals the region's box over the merged vertices
		// point by point, signed zeros included (FBox's min and max keep the later of two equal values both ways)
		int32 TotalVerts = 0, TotalIndices = 0;
		for (const FChunkMeshData* SlotPtr : Slots)
		{
			if (SlotPtr && SlotPtr->IsValid())
			{
				TotalVerts += SlotPtr->Positions.Num();
				TotalIndices += SlotPtr->Indices.Num();
			}
		}
		OutMerged.Positions.Reserve(OutMerged.Positions.Num() + TotalVerts);
		OutMerged.RenderVertices.Reserve(OutMerged.RenderVertices.Num() + TotalVerts);
		OutMerged.Indices.Reserve(OutMerged.Indices.Num() + TotalIndices);
		OutMerged.RenderBounds = FBox(ForceInit);
		for (const FChunkMeshData* SlotPtr : Slots)
		{
			if (!SlotPtr || !SlotPtr->IsValid())
			{
				continue;
			}
			const FChunkMeshData& SlotMesh = *SlotPtr;
			const uint32 Base = static_cast<uint32>(OutMerged.Positions.Num());
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_MergeAttributes);
				OutMerged.Positions.Append(SlotMesh.Positions);
				OutMerged.RenderVertices.Append(SlotMesh.RenderVertices);
				OutMerged.RenderBounds += SlotMesh.RenderBounds;
			}
			{
				// The same values in the same order as the attribute merge's rebase, written without a capacity check each
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_MergeIndices);
				const int32 First = OutMerged.Indices.Num();
				const int32 Count = SlotMesh.Indices.Num();
				OutMerged.Indices.SetNumUninitialized(First + Count, EAllowShrinking::No);
				uint32* Out = OutMerged.Indices.GetData() + First;
				const uint32* In = SlotMesh.Indices.GetData();
				for (int32 i = 0; i < Count; ++i)
				{
					Out[i] = Base + In[i];
				}
			}
		}
		return true;
	}

	// The attribute merge, the code SubmitSeamOwnerBucket ran inline until F1's step 0: the renderer converts its result
	for (const FChunkMeshData* SlotPtr : Slots)
	{
		if (!SlotPtr || !SlotPtr->IsValid())
		{
			continue;
		}
		const FChunkMeshData& SlotMesh = *SlotPtr;
		const uint32 Base = static_cast<uint32>(OutMerged.Positions.Num());
		{
			// The attribute half of the merge, timed apart from the index half (F1 step 0 asks what moving it saves)
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_MergeAttributes);
			OutMerged.Positions.Append(SlotMesh.Positions);
			OutMerged.Normals.Append(SlotMesh.Normals);
			OutMerged.UVs.Append(SlotMesh.UVs);
			OutMerged.UV1s.Append(SlotMesh.UV1s);
			OutMerged.Colors.Append(SlotMesh.Colors);
			// The material blends (VP2-O4): a slot without them (not Dual Contouring) has none, so the merged array is
			// padded to stay one entry per vertex
			if (SlotMesh.MaterialBlends.Num() > 0 || OutMerged.MaterialBlends.Num() > 0)
			{
				OutMerged.MaterialBlends.SetNumZeroed(Base);
				OutMerged.MaterialBlends.Append(SlotMesh.MaterialBlends);
				OutMerged.MaterialBlends.SetNumZeroed(OutMerged.Positions.Num());
			}
		}
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_MergeIndices);
			OutMerged.Indices.Reserve(OutMerged.Indices.Num() + SlotMesh.Indices.Num());
			for (const uint32 Idx : SlotMesh.Indices)
			{
				OutMerged.Indices.Add(Base + Idx);
			}
		}
	}
	return false;
}

void UVoxelChunkManager::SubmitSeamOwnerBucket(const FIntVector& Owner)
{
	FSeamOwnerSlots* OwnerSlots = SeamOwnerSlots.Find(Owner);
	if (!OwnerSlots || !MeshRenderer)
	{
		return;
	}

	FChunkMeshData Merged;
	int32 MinLOD = TNumericLimits<int32>::Max();
	{
		// The bucket's merge on the game thread, apart from the conversion and the bounds the renderer and the region
		// do after it (F1 step 0: VoxelSeam_Convert, VoxelSeam_Bounds)
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_Merge);
		TArray<TSharedPtr<const FVoxelPrebuiltChunkMeshCards, ESPMode::ThreadSafe>, TInlineAllocator<7>> SlotCards;
		FChunkMeshData* SlotMeshes[7];
		for (int32 s = 0; s < 7; ++s)
		{
			FChunkMeshData& SlotMesh = OwnerSlots->Slots[s];
			SlotMeshes[s] = &SlotMesh;
			if (!SlotMesh.IsValid())
			{
				continue;
			}
			// A seam kept from before a Lumen cards change (lost render data re-sends the slots without meshing them again)
			// has its cards fitted again, once, here. Before the merge below: the refit reads and writes the slot's cards
			// alone, which the merge neither reads nor copies
			if (AreVoxelPrebuiltChunkMeshCardsStale(SlotMesh))
			{
				SlotMesh.PrebuiltLumenCards = PrebuildVoxelChunkMeshCards(SlotMesh);
			}
			SlotCards.Add(SlotMesh.PrebuiltLumenCards);
			MinLOD = FMath::Min(MinLOD, FMath::Max(OwnerSlots->SlotLOD[s], 0));
		}
		// The slots' prepared vertices concatenated when every slot has them alike (F1, voxel.Seam.PrepareRenderVertices),
		// else the attribute merge, which the renderer converts at the submit (FVoxelSubmitCounters' seam counts say which;
		// the renderer tells the two apart by the merged mesh's render vertices, so the path's return is not needed here)
		MergeVoxelSeamSlots(TConstArrayView<FChunkMeshData*>(SlotMeshes), CVarSeamPrepareRenderVertices.GetValueOnGameThread() != 0,
			Merged);
		if (MinLOD == TNumericLimits<int32>::Max())
		{
			MinLOD = 0; // all slots empty: the submit removes the bucket, the LOD is unused
		}
		// The bucket's Lumen cards from its seams' (G116; null when a seam has none: the upload fits the bucket then)
		Merged.PrebuiltLumenCards = MergeVoxelPrebuiltChunkMeshCards(SlotCards);
	}

	if (SeamHolds.IsSeamOwnerHeld(Owner))
	{
		MeshRenderer->SetSeamFadeHold(Owner, true);
	}
	MeshRenderer->UpdateSeamMeshFromCPU(Owner, 0, MinLOD, MoveTemp(Merged), /*bCrossfade*/ true);
}

void UVoxelChunkManager::SweepSnapshotCaches()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSeam_SnapshotSweep);
	const double SweepStart = FPlatformTime::Seconds();
	const uint64 MaxAge = static_cast<uint64>(FMath::Max(1, CVarSnapshotMaxAgeTicks.GetValueOnGameThread()));
	// G344: an evicted entry is often the last holder of its array (a 64^3 chunk's snapshot is 1 MB), and freeing a
	// sweep's arrays took 10 to 30 ms of the game thread in a packaged game. They are handed to a worker that drops them.
	const bool bReleaseOnWorker = CVarSnapshotReleaseOnWorker.GetValueOnGameThread() != 0;
	TArray<TSharedPtr<const TArray<FVoxelData>>> ArraysToRelease;
	TArray<TSharedPtr<const FVoxelFaceSlabs>> ShellsToRelease;
	int32 ShellsEvicted = 0, ShellsLast = 0, SnapsEvicted = 0, SnapsLast = 0;
	int64 ShellBytesLast = 0, SnapBytesLast = 0;
	const int32 ShellsSeen = FaceSlabsCache.Num();
	for (auto It = FaceSlabsCache.CreateIterator(); It; ++It)
	{
		if (SeamTickCounter - It->Value.LastUsedTick > MaxAge)
		{
			++ShellsEvicted;
			if (It->Value.Shell.IsValid() && It->Value.Shell.IsUnique())
			{
				++ShellsLast;
				ShellBytesLast += It->Value.Shell->GetAllocatedSize();
			}
			if (bReleaseOnWorker && It->Value.Shell.IsValid())
			{
				ShellsToRelease.Add(MoveTemp(It->Value.Shell));
			}
			It.RemoveCurrent();
		}
	}
	for (auto It = RecentlyEvictedSnapshots.CreateIterator(); It; ++It)
	{
		if (SeamTickCounter - It->Value > 600)
		{
			It.RemoveCurrent();
		}
	}
	const int32 SnapsSeen = VoxelSnapshotCache.Num();
	for (auto It = VoxelSnapshotCache.CreateIterator(); It; ++It)
	{
		if (SeamTickCounter - It->Value.LastUsedTick > MaxAge)
		{
			++SnapsEvicted;
			if (It->Value.Data.IsValid() && It->Value.Data.IsUnique())
			{
				++SnapsLast;
				SnapBytesLast += It->Value.Data->GetAllocatedSize();
			}
			if (bReleaseOnWorker && It->Value.Data.IsValid())
			{
				ArraysToRelease.Add(MoveTemp(It->Value.Data));
			}
			RecentlyEvictedSnapshots.Add(It->Key, SeamTickCounter);
			++SnapshotCounters.EvictedByAge;
			SnapshotCounters.EvictedByAgeUnread += (It->Value.Hits == 0) ? 1 : 0;
			SnapshotCounters.EvictedAgeTicksSum += static_cast<int64>(SeamTickCounter - It->Value.CreatedTick);
			It.RemoveCurrent();
		}
	}

	// Where the sweep's last references were dropped (G344; voxel.Snapshot.Stats)
	const int64 LastRefs = SnapsLast + ShellsLast;
	const int64 LastBytes = SnapBytesLast + ShellBytesLast;
	if (bReleaseOnWorker)
	{
		SnapshotCounters.SweepReleasedOnWorker += LastRefs;
		SnapshotCounters.SweepReleasedOnWorkerBytes += LastBytes;
	}
	else
	{
		SnapshotCounters.SweepFreedOnGameThread += LastRefs;
		SnapshotCounters.SweepFreedOnGameThreadBytes += LastBytes;
	}
	if (ArraysToRelease.Num() > 0 || ShellsToRelease.Num() > 0)
	{
		// Each release waits for the one before, so waiting for the last waits for all (WaitForSnapshotReleases). The task
		// holds no reference to the manager: what it drops outlives a world torn down meanwhile.
		LastSnapshotRelease = UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[Arrays = MoveTemp(ArraysToRelease), Shells = MoveTemp(ShellsToRelease)]() mutable
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_SnapshotRelease);
				Arrays.Empty();
				Shells.Empty();
			},
			UE::Tasks::Prerequisites(LastSnapshotRelease), UE::Tasks::ETaskPriority::BackgroundNormal);
	}

	// A sweep of a millisecond or more, with what it evicted and the last references it dropped (G344)
	const double SweepMs = (FPlatformTime::Seconds() - SweepStart) * 1000.0;
	++SnapshotCounters.Sweeps;
	SnapshotCounters.SweepMaxLastBytes = FMath::Max(SnapshotCounters.SweepMaxLastBytes, LastBytes);
	SnapshotCounters.SweepMaxMs = FMath::Max(SnapshotCounters.SweepMaxMs, SweepMs);
	if (SweepMs >= 1.0)
	{
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("[SnapSweep] t=%.1f ms=%.2f %s | shells %d of %d evicted, %d last %.1f MB | snapshots %d of %d evicted, %d last %.1f MB"),
			GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0f, SweepMs, bReleaseOnWorker ? TEXT("released on a worker") : TEXT("freed here"),
			ShellsEvicted, ShellsSeen, ShellsLast, ShellBytesLast / (1024.0 * 1024.0),
			SnapsEvicted, SnapsSeen, SnapsLast, SnapBytesLast / (1024.0 * 1024.0));
	}
}

void UVoxelChunkManager::WaitForSnapshotReleases()
{
	if (LastSnapshotRelease.IsValid())
	{
		LastSnapshotRelease.Wait();
	}
}

void UVoxelChunkManager::FlushDueSeamBuckets()
{
	if (SeamHolds.NumDeferredBuckets() == 0)
	{
		return;
	}
	const double Now = SeamRegistry->NowSeconds();
	TArray<FIntVector> Due;
	SeamHolds.CollectDueBuckets(Now, Due);
	for (const FIntVector& Owner : Due)
	{
		// The renderer's fade clock is authoritative: if it has not quite finished (clock skew of a
		// frame), wait for it rather than replace the bucket at alpha 0.99.
		const float Remaining = MeshRenderer ? MeshRenderer->GetSeamFadeRemainingSeconds(Owner) : 0.0f;
		if (Remaining > 0.0f)
		{
			SeamHolds.DeferBucket(Owner, Now + Remaining);
			continue;
		}
		SubmitSeamOwnerBucket(Owner);
	}
}

/** Hand a snapshot's decode to a caller that waits for it on its worker, or wait for it here on the game thread (G65). */
static void HandOutSnapshotDecode(const UE::Tasks::FTask& Decode, UE::Tasks::FTask* OutReady, const FIntVector& Coord)
{
	if (OutReady)
	{
		*OutReady = Decode.IsValid() && !Decode.IsCompleted() ? Decode : UE::Tasks::FTask();
		return;
	}
	if (Decode.IsValid() && !Decode.IsCompleted())
	{
		const VoxelResidencyStats::FGameThreadWaitScope WaitScope;
		const uint64 StartCycles = FPlatformTime::Cycles64();
		Decode.Wait();
		VoxelResidencyStats::RecordWait(FPlatformTime::Cycles64() - StartCycles, Coord);
	}
}

/** The snapshot reader bit (UVoxelChunkManager::ESnapshotReader) for a read reason (G69 instrumentation); "collision" is set by the cook itself (own or neighbour). */
static uint8 SnapshotReaderBit(const TCHAR* Reason)
{
	if (!Reason)
	{
		return 1 << 7; // SnapReaderOther
	}
	if (FCString::Strcmp(Reason, TEXT("collision")) == 0)
	{
		return 0;
	}
	if (FCString::Strcmp(Reason, TEXT("collision prefetch")) == 0)
	{
		return 1 << 0; // SnapReaderCollisionOwn
	}
	if (FCString::Strcmp(Reason, TEXT("seam job")) == 0)
	{
		return 1 << 2; // SnapReaderSeamJob
	}
	if (FCString::Strcmp(Reason, TEXT("chunk mesh")) == 0)
	{
		return 1 << 3; // SnapReaderChunkMesh
	}
	if (FCString::Strcmp(Reason, TEXT("prefetch")) == 0)
	{
		return 1 << 4; // SnapReaderPrefetch
	}
	if (FCString::Strncmp(Reason, TEXT("water"), 5) == 0)
	{
		return 1 << 5; // SnapReaderWater
	}
	if (FCString::Strcmp(Reason, TEXT("scatter")) == 0)
	{
		return 1 << 6; // SnapReaderScatter
	}
	return 1 << 7; // SnapReaderOther
}

TSharedPtr<const TArray<FVoxelData>> UVoxelChunkManager::GetUniformSnapshotArray(const FVoxelData& Value, int32 TotalVoxels)
{
	const uint32 Key = static_cast<uint32>(Value.MaterialID) | (static_cast<uint32>(Value.Density) << 8)
		| (static_cast<uint32>(Value.BiomeID) << 16) | (static_cast<uint32>(Value.Metadata) << 24);
	TSharedPtr<const TArray<FVoxelData>>& Shared = UniformSnapshotArrays.FindOrAdd(Key);
	if (!Shared.IsValid() || Shared->Num() != TotalVoxels)
	{
		TSharedPtr<TArray<FVoxelData>> Filled = MakeShared<TArray<FVoxelData>>();
		Filled->Init(Value, TotalVoxels);
		Shared = Filled;
	}
	return Shared;
}

int64 UVoxelChunkManager::GetSnapshotOwnBytes(const FIntVector& Coord, const FVoxelSnapshotEntry& Snap) const
{
	if (!Snap.Data.IsValid() || Snap.Kind == static_cast<uint8>(ESnapshotKind::SharedUniform))
	{
		return 0;
	}
	if (Snap.Kind == static_cast<uint8>(ESnapshotKind::SharedResident))
	{
		// The chunk's own array while the chunk still holds it (G71); once the chunk compacts, unloads or clones it, the
		// entry holds it alone.
		const FVoxelChunkState* State = ChunkStates.Find(Coord);
		if (State && State->Descriptor.SharesVoxelArray(Snap.Data.Get()))
		{
			return 0;
		}
	}
	if (Snap.Ready.IsValid() && !Snap.Ready.IsCompleted())
	{
		const int64 CS = Configuration ? Configuration->ChunkSize : 0;
		return CS * CS * CS * static_cast<int64>(sizeof(FVoxelData));
	}
	return static_cast<int64>(Snap.Data->GetAllocatedSize());
}

void UVoxelChunkManager::NoteSnapshotMade(const FIntVector& Coord, FVoxelSnapshotEntry& Entry, ESnapshotKind Kind)
{
	if (RecentlyEvictedSnapshots.Remove(Coord) > 0)
	{
		++SnapshotCounters.RemadeAfterEviction;
	}
	Entry.Kind = static_cast<uint8>(Kind);
	Entry.CreatedTick = SeamTickCounter;
	Entry.FirstReason = VoxelResidencyStats::GetReadReason();
	Entry.LastReason = Entry.FirstReason;
	Entry.ReaderMask |= SnapshotReaderBit(Entry.FirstReason);
	++SnapshotCounters.Made[static_cast<int32>(Kind)];
}

TSharedPtr<const TArray<FVoxelData>> UVoxelChunkManager::GetVoxelSnapshot(const FIntVector& Coord, FVoxelChunkState& State,
	UE::Tasks::FTask* OutReady)
{
	const uint32 Version = State.Descriptor.ContentVersion;
	if (FVoxelSnapshotEntry* Cached = VoxelSnapshotCache.Find(Coord))
	{
		if (Cached->ContentVersion == Version && Cached->Data.IsValid())
		{
			Cached->LastUsedTick = SeamTickCounter;
			++Cached->Hits;
			Cached->LastReason = VoxelResidencyStats::GetReadReason();
			Cached->ReaderMask |= SnapshotReaderBit(Cached->LastReason);
			++SnapshotCounters.Hits;
			HandOutSnapshotDecode(Cached->Ready, OutReady, Coord);
			return Cached->Data;
		}
		++SnapshotCounters.Replaced;
	}

	// A far-compressed chunk without edits (G65): its snapshot is decoded by a worker task, and the chunk stays compressed.
	// Its readers wait for the task on their own workers (seam jobs, cooks), or here (game-thread readers).
	FVoxelCompactSource Source;
	if (!(EditManager && EditManager->ChunkHasEdits(Coord)) && State.Descriptor.CopyCompactSource(Source))
	{
		// A uniform chunk (G69): every voxel the same, so its snapshot is the shared array for that value. Nothing to decode.
		if (Source.Residency == EVoxelDataResidency::Uniform)
		{
			FVoxelSnapshotEntry& Entry = VoxelSnapshotCache.FindOrAdd(Coord);
			Entry = FVoxelSnapshotEntry();
			Entry.ContentVersion = Version;
			Entry.LastUsedTick = SeamTickCounter;
			Entry.Data = GetUniformSnapshotArray(Source.UniformValue, Source.TotalVoxels);
			NoteSnapshotMade(Coord, Entry, ESnapshotKind::SharedUniform);
			if (OutReady)
			{
				*OutReady = UE::Tasks::FTask();
			}
			return Entry.Data;
		}

		TSharedPtr<TArray<FVoxelData>> Decoded = MakeShared<TArray<FVoxelData>>();
		const TCHAR* Reason = VoxelResidencyStats::GetReadReason();
		UE::Tasks::FTask Decode = UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[Decoded, Source = MoveTemp(Source), Coord, Reason]()
			{
				const VoxelResidencyStats::FReadScope ResidencyReadScope(Reason ? Reason : TEXT("snapshot"));
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelChunk_SnapshotDecode);
				const uint64 StartCycles = FPlatformTime::Cycles64();
				Source.Expand(*Decoded);
				VoxelResidencyStats::RecordExpand(Source.Residency == EVoxelDataResidency::Compressed,
					FPlatformTime::Cycles64() - StartCycles, Coord);
			},
			UE::Tasks::ETaskPriority::BackgroundHigh);
		++SnapshotDecodeTasks;
		FVoxelSnapshotEntry& Entry = VoxelSnapshotCache.FindOrAdd(Coord);
		Entry = FVoxelSnapshotEntry();
		Entry.ContentVersion = Version;
		Entry.LastUsedTick = SeamTickCounter;
		Entry.Data = Decoded;
		Entry.Ready = Decode;
		NoteSnapshotMade(Coord, Entry, ESnapshotKind::DecodedCompressed);
		HandOutSnapshotDecode(Decode, OutReady, Coord);
		return Decoded;
	}

	// Build once per (chunk, content version). ContentVersion covers edits (bumped on explicit voxel edits), so the
	// merged snapshot stays valid exactly as long as the seams that would read it. A resident chunk without edits shares
	// its own array, copy-on-write (G71): no copy, and its readers' voxels never change under them (the water pull's
	// flags, the one write that keeps the ContentVersion, drop this entry and then clone the array if a reader still
	// holds it). With edits the edit-merged copy is built on the game thread.
	const bool bWithEdits = EditManager && EditManager->ChunkHasEdits(Coord);
	TSharedPtr<const TArray<FVoxelData>> Data;
	ESnapshotKind Kind = ESnapshotKind::Copied;
	if (!bWithEdits)
	{
		Data = State.Descriptor.ShareVoxelData();
		Kind = ESnapshotKind::SharedResident;
	}
	if (!Data.IsValid())
	{
		TSharedPtr<TArray<FVoxelData>> Built = MakeShared<TArray<FVoxelData>>(State.Descriptor.GetVoxelDataForRead());
		if (bWithEdits)
		{
			EditManager->ApplyEditsToVoxelData(Coord, *Built);
		}
		Data = Built;
		Kind = bWithEdits ? ESnapshotKind::CopiedWithEdits : ESnapshotKind::Copied;
	}

	FVoxelSnapshotEntry& Entry = VoxelSnapshotCache.FindOrAdd(Coord);
	Entry = FVoxelSnapshotEntry();
	Entry.ContentVersion = Version;
	Entry.LastUsedTick = SeamTickCounter;
	Entry.Data = Data;
	Entry.Ready = UE::Tasks::FTask();
	NoteSnapshotMade(Coord, Entry, Kind);
	if (OutReady)
	{
		*OutReady = UE::Tasks::FTask();
	}
	return Entry.Data;
}

bool UVoxelChunkManager::ShouldUseCollisionShells(int32 Depth) const
{
	return Configuration && 8 * Depth <= Configuration->ChunkSize;
}

TSharedPtr<const FVoxelFaceSlabs> UVoxelChunkManager::StoreChunkFaceSlabs(const FIntVector& Coord, uint32 Version, int32 Depth,
	TSharedPtr<const FVoxelFaceSlabs> Shell, UE::Tasks::FTask Ready, EFaceSlabsKind Kind)
{
	FChunkFaceSlabsEntry& Entry = FaceSlabsCache.FindOrAdd(Coord);
	Entry = FChunkFaceSlabsEntry();
	Entry.ContentVersion = Version;
	Entry.Depth = Depth;
	Entry.LastUsedTick = SeamTickCounter;
	Entry.Shell = MoveTemp(Shell);
	Entry.Ready = MoveTemp(Ready);
	Entry.Kind = static_cast<uint8>(Kind);
	++FaceSlabsMade[static_cast<int32>(Kind)];
	return Entry.Shell;
}

TSharedPtr<const FVoxelFaceSlabs> UVoxelChunkManager::GetChunkFaceSlabs(const FIntVector& Coord, FVoxelChunkState& State, int32 Depth,
	UE::Tasks::FTask* OutReady)
{
	if (OutReady)
	{
		*OutReady = UE::Tasks::FTask();
	}
	if (!Configuration || !State.Descriptor.HasVoxelDataAvailable())
	{
		return nullptr;
	}
	const int32 CS = Configuration->ChunkSize;
	const uint32 Version = State.Descriptor.ContentVersion;
	if (FChunkFaceSlabsEntry* Cached = FaceSlabsCache.Find(Coord))
	{
		if (Cached->ContentVersion == Version && Cached->Depth >= Depth && Cached->Shell.IsValid())
		{
			Cached->LastUsedTick = SeamTickCounter;
			++Cached->Hits;
			++ShellHits;
			HandOutSnapshotDecode(Cached->Ready, OutReady, Coord);
			return Cached->Shell;
		}
	}

	const bool bEdits = EditManager && EditManager->ChunkHasEdits(Coord);

	// Cut the shell from a full snapshot on a worker, once that snapshot is filled (it may still be decoding).
	auto CutFromSnapshot = [this, &Coord, Version, Depth, CS, OutReady](const TSharedPtr<const TArray<FVoxelData>>& Data,
		const UE::Tasks::FTask& DataReady) -> TSharedPtr<const FVoxelFaceSlabs>
	{
		TSharedPtr<FVoxelFaceSlabs> Shell = MakeShared<FVoxelFaceSlabs>();
		auto CutBody = [Shell, Data, CS, Depth]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelChunk_ShellFromSnapshot);
			FVoxelFaceSlabs::Extract(*Data, CS, Depth, *Shell);
		};
		UE::Tasks::FTask Cut;
		if (DataReady.IsValid() && !DataReady.IsCompleted())
		{
			Cut = UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(CutBody), UE::Tasks::Prerequisites(DataReady),
				UE::Tasks::ETaskPriority::BackgroundHigh);
		}
		else
		{
			Cut = UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(CutBody), UE::Tasks::ETaskPriority::BackgroundHigh);
		}
		HandOutSnapshotDecode(Cut, OutReady, Coord);
		return StoreChunkFaceSlabs(Coord, Version, Depth, Shell, Cut, EFaceSlabsKind::FromSnapshot);
	};

	// The chunk's full snapshot at this version is already cached (by a seam job, a mesh job or its own cook): cut from it.
	if (const FVoxelSnapshotEntry* Snap = VoxelSnapshotCache.Find(Coord))
	{
		if (Snap->ContentVersion == Version && Snap->Data.IsValid()
			&& Snap->Kind != static_cast<uint8>(ESnapshotKind::SharedUniform))
		{
			return CutFromSnapshot(Snap->Data, Snap->Ready);
		}
	}

	// A far-compressed chunk without edits: decode on a worker and keep only the shell (the chunk stays compressed).
	FVoxelCompactSource Source;
	if (!bEdits && State.Descriptor.CopyCompactSource(Source))
	{
		if (Source.Residency == EVoxelDataResidency::Uniform)
		{
			const FVoxelData& V = Source.UniformValue;
			const uint64 Key = (static_cast<uint64>(V.MaterialID) | (static_cast<uint64>(V.Density) << 8)
				| (static_cast<uint64>(V.BiomeID) << 16) | (static_cast<uint64>(V.Metadata) << 24)) | (static_cast<uint64>(Depth) << 32);
			TSharedPtr<const FVoxelFaceSlabs>& Shared = UniformFaceSlabs.FindOrAdd(Key);
			if (!Shared.IsValid())
			{
				TSharedPtr<FVoxelFaceSlabs> Filled = MakeShared<FVoxelFaceSlabs>();
				FVoxelFaceSlabs::FillUniform(V, CS, Depth, *Filled);
				Shared = Filled;
			}
			return StoreChunkFaceSlabs(Coord, Version, Depth, Shared, UE::Tasks::FTask(), EFaceSlabsKind::SharedUniform);
		}
		TSharedPtr<FVoxelFaceSlabs> Shell = MakeShared<FVoxelFaceSlabs>();
		const TCHAR* Reason = VoxelResidencyStats::GetReadReason();
		UE::Tasks::FTask Decode = UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[Shell, Source = MoveTemp(Source), Coord, CS, Depth, Reason]()
			{
				const VoxelResidencyStats::FReadScope ResidencyReadScope(Reason ? Reason : TEXT("shell"));
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelChunk_ShellDecode);
				const uint64 StartCycles = FPlatformTime::Cycles64();
				TArray<FVoxelData> Full;
				Source.Expand(Full);
				VoxelResidencyStats::RecordExpand(true, FPlatformTime::Cycles64() - StartCycles, Coord);
				FVoxelFaceSlabs::Extract(Full, CS, Depth, *Shell);
			},
			UE::Tasks::ETaskPriority::BackgroundHigh);
		++SnapshotDecodeTasks;
		HandOutSnapshotDecode(Decode, OutReady, Coord);
		return StoreChunkFaceSlabs(Coord, Version, Depth, Shell, Decode, EFaceSlabsKind::DecodedCompressed);
	}

	// A chunk with edits: cut from its edit-merged snapshot.
	if (bEdits)
	{
		UE::Tasks::FTask SnapReady;
		const TSharedPtr<const TArray<FVoxelData>> Snap = GetVoxelSnapshot(Coord, State, &SnapReady);
		if (!Snap.IsValid())
		{
			return nullptr;
		}
		return CutFromSnapshot(Snap, SnapReady);
	}

	// A resident chunk without edits: cut the faces from its array here.
	TSharedPtr<FVoxelFaceSlabs> Shell = MakeShared<FVoxelFaceSlabs>();
	if (!FVoxelFaceSlabs::Extract(State.Descriptor.GetVoxelDataForRead(), CS, Depth, *Shell))
	{
		return nullptr;
	}
	return StoreChunkFaceSlabs(Coord, Version, Depth, Shell, UE::Tasks::FTask(), EFaceSlabsKind::FromResident);
}

void UVoxelChunkManager::PrefetchCollisionInputs(const FIntVector& ChunkCoord, int32 LODLevel)
{
	if (!Configuration)
	{
		return;
	}
	const int32 Depth = VoxelNeighborSlices::GetNeighborDepth(LODLevel, Configuration->ChunkSize);
	if (!ShouldUseCollisionShells(Depth))
	{
		PrefetchVoxelSnapshotsAround(ChunkCoord);
		return;
	}
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("collision prefetch"));
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	{
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				// Not the chunk itself: its whole snapshot would wait in the cache for as long as the cook waits in the queue
				// (after a teleport, hundreds of them); its decode starts at the cook, and the cook's worker waits for it.
				if (DX == 0 && DY == 0 && DZ == 0)
				{
					continue;
				}
				const FIntVector Coord = ChunkCoord + FIntVector(DX, DY, DZ);
				FVoxelChunkState* State = ChunkStates.Find(Coord);
				// Only far-compressed chunks without edits: the rest are cut at the cook, on the game thread (the faces only).
				if (!State || !State->Descriptor.IsCompact() || (EditManager && EditManager->ChunkHasEdits(Coord)))
				{
					continue;
				}
				UE::Tasks::FTask Decode;
				GetChunkFaceSlabs(Coord, *State, Depth, &Decode);
			}
		}
	}
}

void UVoxelChunkManager::PrefetchVoxelSnapshotsAround(const FIntVector& ChunkCoord)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("prefetch"));
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	{
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				const FIntVector Coord = ChunkCoord + FIntVector(DX, DY, DZ);
				FVoxelChunkState* State = ChunkStates.Find(Coord);
				// Only far-compressed chunks without edits: others would be read (expanded) here.
				if (!State || !State->Descriptor.IsCompact() || (EditManager && EditManager->ChunkHasEdits(Coord)))
				{
					continue;
				}
				UE::Tasks::FTask Decode;
				GetVoxelSnapshot(Coord, *State, &Decode);
			}
		}
	}
}

FString UVoxelChunkManager::DescribeSnapshotCache() const
{
	static const TCHAR* KindNames[] = { TEXT("copied"), TEXT("copied with edits"), TEXT("decoded compressed"),
		TEXT("shared uniform"), TEXT("shared with the resident chunk") };
	constexpr int32 NumKinds = static_cast<int32>(ESnapshotKind::Num);
	const double ToMB = 1.0 / (1024.0 * 1024.0);

	int32 KindN[NumKinds] = {};
	double KindMB[NumKinds] = {};
	int32 Pending = 0;
	int32 Held = 0;
	double HeldMB = 0.0;
	double TotalMB = 0.0;
	// Since the last read, in seam ticks (one a frame): < 16, < 64, < 128, >= 128 (waiting for the sweep).
	int32 AgeN[4] = {};
	double AgeMB[4] = {};
	// Reads after the one that made it: 0, 1-2, 3-9, 10+.
	int32 HitN[4] = {};
	double HitMB[4] = {};
	// Chebyshev distance from the viewer's chunk: 0-1, 2-3, 4-7, 8+; and the chunk's state.
	int32 DistN[4] = {};
	int32 Compact = 0, Resident = 0, Gone = 0;
	TMap<FString, int32> ByFirst, ByLast;
	// Who took each snapshot (ESnapshotReader bits, prefetch aside): a seam job or a chunk mesh; only collision cooks as a
	// neighbour; only its own cook; both; anything else.
	int32 ReadN[5] = {};
	double ReadMB[5] = {};
	// Entries sharing a resident chunk's array (G71), and the MB of those the chunk still holds (not in the cache's total).
	int32 SharedN = 0;
	double SharedResidentMB = 0.0;
	const FIntVector ViewerChunk = WorldToChunkCoord(CurrentViewerPosition);

	for (const auto& Pair : VoxelSnapshotCache)
	{
		const FVoxelSnapshotEntry& Snap = Pair.Value;
		if (!Snap.Data.IsValid())
		{
			continue;
		}
		const bool bPending = Snap.Ready.IsValid() && !Snap.Ready.IsCompleted();
		// What the cache holds of its own (G71: none of a resident chunk's array it shares).
		const double MB = GetSnapshotOwnBytes(Pair.Key, Snap) * ToMB;
		TotalMB += MB;
		const int32 Kind = FMath::Clamp<int32>(Snap.Kind, 0, NumKinds - 1);
		++KindN[Kind];
		KindMB[Kind] += MB;
		Pending += bPending ? 1 : 0;
		const FVoxelChunkState* OwnerState = ChunkStates.Find(Pair.Key);
		const bool bChunkShares = OwnerState && OwnerState->Descriptor.SharesVoxelArray(Snap.Data.Get());
		if (Kind == static_cast<int32>(ESnapshotKind::SharedResident))
		{
			++SharedN;
			SharedResidentMB += bChunkShares ? static_cast<double>(Snap.Data->GetAllocatedSize()) * ToMB : 0.0;
		}
		if (Snap.Kind != static_cast<uint8>(ESnapshotKind::SharedUniform)
			&& Snap.Data.GetSharedReferenceCount() > (bChunkShares ? 2 : 1))
		{
			++Held;
			HeldMB += MB;
		}
		const uint64 Age = SeamTickCounter - Snap.LastUsedTick;
		const int32 AgeBin = Age < 16 ? 0 : (Age < 64 ? 1 : (Age < 128 ? 2 : 3));
		++AgeN[AgeBin];
		AgeMB[AgeBin] += MB;
		const int32 HitBin = Snap.Hits == 0 ? 0 : (Snap.Hits <= 2 ? 1 : (Snap.Hits <= 9 ? 2 : 3));
		++HitN[HitBin];
		HitMB[HitBin] += MB;
		const FIntVector D = Pair.Key - ViewerChunk;
		const int32 Cheb = FMath::Max3(FMath::Abs(D.X), FMath::Abs(D.Y), FMath::Abs(D.Z));
		++DistN[Cheb <= 1 ? 0 : (Cheb <= 3 ? 1 : (Cheb <= 7 ? 2 : 3))];
		if (const FVoxelChunkState* State = OwnerState)
		{
			if (State->Descriptor.IsCompact())
			{
				++Compact;
			}
			else
			{
				++Resident;
			}
		}
		else
		{
			++Gone;
		}
		{
			const uint8 M = Snap.ReaderMask & static_cast<uint8>(~SnapReaderPrefetch);
			const int32 R = (M & (SnapReaderSeamJob | SnapReaderChunkMesh)) ? 0
				: (M == SnapReaderCollisionNeighbor ? 1
				: (M == SnapReaderCollisionOwn ? 2
				: (M == (SnapReaderCollisionOwn | SnapReaderCollisionNeighbor) ? 3 : 4)));
			++ReadN[R];
			ReadMB[R] += MB;
		}
		ByFirst.FindOrAdd(Snap.FirstReason ? Snap.FirstReason : TEXT("(untagged)"))++;
		ByLast.FindOrAdd(Snap.LastReason ? Snap.LastReason : TEXT("(untagged)"))++;
	}

	auto Join = [](const TMap<FString, int32>& Map)
	{
		TArray<TPair<FString, int32>> Sorted;
		for (const auto& P : Map)
		{
			Sorted.Emplace(P.Key, P.Value);
		}
		Sorted.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });
		FString Joined;
		for (const auto& P : Sorted)
		{
			Joined += FString::Printf(TEXT("%s%s %d"), Joined.IsEmpty() ? TEXT("") : TEXT(", "), *P.Key, P.Value);
		}
		return Joined;
	};

	FString Out = FString::Printf(TEXT("entries %d, %.1f MB (%d decoding); held by a reader too: %d (%.1f MB); chunk compact %d, ")
		TEXT("resident %d, unloaded %d\n"), VoxelSnapshotCache.Num(), TotalMB, Pending, Held, HeldMB, Compact, Resident, Gone);
	for (int32 K = 0; K < NumKinds; ++K)
	{
		Out += FString::Printf(TEXT("kind %s: %d, %.1f MB\n"), KindNames[K], KindN[K], KindMB[K]);
	}
	double SharedMB = 0.0;
	for (const auto& P : UniformSnapshotArrays)
	{
		SharedMB += P.Value.IsValid() ? P.Value->GetAllocatedSize() * ToMB : 0.0;
	}
	Out += FString::Printf(TEXT("uniform snapshots: shared arrays %d (%.1f MB, in the total memory stats, not above)\n"),
		UniformSnapshotArrays.Num(), SharedMB);
	{
		int64 Clones = 0;
		double CloneMs = 0.0;
		VoxelResidencyStats::GetSharedArrayClones(Clones, CloneMs);
		Out += FString::Printf(TEXT("resident arrays shared: %d entries, %.1f MB the chunks hold (in the voxel data, not above); ")
			TEXT("copy-on-write clones %lld (%.1f ms)\n"), SharedN, SharedResidentMB, Clones, CloneMs);
	}
	Out += FString::Printf(TEXT("since last read (ticks): <16 %d (%.0f MB), 16-63 %d (%.0f MB), 64-127 %d (%.0f MB), >=128 %d (%.0f MB)\n"),
		AgeN[0], AgeMB[0], AgeN[1], AgeMB[1], AgeN[2], AgeMB[2], AgeN[3], AgeMB[3]);
	Out += FString::Printf(TEXT("reads after the first: 0 %d (%.0f MB), 1-2 %d (%.0f MB), 3-9 %d (%.0f MB), 10+ %d (%.0f MB)\n"),
		HitN[0], HitMB[0], HitN[1], HitMB[1], HitN[2], HitMB[2], HitN[3], HitMB[3]);
	Out += FString::Printf(TEXT("distance from the viewer's chunk: 0-1 %d, 2-3 %d, 4-7 %d, 8+ %d\n"), DistN[0], DistN[1], DistN[2], DistN[3]);
	Out += FString::Printf(TEXT("made by: %s\n"), *Join(ByFirst));
	Out += FString::Printf(TEXT("last read by: %s\n"), *Join(ByLast));
	Out += FString::Printf(TEXT("taken by: a seam job or chunk mesh %d (%.0f MB), only collision cooks as a neighbour %d (%.0f MB), ")
		TEXT("only its own cook %d (%.0f MB), both %d (%.0f MB), other %d (%.0f MB)\n"),
		ReadN[0], ReadMB[0], ReadN[1], ReadMB[1], ReadN[2], ReadMB[2], ReadN[3], ReadMB[3], ReadN[4], ReadMB[4]);
	{
		// The entries a seam job or a chunk mesh took, by the chunk's rendered LOD (0, 1, 2, 3+, none) and by who took
		// them (seam jobs only, its chunk mesh only, both), and what a boundary shell deep enough for that LOD's seam rings
		// would hold (G71): 2 * stride + 2 voxels on the -X/-Y/-Z faces (the neighbour side's first cell layer and its gradient
		// taps), 3 * stride + 2 on the +X/+Y/+Z faces (the owner side's ring a layer further in).
		const int64 CS = Configuration ? Configuration->ChunkSize : 0;
		int32 N[5][3] = {};
		double MB[5][3] = {};
		double ShellEstimateMB[5] = {};
		for (const auto& Pair : VoxelSnapshotCache)
		{
			const FVoxelSnapshotEntry& Snap = Pair.Value;
			const uint8 M = Snap.ReaderMask;
			if (!Snap.Data.IsValid() || !(M & (SnapReaderSeamJob | SnapReaderChunkMesh))
				|| Snap.Kind == static_cast<uint8>(ESnapshotKind::SharedUniform))
			{
				continue;
			}
			const FVoxelChunkState* State = ChunkStates.Find(Pair.Key);
			const int32 LOD = (State && State->MeshedLODLevel >= 0) ? FMath::Min(State->MeshedLODLevel, 3) : 4;
			const int32 Who = (M & SnapReaderChunkMesh) ? ((M & SnapReaderSeamJob) ? 2 : 1) : 0;
			const double EntryMB = GetSnapshotOwnBytes(Pair.Key, Snap) * ToMB;
			++N[LOD][Who];
			MB[LOD][Who] += EntryMB;
			if (LOD < 4 && CS > 0)
			{
				const int64 Stride = int64(1) << (State ? State->MeshedLODLevel : 0);
				const int64 Inner = FMath::Max<int64>(0, CS - (2 * Stride + 2) - (3 * Stride + 2));
				const double ShellShare = 1.0 - static_cast<double>(Inner * Inner * Inner) / static_cast<double>(CS * CS * CS);
				ShellEstimateMB[LOD] += EntryMB * ShellShare;
			}
		}
		static const TCHAR* LODNames[5] = { TEXT("LOD 0"), TEXT("LOD 1"), TEXT("LOD 2"), TEXT("LOD 3+"), TEXT("no mesh") };
		Out += TEXT("G71, seam/mesh entries by LOD (seam jobs only / its mesh only / both; a seam shell would hold):");
		for (int32 L = 0; L < 5; ++L)
		{
			Out += FString::Printf(TEXT(" %s %d/%d/%d (%.0f/%.0f/%.0f MB; shell %.0f MB)"), LODNames[L], N[L][0], N[L][1], N[L][2],
				MB[L][0], MB[L][1], MB[L][2], ShellEstimateMB[L]);
		}
		Out += TEXT("\n");
	}
	{
		static const TCHAR* FaceSlabsKindNames[] = { TEXT("from resident"), TEXT("from snapshot"), TEXT("decoded"), TEXT("shared uniform") };
		int32 ShellN[static_cast<int32>(EFaceSlabsKind::Num)] = {};
		double ShellMB = 0.0;
		int32 ShellPending = 0;
		const int64 CS = Configuration ? Configuration->ChunkSize : 0;
		TSet<const FVoxelFaceSlabs*> SharedShells;
		for (const auto& P : UniformFaceSlabs)
		{
			if (P.Value.IsValid())
			{
				SharedShells.Add(P.Value.Get());
				ShellMB += P.Value->GetAllocatedSize() * ToMB;
			}
		}
		for (const auto& P : FaceSlabsCache)
		{
			const FChunkFaceSlabsEntry& E = P.Value;
			++ShellN[FMath::Clamp<int32>(E.Kind, 0, static_cast<int32>(EFaceSlabsKind::Num) - 1)];
			const bool bPending = E.Ready.IsValid() && !E.Ready.IsCompleted();
			ShellPending += bPending ? 1 : 0;
			if (E.Shell.IsValid() && !SharedShells.Contains(E.Shell.Get()))
			{
				ShellMB += (bPending ? 6.0 * E.Depth * CS * CS * sizeof(FVoxelData)
					: static_cast<double>(E.Shell->GetAllocatedSize())) * ToMB;
			}
		}
		Out += FString::Printf(TEXT("shells: %d, %.1f MB (%d filling): %s %d, %s %d, %s %d, %s %d; ")
			TEXT("session made %lld / %lld / %lld / %lld, hits %lld\n"), FaceSlabsCache.Num(), ShellMB,
			ShellPending, FaceSlabsKindNames[0], ShellN[0], FaceSlabsKindNames[1], ShellN[1], FaceSlabsKindNames[2], ShellN[2], FaceSlabsKindNames[3],
			ShellN[3], FaceSlabsMade[0], FaceSlabsMade[1], FaceSlabsMade[2], FaceSlabsMade[3], ShellHits);
	}
	const FSnapshotCacheCounters& C = SnapshotCounters;
	// One count per ESnapshotKind, in its order (G350: a sixth label read past the array)
	static_assert(static_cast<int32>(ESnapshotKind::Num) == 5, "the session line names each snapshot kind");
	Out += FString::Printf(TEXT("session: made copied %lld, with edits %lld, decoded compressed %lld, shared ")
		TEXT("uniform %lld, shared resident %lld; reads after ")
		TEXT("the first %lld; replaced %lld; evicted by age %lld (%lld never read again, mean life %.0f ticks); removed on unload %lld, on ")
		TEXT("water %lld"),
		C.Made[0], C.Made[1], C.Made[2], C.Made[3], C.Made[4], C.Hits, C.Replaced, C.EvictedByAge, C.EvictedByAgeUnread,
		C.EvictedByAge > 0 ? static_cast<double>(C.EvictedAgeTicksSum) / C.EvictedByAge : 0.0, C.RemovedOnUnload, C.RemovedOnWater);
	Out += FString::Printf(TEXT("\nsession: made again within 600 ticks of an eviction %lld (max age %d ticks); a cook's own dropped ")
		TEXT("after the cook %lld"), C.RemadeAfterEviction, CVarSnapshotMaxAgeTicks.GetValueOnGameThread(), C.ReleasedAfterCook);
	Out += FString::Printf(TEXT("\nsession: %lld age sweeps, the longest %.2f ms, the most one dropped %.0f MB; their last references dropped ")
		TEXT("on a worker %lld (%.0f MB), freed in the sweep %lld (%.0f MB) (voxel.Snapshot.ReleaseOnWorker %d, G344)"), C.Sweeps, C.SweepMaxMs,
		C.SweepMaxLastBytes * ToMB, C.SweepReleasedOnWorker, C.SweepReleasedOnWorkerBytes * ToMB,
		C.SweepFreedOnGameThread, C.SweepFreedOnGameThreadBytes * ToMB, CVarSnapshotReleaseOnWorker.GetValueOnGameThread());
	return Out;
}

void UVoxelChunkManager::ProcessFarCompressionSweep(const FLODQueryContext& Context, FVoxelTimingStats& Timing)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessFarCompressionSweep);
	const bool bEnabled = CVarFarCompression.GetValueOnGameThread() != 0;
	const int32 MinStride = FMath::Max(1, CVarFarCompressionMinStride.GetValueOnGameThread());
	const int64 IdleFrames = FMath::Max(0, CVarFarCompressionIdleFrames.GetValueOnGameThread());
	const int32 MaxScans = FMath::Max(1, CVarFarCompressionMaxScansPerTick.GetValueOnGameThread());
	const int32 MaxInFlight = FMath::Max(1, CVarFarCompressionMaxInFlight.GetValueOnGameThread());
	const EVoxelChunkCodec Codec = static_cast<EVoxelChunkCodec>(FMath::Clamp(CVarFarCompressionCodec.GetValueOnGameThread(), 0, 5));

	// "Far" is keyed on distance: the chunk's distance band must have reached MinStride. With the
	// LOD system running, the chunk's LOD level is that band (distance plus hysteresis and 2:1
	// balance). With it off, as in every cubic world, all chunks are LOD 0, so the strategy maps the
	// chunk's distance onto the same bands instead; without that, nothing would ever compress.
	const bool bLODActive = Configuration && Configuration->IsLODEnabled();

	// Only settled, currently-resident far chunks that aren't pending a remesh.
	auto IsFarCandidate = [&](const FIntVector& Coord, const FVoxelChunkState& S) -> bool
	{
		if (S.State != EChunkState::Loaded) return false;
		if (S.Descriptor.Residency != EVoxelDataResidency::Resident) return false;
		if (S.Descriptor.bIsDirty) return false;
		// Idle: LastStateChangeFrame is the frame the chunk entered Loaded; it stays fixed while
		// settled and resets on any remesh (Loaded -> PendingMeshing -> ... -> Loaded).
		if ((CurrentFrame - S.LastStateChangeFrame) < IdleFrames) return false;
		int32 BandLOD = (bLODActive || !LODStrategy) ? S.LODLevel : LODStrategy->GetDistanceBandLOD(Coord, Context);
		if ((1 << FMath::Clamp(BandLOD, 0, 7)) < MinStride) return false;
		// A further viewer's ground chunk (G217) is far from the streaming viewer and may be near a player: the band of the
		// nearest viewer decides, so the chunks around a server's other player stay resident for its collision cooks and
		// the server's point reads, as the ones around the first do, and the rest of its window compresses as the first's.
		if (LODStrategy && GroundKeepChunks.Contains(Coord))
		{
			for (const FVoxelFurtherViewer& Viewer : FurtherViewers)
			{
				BandLOD = FMath::Min(BandLOD, LODStrategy->GetDistanceBandLODAround(Coord, Viewer.Position));
			}
		}
		return (1 << FMath::Clamp(BandLOD, 0, 7)) >= MinStride;
	};

	// Install finished async encodes. Drained even with the sweep off.
	int32 Applied = 0;
	FFarCompressResult Result;
	while (FarCompressResults->Dequeue(Result))
	{
		--FarCompressJobsInFlight;

		// A mismatched ticket means the chunk unloaded, or its array was written or changed residency
		// after the copy was taken (every write path clears the ticket): the form no longer describes it.
		FVoxelChunkState* S = ChunkStates.Find(Result.ChunkCoord);
		if (!S || S->Descriptor.AsyncCompactTicket != Result.Ticket)
		{
			++FarCompressStale;
			continue;
		}
		// The form matches the array, so keep it either way. Drop the raw array only if the chunk still
		// qualifies; one that started a re-mesh or came closer meanwhile keeps it, and the sweep
		// re-applies the cached form for free once it qualifies again.
		const bool bDrop = bEnabled && IsFarCandidate(Result.ChunkCoord, *S);
		S->Descriptor.InstallCompactForm(MoveTemp(Result.Form), bDrop);
		++FarCompressInstalled;
		++Applied;
	}
	Timing.FarCompressApplyCount = Applied;

	if (!bEnabled)
	{
		return;
	}

	int32 Budget = 0;
	for (auto& Pair : ChunkStates)
	{
		FVoxelChunkState& S = Pair.Value;
		FChunkDescriptor& D = S.Descriptor;

		if (!IsFarCandidate(Pair.Key, S)) continue;

		if (D.bUniformValueValid || D.CompressedVoxelData.Num() > 0)
		{
			// A compact form is already cached (the chunk was expanded by access); re-apply it for
			// free — no scan, no re-encode. Not budgeted. The seam pipeline reads neighbours through
			// its snapshot cache (one decode per content version), so re-compacting at once is safe.
			D.TryCompress(Codec);
			continue;
		}
		if (D.bCompressionEvaluated)
		{
			// Already attempted; neither uniform nor the codec beat raw. Skip until content changes.
			continue;
		}
		if (D.AsyncCompactTicket != 0)
		{
			// An encode of exactly this array is in flight.
			continue;
		}
		if (Budget >= MaxScans || FarCompressJobsInFlight >= MaxInFlight)
		{
			// Out of budget this tick; retry next tick (bCompressionEvaluated stays false).
			continue;
		}
		++Budget;
		++FarCompressEncodes;
		DispatchFarCompression(Pair.Key, D, Codec);
	}
	Timing.FarCompressDispatchCount = Budget;
}

void UVoxelChunkManager::DispatchFarCompression(const FIntVector& ChunkCoord, FChunkDescriptor& Descriptor, EVoxelChunkCodec Codec)
{
	if (++NextFarCompressTicket == 0)
	{
		++NextFarCompressTicket; // 0 means "no encode in flight"
	}
	const uint32 Ticket = NextFarCompressTicket;
	Descriptor.AsyncCompactTicket = Ticket;

	// The resident array stays readable (neighbour reads, seam snapshots, point queries) and writable while the worker
	// runs, and a write clears the ticket, which voids the result. The worker encodes the chunk's own array, shared
	// copy-on-write (G71: a write meanwhile clones it).
	TSharedPtr<const TArray<FVoxelData>> Shared = Descriptor.ShareVoxelData();
	++FarCompressJobsInFlight;

	// Background priority, outside the thread pool that runs generation, meshing and seam jobs:
	// compression only saves memory, so it never delays the streaming front.
	UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[Results = FarCompressResults, ChunkCoord, Ticket, Codec, ChunkSize = Descriptor.ChunkSize, Shared = MoveTemp(Shared)]() mutable
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_FarCompress);
			FFarCompressResult Done;
			Done.ChunkCoord = ChunkCoord;
			Done.Ticket = Ticket;
			static const TArray<FVoxelData> NoVoxels;
			Done.Form = FChunkDescriptor::ComputeCompactForm(Shared.IsValid() ? *Shared : NoVoxels, Codec, ChunkSize);
			Shared.Reset(); // let go before the result lands, so the chunk's array is unique again when it is installed
			Results->Enqueue(MoveTemp(Done));
		},
		UE::Tasks::ETaskPriority::BackgroundNormal);
}

// ==================== Generation/Meshing Callbacks ====================

void UVoxelChunkManager::NoteGenerationToMesh(FVoxelChunkState& State)
{
	if (State.GenerationCompleteSeconds > 0.0)
	{
		GenerationToMeshSecondsThisTick += State.MeshSubmitSeconds - State.GenerationCompleteSeconds;
		++GenerationToMeshCountThisTick;
		State.GenerationCompleteSeconds = 0.0;
	}
}

void UVoxelChunkManager::OnChunkGenerationComplete(const FIntVector& ChunkCoord)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_Notify);
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || State->State != EChunkState::Generating)
	{
		return;
	}

	++TotalChunksGenerated;

	// Queue for meshing with sorted insertion
	FChunkLODRequest Request;
	Request.ChunkCoord = ChunkCoord;
	Request.LODLevel = State->LODLevel;
	Request.Priority = State->Priority;

	double PartStart = FPlatformTime::Seconds();
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_MeshQueue);
		AddToMeshingQueue(Request);
		SetChunkState(ChunkCoord, EChunkState::PendingMeshing);
	}
	double PartEnd = FPlatformTime::Seconds();
	ApplyMeshQueueSecondsThisTick += PartEnd - PartStart;
	PartStart = PartEnd;

	// No neighbour re-meshes: chunk meshes never read neighbour data. This chunk's arrival restales
	// the seams it participates in, through the registry below.

	// Seam-ownership: this chunk's voxel data is now available — register it (restales its incident
	// seams). ContentVersion is the seam-invalidation key; rendered LOD is not set yet (mesh follows).
	if (SeamRegistry.IsValid())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_Seams);
		SeamRegistry->RegisterChunk(ChunkCoord, State->Descriptor.ContentVersion, State->MeshedLODLevel);
	}
	PartEnd = FPlatformTime::Seconds();
	ApplySeamsSecondsThisTick += PartEnd - PartStart;
	PartStart = PartEnd;

	// Collision is cooked whole-chunk with its 26 neighbours' voxels, a missing one read as air: re-cook the neighbours
	// that were cooked before this chunk had data (G32: stale collision strips along chunk faces).
	if (CollisionManager)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_CollisionArrival);
		CollisionManager->OnChunkVoxelDataAvailable(ChunkCoord);
	}
	PartEnd = FPlatformTime::Seconds();
	ApplyCollArrivalSecondsThisTick += PartEnd - PartStart;
	PartStart = PartEnd;

	// New voxel data has no water pulled from the neighbours yet: its first mesh submit does that (G58).
	State->bWaterSettled = false;

	// Fire event
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelApply_Broadcast);
		OnChunkGenerated.Broadcast(ChunkCoord);
	}
	ApplyBroadcastSecondsThisTick += FPlatformTime::Seconds() - PartStart;

	UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d, %d, %d) generation complete"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
}

void UVoxelChunkManager::HandOffChunkScatter(const FIntVector& ChunkCoord, FVoxelChunkState& State)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("scatter"));
	if (!ScatterManager || !Configuration || !Configuration->bEnableScatter)
	{
		return;
	}
	// Scatter must classify against the terrain the player actually sees. When the chunk has edits (player dig/build, POI,
	// editor), merge them into a scratch copy so scatter extracts from edit-merged voxels: otherwise grass can cover a dug
	// cave opening or mushrooms can appear on a carved-flat surface.
	if (CVarScatterHandOffSnapshot.GetValueOnGameThread() != 0)
	{
		// The chunk's snapshot (G295): its own array shared copy-on-write (G71), its edit-merged copy built once per content
		// version and shared with the seams, or a far-compressed chunk's decode (G65). The extraction queued keeps it
		// instead of a copy of the voxels; a write to the chunk meanwhile (the water pull's flags) clones the array, so
		// scatter reads what it was handed, as with the copy.
		ScatterManager->HandOffChunkVoxels(ChunkCoord, GetVoxelSnapshot(ChunkCoord, State), State.Descriptor.ChunkSize,
			Configuration->VoxelSize);
	}
	else if (EditManager && EditManager->ChunkHasEdits(ChunkCoord))
	{
		TArray<FVoxelData> EditMergedVoxels = State.Descriptor.GetVoxelDataForRead();
		EditManager->ApplyEditsToVoxelData(ChunkCoord, EditMergedVoxels);
		ScatterManager->HandOffChunkVoxels(ChunkCoord, EditMergedVoxels, State.Descriptor.ChunkSize, Configuration->VoxelSize);
	}
	else if (State.Descriptor.IsCompact())
	{
		// A far-compressed chunk hands scatter its snapshot (decoded on a worker, prefetched when the chunk was queued for
		// its mesh) and stays compressed (G65).
		const TSharedPtr<const TArray<FVoxelData>> Snapshot = GetVoxelSnapshot(ChunkCoord, State);
		ScatterManager->HandOffChunkVoxels(ChunkCoord, *Snapshot, State.Descriptor.ChunkSize, Configuration->VoxelSize);
	}
	else
	{
		ScatterManager->HandOffChunkVoxels(ChunkCoord, State.Descriptor.GetVoxelDataForRead(), State.Descriptor.ChunkSize,
			Configuration->VoxelSize);
	}
}

void UVoxelChunkManager::ProcessEditScatterReaders()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessEditScatterReaders);
	if (EditScatterReaderChunks.Num() == 0)
	{
		EditScatterEditedChunks.Reset();
		return;
	}
	for (const FIntVector& Reader : EditScatterReaderChunks)
	{
		// An edited chunk re-extracts with its re-mesh, and its extraction launches after this edit: it reads it.
		if (EditScatterEditedChunks.Contains(Reader))
		{
			++EditScatterStats.ReadersFolded;
			continue;
		}
		// A chunk without voxel data has not been handed to scatter yet (its extraction reads the edit when it is), or is
		// on its way out.
		FVoxelChunkState* State = ChunkStates.Find(Reader);
		if (!State || !State->Descriptor.HasVoxelDataAvailable() || State->State == EChunkState::PendingUnload)
		{
			++EditScatterStats.ReadersWithoutData;
			continue;
		}
		// Its own voxels did not change, so no re-mesh: drop its scatter caches (the instances stay until the re-extraction
		// replaces them) and hand its voxels to scatter now. A re-mesh hand-off that follows finds its types done.
		ScatterManager->RegenerateChunkScatter(Reader);
		HandOffChunkScatter(Reader, *State);
		++EditScatterStats.ReadersReextracted;
	}
	EditScatterReaderChunks.Reset();
	EditScatterEditedChunks.Reset();
}

void UVoxelChunkManager::OnChunkMeshingComplete(const FIntVector& ChunkCoord)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_OnChunkMeshingComplete);
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || State->State != EChunkState::Meshing)
	{
		// State changed while mesh was in PendingMeshQueue (e.g., chunk re-queued for remesh
		// or marked for unload). Still submit the mesh to the renderer to keep the chunk visible,
		// but don't change chunk state — the new mesh cycle will handle the state transition.
		bool bMeshSubmitted = false;
		int32 SubmittedLOD = -1;
		int32 PreviousMeshedLOD = State ? State->MeshedLODLevel : -1;

		for (int32 i = PendingMeshQueue.Num() - 1; i >= 0; --i)
		{
			if (PendingMeshQueue[i].ChunkCoord == ChunkCoord)
			{
				if (MeshRenderer && State)
				{
					// Scatter hears of this submit too (world modes review G79): a chunk whose first mesh landed after it was
					// re-queued (a LOD change decided while the mesh was on a worker) went to the renderer here and never to
					// scatter, so its first extraction waited for its next mesh on the path below, the LOD refine near the
					// viewer, with every type landing at once. The hand-off reads the chunk's voxels, not this mesh, and a
					// chunk whose types are done takes nothing from it. A chunk on its way out is left alone.
					if (ScatterManager && Configuration && Configuration->bEnableScatter
						&& State->State != EChunkState::PendingUnload && State->State != EChunkState::Unloaded)
					{
						const double ScatT0 = FPlatformTime::Seconds();
						HandOffChunkScatter(ChunkCoord, *State);
						SubmitScatterSecondsThisTick += FPlatformTime::Seconds() - ScatT0;
					}

					// An LOD change (or a faded-in first appearance, P3) holds the swap until its seams land (see BeginSeamHold; R24).
					const bool bHoldForSeams = ShouldHoldForSeams(ChunkCoord, PreviousMeshedLOD,
						PendingMeshQueue[i].LODLevel, PendingMeshQueue[i].MeshData);
					if (bHoldForSeams)
					{
						MeshRenderer->SetChunkFadeHold(ChunkCoord, true);
					}

					// Entry is discarded right after — move the mesh data into the renderer
					const double RendT0 = FPlatformTime::Seconds();
					MeshRenderer->UpdateChunkMeshFromCPU(
						ChunkCoord,
						PendingMeshQueue[i].LODLevel,
						MoveTemp(PendingMeshQueue[i].MeshData));
					NoteFarFieldChunkChanged(ChunkCoord);
					SubmitRendererSecondsThisTick += FPlatformTime::Seconds() - RendT0;
					State->MeshedLODLevel = PendingMeshQueue[i].LODLevel;
					State->MeshSubmitSeconds = FPlatformTime::Seconds();
					NoteGenerationToMesh(*State);
					if (CollisionManager)
					{
						CollisionManager->NoteChunkMeshSubmitted(ChunkCoord, State->MeshedLODLevel);
					}
					// Rendered LOD known — refresh the seam registry (no-op if unchanged).
					if (SeamRegistry.IsValid())
					{
						SeamRegistry->UpdateChunkRenderedLOD(ChunkCoord, State->MeshedLODLevel);
					}
					if (bHoldForSeams)
					{
						BeginSeamHold(ChunkCoord);
					}
					BenchCounters.EverMeshed.Add(ChunkCoord);
					SubmittedLOD = PendingMeshQueue[i].LODLevel;
					bMeshSubmitted = true;
				}
				PendingMeshQueue.RemoveAtSwap(i, EAllowShrinking::No);
				UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d) mesh submitted despite state change (state=%d)"),
					ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, State ? static_cast<int32>(State->State) : -1);
				break;
			}
		}

		// Safety net: if chunk is in an unexpected state (not actively transitioning and not Loaded),
		// force it to Loaded to avoid permanently invisible chunks. (A chunk already Loaded needs
		// nothing more: the seam registry restaled its seams through UpdateChunkRenderedLOD above.)
		if (bMeshSubmitted && State &&
			State->State != EChunkState::PendingMeshing &&
			State->State != EChunkState::Meshing &&
			State->State != EChunkState::Loaded &&
			State->State != EChunkState::PendingUnload &&
			State->State != EChunkState::Unloaded)
		{
			UE_LOG(LogVoxelStreaming, Warning,
				TEXT("Chunk (%d,%d,%d) mesh submitted but chunk in unexpected state %d — forcing to Loaded"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, static_cast<int32>(State->State));
			LoadedChunkCoords.Add(ChunkCoord);
			NoteFarFieldChunkChanged(ChunkCoord);
			State->Descriptor.bIsDirty = false;
			SetChunkState(ChunkCoord, EChunkState::Loaded);
			OnChunkLoaded.Broadcast(ChunkCoord);
			RemeshIfEditedWhileMeshing(ChunkCoord);
		}

		return;
	}

	++TotalChunksMeshed;

	// Find mesh in pending queue (search from back since we pop from back)
	int32 PendingIndex = INDEX_NONE;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_FindPending);
		for (int32 i = PendingMeshQueue.Num() - 1; i >= 0; --i)
		{
			if (PendingMeshQueue[i].ChunkCoord == ChunkCoord)
			{
				PendingIndex = i;
				break;
			}
		}
	}

	if (PendingIndex != INDEX_NONE && MeshRenderer)
	{
		FPendingMeshData& PendingMesh = PendingMeshQueue[PendingIndex];
		const int32 PreviousMeshedLOD = State->MeshedLODLevel;

		// Notify scatter manager with voxel data for LOD-independent surface extraction. Scatter reads
		// the chunk's voxels, never the mesh: the interior mesh has no vertex in the cells along the
		// chunk's max faces, which belong to its seams (world modes review G27).
		if (ScatterManager && Configuration && Configuration->bEnableScatter)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_Scatter);
			const double ScatT0 = FPlatformTime::Seconds();
			HandOffChunkScatter(ChunkCoord, *State);
			SubmitScatterSecondsThisTick += FPlatformTime::Seconds() - ScatT0;
		}

		// An LOD change (or a faded-in first appearance, P3) holds the swap until its seams land (see BeginSeamHold; R24).
		bool bHoldForSeams = false;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_SeamHold);
			bHoldForSeams = ShouldHoldForSeams(ChunkCoord, PreviousMeshedLOD, PendingMesh.LODLevel, PendingMesh.MeshData);
			if (bHoldForSeams)
			{
				MeshRenderer->SetChunkFadeHold(ChunkCoord, true);
			}
		}

		// Send mesh to renderer (entry is discarded below — move the mesh data in)
		const double RendT0 = FPlatformTime::Seconds();
		MeshRenderer->UpdateChunkMeshFromCPU(
			ChunkCoord,
			PendingMesh.LODLevel,
			MoveTemp(PendingMesh.MeshData)
		);
		NoteFarFieldChunkChanged(ChunkCoord);
		SubmitRendererSecondsThisTick += FPlatformTime::Seconds() - RendT0;

		// Track which LOD is actually rendered so neighbors can read the correct
		// LOD level for MergeLODBoundaryCells and transition face setup.
		State->MeshedLODLevel = PendingMesh.LODLevel;
		State->MeshSubmitSeconds = FPlatformTime::Seconds();
		NoteGenerationToMesh(*State);
		if (CollisionManager)
		{
			CollisionManager->NoteChunkMeshSubmitted(ChunkCoord, State->MeshedLODLevel);
		}
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_SeamRegistry);
			// Rendered LOD known — refresh the seam registry (no-op if unchanged).
			if (SeamRegistry.IsValid())
			{
				SeamRegistry->UpdateChunkRenderedLOD(ChunkCoord, State->MeshedLODLevel);
			}
			if (bHoldForSeams)
			{
				BeginSeamHold(ChunkCoord);
			}
		}
		BenchCounters.EverMeshed.Add(ChunkCoord);

		// Propagate water flags from loaded neighbors into this chunk's voxel data
		// so caves connected across chunk boundaries receive consistent water flags.
		if (Configuration && (GetWaterLevels().HasWater() || HasWaterBodies()))
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_Water);
			const double WaterT0 = FPlatformTime::Seconds();
			uint8 FloodedFaces = 0;
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_Pull);
				PropagateWaterFromNeighbors(ChunkCoord, &FloodedFaces);
			}

			// The chunk's water is in place, the first time since its voxel data arrived: an edit that reached it before (a
			// POI's terraform or a dungeon stamp at stream-in, a save's edits) is scanned for voxels it opened to the sea now
			// (G58), and the faces it shares with chunks whose water is in place for edit water to cross (G59).
			const bool bWaterArrived = !State->bWaterSettled;
			State->bWaterSettled = true;
			if (WaterPropagation && bWaterArrived)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_Settled);
				WaterPropagation->OnChunkWaterSettled(ChunkCoord);
			}

			// Its neighbours that pulled before its water was there pull again (G70): across every face the first time (its
			// generated water arrived with it), else across the faces this pull flooded.
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_Repulls);
				QueueWaterRepulls(ChunkCoord, bWaterArrived ? 0x3F : FloodedFaces);
			}

			// Update this chunk's contribution to its 2D water tile
			if (UsesWaterTiles())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_Tile);
				UpdateWaterTileContribution(ChunkCoord);
			}
			SubmitWaterSecondsThisTick += FPlatformTime::Seconds() - WaterT0;
		}

		// Remove from pending queue — O(1) swap since order doesn't matter (accessed by coord); the mesh's arrays the
		// renderer did not take are freed here
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_FreeMesh);
		PendingMeshQueue.RemoveAtSwap(PendingIndex, EAllowShrinking::No);
	}
	else if (PendingIndex == INDEX_NONE)
	{
		// Safety net: chunk reached OnChunkMeshingComplete but had no pending mesh data.
		// Re-queue for meshing to avoid an invisible loaded chunk.
		UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d) completed meshing with no pending mesh data — re-queueing"),
			ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);
		FChunkLODRequest Request;
		Request.ChunkCoord = ChunkCoord;
		Request.LODLevel = State->LODLevel;
		Request.Priority = 80.0f;
		if (AddToMeshingQueue(Request))
		{
			SetChunkState(ChunkCoord, EChunkState::PendingMeshing);
		}
		return; // Don't set to Loaded — it needs to remesh first
	}

	// Mark as loaded
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelSubmit_Loaded);
	LoadedChunkCoords.Add(ChunkCoord);
	NoteFarFieldChunkChanged(ChunkCoord);
	State->Descriptor.bIsDirty = false;
	SetChunkState(ChunkCoord, EChunkState::Loaded);

	// Fire event
	OnChunkLoaded.Broadcast(ChunkCoord);

	UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d, %d, %d) loaded"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z);

	RemeshIfEditedWhileMeshing(ChunkCoord);
}

void UVoxelChunkManager::RemeshIfEditedWhileMeshing(const FIntVector& ChunkCoord)
{
	// Found again: an OnChunkLoaded listener may have changed ChunkStates.
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (State && State->bRemeshAfterMeshing && State->State == EChunkState::Loaded)
	{
		// The mesh that just landed was built before an edit reached the chunk (G57): mesh it again with the edit.
		State->bRemeshAfterMeshing = false;
		++MeshWorkStats.RemeshesAfterMeshing;
		MarkChunkDirty(ChunkCoord);
	}
}

bool UVoxelChunkManager::UsesWaterTiles() const
{
	// The tiles are XY columns meshed at the sea's plane; a planet's sea is a sphere (its surface is the world
	// actor's water sphere until SP-E2), so the tiles would draw in the wrong place there.
	return Configuration && GetWaterLevels().HasWater() && Configuration->WaterMeshMaterial
		&& Configuration->WorldMode != EWorldMode::SphericalPlanet;
}

bool UVoxelChunkManager::IsChunkAboveWaterTileLevel(const FIntVector& ChunkCoord) const
{
	if (!Configuration)
	{
		return false;
	}
	// World Z, as generation floods (G19).
	const FVector ChunkWorldPos = FVoxelCoordinates::ChunkToWorld(ChunkCoord, Configuration->ChunkSize, Configuration->VoxelSize) + Configuration->WorldOrigin;
	return ChunkWorldPos.Z > GetWaterTileGrid().GetTileLevel(FIntVector2(ChunkCoord.X, ChunkCoord.Y));
}

bool UVoxelChunkManager::WantsWetColumns(const FIntVector& ChunkCoord) const
{
	return CVarWaterTileMaskFromSummary.GetValueOnGameThread() != 0 && UsesWaterTiles() && !IsChunkAboveWaterTileLevel(ChunkCoord);
}

bool UVoxelChunkManager::PropagateWaterFromNeighbors(const FIntVector& ChunkCoord, uint8* OutFloodedFaces, int32* OutFloodedVoxels)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("water pull"));
	++WaterPullStats.Calls;
	if (OutFloodedFaces)
	{
		*OutFloodedFaces = 0;
	}
	if (OutFloodedVoxels)
	{
		*OutFloodedVoxels = 0;
	}
	// The water levels, taken once for the whole pull (the per-voxel tests below read this copy): the sea's, or where a
	// lake or a river reach may reach the chunk the levels gathered over it, read through the chunk's water columns
	// (the generation request's own gather and test, so the pull floods to the levels the fill did).
	const FVoxelWaterLevels SeaLevels = GetWaterLevels();
	FVoxelChunkWaterReader* const Reader = FindChunkWaterReader(ChunkCoord);
	const FVoxelWaterLevels& Water = Reader ? Reader->GetWater() : SeaLevels;
	if (!Configuration || !Water.HasWater())
	{
		return false;
	}

	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || !State->Descriptor.HasVoxelDataAvailable())
	{
		return false;
	}

	const int32 CS = Configuration->ChunkSize;
	const float VS = Configuration->VoxelSize;
	const int32 SliceSize = CS * CS;
	const FVector ChunkWorldPos = FVoxelCoordinates::ChunkToWorld(ChunkCoord, CS, VS);

	// "Below the water" as generation's fill pass tests it: under the surface of the body over the voxel (the sea's
	// plane, or a planet's sea sphere, SP-B8), in world space (the chunk grid is relative to WorldOrigin; a plane's
	// level is world Z, as the terrain's heights are, G19). The per-voxel test is the sample's cheap form; with a lake or
	// a river reach near, the voxel against the level over its own column (a down-line on a planet).
	const FVector VoxelOrigin = ChunkWorldPos + Configuration->WorldOrigin;
	auto IsBelowSea = [&Water, Reader, &VoxelOrigin, VS](int32 X, int32 Y, int32 Z)
	{
		return Reader ? Reader->IsVoxelUnder(FIntVector(X, Y, Z)) : Water.IsUnder(VoxelOrigin + FVector(X, Y, Z) * VS);
	};

	// Entirely above the water — no voxel can qualify as a seed (the per-voxel check
	// below rejects everything), so skip the 6-face boundary scan outright. This runs per
	// mesh submit and most submitted chunks are above the sea.
	const FBox VoxelBox(VoxelOrigin, VoxelOrigin + FVector((CS - 1) * VS));
	if (Water.IsAbove(VoxelBox))
	{
		return false;
	}
	++WaterPullStats.Scanned;

	// World Z levels: voxels above the highest water level over the chunk never seed — clamp the Z iteration up front
	// instead of rejecting them one by one. For the X/Y faces, loop axis B is Z. A sphere checks every voxel.
	const bool bLevelsAreZ = !Water.IsRadial();
	const double TopLevelZ = Water.GetRange(VoxelBox).MaxLevel;
	const int32 MaxSeedZ = bLevelsAreZ ? FMath::Clamp(FMath::FloorToInt32((TopLevelZ - VoxelOrigin.Z) / VS), 0, CS - 1) : CS - 1;

	// The seed search reads only (G65): a far-compressed chunk without edits through its snapshot (decoded on a worker,
	// usually prefetched when the chunk was queued), so a chunk no water flows into is neither expanded nor marked
	// mutated. The chunk's own array is taken for writing once a seed is found.
	auto ReadVoxels = [this](const FIntVector& Coord, FVoxelChunkState& ReadState,
		TSharedPtr<const TArray<FVoxelData>>& OutHold) -> const TArray<FVoxelData>&
	{
		if (ReadState.Descriptor.IsCompact() && !(EditManager && EditManager->ChunkHasEdits(Coord)))
		{
			OutHold = GetVoxelSnapshot(Coord, ReadState);
			return *OutHold;
		}
		return ReadState.Descriptor.GetVoxelDataForRead();
	};

	// The faces' summaries (G307): two faces' bits ANDed, the dry air on this side and the water across, and the level
	// tested only at the voxels left, instead of reading every voxel of the six faces. The same seeds in the same order as
	// the scan (bit A + B * CS: B outer, A inner). voxel.Water.FaceSummary 0, or voxel.Water.StridedScans 1, scans.
	const bool bStridedScans = CVarWaterStridedScans.GetValueOnGameThread() != 0;
	const bool bUseSummaries = !bStridedScans && CVarWaterFaceSummary.GetValueOnGameThread() != 0
		&& FVoxelChunkFaceSummary::SupportsChunkSize(CS);
	const bool bVerify = bUseSummaries && CVarWaterFaceSummaryVerify.GetValueOnGameThread() != 0;
	const bool bCensus = bUseSummaries && CVarWaterPullCensus.GetValueOnGameThread() != 0;
	const TSharedPtr<const FVoxelChunkFaceSummary> OwnSummary = bUseSummaries ? GetOrBuildFaceSummary(ChunkCoord, *State) : nullptr;

	TSharedPtr<const TArray<FVoxelData>> OwnHold;
	const TArray<FVoxelData>* OwnVoxels = nullptr;
	auto GetOwnVoxels = [&]() -> const TArray<FVoxelData>&
	{
		if (!OwnVoxels)
		{
			OwnVoxels = &ReadVoxels(ChunkCoord, *State, OwnHold);
		}
		return *OwnVoxels;
	};

	// Collect seed voxels from 6 face neighbors
	VoxelWaterPullFaces::FSeeds Found;
	// voxel.Water.FaceSummaryVerify: the scan's seeds beside the summaries', compared in order at the end.
	VoxelWaterPullFaces::FSeeds Verify;
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_PullFaces);

	static const FIntVector FaceOffsets[6] = {
		{1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}
	};

	for (int32 F = 0; F < 6; ++F)
	{
		const FIntVector NeighborCoord = ChunkCoord + FaceOffsets[F];
		FVoxelChunkState* NeighborState = ChunkStates.Find(NeighborCoord);
		if (!NeighborState || !NeighborState->Descriptor.HasVoxelDataAvailable())
		{
			continue;
		}

		// For face direction F, our boundary face against the neighbour's opposite one (e.g. +X: our X=CS-1, its X=0).
		const int32 MaxIdx = CS - 1;

		// +Z face: the whole plane sits at Z=MaxIdx — skip it when that plane is above water
		if (bLevelsAreZ && F == 4 && (VoxelOrigin.Z + MaxIdx * VS) > TopLevelZ)
		{
			continue;
		}
		++WaterPullStats.Faces;

		// X/Y faces iterate Z on axis B — only the underwater band can seed
		const int32 MaxB = (F < 4) ? MaxSeedZ : MaxIdx;
		const int32 SeedsBefore = Found.Order.Num();

		const TSharedPtr<const FVoxelChunkFaceSummary> NeighborSummary = OwnSummary.IsValid()
			? GetOrBuildFaceSummary(NeighborCoord, *NeighborState) : nullptr;
		if (OwnSummary.IsValid() && NeighborSummary.IsValid() && OwnSummary->ChunkSize == CS && NeighborSummary->ChunkSize == CS)
		{
			++WaterPullStats.SummaryFaces;
			const int64 Tests = VoxelWaterPullFaces::SummaryFace(*OwnSummary, *NeighborSummary, F, MaxB, IsBelowSea, Found);
			WaterPullStats.LevelTests += Tests;
			const int32 Opposite = FVoxelChunkFaceSummary::OppositeFace(F);
			if (OwnSummary->GetKind(F, FVoxelChunkFaceSummary::Dry) == FVoxelChunkFaceSummary::EMaskKind::None
				|| NeighborSummary->GetKind(Opposite, FVoxelChunkFaceSummary::Water) == FVoxelChunkFaceSummary::EMaskKind::None)
			{
				++WaterPullStats.SummaryFacesEmpty;
			}
			if (bCensus)
			{
				bool bDryUnder = false;
				bool bWaterAcross = false;
				VoxelWaterPullFaces::CensusFace(*OwnSummary, *NeighborSummary, F, MaxB, IsBelowSea, bDryUnder, bWaterAcross);
				WaterPullStats.CensusDryUnderFaces += bDryUnder ? 1 : 0;
				WaterPullStats.CensusWaterFaces += bWaterAcross ? 1 : 0;
				WaterPullStats.CensusBothFaces += (bDryUnder && bWaterAcross) ? 1 : 0;
			}
			if (bVerify)
			{
				TSharedPtr<const TArray<FVoxelData>> NeighborHold;
				VoxelWaterPullFaces::ScanFace(GetOwnVoxels(), ReadVoxels(NeighborCoord, *NeighborState, NeighborHold), CS, F, MaxB,
					false, IsBelowSea, Verify);
			}
		}
		else
		{
			++WaterPullStats.VoxelFaces;
			if (bUseSummaries)
			{
				++WaterPullStats.SummaryPendingFaces;
			}
			TSharedPtr<const TArray<FVoxelData>> NeighborHold;
			WaterPullStats.LevelTests += VoxelWaterPullFaces::ScanFace(GetOwnVoxels(), ReadVoxels(NeighborCoord, *NeighborState, NeighborHold),
				CS, F, MaxB, bStridedScans, IsBelowSea, Found);
			if (bVerify)
			{
				// A face scanned is its own check.
				for (int32 I = SeedsBefore; I < Found.Order.Num(); ++I)
				{
					Verify.Add(Found.Order[I]);
				}
			}
		}
		if (Found.Order.Num() > SeedsBefore)
		{
			++WaterPullStats.SeedFaces;
		}
	}

	if (bVerify)
	{
		++WaterPullStats.Verified;
		if (Verify.Order != Found.Order)
		{
			++WaterPullStats.VerifyMismatches;
			UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d): the water pull's face summaries gave %d seeds, the scan %d (voxel.Water.FaceSummaryVerify)"),
				ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Found.Order.Num(), Verify.Order.Num());
		}
	}

	TArray<int32> Seeds = MoveTemp(Found.Order);

	if (Seeds.Num() == 0)
	{
		return false;
	}
	++WaterPullStats.SeededPulls;
	WaterPullStats.Seeds += Seeds.Num();

	// The flags go into the voxel array without a ContentVersion bump (GetVoxelDataMutable): an edit-merged snapshot
	// built before them would lack them, and the water tile reads one for a chunk with edits (G59). Dropped before the
	// write, so a snapshot sharing the resident array (G71) does not make the write clone it unless a job still holds it.
	OwnHold.Reset();
	OwnVoxels = nullptr;
	SnapshotCounters.RemovedOnWater += VoxelSnapshotCache.Remove(ChunkCoord);
	FaceSlabsCache.Remove(ChunkCoord);

	// Water flows in: write the seeds' flags into the chunk's own array, and flood from them. The write drops the array's
	// face summary; the one it held before is brought up to date with the voxels flagged after the flood (G307), its water
	// tile's column mask too when it holds one (F3).
	const TSharedPtr<const FVoxelChunkFaceSummary> SummaryBefore = State->Descriptor.FaceSummary;
	TArray<FVoxelData>& VoxelData = State->Descriptor.GetVoxelDataMutable();
	for (const int32 SeedIdx : Seeds)
	{
		VoxelData[SeedIdx].SetWaterFlag(true);
	}

	// BFS flood fill from seeds (same algorithm as ApplyWaterFillPass Phase 2)
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_PullFlood);
	const int32 NumSeeds = Seeds.Num();
	TArray<int32> BFSQueue = MoveTemp(Seeds);
	int32 QueueHead = 0;

	static constexpr int32 DX[6] = { 1, -1,  0,  0,  0,  0 };
	static constexpr int32 DY[6] = { 0,  0,  1, -1,  0,  0 };
	static constexpr int32 DZ[6] = { 0,  0,  0,  0,  1, -1 };

	while (QueueHead < BFSQueue.Num())
	{
		const int32 CurrentIdx = BFSQueue[QueueHead++];
		const int32 CZ = CurrentIdx / SliceSize;
		const int32 CY = (CurrentIdx - CZ * SliceSize) / CS;
		const int32 CX = CurrentIdx - CZ * SliceSize - CY * CS;

		for (int32 D = 0; D < 6; ++D)
		{
			const int32 NX = CX + DX[D];
			const int32 NY = CY + DY[D];
			const int32 NZ = CZ + DZ[D];

			if (NX < 0 || NX >= CS || NY < 0 || NY >= CS || NZ < 0 || NZ >= CS)
			{
				continue;
			}

			const int32 NeighborIdx = NX + NY * CS + NZ * SliceSize;
			FVoxelData& Neighbor = VoxelData[NeighborIdx];

			if (Neighbor.IsSolid() || Neighbor.HasWaterFlag())
			{
				continue;
			}

			if (!IsBelowSea(NX, NY, NZ))
			{
				continue;
			}

			Neighbor.SetWaterFlag(true);
			BFSQueue.Add(NeighborIdx);
		}
	}
	if (SummaryBefore.IsValid())
	{
		State->Descriptor.SetFaceSummary(SummaryBefore->WithWaterAdded(BFSQueue, VoxelData));
	}

	UE_LOG(LogVoxelStreaming, Verbose, TEXT("Chunk (%d,%d,%d): PropagateWaterFromNeighbors — %d seeds, %d total propagated"),
		ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, NumSeeds, BFSQueue.Num());

	// The faces the flood reached (the neighbours there may pull it on: G70). The queue holds every voxel it flagged.
	if (OutFloodedFaces)
	{
		uint8 Faces = 0;
		for (const int32 Idx : BFSQueue)
		{
			const int32 Z = Idx / SliceSize;
			const int32 Y = (Idx - Z * SliceSize) / CS;
			const int32 X = Idx - Z * SliceSize - Y * CS;
			Faces |= (X == CS - 1 ? 1 : 0) | (X == 0 ? 2 : 0) | (Y == CS - 1 ? 4 : 0) | (Y == 0 ? 8 : 0)
				| (Z == CS - 1 ? 16 : 0) | (Z == 0 ? 32 : 0);
			if (Faces == 0x3F)
			{
				break;
			}
		}
		*OutFloodedFaces = Faces;
	}
	if (OutFloodedVoxels)
	{
		*OutFloodedVoxels = BFSQueue.Num();
	}

	return true;
}

TSharedPtr<const FVoxelChunkFaceSummary> UVoxelChunkManager::GetOrBuildFaceSummary(const FIntVector& ChunkCoord, FVoxelChunkState& State)
{
	if (State.Descriptor.FaceSummary.IsValid())
	{
		return State.Descriptor.FaceSummary;
	}
	const int32 CS = State.Descriptor.ChunkSize;
	if (!FVoxelChunkFaceSummary::SupportsChunkSize(CS) || !State.Descriptor.HasVoxelDataAvailable())
	{
		return nullptr;
	}
	// On its way from a worker (LaunchFaceSummaryBuild): the pull scans this chunk's faces meanwhile.
	if (FaceSummaryBuildsInFlight.Contains(ChunkCoord))
	{
		return nullptr;
	}
	// The voxels the pull reads (G65): a far-compressed chunk without edits through its snapshot, else its own array (the
	// generated voxels either way; the summary describes them, and the descriptor keeps it until a write).
	TSharedPtr<const FVoxelChunkFaceSummary> Built;
	if (State.Descriptor.Residency == EVoxelDataResidency::Uniform && State.Descriptor.bUniformValueValid)
	{
		Built = FVoxelChunkFaceSummary::BuildUniform(State.Descriptor.UniformValue, CS);
	}
	else if (State.Descriptor.IsCompact() && !(EditManager && EditManager->ChunkHasEdits(ChunkCoord)))
	{
		if (const TSharedPtr<const TArray<FVoxelData>> Snapshot = GetVoxelSnapshot(ChunkCoord, State))
		{
			Built = FVoxelChunkFaceSummary::Build(*Snapshot, CS);
		}
	}
	else
	{
		Built = FVoxelChunkFaceSummary::Build(State.Descriptor.GetVoxelDataForRead(), CS);
	}
	if (Built.IsValid())
	{
		++WaterPullStats.SummariesBuilt;
		State.Descriptor.SetFaceSummary(Built);
	}
	return Built;
}

void UVoxelChunkManager::LaunchFaceSummaryBuild(const FIntVector& ChunkCoord, FVoxelChunkState& State, bool bWithWetColumns)
{
	FChunkDescriptor& D = State.Descriptor;
	const int32 CS = D.ChunkSize;
	if (!FVoxelChunkFaceSummary::SupportsChunkSize(CS))
	{
		return;
	}
	// A uniform chunk's summary reads no voxel.
	if (D.Residency == EVoxelDataResidency::Uniform && D.bUniformValueValid)
	{
		D.SetFaceSummary(FVoxelChunkFaceSummary::BuildUniform(D.UniformValue, CS, bWithWetColumns));
		return;
	}
	if (!D.IsVoxelDataResident())
	{
		return; // a compact chunk: built when a pull needs it (GetOrBuildFaceSummary)
	}
	// The worker holds the resident array (shared copy-on-write, G71): a write before its summary is installed clones the
	// array, so the summary is installed only while the chunk's array is still the one it read.
	const TSharedPtr<const TArray<FVoxelData>> Shared = D.ShareVoxelData();
	if (!Shared.IsValid())
	{
		return;
	}
	++FaceSummaryBuildsInFlight.FindOrAdd(ChunkCoord);
	++WaterPullStats.SummariesLaunched;
	TWeakObjectPtr<UVoxelChunkManager> WeakThis(this);
	Async(EAsyncExecution::ThreadPool, [WorkerGuard = FVoxelWorkerJobGuard(WorkerJobs), WeakThis, ChunkCoord, CS, Shared, bWithWetColumns]()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_FaceSummary);
		FFaceSummaryBuildResult Result;
		Result.ChunkCoord = ChunkCoord;
		Result.Voxels = Shared;
		Result.Summary = FVoxelChunkFaceSummary::Build(*Shared, CS, bWithWetColumns);
		if (UVoxelChunkManager* This = WeakThis.Get())
		{
			This->CompletedFaceSummaries.Enqueue(MoveTemp(Result));
		}
	});
}

void UVoxelChunkManager::ProcessCompletedFaceSummaries()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessFaceSummaries);
	FFaceSummaryBuildResult Result;
	while (CompletedFaceSummaries.Dequeue(Result))
	{
		if (int32* InFlight = FaceSummaryBuildsInFlight.Find(Result.ChunkCoord))
		{
			if (--*InFlight <= 0)
			{
				FaceSummaryBuildsInFlight.Remove(Result.ChunkCoord);
			}
		}
		// Installed only on the array it was built from: a write since cloned the array (the result holds it), a new
		// generation or a residency change replaced it. A summary already there (the flood's) is kept.
		FVoxelChunkState* State = ChunkStates.Find(Result.ChunkCoord);
		if (State && Result.Summary.IsValid() && !State->Descriptor.FaceSummary.IsValid()
			&& State->Descriptor.SharesVoxelArray(Result.Voxels.Get()))
		{
			State->Descriptor.SetFaceSummary(MoveTemp(Result.Summary));
			++WaterPullStats.SummariesInstalled;
		}
		else
		{
			++WaterPullStats.SummariesDiscarded;
		}
	}
}

UVoxelChunkManager::FFaceSummaryMemory UVoxelChunkManager::GetFaceSummaryMemory() const
{
	FFaceSummaryMemory Out;
	for (const TPair<FIntVector, FVoxelChunkState>& Pair : ChunkStates)
	{
		const FChunkDescriptor& D = Pair.Value.Descriptor;
		if (!D.HasVoxelDataAvailable())
		{
			continue;
		}
		++Out.ChunksWithData;
		if (!D.FaceSummary.IsValid())
		{
			continue;
		}
		++Out.ChunksWithSummary;
		Out.Bytes += static_cast<int64>(D.FaceSummary->GetAllocatedSize());
		for (int32 Slot = 0; Slot < FVoxelChunkFaceSummary::NumFaces * 2; ++Slot)
		{
			switch (D.FaceSummary->Kinds[Slot])
			{
			case FVoxelChunkFaceSummary::EMaskKind::None: ++Out.MasksNone; break;
			case FVoxelChunkFaceSummary::EMaskKind::All: ++Out.MasksAll; break;
			default: ++Out.MasksBits; break;
			}
		}
	}
	return Out;
}

// ==================== 2D Water Tile System ====================

void UVoxelChunkManager::QueueWaterRepulls(const FIntVector& ChunkCoord, uint8 FaceMask)
{
	const FVoxelWaterLevels WaterLevels = GetWaterLevels();
	if (FaceMask == 0 || !Configuration || !(WaterLevels.HasWater() || HasWaterBodies()))
	{
		return;
	}
	static const FIntVector FaceOffsets[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
	const int32 CS = Configuration->ChunkSize;
	const float VS = Configuration->VoxelSize;
	for (int32 F = 0; F < 6; ++F)
	{
		if (!(FaceMask & (1 << F)))
		{
			continue;
		}
		const FIntVector Neighbour = ChunkCoord + FaceOffsets[F];
		const FVoxelChunkState* NeighbourState = ChunkStates.Find(Neighbour);
		// A neighbour that has not pulled yet does when its mesh lands, and reads this chunk's water then.
		if (!NeighbourState || !NeighbourState->bWaterSettled || !NeighbourState->Descriptor.HasVoxelDataAvailable())
		{
			continue;
		}
		// Wholly above the water: nothing to flood (PropagateWaterFromNeighbors' own test, on the levels over the neighbour).
		const FVector VoxelOrigin = FVoxelCoordinates::ChunkToWorld(Neighbour, CS, VS) + Configuration->WorldOrigin;
		const FVoxelChunkWaterReader* const NeighbourReader = FindChunkWaterReader(Neighbour);
		if ((NeighbourReader ? NeighbourReader->GetWater() : WaterLevels).IsAbove(FBox(VoxelOrigin, VoxelOrigin + FVector((CS - 1) * VS))))
		{
			continue;
		}
		bool bAlreadyQueued = false;
		WaterRepullSet.Add(Neighbour, &bAlreadyQueued);
		if (!bAlreadyQueued)
		{
			WaterRepullQueue.Add(Neighbour);
			++WaterRepullStats.Queued;
		}
	}
}

void UVoxelChunkManager::ProcessWaterRepulls()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessWaterRepulls);
	// About a millisecond a tick, at least one pull: a pull without seeds reads only its six faces, one that floods a chunk
	// runs a BFS over it. First in, first out, so a flood spreads ring by ring.
	const double Deadline = FPlatformTime::Seconds() + 0.001;
	int32 Index = 0;
	for (; Index < WaterRepullQueue.Num(); ++Index)
	{
		if (Index > 0 && FPlatformTime::Seconds() > Deadline)
		{
			break;
		}
		const FIntVector ChunkCoord = WaterRepullQueue[Index];
		WaterRepullSet.Remove(ChunkCoord);
		FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
		// Only a Loaded chunk: one queued for a mesh or meshing pulls when that mesh lands, and its voxels are not written
		// while a job may read them.
		if (!State || !State->Descriptor.HasVoxelDataAvailable() || !State->bWaterSettled || State->State != EChunkState::Loaded)
		{
			++WaterRepullStats.Skipped;
			continue;
		}
		++WaterRepullStats.Run;
		++WaterPullStats.RepullCalls;
		uint8 FloodedFaces = 0;
		int32 FloodedVoxels = 0;
		if (PropagateWaterFromNeighbors(ChunkCoord, &FloodedFaces, &FloodedVoxels))
		{
			++WaterRepullStats.Flooded;
			WaterRepullStats.FloodedVoxels += FloodedVoxels;
			if (UsesWaterTiles())
			{
				UpdateWaterTileContribution(ChunkCoord);
			}
			QueueWaterRepulls(ChunkCoord, FloodedFaces);
		}
	}
	WaterRepullQueue.RemoveAt(0, Index, EAllowShrinking::No);
}

void UVoxelChunkManager::UpdateWaterTileContribution(const FIntVector& ChunkCoord)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("water tile"));
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || !State->Descriptor.HasVoxelDataAvailable())
	{
		return;
	}

	const int32 CS = State->Descriptor.ChunkSize;

	// Chunks entirely above the water level cannot hold water flags — skip the full-volume
	// column scan (this runs per mesh submit) and just clear any stale contribution.
	if (IsChunkAboveWaterTileLevel(ChunkCoord))
	{
		RemoveWaterTileContribution(ChunkCoord);
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_TileMask);
	TArray<bool> PartialMask;
	PartialMask.SetNumZeroed(CS * CS);

	// The water as it is: an edit-driven flood puts its flags in the edit layer (UVoxelWaterPropagation), so a chunk with
	// edits builds its columns from the edit-merged voxels, which a dug channel's water and a filled sea's rock are part of
	// (G59). The snapshot is the one the seam jobs read for this content version; most chunks have no edits.
	const bool bHasEdits = EditManager && EditManager->ChunkHasEdits(ChunkCoord);
	auto ScanColumns = [this, &ChunkCoord, State, CS, bHasEdits](TArray<bool>& OutMask)
	{
		TSharedPtr<const TArray<FVoxelData>> EditMerged;
		if (bHasEdits)
		{
			EditMerged = GetVoxelSnapshot(ChunkCoord);
		}
		else if (State->Descriptor.IsCompact())
		{
			// A far-compressed chunk reads its snapshot (the generated voxels, no edits), decoded on a worker (G65).
			EditMerged = GetVoxelSnapshot(ChunkCoord, *State);
		}
		const TArray<FVoxelData>& MaskVoxels = EditMerged.IsValid() ? *EditMerged : State->Descriptor.GetVoxelDataForRead();
		return CVarWaterStridedScans.GetValueOnGameThread() != 0
			? FVoxelWaterMesher::BuildColumnMaskByColumn(MaskVoxels, CS, OutMask)
			: FVoxelWaterMesher::BuildColumnMask(MaskVoxels, CS, OutMask);
	};
	// The mask built with the chunk's face summary off the game thread (F3): the summary describes the generated voxels
	// exactly (every write of them drops it; the pull's flood brings its mask up to date), so for a chunk without edits it
	// is the scan's. A chunk with edits, a summary without the mask (built on the game thread, launched with the cvar 0 or
	// over the level), or none yet, scans.
	const TSharedPtr<const FVoxelChunkFaceSummary>& Summary = State->Descriptor.FaceSummary;
	bool bAnyWater;
	if (CVarWaterTileMaskFromSummary.GetValueOnGameThread() != 0 && !bHasEdits && Summary.IsValid() && Summary->HasWetColumns())
	{
		bAnyWater = Summary->CopyWetColumns(PartialMask);
		++WaterPullStats.TileMasksFromSummary;
		if (CVarWaterFaceSummaryVerify.GetValueOnGameThread() != 0)
		{
			TArray<bool> Scanned;
			Scanned.SetNumZeroed(CS * CS);
			const bool bScannedAny = ScanColumns(Scanned);
			++WaterPullStats.TileMasksVerified;
			if (bScannedAny != bAnyWater || Scanned != PartialMask)
			{
				++WaterPullStats.TileMaskVerifyMismatches;
				int32 Differ = 0;
				for (int32 I = 0; I < CS * CS; ++I)
				{
					Differ += Scanned[I] != PartialMask[I] ? 1 : 0;
				}
				UE_LOG(LogVoxelStreaming, Warning, TEXT("Chunk (%d,%d,%d): the water tile's column mask from the face summary differs from the scan in %d columns (any water %d against %d; voxel.Water.FaceSummaryVerify)"),
					ChunkCoord.X, ChunkCoord.Y, ChunkCoord.Z, Differ, bAnyWater ? 1 : 0, bScannedAny ? 1 : 0);
			}
		}
	}
	else
	{
		bAnyWater = ScanColumns(PartialMask);
		++WaterPullStats.TileMasksScanned;
	}

	// The tiles are the sea's (the hydrology plan's section 5.5): a column whose level is not the sea's, a lake's or a
	// river reach's, adds nothing to the mask. Its water is drawn by the body's own mesh. Only a chunk a body may reach
	// has a reader of its water columns; every other chunk's mask is as it was.
	if (bAnyWater)
	{
		if (FVoxelChunkWaterReader* Reader = FindChunkWaterReader(ChunkCoord))
		{
			const FVoxelSeaSurface& Sea = Reader->GetWater().GetSea();
			const float SeaLevel = static_cast<float>(Sea.PlaneZ);
			bAnyWater = false;
			for (int32 Y = 0; Y < CS; ++Y)
			{
				for (int32 X = 0; X < CS; ++X)
				{
					bool& bWet = PartialMask[X + Y * CS];
					if (bWet && !(Sea.bEnabled && Reader->GetRowOf(FIntVector(X, Y, 0)).Y == SeaLevel))
					{
						bWet = false;
					}
					bAnyWater |= bWet;
				}
			}
		}
	}

	if (bAnyWater)
	{
		// A new tile: the far field's edge patches over this column hide their sea under it (WM-MP1), so they re-select
		// (the far field re-reads the window on a chunk-state version change).
		if (WaterTiles.Contribute(ChunkCoord, MoveTemp(PartialMask)))
		{
			++ChunkStateVersion;
		}
	}
	else
	{
		// No water in this chunk — only touch the tile if a stale contribution needs removing.
		// (Previously this dirtied the tile unconditionally, so every dry-chunk remesh forced a
		// spurious water tile rebuild in ProcessDirtyWaterTiles.)
		RemoveWaterTileContribution(ChunkCoord);
	}
}

bool UVoxelChunkManager::HasWaterTile(const FIntPoint& Column) const
{
	return WaterTiles.Has(Column);
}

bool UVoxelChunkManager::GetWaterTileColumn(const FVector& WorldPosition, TArray<int32>& OutWetChunkZ) const
{
	OutWetChunkZ.Reset();
	if (!Configuration)
	{
		return false;
	}
	return WaterTiles.GetColumn(WorldPosition, GetWaterTileGrid(), OutWetChunkZ);
}

void UVoxelChunkManager::AuditWaterTiles(int32 MaxList, const FIntPoint& DetailColumn)
{
	if (!Configuration || !UsesWaterTiles())
	{
		UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.Water.TileAudit: no water tiles in this world."));
		return;
	}
	const int32 CS = Configuration->ChunkSize;
	const double VS = Configuration->VoxelSize;
	const double ChunkWorld = CS * VS;
	// The audit compares every tile against the one sea plane (the levels' range over the whole world).
	const double WaterZ = GetWaterLevels().GetRange(FVoxelWaterLevels::WholeWorld()).GetLevel();
	const int32 WaterLayer = FMath::FloorToInt32((WaterZ - Configuration->WorldOrigin.Z) / ChunkWorld);

	struct FColumnAudit
	{
		FIntVector2 Tile = FIntVector2(0, 0);
		bool bTile = false;
		int32 Wet = 0;
		int32 ShouldBeWet = 0;
		int32 Missing = 0;
		int32 Extra = 0;
	};
	// Every chunk column with a tile or a loaded chunk at the water plane's layer.
	TSet<FIntVector2> Columns;
	for (const TPair<FIntVector, FVoxelChunkState>& Pair : ChunkStates)
	{
		if (Pair.Key.Z == WaterLayer && Pair.Value.Descriptor.HasVoxelDataAvailable())
		{
			Columns.Add(FIntVector2(Pair.Key.X, Pair.Key.Y));
		}
	}
	for (const TPair<FIntVector2, FVoxelWaterTiles::FTile>& Pair : WaterTiles.GetTiles())
	{
		Columns.Add(Pair.Key);
	}
	TArray<FColumnAudit> Audits;
	int64 TotalWet = 0, TotalShould = 0, TotalMissing = 0, TotalExtra = 0;
	int32 NoTileColumns = 0, NoTileMissing = 0, ColumnsMissing = 0;
	for (const FIntVector2& TileCoord : Columns)
	{
		FColumnAudit A;
		A.Tile = TileCoord;
		const FVoxelWaterTiles::FTile* Tile = WaterTiles.Find(TileCoord);
		A.bTile = Tile != nullptr;
		TArray<bool> Wet;
		Wet.SetNumZeroed(CS * CS);
		if (Tile)
		{
			for (const TPair<int32, TArray<bool>>& Layer : Tile->PartialMasks)
			{
				for (int32 I = 0; I < CS * CS && I < Layer.Value.Num(); ++I)
				{
					Wet[I] = Wet[I] || Layer.Value[I];
				}
			}
		}
		for (int32 Y = 0; Y < CS; ++Y)
		{
			for (int32 X = 0; X < CS; ++X)
			{
				const double WX = Configuration->WorldOrigin.X + (static_cast<double>(TileCoord.X) * CS + X + 0.5) * VS;
				const double WY = Configuration->WorldOrigin.Y + (static_cast<double>(TileCoord.Y) * CS + Y + 0.5) * VS;
				// The height: a water body's footprint has no relief (amplitude 0 there), so the count is the same and the audit
				// does not pay a walk of the relief for every column (D233).
				const double Ground = GetGeneratedHeightPoint(FVector(WX, WY, 0.0)).Z;
				const bool bShould = Ground < WaterZ - VS; // at least a voxel of water over the ground
				const bool bWet = Wet[X + Y * CS];
				A.Wet += bWet ? 1 : 0;
				A.ShouldBeWet += bShould ? 1 : 0;
				A.Missing += (bShould && !bWet) ? 1 : 0;
				A.Extra += (bWet && Ground > WaterZ + VS) ? 1 : 0;
			}
		}
		TotalWet += A.Wet;
		TotalShould += A.ShouldBeWet;
		TotalMissing += A.Missing;
		TotalExtra += A.Extra;
		if (!A.bTile)
		{
			++NoTileColumns;
			NoTileMissing += A.Missing;
		}
		ColumnsMissing += A.Missing > 0 ? 1 : 0;
		Audits.Add(A);
	}
	Audits.Sort([](const FColumnAudit& L, const FColumnAudit& R) { return L.Missing > R.Missing; });
	UE_LOG(LogVoxelStreaming, Warning,
		TEXT("voxel.Water.TileAudit: water plane Z %.0f (chunk layer %d); %d chunk columns (%d tiles, %d loaded at the plane's layer with no tile); voxel columns wet %lld, under the plane by a voxel or more %lld, missing (under the plane, dry) %lld in %d chunk columns (%d of them in columns with no tile), extra (wet over the plane) %lld"),
		WaterZ, WaterLayer, Columns.Num(), WaterTiles.Num(), NoTileColumns, TotalWet, TotalShould, TotalMissing, ColumnsMissing, NoTileMissing, TotalExtra);

	int32 Listed = 0;
	for (const FColumnAudit& A : Audits)
	{
		const bool bDetail = DetailColumn.X == A.Tile.X && DetailColumn.Y == A.Tile.Y;
		if (!bDetail && (A.Missing == 0 || Listed >= MaxList))
		{
			continue;
		}
		if (!bDetail)
		{
			++Listed;
		}
		const double CX = Configuration->WorldOrigin.X + (A.Tile.X + 0.5) * ChunkWorld;
		const double CY = Configuration->WorldOrigin.Y + (A.Tile.Y + 0.5) * ChunkWorld;
		UE_LOG(LogVoxelStreaming, Warning, TEXT("  chunk column (%d, %d) centre (%.0f, %.0f): tile %s; wet %d, under the plane %d, missing %d, extra %d"),
			A.Tile.X, A.Tile.Y, CX, CY, A.bTile ? TEXT("yes") : TEXT("NO"), A.Wet, A.ShouldBeWet, A.Missing, A.Extra);
		const FVoxelWaterTiles::FTile* Tile = WaterTiles.Find(A.Tile);
		if (Tile && MeshRenderer)
		{
			FString RendererLine;
			MeshRenderer->GetWaterTileDrawInfo(A.Tile, RendererLine);
			UE_LOG(LogVoxelStreaming, Warning, TEXT("    tile dirty %s, in the dirty queue %s; renderer: %s"),
				Tile->bDirty ? TEXT("yes") : TEXT("no"), WaterTiles.IsQueued(A.Tile) ? TEXT("yes") : TEXT("no"), *RendererLine);
		}
		for (TPair<FIntVector, FVoxelChunkState>& Pair : ChunkStates)
		{
			if (Pair.Key.X != A.Tile.X || Pair.Key.Y != A.Tile.Y)
			{
				continue;
			}
			const FIntVector Coord = Pair.Key;
			FVoxelChunkState& State = Pair.Value;
			const TCHAR* Residency = TEXT("?");
			switch (State.Descriptor.Residency)
			{
			case EVoxelDataResidency::Resident: Residency = TEXT("resident"); break;
			case EVoxelDataResidency::Uniform: Residency = TEXT("uniform"); break;
			case EVoxelDataResidency::Compressed: Residency = TEXT("compressed"); break;
			default: Residency = TEXT("empty"); break;
			}
			int32 StoredWet = -1;
			const TArray<bool>* Stored = Tile ? Tile->PartialMasks.Find(Coord.Z) : nullptr;
			if (Stored)
			{
				StoredWet = 0;
				for (const bool B : *Stored)
				{
					StoredWet += B ? 1 : 0;
				}
			}
			// The mask rebuilt from the chunk's voxels, as UpdateWaterTileContribution reads them.
			int32 FreshWet = -1, Stale = 0, FreshMissing = 0;
			if (State.Descriptor.HasVoxelDataAvailable())
			{
				TSharedPtr<const TArray<FVoxelData>> EditMerged;
				if (EditManager && EditManager->ChunkHasEdits(Coord))
				{
					EditMerged = GetVoxelSnapshot(Coord);
				}
				else if (State.Descriptor.IsCompact())
				{
					EditMerged = GetVoxelSnapshot(Coord, State);
				}
				TArray<bool> Fresh;
				Fresh.SetNumZeroed(CS * CS);
				FVoxelWaterMesher::BuildColumnMask(EditMerged.IsValid() ? *EditMerged : State.Descriptor.GetVoxelDataForRead(), CS, Fresh);
				FreshWet = 0;
				for (int32 Y = 0; Y < CS; ++Y)
				{
					for (int32 X = 0; X < CS; ++X)
					{
						const int32 I = X + Y * CS;
						FreshWet += Fresh[I] ? 1 : 0;
						if (Stored && (*Stored)[I] != Fresh[I])
						{
							++Stale;
						}
						if (!Stored && Fresh[I])
						{
							++Stale; // a contribution the tile never received
						}
						if (Coord.Z == WaterLayer && !Fresh[I])
						{
							const double WX = Configuration->WorldOrigin.X + (static_cast<double>(Coord.X) * CS + X + 0.5) * VS;
							const double WY = Configuration->WorldOrigin.Y + (static_cast<double>(Coord.Y) * CS + Y + 0.5) * VS;
							// The height, as the audit's first walk reads it (a water footprint has no relief)
							FreshMissing += GetGeneratedHeightPoint(FVector(WX, WY, 0.0)).Z < WaterZ - VS ? 1 : 0;
						}
					}
				}
			}
			UE_LOG(LogVoxelStreaming, Warning, TEXT("    layer Z %d: state %d, %s (version %u), edits %s, water settled %s, LOD %d (meshed %d); stored mask wet %d; rebuilt wet %d, stale (stored != rebuilt) %d%s"),
				Coord.Z, static_cast<int32>(State.State), Residency, State.Descriptor.ContentVersion,
				(EditManager && EditManager->ChunkHasEdits(Coord)) ? TEXT("yes") : TEXT("no"), State.bWaterSettled ? TEXT("yes") : TEXT("no"),
				State.LODLevel, State.MeshedLODLevel, StoredWet, FreshWet, Stale,
				Coord.Z == WaterLayer ? *FString::Printf(TEXT(", under the plane with no water flag in the voxels %d"), FreshMissing) : TEXT(""));
		}
	}
}

int32 UVoxelChunkManager::ResendWaterTiles()
{
	WaterTiles.MarkAllDirty();
	return WaterTiles.Num();
}

void UVoxelChunkManager::RemoveWaterTileContribution(const FIntVector& ChunkCoord)
{
	// A tile that goes with its last contributor: the far field's edge patches over this column drew no sea under it
	// (WM-MP1): a chunk-state version change has them re-select.
	if (WaterTiles.Remove(ChunkCoord, MeshRenderer))
	{
		++ChunkStateVersion;
	}
}

void UVoxelChunkManager::RecoverLostRenderData()
{
	TArray<FIntVector> LostChunks;
	if (!MeshRenderer || !MeshRenderer->ConsumeLostRenderData(LostChunks))
	{
		return;
	}

	// Chunks still in the pipeline submit to the new proxy on their own; a Loaded chunk's mesh is the one lost.
	int32 Remeshed = 0;
	for (const FIntVector& Coord : LostChunks)
	{
		if (GetChunkState(Coord) == EChunkState::Loaded)
		{
			MarkChunkDirty(Coord);
			++Remeshed;
			if (!bStreamingEnabled)
			{
				PausedRemeshChunks.Add(Coord);
			}
		}
	}
	bPausedRemeshActive |= !bStreamingEnabled;

	// The merged seam buckets are rebuilt from the slots kept here; no seam job has to run again.
	TArray<FIntVector> SeamOwners;
	SeamOwnerSlots.GetKeys(SeamOwners);
	for (const FIntVector& Owner : SeamOwners)
	{
		SubmitSeamOwnerBucket(Owner);
	}

	WaterTiles.MarkAllDirty();

	UE_LOG(LogVoxelStreaming, Log, TEXT("Renderer lost its geometry (scene proxy recreated): re-meshing %d chunk(s), re-sending %d seam bucket(s) and %d water tile(s)%s"),
		Remeshed, SeamOwners.Num(), WaterTiles.Num(), bStreamingEnabled ? TEXT("") : TEXT(" (streaming paused: the chunks alone re-mesh)"));
}

void UVoxelChunkManager::TickWhilePaused()
{
	RecoverLostRenderData();
	if (!bPausedRemeshActive || !MeshRenderer)
	{
		return;
	}

	// Launch the meshes of the chunks re-meshed in place alone: the rest of the meshing queue waits for the resume.
	if (PausedRemeshChunks.Num() > 0)
	{
		TArray<FChunkLODRequest> Held;
		for (int32 i = MeshingQueue.Num() - 1; i >= 0; --i)
		{
			if (!PausedRemeshChunks.Contains(MeshingQueue[i].ChunkCoord))
			{
				Held.Add(MeshingQueue[i]);
				MeshingQueueSet.Remove(MeshingQueue[i].ChunkCoord);
				MeshingQueue.RemoveAt(i, EAllowShrinking::No);
			}
		}
		FVoxelTimingStats Timing;
		ProcessMeshingQueue(Configuration ? Configuration->StreamingTimeSliceMS * 0.4f : 0.8f, Timing);
		for (const FChunkLODRequest& Request : Held)
		{
			AddToMeshingQueue(Request);
		}
	}

	// Submit what lands. The meshes that were on workers when the pause began land too: holding them would fill the
	// pending queue, whose cap stops the launches above.
	ProcessCompletedAsyncMeshes();
	SubmitRendererSecondsThisTick = 0.0;
	SubmitScatterSecondsThisTick = 0.0;
	SubmitWaterSecondsThisTick = 0.0;
	const int32 MaxRenderSubmitsPerFrame = ResolveMaxLoadPerFrame();
	for (int32 Submitted = 0; PendingMeshQueue.Num() > 0 && Submitted < MaxRenderSubmitsPerFrame; ++Submitted)
	{
		const FIntVector ChunkCoord = PendingMeshQueue.Last().ChunkCoord;
		OnChunkMeshingComplete(ChunkCoord);
		// A chunk whose landed mesh was on a worker when the re-mesh was asked for is queued again (RemeshIfEditedWhileMeshing)
		// and stays in the set, so its next mesh launches here too.
		if (GetChunkState(ChunkCoord) == EChunkState::Loaded)
		{
			PausedRemeshChunks.Remove(ChunkCoord);
		}
	}
	// A chunk that left the pipeline another way (a failed mesh retries as PendingMeshing) is no longer waited on once it is
	// neither queued nor meshing.
	for (auto It = PausedRemeshChunks.CreateIterator(); It; ++It)
	{
		const EChunkState State = GetChunkState(*It);
		if (State != EChunkState::PendingMeshing && State != EChunkState::Meshing)
		{
			It.RemoveCurrent();
		}
	}

	if (UsesWaterTiles())
	{
		ProcessDirtyWaterTiles(8);
	}

	// The seams RemeshAllLoadedChunks restaled (G115): the scheduler builds the ready dirty seams, which with no residency or
	// LOD change while paused are those and any left dirty from before the pause, and submits what lands.
	if (bPausedSeamRebuild)
	{
		TickSeamScheduler();
	}

	// The renderer batches its updates and draws them at the flush, as at the end of the streaming tick.
	MeshRenderer->FlushPendingOperations();
}

void UVoxelChunkManager::ProcessDirtyWaterTiles(int32 MaxTilesPerFrame)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelTick_ProcessDirtyWaterTiles);
	if (!Configuration || !MeshRenderer)
	{
		return;
	}
	WaterTiles.ProcessDirty(MaxTilesPerFrame, GetWaterTileGrid(), *MeshRenderer);
}

FVoxelWaterTileGrid UVoxelChunkManager::GetWaterTileGrid() const
{
	FVoxelWaterTileGrid Grid;
	Grid.ChunkSize = Configuration->ChunkSize;
	Grid.VoxelSize = Configuration->VoxelSize;
	Grid.WorldOrigin = Configuration->WorldOrigin;
	Grid.Water = GetWaterLevels();
	return Grid;
}

// ==================== Queue Management ====================

bool UVoxelChunkManager::AddToGenerationQueue(const FChunkLODRequest& Request)
{
	// O(1) duplicate check
	if (GenerationQueueSet.Contains(Request.ChunkCoord))
	{
		return false;
	}

	// Add to tracking set
	GenerationQueueSet.Add(Request.ChunkCoord);

	// Binary search for sorted insertion (ascending — highest priority at back for O(1) pop)
	int32 InsertIndex = Algo::LowerBound(GenerationQueue, Request);
	GenerationQueue.Insert(Request, InsertIndex);

	return true;
}

bool UVoxelChunkManager::AddToMeshingQueue(const FChunkLODRequest& Request, EVoxelRemeshReason Reason)
{
	// O(1) duplicate check
	if (MeshingQueueSet.Contains(Request.ChunkCoord))
	{
		return false;
	}

	// Benchmark thrash is counted when the job launches (ProcessMeshingQueue); remember why it was queued.
	if (bBenchmarkViewActive)
	{
		BenchCounters.QueuedRemeshReason.FindOrAdd(Request.ChunkCoord, Reason);
	}

	// Add to tracking set
	MeshingQueueSet.Add(Request.ChunkCoord);

	// Binary search for sorted insertion (ascending — highest priority at back for O(1) pop)
	int32 InsertIndex = Algo::LowerBound(MeshingQueue, Request);
	MeshingQueue.Insert(Request, InsertIndex);

	// Its seam jobs and the water pull at its mesh's completion read it and its neighbours: start the far-compressed ones'
	// snapshots decoding while it waits (G65).
	PrefetchVoxelSnapshotsAround(Request.ChunkCoord);

	return true;
}

bool UVoxelChunkManager::AddToUnloadQueue(const FIntVector& ChunkCoord)
{
	// O(1) duplicate check
	if (UnloadQueueSet.Contains(ChunkCoord))
	{
		return false;
	}

	// Add to tracking set and queue
	UnloadQueueSet.Add(ChunkCoord);
	UnloadQueue.Add(ChunkCoord);

	// Benchmark: stamp enqueue time to measure unload latency (lazy-deletion lag).
	if (bBenchmarkViewActive)
	{
		BenchCounters.UnloadEnqueueTimeSeconds.Add(ChunkCoord, FPlatformTime::Seconds());
	}

	return true;
}

void UVoxelChunkManager::RemoveFromGenerationQueue(const FIntVector& ChunkCoord)
{
	// Remove from tracking set
	GenerationQueueSet.Remove(ChunkCoord);

	// Remove from queue (linear search, but only called when processing)
	for (int32 i = 0; i < GenerationQueue.Num(); ++i)
	{
		if (GenerationQueue[i].ChunkCoord == ChunkCoord)
		{
			GenerationQueue.RemoveAt(i);
			return;
		}
	}
}

void UVoxelChunkManager::RemoveFromMeshingQueue(const FIntVector& ChunkCoord)
{
	// Remove from tracking set
	MeshingQueueSet.Remove(ChunkCoord);

	// Remove from queue (linear search, but only called when processing)
	for (int32 i = 0; i < MeshingQueue.Num(); ++i)
	{
		if (MeshingQueue[i].ChunkCoord == ChunkCoord)
		{
			MeshingQueue.RemoveAt(i);
			return;
		}
	}
}

void UVoxelChunkManager::RemoveFromUnloadQueue(const FIntVector& ChunkCoord)
{
	// Remove from tracking set
	UnloadQueueSet.Remove(ChunkCoord);

	// Remove from queue
	UnloadQueue.Remove(ChunkCoord);
}

// ==================== Streaming Benchmark ====================

void UVoxelChunkManager::ResetBenchCounters()
{
	BenchCounters.Reset();
}

void UVoxelChunkManager::StartBenchmark(const FVoxelBenchConfig& InConfig)
{
	ActiveBenchmark = MakeUnique<FVoxelStreamingBenchmark>(InConfig, this);
}

// ==================== Queue Re-Prioritization ====================

int32 UVoxelChunkManager::ReprioritizeQueues(const FLODQueryContext& Context)
{
	if (!Configuration)
	{
		return 0;
	}

	const FVector& ViewerPosition = Context.ViewerPosition;
	const float ChunkWorldSize = Configuration->GetChunkWorldSize();
	const FVector WorldOrigin = Configuration->WorldOrigin;
	const float ViewDistance = Configuration->ViewDistance;
	// Add 20% buffer to prevent flip-flopping at ViewDistance boundary
	const float EvictDistanceSq = FMath::Square(ViewDistance * 1.2f);

	int32 EvictedCount = 0;
	int32 LODUpdatedCount = 0;
	// Above a planet's voxel cut-over (WM-BP10) nothing queued is wanted.
	const bool bWindowSuspended = LODStrategy && LODStrategy->IsWindowSuspended();

	// Re-prioritize, update LOD levels, and evict stale items from generation queue
	for (int32 i = GenerationQueue.Num() - 1; i >= 0; --i)
	{
		FChunkLODRequest& Request = GenerationQueue[i];
		const FVector ChunkCenter = WorldOrigin + FVector(Request.ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
		const float DistSq = FVector::DistSquared(ChunkCenter, ViewerPosition);
		// In range by the strategy's horizon (horizontal in heightmap worlds), not 3D: a viewer high above the terrain
		// would otherwise evict the ground it just requested.
		const float HorizonDistance = LODStrategy ? LODStrategy->GetStreamingHorizon(ChunkCenter, ViewerPosition) : FMath::Sqrt(DistSq);

		// A further viewer's ground chunk stays queued whatever the streaming viewer's distance and cut-over (G217).
		const bool bGroundChunk = GroundKeepChunks.Num() > 0 && GroundKeepChunks.Contains(Request.ChunkCoord);
		if (!bGroundChunk && (bWindowSuspended || FMath::Square(HorizonDistance) > EvictDistanceSq))
		{
			// Beyond view distance — evict from queue and reset chunk state
			GenerationQueueSet.Remove(Request.ChunkCoord);
			SetChunkState(Request.ChunkCoord, EChunkState::Unloaded);
			RemoveChunkState(Request.ChunkCoord);
			GenerationQueue.RemoveAtSwap(i);
			++EvictedCount;
		}
		else
		{
			// Update priority: closer = higher priority (to the nearest viewer, G217: the streaming viewer alone has none else)
			Request.Priority = 1.0f / FMath::Max(GetNearestViewerDistance(ChunkCenter, FMath::Sqrt(DistSq)), 1.0f);

			// Update LOD level based on current viewer position
			// This prevents chunks from being generated at a stale LOD level
			if (LODStrategy)
			{
				const int32 NewLOD = LODStrategy->GetLODForChunk(Request.ChunkCoord, Context);
				if (Request.LODLevel != NewLOD)
				{
					Request.LODLevel = NewLOD;
					// Also update the chunk state's LOD level
					if (FVoxelChunkState* State = ChunkStates.Find(Request.ChunkCoord))
					{
						State->LODLevel = NewLOD;
					}
					++LODUpdatedCount;
				}
			}
		}
	}

	// Re-sort generation queue (ascending — highest priority at back)
	if (GenerationQueue.Num() > 1)
	{
		GenerationQueue.Sort();
	}

	// Re-prioritize and update LOD levels in meshing queue (don't evict — generation data already computed)
	for (FChunkLODRequest& Request : MeshingQueue)
	{
		const FVector ChunkCenter = WorldOrigin + FVector(Request.ChunkCoord) * ChunkWorldSize + FVector(ChunkWorldSize * 0.5f);
		const float Dist = GetNearestViewerDistance(ChunkCenter, FVector::Dist(ChunkCenter, ViewerPosition));
		Request.Priority = 1.0f / FMath::Max(Dist, 1.0f);

		// Update LOD level for meshing queue items too
		if (LODStrategy)
		{
			const int32 NewLOD = LODStrategy->GetLODForChunk(Request.ChunkCoord, Context);
			if (Request.LODLevel != NewLOD)
			{
				Request.LODLevel = NewLOD;
				if (FVoxelChunkState* State = ChunkStates.Find(Request.ChunkCoord))
				{
					State->LODLevel = NewLOD;
				}
				++LODUpdatedCount;
			}
		}
	}

	if (MeshingQueue.Num() > 1)
	{
		MeshingQueue.Sort();
	}

	if (EvictedCount > 0 || LODUpdatedCount > 0)
	{
		UE_LOG(LogVoxelStreaming, Log, TEXT("ReprioritizeQueues: Evicted %d gen items, updated %d LOD levels, Gen=%d Mesh=%d remaining"),
			EvictedCount, LODUpdatedCount, GenerationQueue.Num(), MeshingQueue.Num());
	}
	return EvictedCount;
}

// ==================== Collision Mesh Generation ====================

bool UVoxelChunkManager::PrepareCollisionMeshRequest(
	const FIntVector& ChunkCoord,
	int32 LODLevel,
	FVoxelMeshingRequest& OutMeshRequest,
	TSharedPtr<const TArray<FVoxelData>>& OutSharedVoxels,
	TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>>& OutNeighborSnapshots,
	uint32* OutMissingNeighborMask,
	TArray<UE::Tasks::FTask>* OutSnapshotsReady,
	TMap<FIntVector, TSharedPtr<const FVoxelFaceSlabs>>* OutNeighborFaceSlabs)
{
	const VoxelResidencyStats::FReadScope ResidencyReadScope(TEXT("collision"));
	if (OutMissingNeighborMask)
	{
		*OutMissingNeighborMask = 0;
	}
	if (!bIsInitialized || !Configuration || !Mesher)
	{
		return false;
	}

	// Get chunk state (non-const: the snapshot path updates the cache entry's last-used tick)
	FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State || State->State == EChunkState::Unloaded)
	{
		return false;
	}

	// Verify we have voxel data
	const int32 ChunkSize = Configuration->ChunkSize;
	if (!State->Descriptor.HasVoxelDataAvailable())
	{
		return false;
	}

	// Build meshing request for collision LOD
	OutMeshRequest.ChunkCoord = ChunkCoord;
	OutMeshRequest.LODLevel = LODLevel;
	OutMeshRequest.ChunkSize = ChunkSize;
	OutMeshRequest.VoxelSize = Configuration->VoxelSize;
	OutMeshRequest.WorldOrigin = Configuration->WorldOrigin;
	OutMeshRequest.LocalUp = GetChunkLocalUp(ChunkCoord);

	// Hand out the shared edit-merged snapshot (built at most once per chunk content version, usually
	// already cached by the seam pipeline). The worker copies it into the request off the game thread.
	// A far-compressed chunk's snapshot may still be decoding on a worker (G65): with OutSnapshotsReady the cook's worker
	// waits for it; its size is the chunk's once decoded.
	UE::Tasks::FTask OwnDecode;
	OutSharedVoxels = GetVoxelSnapshot(ChunkCoord, *State, OutSnapshotsReady ? &OwnDecode : nullptr);
	if (!OutSharedVoxels.IsValid() || (!OwnDecode.IsValid() && OutSharedVoxels->Num() == 0))
	{
		return false;
	}
	if (OwnDecode.IsValid())
	{
		OutSnapshotsReady->Add(MoveTemp(OwnDecode));
	}
	if (FVoxelSnapshotEntry* OwnEntry = VoxelSnapshotCache.Find(ChunkCoord))
	{
		OwnEntry->ReaderMask |= SnapReaderCollisionOwn;
	}

	// Neighbours as boundary shells (G69): the slice extraction reads only GetNeighborDepth planes of each.
	const int32 ShellDepth = VoxelNeighborSlices::GetNeighborDepth(LODLevel, ChunkSize);
	const bool bShells = OutNeighborFaceSlabs && ShouldUseCollisionShells(ShellDepth);
	if (bShells)
	{
		OutNeighborFaceSlabs->Reserve(26);
		// A cook reads its own chunk once: cut the chunk's shell from the snapshot for its neighbours' cooks, then drop the
		// snapshot unless another reader (a seam job, a mesh job, the water) took it too. The cook's worker holds the data.
		UE::Tasks::FTask OwnShellReady;
		GetChunkFaceSlabs(ChunkCoord, *State, ShellDepth, &OwnShellReady);
		if (const FVoxelSnapshotEntry* OwnEntry = VoxelSnapshotCache.Find(ChunkCoord))
		{
			if ((OwnEntry->ReaderMask & static_cast<uint8>(~SnapReaderCollisionOwn)) == 0)
			{
				VoxelSnapshotCache.Remove(ChunkCoord);
				++SnapshotCounters.ReleasedAfterCook;
			}
		}
	}

	// Shared snapshots for the 26 neighbours that have data (map lookups; builds only on cache miss,
	// which also seeds the seam pipeline's cache). The worker runs the slice extraction from these off
	// the game thread: collision is cooked whole-chunk from the main mesher, boundary faces included.
	OutNeighborSnapshots.Reserve(26);
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		if (DX == 0 && DY == 0 && DZ == 0)
		{
			continue;
		}
		const FIntVector NCoord = ChunkCoord + FIntVector(DX, DY, DZ);
		bool bHasData = false;
		if (FVoxelChunkState* NState = ChunkStates.Find(NCoord))
		{
			if (NState->Descriptor.HasVoxelDataAvailable() && bShells)
			{
				UE::Tasks::FTask Decode;
				TSharedPtr<const FVoxelFaceSlabs> Shell = GetChunkFaceSlabs(NCoord, *NState, ShellDepth, OutSnapshotsReady ? &Decode : nullptr);
				if (Shell.IsValid())
				{
					OutNeighborFaceSlabs->Add(NCoord, MoveTemp(Shell));
					bHasData = true;
					if (Decode.IsValid())
					{
						OutSnapshotsReady->Add(MoveTemp(Decode));
					}
				}
			}
			else if (NState->Descriptor.HasVoxelDataAvailable())
			{
				UE::Tasks::FTask Decode;
				TSharedPtr<const TArray<FVoxelData>> Snap = GetVoxelSnapshot(NCoord, *NState, OutSnapshotsReady ? &Decode : nullptr);
				if (FVoxelSnapshotEntry* NEntry = VoxelSnapshotCache.Find(NCoord))
				{
					NEntry->ReaderMask |= SnapReaderCollisionNeighbor;
				}
				if (Snap.IsValid() && (Decode.IsValid() || Snap->Num() > 0))
				{
					OutNeighborSnapshots.Add(NCoord, MoveTemp(Snap));
					bHasData = true;
					if (Decode.IsValid())
					{
						OutSnapshotsReady->Add(MoveTemp(Decode));
					}
				}
			}
		}
		if (!bHasData && OutMissingNeighborMask)
		{
			*OutMissingNeighborMask |= UVoxelCollisionManager::GetNeighborBit(FIntVector(DX, DY, DZ));
		}
	}

	// For collision, we don't need transition cells
	OutMeshRequest.TransitionFaces = 0;
	for (int32 i = 0; i < 6; ++i)
	{
		OutMeshRequest.NeighborLODLevels[i] = LODLevel;
	}

	return true;
}

FVoxelCollisionMeshReach UVoxelChunkManager::GetCollisionMeshReach(const FIntVector& ChunkCoord, int32 LODLevel) const
{
	FVoxelCollisionMeshReach Reach;
	// A mesh of the chunk queued or on a worker (set lookups only: this runs for every cook and its 26 neighbours). A finished
	// mesh waiting for its submit leaves the chunk Meshing, which the state checks below read as coming.
	auto IsMeshComing = [this](const FIntVector& Coord)
	{
		return MeshingQueueSet.Contains(Coord) || AsyncMeshingInProgress.Contains(Coord);
	};
	// Drawn at the LOD, of the current voxels: loaded with that LOD submitted and nothing newer coming.
	auto IsDrawnAt = [](const FVoxelChunkState& S, int32 LOD, bool bComing)
	{
		return S.State == EChunkState::Loaded && S.MeshedLODLevel == LOD && S.MeshSubmitSeconds > 0.0 && !bComing;
	};

	const FVoxelChunkState* State = ChunkStates.Find(ChunkCoord);
	if (!State)
	{
		return Reach;
	}
	const bool bOwnComing = IsMeshComing(ChunkCoord);
	if (IsDrawnAt(*State, LODLevel, bOwnComing))
	{
		Reach.Own = EVoxelCollisionOwnMesh::DrawnAtLOD;
		Reach.OwnMeshAgeSeconds = FPlatformTime::Seconds() - State->MeshSubmitSeconds;
	}
	else if (bOwnComing || State->State == EChunkState::PendingMeshing || State->State == EChunkState::Meshing)
	{
		Reach.Own = State->LODLevel == LODLevel ? EVoxelCollisionOwnMesh::ComingAtLOD : EVoxelCollisionOwnMesh::OtherLOD;
	}
	else if (State->MeshSubmitSeconds > 0.0)
	{
		Reach.Own = EVoxelCollisionOwnMesh::OtherLOD;
	}

	for (int32 DZ = -1; DZ <= 1; ++DZ)
	for (int32 DY = -1; DY <= 1; ++DY)
	for (int32 DX = -1; DX <= 1; ++DX)
	{
		if (DX == 0 && DY == 0 && DZ == 0)
		{
			continue;
		}
		const FIntVector NCoord = ChunkCoord + FIntVector(DX, DY, DZ);
		const FVoxelChunkState* NState = ChunkStates.Find(NCoord);
		if (!NState || !NState->Descriptor.HasVoxelDataAvailable())
		{
			continue;
		}
		++Reach.NeighborsWithVoxels;
		Reach.NeighborsTargetLOD += NState->LODLevel == LODLevel ? 1 : 0;
		Reach.NeighborsDrawnAtLOD += IsDrawnAt(*NState, LODLevel, IsMeshComing(NCoord)) ? 1 : 0;
	}
	return Reach;
}
