# Rendering System Architecture

> State as of 2026-11-04 (code review CR5; F3.3 ray tracing geometry; G116 steps 1-3, the chunk primitives). Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelRendering
**Dependencies**: VoxelCore

## Table of Contents

1. [Overview](#overview)
2. [Architecture](#architecture)
3. [Key Components](#key-components)
4. [Render Regions](#render-regions)
5. [Chunk Primitives](#chunk-primitives)
6. [The Terrain on Nanite](#the-terrain-on-nanite)
7. [Shadow Culling](#shadow-culling)
8. [Crossfades](#crossfades)
9. [Vertex Format and Colour Encoding](#vertex-format-and-colour-encoding)
10. [Renderer Interface](#renderer-interface)
11. [Water Tile Rendering](#water-tile-rendering)
12. [What the Renderer Does Not Draw](#what-the-renderer-does-not-draw)
13. [Pipeline States in a Cooked Game](#pipeline-states-in-a-cooked-game)
14. [Collision](#collision)
15. [Integration Flow](#integration-flow)
16. [Debugging](#debugging)

---

## Overview

The rendering system has one implementation of the `IVoxelMeshRenderer` interface, `FVoxelMeshRenderer`: a
`UVoxelRegionComponent` per render region, whose `FVoxelSceneProxy` uploads each chunk, seam and water mesh into
UE's `FLocalVertexFactory` and crossfades mesh swaps. The `ProceduralMeshComponent` fallback renderer the design
started with was deleted in code review CR1 (D-CR7): no asset or script ever selected it, and it had not implemented
the seam, fade, lost-data or water-draw members since seam ownership. The streaming tests record into a stub.

### Design Goals

- **Performance**: no CPU-side copy of a mesh after its upload
- **Maintainability**: one renderer behind one interface, the chunk manager's view of it

### Why FLocalVertexFactory

The first design was a custom `FVoxelVertexFactory` with the mesher's packed 28-byte vertex, a per-chunk LOD morph
uniform and GPU mesher buffers bound directly. It drew terrain attached to the camera, translucent-looking or blank
under UE5's large world coordinates, and the project switched to Epic's `FLocalVertexFactory`: a larger vertex
(40 bytes), no vertex-shader morph (LOD changes crossfade between meshes instead), full material compatibility. The
GPU meshers it was built for were deleted in CR1 (D-CR12); meshes are uploaded from the CPU.

---

## Architecture

```
AVoxelWorldActor
    │
    ├── UVoxelChunkManager (component)
    │   └── Coordinates chunk streaming, meshing and the far field
    │
    └── IVoxelMeshRenderer (interface)
        │
        └── FVoxelMeshRenderer
            └── UVoxelRegionComponent (one per render region)
                ├── FVoxelChunkSceneProxy per chunk mesh and seam bucket (a primitive without a component, G116)
                │   └── FVoxelChunkMesh: FLocalVertexFactory, buffers, ray tracing geometry
                └── FVoxelSceneProxy
                    └── FLocalVertexFactory per water tile (and per chunk and seam mesh with voxel.Render.ChunkPrimitives 0)
```

---

## Key Components

**FVoxelMeshRenderer** (`VoxelRendering/Private/VoxelMeshRenderer.cpp`)
- Implements `IVoxelMeshRenderer`
- Keeps one `UVoxelRegionComponent` per render region and routes every chunk, seam, water tile and fade to its region
- Converts the mesher's `FChunkMeshData` to vertices (`ConvertToVoxelVertices`) and assigns the configuration's
  runtime virtual textures before registration

**UVoxelRegionComponent** (`VoxelRendering/Public/VoxelRegionComponent.h`)
- `UPrimitiveComponent` that bridges game thread and render thread
- Creates `FVoxelSceneProxy` for actual rendering
- Drives the crossfades (`FVoxelFadeScheduler`, the fade material instances)
- Pushes `voxel.Material.MacroVariation` into `MPC_VoxelMaterial` ([MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md))
- Exposes statistics and chunk queries (`GetChunkDrawInfo`)

**FVoxelSceneProxy** (`VoxelRendering/Private/VoxelSceneProxy.cpp`)
- Manages per-chunk `FLocalVertexFactory` instances, created in `ProcessBatchUpdate_RenderThread`
- Culls chunk and seam batches per view and issues draw calls in `GetDynamicMeshElements()` (at most 2,000 batches a
  frame: chunks, their RVT clones, seam buckets, water tiles)
- Opts into the runtime virtual texture pass when the component has RVTs and emits the RVT batches
- Holds the only copy of the GPU geometry: the engine recreates the proxy on material and render-state changes
  (also in the first second of play, when the scatter system compiles its runtime billboard material), and a new
  proxy starts empty. `CreateSceneProxy` flags it, `IVoxelMeshRenderer::ConsumeLostRenderData` reports it once, and the
  chunk manager re-meshes the chunks that had a mesh and re-sends every seam bucket and water tile
  (`UVoxelChunkManager::RecoverLostRenderData`; G15, test `Streaming.Cubic.RendererProxyRecreated`), also while
  streaming is paused (`TickWhilePaused`; F3.4, test `Streaming.Cubic.RendererProxyRecreatedWhilePaused`)

**FVoxelChunkSceneProxy** (`VoxelRendering/Public/VoxelChunkSceneProxy.h`)
- One primitive per chunk interior mesh and seam bucket, registered by its region component without a component of its
  own; draws on the static path, and on the dynamic one while it fades (below, [Chunk Primitives](#chunk-primitives))
- Holds `FVoxelChunkMesh`es: the GPU geometry of one mesh (vertex factory, buffers, ray tracing geometry), shared by the
  primitive that draws it and the one fading out of it

**FVoxelLocalVertex** (`VoxelRendering/Public/VoxelLocalVertexFactory.h`)
- 40-byte vertex format compatible with `FLocalVertexFactory`, the CPU-side conversion; uploaded whole only where the
  vertex factory has no manual vertex fetch (below, G120)
- Converts from `FVoxelVertex` (the mesher's 28-byte output)
- Encodes MaterialID, face type, BiomeID and AO in UV1 and the vertex colour (below)

---

## Render Regions

The terrain renders in regions of `voxel.Render.RegionChunks`^3 chunks (`FVoxelRenderRegions`,
`VoxelCore/Public/VoxelRenderRegions.h`; 16 by default, 0 turns them off) in every world mode: planets since
spherical Phase 6 (WM-BP7, D23), heightmap worlds since the world modes review's MP2 (WM-MP5, D40), since a plane
100 km from its origin loses float precision as a big planet does.

- `FVoxelMeshRenderer` keeps one `UVoxelRegionComponent` per region at the region's origin (its min corner, in double),
  creating it on demand with the material, RVTs, atlas, distances and viewer replayed, and retiring it when it holds
  nothing (`UVoxelRegionComponent::HasRenderContent`). The primary component is region (0, 0, 0) and stays.
- The scene proxy stores vertices relative to its component's location (`FVoxelSceneProxy::RenderOrigin`,
  `ToRenderOffset`), so a float offset is at most a region across: a vertex 1,000 km from the origin is within
  0.0005 uu of the double reference, on a plane and on a planet (test `Rendering.Planet.RegionPrecision`).
- Scatter keeps one HISM per type and region (`FVoxelScatterHISMKey`) at the region's origin.
- **Water-only regions (G77).** A water tile goes to the region of its column's Z-0 chunk, which over a lake is often
  air with no mesh. Such a region draws its water tiles: the proxy draws with water tiles alone, the component's render
  bounds (`CalcBounds`) are the union of its chunk meshes and its water tiles' boxes (`WaterTileWorldBounds`) padded by
  a chunk, and every bounds change schedules the tick that sends them to the scene (`RequestRenderBoundsRefresh`).
  Before, a lake under such a region drew its bed without water in a block of chunk columns seen from altitude
  (test `Rendering.WaterTile.ComponentBounds`; `voxel.Water.ResendTiles`).

---

## Chunk Primitives

Every chunk interior mesh and seam bucket is a primitive of its own (G116 steps 1-3, 2026-11-04; the plan is
[LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md](../Research/LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md)). The engine culls static meshes,
caches ray tracing instances and captures Lumen's cards per primitive, so a region proxy drawing a thousand meshes got
none of it; a primitive per mesh gets all three. `voxel.Render.ChunkPrimitives` (1) chooses it; 0 is the region proxy
drawing every chunk and seam mesh itself, as before (a change re-meshes the terrain).

- **No component per chunk.** `UVoxelRegionComponent` registers each `FVoxelChunkSceneProxy` through
  `FPrimitiveSceneDesc` (`FSceneInterface::BatchAddPrimitives`, and `BatchRemovePrimitives` by proxy), as the engine's
  FastGeo streaming does: the spike measured 0.14 ms of game thread per registered component. Submits, re-meshes and
  removals queue on the game thread and go to the scene in one batch from the renderer's flush. A primitive sits at its
  chunk's origin (its vertices are float offsets a chunk across) with its mesh's box, padded by two voxels, as bounds.
- **The region component keeps** the water tiles (its own proxy draws them, re-sent from the component's copies when the
  engine recreates that proxy), the crossfade driver and G15's recovery: a recreated region proxy no longer loses the
  chunks, since they are not its own. A primitive's description is the component's (shadow, decals, virtual textures,
  ray tracing), with `bCastFarShadow` per primitive from its mesh's LOD (D-VP3's far cascades take LOD
  `voxel.Render.FarShadowMinLOD` and coarser, the region proxy's per-mesh filter).
- **Static draw.** `DrawStaticElements` gives the terrain batch and its runtime virtual texture clones once; the scene
  caches their draw commands per pass in GPUScene and culls the primitive per view and shadow cascade. The region proxy's
  per-mesh loop and its 2,000-batch cap are gone for the terrain.
- **Fades through dynamic relevance** (step 2). A fading primitive answers dynamic relevance for the fade's length and
  draws its two dithered halves in `GetDynamicMeshElements` (the crossfade, an appearance, a held swap, a seam bucket
  fading out), as the region proxy did; its static batches are not drawn meanwhile, and no cached command changes when a
  fade starts or ends. A new mesh is a new primitive that holds the outgoing one as its Previous, so the swap and the
  fade's first frame are the same frame; the fade's end clears the Previous on the render thread
  (`voxel.Render.ChunkPrimitives.Dynamic 1` draws every primitive dynamically, a diagnostic).
- **Cached ray tracing** (step 3). Each mesh's `FRayTracingGeometry` has a geometry group of its own, and the primitive
  caches its one instance (`CacheInstances`): a build completing or a mesh released dirties that primitive only. There is
  no per-frame gather any more, so every chunk is in the ray tracing scene again, not only those within the view's Lumen
  trace distance; `voxel.Render.RayTracing.TraceDistanceScale` acts on the region proxy's path alone.
- **Release.** The scene deletes a removed primitive in a task of its update; the primitive's meshes go to a queue the
  render thread drains each frame, where their vertex factories, buffers and ray tracing geometry are released.

What the engine needs from primitives without components, found the hard way:

- **Material and shader updates find primitives through `IPrimitiveComponent` only** (the renderer's `UpdateStaticDrawListsForMaterials`,
  the shader compiler's `PropagateMaterialChangesToPrimitives`, `FGlobalComponentRecreateRenderStateContext`). Without
  it a recompiled material left cached draw commands on freed shaders: a crash in `SetShaderBindings`. The module
  registers a resolver on `UVoxelRegionComponent` (`IPrimitiveComponent::AddImplementer`, FastGeo's pattern) that gives
  one interface per primitive; in the editor each add and removal tells the object cache
  (`FObjectCacheEventSink::NotifyUsedMaterialsChanged_Concurrent`), and the component's `GetUsedMaterials` names its
  materials (the default returns none).
- **The scene deletes proxies beside the tasks that cache new ones' draw commands**: releasing render resources in the
  destructor there gave commands bound to stale uniform buffers, hence the render thread's release queue.
- **`FSceneInterface::UpdateAllPrimitiveSceneInfos` asserts inside a render command pipe's replay**: nothing calls it
  from a render command.

Measured 2026-11-04 (the streaming bench, `voxel.Render.ChunkPrimitives` 0 and 1 interleaved, three runs each, noon
with the clock stopped, the 2,874 x 1,360 PIE viewport, ray tracing on; `RTBusyMs` is the render thread's own CPU time
in its frame, since the engine's `RTMs` reads 0 in the editor's PIE):

| Route | Path | GPU frame P50 / P95 | Render thread P50 / P95 | Game thread P50 / P95 | Primitives, added a second |
|---|---|---|---|---|---|
| `VoxelDemo`'s chord | region proxy | 6.32 / 8.02 | 8.85 / 14.52 | 18.57 / 27.58 | 0 |
| | chunk primitives | 6.37 / 8.05 | 8.63 / 14.59 | 18.35 / 27.72 | 1,079, 159 |
| `PlanetTest`'s great circle | region proxy | 6.50 / 8.73 | 12.72 / 23.57 | 23.74 / 35.91 | 0 |
| | chunk primitives | 6.36 / 8.65 | 12.53 / 23.56 | 24.42 / 37.55 | 1,070, 190 |

The great circle's six runs a side ran while other work loaded the machine: its game thread moved by -1.3 to +4.1 ms
between adjacent runs of the two paths, and an earlier quieter set (before the review fixes, three runs a side) gave
20.13 → 19.88 ms game thread and 6.22 → 6.04 ms GPU.

The cost the plan feared, caching every pass's commands at each of 160-190 adds a second, does not show on the render
thread, and the GPU is unchanged. Ray tracing at rest is the same geometry (`VoxelDemo` 1,098 meshes, 56.7 MB of BLAS;
`PlanetTest` 865, 45.9 MB), now all of it traced where the region proxy gathered 291-303 a frame. While streaming the
peak is about 85 geometries and 6 MB higher (1,163 against 1,080, 68 against 62 MB on the chord): a fading primitive's
outgoing mesh keeps its geometry until the fade ends. `r.RayTracing.Visualize` from 6,000 uu above `VoxelDemo`'s ground shows
the ridges past the Lumen trace distance in the ray tracing scene, which the gather left out. Lumen's frame is unchanged
until the cards: F3.3's repro gives the same figures on both paths (under the overhang 0.177 → 0.159, 0.90, the sealed
cave 0.111 on `VoxelDemo`; 0.433 → 0.378, 0.87, and 0.029 on `PlanetTest`), since a ray past the trace distance still
ends in screen traces and a terrain hit is still black. Tests `Rendering.ChunkPrimitives.Lifecycle`, `.Crossfade`
(`Crossfade.SwapReachesProxy` on the chunk primitives) and `.RayTracing` (`Rendering.RayTracing.ChunkGeometry`
likewise), in the in-editor gate.

---

## The Terrain on Nanite

A world can have its terrain rasterized by Nanite instead of the vertex factory above (the runtime Nanite opt-in plan,
2026-11-18 to 11-19, the parent's `Documentation/RUNTIME_NANITE_OPTIN_PLAN.md`, frozen; why it is an option and not the
default: [ARCHITECTURE.md](../ARCHITECTURE.md), "Nanite as an option, not the default"). It needs the chunk primitives
(`voxel.Render.ChunkPrimitives 1`, the default).

**Choosing (D158, D160).** `UVoxelWorldConfiguration::NaniteTerrain`: Off, On, or Auto, the default, which turns it on
when `r.Shadow.Virtual.Enable` is on as the world's renderer starts (a world's own `ShadowMethod` can set it, "A World's
Shadow Method" below). `voxel.Render.Nanite` overrides every world: -1 each world's setting, 0 off, 1 on. The region
component resolves it at each submit through one pure function, `ResolveVoxelNaniteTerrain`. It is off on a dedicated
server and in a process with no renderer (nothing is encoded), on a platform without Nanite, and on an engine whose
Nanite format the encoder was not checked against (5.8 and 5.9 are; another version draws the terrain as before and logs
one warning). The renderer logs one line per world, "the terrain on Nanite on" or "off", with the setting, the
override, the virtual shadow maps, the shadow method and the net mode.

**Encoding (D152).** `VoxelNaniteEncoder` (VoxelRendering, `Private/Nanite/`) turns a chunk mesh or a seam bucket into a
Nanite resource at runtime: clusters taken in index order (the leaves' triangles last, in a section of their own, D162),
every page a root page, a flat hierarchy and no simplification, since chunk LOD, seams and crossfades stay ours. A
triangle's corner refers back to a vertex its cluster already holds (`voxel.Render.Nanite.Reuse`: about 2.6 times
smaller on the GPU on a terrain grid). The encode runs on a task while the mesh draws as before
(`voxel.Render.Nanite.Async`, `ProcessNaniteEncodes`; 0.3-0.4 ms a mesh on the game thread without it), and
`voxel.Render.Nanite.Validate` decodes each encode on the CPU and compares it with its input. The engine's Nanite
layouts the encoder writes are copied into the plugin (`VoxelNaniteFormat.h`) with static assertions on their sizes;
`check_nanite_layouts.py` beside them compares them with the editor's engine in the in-editor gate, so an engine upgrade
that changes them fails there before it reaches a GPU.

**Drawing (D153-D155).** `FVoxelChunkNaniteSceneProxy`, a `Nanite::FSceneProxyBase`, draws the resource and is
registered like any chunk primitive. A fading mesh stays an `FVoxelChunkSceneProxy` and is replaced by its Nanite
primitive when its fade ends. Two material sections: the opaque one with the world's `NaniteMaterial`, or
`voxel.Render.Nanite.Material` when it names none, and the masked one (the leaves) with the terrain material
([MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md), "The Terrain on Nanite", which also covers tessellation). Each Nanite mesh
keeps a position and index buffer for its ray tracing geometry, as the chunk primitives do ("What Lumen Sees"), and
`r.RayTracing.Nanite.Mode 1` works as well. The far field and the water stay on the hand-built renderer.

**What it costs** (P50 on the bench routes; the spike plan and the opt-in plan in the parent's `Documentation/`, both
frozen):

| World | GPU | Render thread |
|---|---|---|
| No other Nanite content (VoxelDemo), shadow maps | about +1 ms (Nanite's fixed per-frame cost) | about +1.5 ms |
| Nanite content already drawn (SmoothTerrain_Planet), shadow maps | +0.0 to +0.2 ms | +0.6 to +0.8 ms |
| Virtual shadow maps, against shadow maps with the terrain off (planet routes) | within 0.1 ms | +0.5 to +0.8 ms |
| Tessellated (`MI_VoxelMaster_Tessellated`, 10 uu), against the plain material (VoxelDemo chord) | about +1 ms | unchanged |

With virtual shadow maps the terrain on Nanite also takes most of the "Non-Nanite Marking Job Queue overflow" warnings
away (one route in four against three). A world that leaves the terrain off encodes nothing, and its counters read 0.

**Debugging and tests.** `voxel.Render.NaniteStats [reset]`: the resources live, the encodes (count, triangles, how
many in a masked section, mean and longest time), failures, the Nanite primitives created and the fades swapped to
Nanite. Tests `VoxelWorlds.Rendering.Nanite.EncodeRoundTrip` (the encoder's round trip, masked materials included),
`.TerrainSetting` (every case of the setting) and `.WorldShadowMethod`, in the in-editor gate with the layout check.

**Not known.** Whether a packaged game switches the shadow method cleanly at runtime when the project's is shadow maps
(whether its cooked shaders cover both); two worlds of a listen server that choose different shadow methods (the last
one wins, logged). Under tessellation, the corner where a quad has a fourth material (the one hard corner the soft
borders keep) has no mask; no crack was seen at the borders looked at, and the pawn's feet against the collision were
not shot (at 10 uu about the centre the surface moves at most 5 uu).

---

## Shadow Culling

The proxy culls each batch per view (`FVoxelViewCull`): against the view's frustum, and in a shadow depth pass
against the shadow's caster volume (`FSceneView::GetDynamicMeshElementsShadowCullFrustum`, boxes moved by
`GetPreShadowTranslation`). A shadow pass calls with a snapshot of the camera's view whose `ViewFrustum` is still the
camera's; culling with it left every chunk out of view out of the shadow map, so hills behind or beside the camera
cast no shadow until turned into view. With the caster volume a hill out of view casts again, and shadow-pass voxel
batches fell from about 1,070 to 335 a frame at no GPU cost (VP3-O1). A shadow pass also skips the RVT clones and
water, which cast no shadow.
`FVoxelBatchCounters::FCounts::ShadowDrawn` and the bench's `ShadowBatchN` column count the batches drawn into shadow
maps.

### Far Shadow Cascades

The sun's dynamic cascades end at the light's `DynamicShadowDistanceMovableLight` (20,000 uu on the maps) against a
40,000 uu view, so past 200 m nothing cast a shadow and the shadow's edge moved with the camera (visual polish F3.2).
Since D-VP3 every map's sun has two far cascades from there to `FarShadowDistance` 40,000
(`Scripts/setup_far_shadow_cascades.py`; the day/night controller drives the map's light, `ADayNightController::SunLight`,
and leaves its shadow settings alone). The engine draws into a far cascade only the primitives with `bCastFarShadow`,
which the region components set, and flags the gather with `EDrawDynamicFlags::FarShadowCascade`.

In a far cascade the proxy draws the coarse terrain only (`FVoxelViewCull::bFarShadowCascade`): chunks and seam buckets
of LOD `voxel.Render.FarShadowMinLOD` (1) and coarser, each the current mesh once with the opaque material (no
crossfade halves: a dither mask is noise at a far cascade's texel), culled by the caster volume as every shadow gather
is. The far cascades' receivers lie past 20,000 uu, in the coarsest band (LOD 2 from 14,000 on the demo bands), so they
cast with the mesh they draw and do not self-shadow. A LOD 0 chunk (within 7,000 uu) shadows a far receiver only at a
very low sun; it is left out. Neither scatter's HISMs nor the far field cast into the far cascades (the HISMs keep
their own `bCastFarShadow`, off; the far field's components cast no shadow at all).
`FCounts::FarShadowDrawn`, `SkippedTooFine` and `MaxPerCall` and the bench's `FarShadowBatchN`, `MaxCallBatchN`
columns (the report's `farShadowBatchesDrawnP50`, `farShadowBatchesDrawnP95`, `farShadowBatchesDrawnMax`, `maxBatchesPerCall`) count them; one call draws at most 2,000 batches.

Measured 2026-11-02 (the gate editor at 2,874 x 1,360, the bench's chord on `VoxelDemo` and great circle on
`PlanetTest` with the clock stopped; the far cascades off is the engine's r.Shadow.MaxNumFarShadowCascades 0):

| Sun | Route | Voxel shadow batches a frame (P50), off → on | Of them in the far cascades | Most in one call |
|---|---|---|---|---|
| 17:30 (12° up) | chord | 672 → 2,460 | 1,700 | 550 |
| 17:30 | great circle | 500 → 1,100 | 550 | 400 |
| 12:00 | chord | 239 → 594 | 356 | 284 |
| 12:00 | great circle | 248 → 706 | 435 | 393 |

A low sun stretches every cascade's caster volume toward the light, so the far cascades take most of the window's
coarse chunks. `voxel.Render.FarShadowMinLOD 2` only trims the low-sun chord's far batches to 1,480. GPU frame P50 moved
by +0.3 ms at the low sun on the chord (6.48 → 6.77 in the quietest interleaved pair) and +0.1 ms on the great circle;
the other pairs were inside the shared machine's noise (other sessions' editors were running). The picture changes
from raised views: a hill's shadow that faded at 200 m now runs on across the far slope; at eye level the ground past
200 m is a thin band and almost no pixel changes. With the near cascades shortened (r.Shadow.DistanceScale 0.1) every
terrain shadow past 2,000 uu comes from the far cascades, which shows them working end to end.

### A World's Shadow Method (D164)

The shadow method is the project's (shadow maps here: the cascades above; `r.Shadow.Virtual.Enable 0`), but a world can
ask for its own while it runs: `UVoxelWorldConfiguration::ShadowMethod`, Project (the default, untouched),
VirtualShadowMaps or ShadowMaps. `FVoxelShadowMethodOverride` sets the cvar when the world's renderer starts (before the
first region component reads it for the terrain's Nanite setting, so Auto then puts the terrain on Nanite) and gives
the value from before back when the last world that set it ends; worlds that disagree are logged and the last one wins;
a value typed at the console wins over every world; a dedicated server sets nothing. The renderer's "the terrain on
Nanite" line names the world's shadow method.

The case for it (the parent's `Documentation/RUNTIME_NANITE_OPTIN_PLAN.md`, O3, frozen): a planet seen from altitude. At a low
sun virtual shadow maps draw the terrain's cast shadows across the disc, where the cascades end; with the terrain on
Nanite they cost about the cascades' GPU time on the planet routes (0.5-0.8 ms more render thread). On a plane world
they cost 0.6-1.0 ms more GPU for sharper near shadows, so the project keeps the cascades.

### What Lumen Sees

Lumen (hardware ray tracing on this project: `r.Lumen.HardwareRayTracing` 1) traces the ray tracing scene, so the
terrain is in it: every current chunk mesh and seam bucket of `FVoxelSceneProxy` has an `FRayTracingGeometry` over the
vertex and index buffers the proxy uploaded (visual polish F3.3, 2026-11-03; D-VP4's spike chose the path,
[LUMEN_OFFSCREEN_TERRAIN_SPIKE.md](../Research/LUMEN_OFFSCREEN_TERRAIN_SPIKE.md)). An overhang that leaves the screen
keeps darkening the ground under it, and a sealed cave stays dark.

- **Built once on the GPU.** An upload builds its mesh's acceleration structure (fast build, no updates); nothing runs
  on the workers and no voxel is read. The geometry belongs to the mesh: an LOD swap, an edit's re-mesh and a seam
  rebuild upload new buffers and build anew, an unload or a cleared bucket releases it, and a recreated proxy gets its
  meshes, and with them its geometry, back through `RecoverLostRenderData` (G15, F3.4).
- **The current mesh only.** A crossfade's outgoing mesh, a held swap's visible Previous and a seam bucket fading out
  have none: rays see the mesh the fade ends on.
- **Cached per chunk** on the chunk primitives (the default since G116, [Chunk Primitives](#chunk-primitives)): every
  chunk and seam mesh whose build has completed is in the ray tracing scene, with no per-frame work. The rest of this
  bullet is the region proxy's path (`voxel.Render.ChunkPrimitives 0`).
- **Gathered every frame** (`GetDynamicRayTracingInstances`), one instance per mesh whose build has completed, with the
  terrain material; a mesh still building joins the next frame. Each mesh keeps its mesh batch and the instances view it
  and the proxy's transform, so the gather allocates nothing. Only meshes whose box is within the view's Lumen max
  trace distance (the post process setting, 20,000 uu by default) times `voxel.Render.RayTracing.TraceDistanceScale`
  (1) are gathered: about 290 of the window's 1,100 meshes. The engine's per-instance work each frame is the gather's
  cost: all 1,100 cost the game thread +0.9 ms (chord) and +1.5-3.0 ms (great circle). A ray from a pixel near the camera
  ends before the meshes left out; a pixel farther than the trace distance traces as before (screen traces). The
  engine's cached path (`CacheInstances`) would remove the per-frame work, but it takes instance transforms from
  GPUScene, which this proxy does not use (its batches carry the primitive uniform buffer): a first version on that path
  cached its instances and none reached the ray tracing scene.
- **Cost** (2026-11-03, the streaming bench, `voxel.Render.RayTracing` 0 and 1 interleaved, three runs each, noon with
  the clock stopped, a 2,874 x 1,358 PIE viewport): GPU frame P50 +0.14 ms on `VoxelDemo`'s chord (6.45 → 6.59) and
  +0.10 ms on `PlanetTest`'s great circle (5.82 → 5.92), game thread P50 +0.29 and +0.42 ms; 62 MB of BLAS at the
  chord's peak (55-57 MB at rest, about 1,100 meshes) and 68 MB on the great circle (46 MB at rest), the bench's
  `RTGeomN` and `BLASMB` columns (`peakRayTracingMB` in its JSON). Built on the GPU: about 19,000 builds a run, nothing
  on the workers.
- **Off** with `voxel.Render.RayTracing 0` (a change recreates the region proxies, whose chunks re-mesh), or where the
  project or the RHI does not allow ray tracing. `voxel.Render.RayTracingStats` gives the geometries alive, their BLAS
  megabytes and the instances the last frame gathered; test `Rendering.RayTracing.ChunkGeometry` (the in-editor gate).

**Lumen's surface cache** (G116 step 4, 2026-11-04, and the fitted cards, 2026-11-05; the plan is
[LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md](../Research/LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md) §4). With
`voxel.Render.LumenCards` 1 (axis cards) or 2 (cards fitted to the surface) every chunk primitive's mesh has Lumen cards
and the primitive is in Lumen's scene, so a ray that hits the terrain reads the surface cache: the bounce off the terrain
is back. **Off by default** (0), the user's choice until the cards close the gap under overhangs: the fitted cards cover
the overhang's underside and bring the voxel terrain to the level of an engine mesh with its own cards when only world
traces count, but on screen Lumen's screen traces read the visible underside's lit pixels, which no card matches (below).
G116 is closed as an engine limit (2026-11-05): that residual is the screen traces', not the terrain's cards.

- **Six axis-aligned cards over the mesh's box** (`BuildVoxelChunkMeshCards`, `MeshCardRepresentation::SetCardsFromBounds`,
  as the engine gives dynamic and spline meshes), built with the mesh when the region component takes it (the box is all
  they need: nothing on the workers, no neighbour read) and released with it. One-sided: a two-sided mesh's 50 uu
  sampling bias would let a cave's hit take the lit ground's card above it.
- **The primitive joins Lumen's scene** through `GetMeshCardRepresentation` and `bAffectDynamicIndirectLighting` (off
  without cards; `UpdateVisibleInLumenScene` after the proxy's constructor sets it), which also has the scene cache a
  `LumenCardCapture` draw command for its static batch: Lumen captures each card page from it, at the resolution the
  page's distance asks for. A crossfading primitive keeps its cached commands, so its cards are captured as usual.
- **One layer per direction.** A card captures the first surface facing it inside its box, so one card per direction over
  a whole chunk sees one layer: where a chunk holds an overhang above a cave, the -Z card captures the cave's ceiling and
  the overhang's underside has no coverage (Lumen's coverage view, `r.Lumen.Visualize 5`, shows it magenta), and a ray
  that hits it reads black as before. `voxel.Render.LumenCards.Slices` cuts the box into parts along each axis with two
  cards per part, which peels the layers (3 slices cover the repro's underside) at that many times the surface cache's
  texels.
- **Cards fitted to the surface** (`voxel.Render.LumenCards 2`, `BuildVoxelChunkMeshFittedCards` in
  `VoxelChunkMeshCards.cpp`): the engine's mesh card build for static meshes (`MeshCardRepresentationUtilities`,
  editor-only and ray traced with Embree) redone over the mesh's own triangles. The triangles are sampled into a grid of
  cells over the mesh's box (`.Resolution`, 16 along the longest side: four of a 64-voxel chunk's voxels a cell, the grid
  a quarter cell off the box so voxel-aligned faces never sit on a cell boundary); for each of the six directions every
  column is walked from the box's face on that side, and a cell of surface facing that way (by the engine's normal
  threshold) that follows empty space is a surface element, capturable from any near plane between the last surface in
  front of it and itself. Clusters grow greedily as the engine's do: the outer layer first, then the near plane that
  captures most of what is left, while a cluster covers `.MinCells` (4) densely enough; a card over each cluster's cells,
  its near face on the cell boundary behind the surface in front. `.MaxCards` (16 of Lumen's 32) keeps the ones covering
  most. So the overhang's underside above a cave's ceiling, a cave's floor under the ground and a wall behind another
  each get a card; Lumen's coverage view shows the repro's underside covered (the axis cards leave it magenta). A chunk's
  cards are fitted on its mesh worker (`PrebuildVoxelChunkMeshCards`, about 400 us a 64-voxel interior) and a seam's on
  its seam worker, the bucket keeping its seams' best by coverage (`MergeVoxelPrebuiltChunkMeshCards`): nothing on the game
  thread (a settings change between the worker and the upload, or the tests, fit them at the upload instead). About 9.7
  cards a chunk mesh and 12 a seam bucket; the kept cards capture 93 % of the sampled surface elements of a chunk mesh
  and 84 % of a bucket's (`voxel.Render.LumenCardStats`). The surface cache holds them in fewer pages than the axis cards
  (438-447 of 1,024 at rest on `VoxelDemo` against 471; at most 348-366 while streaming against 442-825), as fitted cards
  span the surface, not the box.
- **Cost** (2026-11-04, the streaming bench, `voxel.Render.LumenCards` 0 and 1 interleaved, three runs each, noon with the
  clock stopped, 2,874 x 1,360): GPU frame P50 +0.25 ms on `VoxelDemo`'s chord (6.94 → 7.19) and +0.22 ms on
  `PlanetTest`'s great circle (6.25 → 6.47); the render thread's busy time +1.0 and +0.7 ms (9.48 → 10.47,
  11.63 → 12.30); the game thread +1.6 ms on the chord (19.43 → 21.03) and none on the great circle. Lumen captures
  about 26 card pages a frame while streaming against 8.5 without the terrain's cards (P95 78, at most 235 of its 300 a
  frame), with at most 8 mesh cards waiting; the surface cache's atlas (a fixed allocation) holds the terrain's cards in
  31-66 % of its pages at rest and at most 825 of 1,024 on the great circle, plus about 1.5 MB on the CPU.
- **Cost of the fitted cards** (2026-11-05, the streaming bench, `voxel.Render.LumenCards` 0, 1 and 2 interleaved, three
  runs each, noon with the clock stopped, this worktree's 1,280 x 722 PIE viewport): GPU frame P50 off → axis → fitted
  5.40 → 5.53 → 5.63 ms on the chord and 5.43 → 5.54 (fitted) on the great circle (an axis run there reads 8.42, an
  outlier); the render thread's busy time 9.14 → 9.37 → 9.69 and 11.39 → 12.27 → 12.82 ms; the game thread 18.48 →
  18.24 → 18.47 on the chord and 21.76 → 22.92 → 23.45 on the great circle, where the runs of one side span 3.8 ms
  (19.94-23.70 off). Lumen captures about 37-40 card pages a frame while streaming with the fitted cards against 24 with
  the axis cards and 10 without (P95 103-120, under its 300), with at most 2 mesh cards waiting. Fitting on the game
  thread instead (a first version) cost the chord's game thread +1.0 ms P50: seam buckets are most of the uploads.
- **On** with `voxel.Render.LumenCards 1` or 2, off (the default) with 0: a change recreates the primitives from re-sent
  meshes, in or out of Lumen's scene.
  Tests `Rendering.ChunkPrimitives.CardsFromBounds` (the axis cards' boxes, headless), `Rendering.ChunkPrimitives.FittedCards`
  (stacked layers, walls, the cap, the workers' cards and the bucket merge, headless) and `Rendering.ChunkPrimitives.Lifecycle`
  (cards and scene membership in both modes, the in-editor gate).

What it does not give yet:

- **The on-screen brightness off screen.** The ground under a voxel overhang reads 0.91 of its on-screen brightness off
  screen with the axis cards and 0.92-0.93 with the fitted cards (and with 3 slices), where under an engine cube with its
  own cards it reads 0.98 (the table below). The cards are not what is left: the fitted cards cover the underside (the
  coverage view), and a finer grid (`.Resolution 32`), 4 times the cards' texel density or hit lighting change nothing
  (0.91-0.92). With Lumen's screen traces off (`r.Lumen.ScreenProbeGather.ScreenTraces 0`, both frames on world traces)
  the voxel overhang reads 0.94 without cards, 0.95 with the axis cards and **0.96** with the fitted ones, against
  0.96 → 0.97 under the engine cube: the fitted cards give the terrain what the engine's own cards give its meshes. On
  screen the voxel overhang's rounded underside is in view, and screen traces read its final lit pixels; the cube's flat
  underside is edge-on from the camera, so its ground is lit by world traces in both frames and the cube is not a like
  for like reference. On `PlanetTest` the site reads 0.88-0.89 whatever the cards.
- **Hit lighting is not the answer.** `r.Lumen.HardwareRayTracing.LightingMode 1` evaluates the terrain's material and
  direct light at a hit, and works with this proxy as it is (hit shaders take positions from the ray tracing geometry,
  not the vertex factory's position view, which the proxy leaves null). Sunlit terrain seen in a ray turns from black to
  lit, but terrain in shadow still reads its own indirect light from the missing surface cache: off screen under the
  overhang 0.160 → 0.171 on `VoxelDemo` and 0.376 → 0.383 on `PlanetTest`, the sealed caves unchanged (0.111, 0.029),
  for +1.3 ms of GPU frame P50 on the chord (4.91 → 6.20) and +0.85 ms on the great circle (4.83 → 5.68) (the streaming bench, three interleaved runs each) (2026-11-03, G116's work; captures on the parent's `media/g116-surface-cache-plan` branch).
- **Water.** Water tiles have no ray tracing geometry: the sea is translucent (or Single Layer Water) and is not an
  occluder Lumen needs.
- **The far field, unless Lumen's far field is on.** Its patches are in the ray tracing scene, but the engine culls
  the near-field layer past `r.RayTracing.Culling.Radius` (30,000 uu, culling mode 3, in front of the camera too), and
  every patch drawn lies past the voxel window: none was ever traced (G117; `r.RayTracing.Culling 0` shows them all). The patches now sit in the engine's far-field layer
  (`bRayTracingFarField`, `voxel.World.FarFieldRayTracing` 1), which Lumen traces past the near field's reach when
  `r.LumenScene.FarField` is 1, out to `r.LumenScene.FarField.MaxTraceDistance` (10 km); the project leaves it 0, and
  then nothing gathers them. Turned on, it changes nothing visible on `VoxelDemo` from 9,000 uu up or on `PlanetTest`
  at 1.6 R (a hit is black for the same reason as the terrain's, G116) and costs +0.09-0.15 ms GPU P50 (the streaming
  bench, three interleaved runs, noon with the clock stopped: chord 6.34 → 6.46, great circle 5.85 → 5.94, a great
  circle at 1.6 R 4.82 → 4.97), so it stays off (decision D42 in the project's findings). The layer itself costs nothing
  against the near-field layer: both cull every patch with Lumen's far field off.
- **The far field's acceleration structures only when something traces them** (G121, 2026-11-04). A patch is a
  `UVoxelFarFieldPatchComponent`: its proxy draws the sections as `UProceduralMeshComponent`'s did (`FLocalVertexFactory`,
  a dynamic batch a section, the same vertices) and builds ray tracing geometry for the terrain section alone (the sea and
  its underside are translucent, and Lumen's rays pass them), only while the patch can be traced: in the far-field layer
  (mode 1) with `r.LumenScene.FarField` on, whose change recreates every proxy, in the near-field layer (mode 2) always,
  out of the scene (mode 0) never. A proxy with no geometry is not ray tracing relevant, so the scene skips it. The
  engine's procedural mesh proxy built a BLAS for every section whenever ray tracing was enabled, whatever the flags, and
  held it while the component lived (`r.RayTracing.Geometry.ProceduralMeshes` only dropped its instances and no longer
  reaches the far field). `D3D12.DumpRayTracingGeometries all` on `VoxelDemo` from 9,000 uu up: 4,977 geometries and
  102.4 MB of the scene's 148.6 MB in every mode before, none now at the defaults (the scene 45.4 MB), 1,875 terrain
  sections and 82.5 MB with Lumen's far field on or in mode 2; on `PlanetTest` at 1.6 R (no far-field sea): 1,173 and
  51.6 MB of 56.0 MB before, none now (3.9 MB), the same 1,173 and 51.6 MB with Lumen's far field on. The frame is the same: the ray tracing far-field view
  (`r.RayTracing.Visualize Barycentrics`, `r.RayTracing.Visualize.FarField 1`) with Lumen's far field on shows every
  patch and is identical before and after (at most 1 level), the lit frames from those two poses differ within the runs
  of one build, and the fixed-exposure captures are within their floor. The streaming bench (three runs a route, noon
  with the clock stopped, adjacent fresh-editor sets): GPU frame P50 8.40 → 8.47 ms on the chord and 6.72 → 6.81 on the
  great circle, game thread 18.86 → 18.97 and 21.34 → 22.50, whose runs overlap (21.3-22.1 against 22.0-22.7). Tests
  `FarField.Planet.RayTracingLayer` (the sections each mode traces, headless) and `Rendering.RayTracing.FarFieldGeometry`
  (the proxy's geometries, the in-editor gate).

| `VoxelDemo`, overhang and sealed cave (D-VP4's repro) | Under the overhang, on screen → off screen | Off / on | Sealed cave |
|---|---|---|---|
| `voxel.Render.RayTracing 0` (Lumen in screen space only) | 0.240 → 0.258 | 1.08 (brightens: F3.3) | 0.247 |
| `voxel.Render.RayTracing 1` | 0.177 → 0.159 | 0.90 | 0.111 |
| `PlanetTest` (30N 20E), 0 | 0.443 → 0.398 | 0.90 | 0.090 |
| `PlanetTest`, 1 | 0.433 → 0.378 | 0.87 | 0.029 |
| `VoxelDemo`, chunk primitives, `voxel.Render.LumenCards 0` (2026-11-04) | 0.174-0.177 → 0.160-0.162 | 0.91-0.92 | 0.111 |
| `VoxelDemo`, `voxel.Render.LumenCards 1` | 0.192-0.193 → 0.175-0.177 | 0.91-0.92 | 0.111 |
| `VoxelDemo`, cards, 2 slices / 3 slices | 0.191 → 0.178 / 0.194 → 0.181 | 0.93 / 0.93 | 0.111 |
| `VoxelDemo`, an engine cube slab in the overhang's place, cards 0 | 0.162 → 0.153 | 0.94 | 0.111 |
| `VoxelDemo`, the cube slab, cards 1 | 0.203-0.204 → 0.199-0.200 | 0.98 | 0.111 |
| `PlanetTest`, cards 0 | 0.433 → 0.378 | 0.87 | 0.029 |
| `PlanetTest`, cards 1 (1, 2 or 3 slices) | 0.437 → 0.383 | 0.88 | 0.029 |
| `VoxelDemo`, cards 0 / 1 / 2 (fitted, 2026-11-05) | 0.175 → 0.158 / 0.190 → 0.173 / 0.192-0.193 → 0.177-0.180 | 0.90 / 0.91 / 0.92-0.93 | 0.098 |
| `VoxelDemo`, cards 2 with `.Resolution 32`, 4 x the texel density, hit lighting | 0.190-0.194 → 0.174-0.179 | 0.91-0.92 | 0.098 |
| `VoxelDemo`, screen traces off: cards 0 / 1 / 2 | 0.179 → 0.169 / 0.182 → 0.173 / 0.185 → 0.178 | 0.94 / 0.95 / 0.96 | 0.097 |
| `VoxelDemo`, the cube slab, cards 2 / screen traces off: 0 / 2 | 0.202 → 0.198 / 0.156 → 0.150 / 0.180 → 0.175 | 0.98 / 0.96 / 0.97 | 0.098 |
| `PlanetTest`, cards 0 / 1 / 2 (2026-11-05) | 0.414-0.416 → 0.367-0.370 | 0.88-0.89 | 0.024 |

Mean luminance of the inner 60 % of the compared regions, noon with the clock stopped, exposure and anti-aliasing off;
the spike's numbers for its prototype were 0.176 → 0.159 (0.91) on the demo and a planet cave of 0.039. The cards' rows
are one PIE each, the settings switched in turn (ranges: the same setting twice). With the cards the ground under the
overhang is 10 % brighter on and off screen (the overhang's lit top and the ground around it bounce light again) and the
sealed caves are unchanged (no leak); under an engine cube with its own cards the off-screen ground is within 2 % of the
on-screen one, so the remaining gap under the voxel overhang was its cards' coverage. The 2026-11-05 rows are one PIE
each on a later build (main with G73 and G125) in a 1,280 x 722 PIE window (step 4's: 2,874 x 1,360); the sealed cave
reads 0.098 there in every mode against step 4's 0.111, the cause not looked into, and every mode was measured on the
same build and window: the
fitted cards cover the underside and take the ratio to 0.92-0.93; with screen traces off they reach the engine cube's
level (0.96 against 0.97), so what is left on screen is the screen traces' view of the underside, not the cards.

---

## Crossfades

A chunk's mesh is never swapped in one frame. When a chunk re-meshes (an LOD change, a correction) the proxy keeps the
previous mesh and draws both with complementary dither masks for `voxel.MeshFade.Duration` (0.35 s) through the
Masked fade material; `voxel.MeshFade 0` swaps at once. `FVoxelFadeScheduler` keeps the clock:
interiors and seam buckets share one scheduler so everything released together fades together.

- **The fade material.** The world actor's `FadeMaterial` if it names one, else the terrain material's companion by
  name: its base material's `<Base>_Fade` beside it (`M_VoxelMaster_Fade` for `M_VoxelMaster` and its instances,
  `UVoxelRegionComponent::GetDerivedFadeMaterialPath`); none (an engine material, no companion) swaps at once. A name is
  no reference the cooker follows, so a packaged game had no crossfade until G342 (2026-12-04): the cook of a level now
  records the companion as its world actor's `FadeMaterial` when that is None (`AVoxelWorldActor::PreSave`, a save
  with a target platform only), a soft reference the cooker takes, and the region components use the world's before
  the name (`SetWorldFadeMaterial`, through `FVoxelMeshRenderer::SetFadeMaterial`). An editor save keeps None, so in
  the editor the companion follows `VoxelMaterial` as before. A world actor spawned at runtime, never saved in a
  cooked level, records nothing: it names its fade material itself or ships the companion another way. Test
  `Streaming.CookedFadeMaterial` (headless too); the packaged game's record is under G342 in `Documentation/FINDINGS.md`.
  The two other materials the code found by a path, the Nanite section's and the cross billboards', are recorded the
  same way since G349 (`MATERIAL_SYSTEM.md` "The Terrain on Nanite", `SCATTER_SYSTEM.md` "Billboard Material").

- **Holds** (R24). An LOD-change interior swap holds at the old mesh until its rebuilt seams land, then fades in with
  them (`voxel.MeshFade.SeamHoldMs`, 1,000 ms, a failsafe; a ring sweep releases in 0.2-0.6 s). The chunk manager
  drives them through `SetChunkFadeHold` / `SetSeamFadeHold`.
- **Appearances** (R24). New geometry at the streaming frontier fades in from nothing, held until its ready seams land
  (`voxel.MeshFade.AppearHold`); only geometry beyond `voxel.MeshFade.AppearMinDistance` (7,000 uu, the LOD 0 band's
  edge) fades, so nothing near the player turns see-through. The distance is measured from the camera
  (`SetViewerPosition`), not from the streaming viewer, which a descending camera's prefetch puts below it.
- `voxel.MeshFade.MaxConcurrent` (512) caps fades in flight; `voxel.MeshFade.Stats [fades] [x y z]` lists them, the
  holds, the proxy's fade states and what the last frame drew of a chunk (tests `Rendering.Crossfade.SwapReachesProxy`,
  `Streaming.EditReachesProxy.*`, which need a real RHI).

On the chunk primitives a fade is a primitive drawing dynamically for its length ([Chunk Primitives](#chunk-primitives));
the scheduler, the holds and the materials are the same, and so are the tests (`Rendering.ChunkPrimitives.Crossfade`).

The scheduling side (when a swap is held, seam buckets) is in [STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md).

---

## Vertex Format and Colour Encoding

`FVoxelLocalVertex` (40 bytes): position, tangent X and Z (`FPackedNormal`), UV0 (the face UVs for tiling), UV1, colour.

| Attribute | Data | Material access |
|-----------|------|-----------------|
| UV1.x | MaterialID (exact float) | `MF_GetMaterialID` |
| UV1.y | Face type against local up: 0 top, 1 side, 2 bottom (on a planet the radial direction) | |
| Colour R | MaterialID (0-255); in a material blend (the far field, G45; a Dual Contouring border, VP2-O4) the quad's second material | `round(VertexColor.R * 255)` |
| Colour G | BiomeID (0-255); on a Dual Contouring border with three materials the third | `round(VertexColor.G * 255)` |
| Colour B | AO in the top 2 bits (0, 64, 128, 192); on a Dual Contouring border the third material's weight (0-63) | `floor(VertexColor.B * 4)` → 0-3 |
| Colour A | 255; in a material blend below 255: the far field 255 less the second material's weight, a Dual Contouring border 254 less 254 x it | |

```cpp
// In material:
AO = floor(VertexColor.B * 4);  // 0-3
AOFactor = 1.0 - (AO * 0.25);   // 1.0, 0.75, 0.5, 0.25
FinalColor = BaseColor * AOFactor;

```



### The Mesh Buffers

`FVoxelSceneProxy::CreateMeshBuffers_RenderThread` uploads every chunk, seam and water mesh as five buffers: the vertex
stream, the colour (4 bytes a vertex), tangent (8) and texcoord (UV0 and UV1, 16) buffers behind the vertex factory's
shader resource views, and the 32-bit indices. Where `FLocalVertexFactory` has manual vertex fetch at the proxy's feature
level (`bPositionOnlyVertexStream`: every desktop RHI the project targets) its shaders read only the position stream
and fetch the other attributes from the views, so the vertex stream holds the positions alone (12 bytes,
`FVoxelChunkRenderData::VertexStride`); elsewhere it holds the interleaved `FVoxelLocalVertex` (40). The tangent,
texcoord and colour stream components name the position buffer flagged `ManualFetch`: no stream binds them, and since
the position buffer is also the tangent one the vertex factory makes no position-only declarations, so the depth and
shadow passes draw as before. The ray tracing geometry (F3.3) reads the positions at the stream's stride. A vertex
costs 40 bytes on the GPU with manual vertex fetch, 68 without, plus the indices.

Each proxy counts the bytes of the mesh buffers it holds (`FVoxelSceneProxy::GetMeshBufferBytes`: added at upload,
taken off by `FVoxelChunkRenderData::ReleaseResources`), crossfade-retained meshes included; the renderer's
`GetGPUMemoryUsage`, the streaming bench's `RendGPUMB`, sums its region proxies
(`UVoxelRegionComponent::GetProxyGPUMemoryUsage`), and `VoxelWorlds.Rendering.RayTracing.ChunkGeometry` checks the
count and the stride through an upload, a crossfade, a seam and an unload.

Results (2026-11-04, VoxelWorlds `fix/g119-g120-vertex-memory`):
- **G119.** `FVoxelChunkRenderData::GetGPUMemoryUsage` counted the texcoord buffer at 8 bytes a vertex; it is 16
  (`CalcGPUMemoryUsage`). And `RendGPUMB` was not the proxies' figure: it was the mesher's vertices (`FVoxelVertex`,
  28 bytes) and the indices of the chunk meshes alone. It reads what the proxies hold now, about 2.5 times the old
  figure (chord peak / end 24.3 / 23.2 MB on main, 64.1 / 56.9 counted; great circle 26.6 / 25.8, 66.4 / 61.5).
  The proxy's memory footprint (`GetGPUMemoryUsage`, memreport) now covers the seam and water meshes it left out.
- **G120.** Every vertex went up twice, interleaved (40 bytes) and in the views (28), and the shaders read 12 of the
  interleaved 40. With the positions alone: `RendGPUMB` chord 64.1 / 56.9 → 43.0 / 38.7 MB (-33% / -32%), great
  circle 66.4 / 61.5 → 45.8 / 41.6 (-31% / -32%), three runs each, the clock fixed; the RHI's own sizes on `VoxelDemo`
  (settled, streaming frozen): the chunk vertex buffers 16.37 → 4.91 MB (12/40), the other four unchanged. GPU frame
  and game thread P50 unchanged (two adjacent pairs of fresh-editor sets: chord GPU 6.94 → 6.80 ms, game thread
  18.36 → 18.60; great circle 6.26 → 6.22 and 21.18 → 21.19; the machine drifted +2 ms of game thread over the session,
  so sets an hour apart do not compare). Mesh digests
  (209), the editor gate (20/20, the 111 parity lines) and `voxel.Render.RayTracingStats` on `VoxelDemo` (940
  geometries, 51.4 MB) unchanged; the captures within the run-to-run floor.

---

## Renderer Interface

`Source/VoxelRendering/Public/IVoxelMeshRenderer.h`, called from the game thread only. The groups:

| Group | Members |
|-------|---------|
| Lifecycle | `Initialize`, `Shutdown`, `IsInitialized`, `FlushPendingOperations` |
| Chunk meshes | `UpdateChunkMeshFromCPU`, `RemoveChunk`, `ClearAllChunks` |
| Seam meshes | `UpdateSeamMeshFromCPU`, `RemoveSeamMesh`, `ClearAllSeamMeshes`, `GetSeamMeshOwners` |
| Fades | `SetChunkFadeHold`, `SetSeamFadeHold`, `GetSeamFadeRemainingSeconds`, `WillFadeInChunk`, `SetViewerPosition` |
| Materials | `SetMaterial`, `GetMaterial`, `GetSurfaceMaterial`, `UpdateMaterialParameters`, `SetMaterialAtlas`, `GetMaterialAtlas` |
| Water | `SetWaterMaterial`, `UpdateWaterTileMesh`, `RemoveWaterTile`, `ClearAllWaterTiles`, `GetWaterTileDrawInfo` |
| Recovery | `ConsumeLostRenderData` |
| Queries | `IsChunkLoaded`, `GetLoadedChunkCount`, `GetLoadedChunks`, `GetGPUMemoryUsage`, `GetTotalVertexCount`, `GetTotalTriangleCount`, `GetChunkBounds`, `GetTotalBounds` |
| Debugging | `GetDebugStats`, `DrawDebugVisualization`, `GetRendererTypeName` |

---

## Water Tile Rendering

Water tiles are keyed by `FIntVector2` (XY chunk column), separate from terrain chunks keyed by `FIntVector`. See
[WATER_SYSTEM.md](WATER_SYSTEM.md) for the water system (flag storage, propagation, meshing, tile management).

```
FVoxelMeshRenderer::UpdateWaterTileMesh()
    ↓ ConvertToVoxelVertices (FChunkMeshData → FVoxelVertex[])
    ↓ the tile's render region
UVoxelRegionComponent::UpdateWaterTileFromCPUData()
    ↓ ENQUEUE_RENDER_COMMAND
FVoxelSceneProxy::UpdateWaterTileFromCPUData_RenderThread()
    ↓ GPU buffers, an FLocalVertexFactory, stored by FIntVector2

FVoxelSceneProxy::GetDynamicMeshElements()
    ├── [Pass 1] Terrain chunks and seams
    └── [Pass 2] Water tiles: WaterMaterial, the same culling, no shadow, not an occluder
```

**GetViewRelevance**: Water material relevance is OR'd with terrain material relevance so the scene proxy correctly
reports translucency support when water uses a translucent or Single Layer Water material. **CreateSceneProxy**: the
water material is re-synced to a recreated proxy.

### Water Material Requirements

- **Translucent** or **Single Layer Water** shading model, not opaque (water draws in a separate pass and needs sorting)
- Configured via `UVoxelWorldConfiguration::WaterMeshMaterial`; when null no water is drawn (the demo actor's
  fallback plane aside, `AVoxelDemoActor::bShowWaterPlane`)

---

## What the Renderer Does Not Draw

**An island's far ocean** (WM-E1): the chunk manager builds it on its own procedural mesh components, using
`IVoxelMeshRenderer::GetSurfaceMaterial()` (the material terrain is drawn with: the world component's atlas instance)
for its seabed.

**The far field** (a planet's since spherical Phase 6, WM-BP9; a plane's and an island's since MP3, WM-MP1;
[LOD_SYSTEM.md](LOD_SYSTEM.md) "The Far Field"): the chunk manager's `FVoxelFarFieldPresenter` keeps one procedural
mesh component per built patch, at the patch's origin in double with float offsets of the patch's size (the render
regions' rule, a patch being its own region): section 0 the terrain with `GetSurfaceMaterial()`, 1 the sea and 2 its
underside with the water material.

- A far-field terrain vertex is a voxel terrain vertex as the voxel vertex factory presents it
  (`FVoxelLocalVertex::FromVoxelVertex` with the planet's radial face up, +Z on a heightmap world): UV1 = (material id,
  face type), colour (the quad's second material, biome, AO 0, alpha 255 less the second material's weight; G45), the
  tangent cross(Z, N), UV0 the position on the normal's dominant plane in voxels (relative to the patch).
- Both materials are flat per triangle (vertices duplicated where quads' pairs differ) and the terrain material picks
  between them per pixel by the interpolated weight ([MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md) "Far-Field Material
  Blend"). A voxel chunk vertex has alpha 255 (weight 0) except on a Dual Contouring material border, which blends
  the same way since VP2-O4 ([DUAL_CONTOURING.md](DUAL_CONTOURING.md) "Materials and soft borders"). The chunk meshes'
  colour view is `R8G8B8A8` over `FColor`'s bytes, as the engine's `FColorVertexBuffer` uses: the manual fetch swizzles
  `.bgra` itself ([MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md) "Soft Material Borders").
- Sections are shown and hidden with `SetMeshSectionVisible` (a render command), so the window's hole moving costs no
  proxy rebuild; a component is created when its patch is built and goes when the patch is released or pruned. They
  are about 200 bytes a vertex (the component's CPU copy and the GPU one): 29-56 MB at the surveyed sites of the three
  test planets, up to 83 MB looking down on the small one from orbit (P6.4).
- Above the voxel cut-over ([LOD_SYSTEM.md](LOD_SYSTEM.md) "Orbit and Back") the window holds no chunk and the far
  field is all that draws the terrain: on the 50 km test planet 145 patches (18.5 MB) at 600 m, 59 (9 MB) from 1 R and
  41 (6 MB) from 2 R.

---

## Pipeline States in a Cooked Game

A cooked game has no shader compiler, but the driver still turns each pipeline state (a material's shaders with a
vertex declaration and a pass's render state) into GPU code. The engine's PSO precaching (`r.PSOPrecaching`) does that
on its precompile pool when a component registers, for the materials the component reports; a state a draw needs that
was not precached is created at that draw, on the render thread, and the game logs it as
`Encountered a new graphics PSO ... (PSOPrecacheState: Missed)`. The editor precaches nothing (`IsComponentPSOPrecachingEnabled`
is off with `GIsEditor`), so only a packaged game, or `UnrealEditor.exe -game`, shows any of this.

**What the voxel engine reports (G346, 2026-12-05).** `UPrimitiveComponent::PrecachePSOs` asks the class's
`CollectPSOPrecacheData`, which is empty unless the class fills it, and `UMeshComponent::SetMaterial` calls it again on
a new material. The voxel components filled nothing, so a cooked game created every voxel state at its first draw:
under `r.PSOPrecache.Validation 2` eight kinds, `M_VoxelMaster` on the region component (shadow, one-pass point light,
velocity and virtual texture passes) and on the far field's patches (depth and base), `M_VoxelMaster_Fade` on the region
component (base, shadow, depth), and `M_VoxelWater` and `MI_VoxelRiver_Demo` on the procedural meshes of the seas and the
water bodies (single layer water). Now:

- `UVoxelRegionComponent::CollectPSOPrecacheData` reports the terrain material, the crossfade's and the water's (each
  once) through the local vertex factory the chunk meshes use, at high priority; the component asks for them at
  `OnRegister` and when `SetMaterial`, `SetFadeMaterial` or `SetWaterMaterial` changes one. The vertex factory's data
  is `VoxelPSOPrecache::GetChunkVertexFactoryDataList` (`VoxelPSOPrecache.h`): with manual vertex fetch (DirectX 12) the
  type's default declaration, whose position-only stream is the chunk meshes' (the stride is no part of a D3D12
  pipeline state); without it the declaration `InitVoxelLocalVertexFactory` builds, from the same
  `FillVoxelLocalVertexFactoryData`. The runtime Nanite primitives draw through another vertex factory and are not
  reported.
- `UVoxelFarFieldPatchComponent::CollectPSOPrecacheData` reports its sections' materials through the local vertex
  factory.
- The procedural mesh components (an engine class that reports nothing) are requested by their owners after their
  materials are set: the far ocean's sections (`VoxelFarOceanManagerPrivate::SetSection`, only for a new material), the
  planet's ocean and the water bodies' meshes (`VoxelPSOPrecache::RequestLocalVertexFactoryMaterials`).

Tests `Rendering.PSOPrecache.RegionReportsItsMaterials` and `Rendering.PSOPrecache.AddMaterials` (headless too) read
what the region component reports; the requests themselves only a packaged game shows (`r.PSOPrecache.Validation 2` on
its command line as `-ini:Engine:[ConsoleVariables]:r.PSOPrecache.Validation=2` logs a `PSO PRECACHING MISS` block per
kind, with the component and the material).

**What is left is the engine's.** Twelve packaged walks of `VoxelDemo` before and after (`walk_frames.py --packaged`, three
at `t.MaxFPS 60` and three uncapped each, the driver's shader cache warm) log 91 or 92 misses before and 83 or 84 after:
about 80 global graphics states at the start that nothing precaches, the Lumen scene's raster state about 100 s in and
the hair pass's at about 174 s. With the driver's cache warm (every launch of an executable after its first) none costs a
frame: the first frames, the walk's percentiles and its frames over 33.3 ms are the same before and after (the misses'
creation time in the first 20 s, 0.33 to 1.4 s on the workers before, 0.19 to 0.74 s after). With it cold (the first
launch after an install or a driver update; two runs each with a renamed executable) the first frame takes 3.8 to 4.6 s
and the fourth 1.8 to 2.4 s before and after alike; after, the fifth is 0.25 to 0.41 s instead of 0.62 to 0.68 s, a
0.35 to 0.39 s frame about a second after it is gone, the misses' creation time is 5.1 to 5.9 s instead of 7.8 to 8.7 s, and the
pawn stands 0.8 s sooner. On a cold cache the precache pool's 15 threads also compile about 5,600 states for about 110 s,
before and after alike (the fix adds 27): most are the engine's global compute shaders, all of which Windows precaches at
the start (`r.PSOPrecache.GlobalShaders 1`, MegaLights' and Lumen's among them), and while they compile the game thread
can starve (one cold run of four had 33 frames over 33.3 ms in the walk's first 40 s). Whether a bundled, recorded
pipeline cache should take the start's share is D213 in `Documentation/FINDINGS.md`.

---

## Collision

Collision is cooked apart from the visual meshes, on workers, by `UVoxelCollisionManager` (VoxelStreaming): chunks
within a radius of the focus with a velocity lead, meshed with the main mesher at the collision LOD (whole-chunk
domain, the neighbours read from their boundary shells), built into a Chaos triangle mesh off the game thread and
registered on `UBoxComponent` holders under one container actor; edits mark chunks dirty, and a neighbour that arrives
after a cook re-cooks it (G32). The pipeline, its cvars and its audits are in
[STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md) "Collision cooking".

---

## Integration Flow

### Chunk Generation → Rendering

```
[Frame N] ChunkManager dispatches the chunk mesh to a worker
    ↓
[Frame N+1] the worker meshes it (FChunkMeshData)
    ↓
[Frame N+2] ChunkManager receives the mesh (ProcessCompletedAsyncMeshes)
    ↓
ChunkManager::OnChunkMeshingComplete()
    ↓
    ├→ MeshRenderer->UpdateChunkMeshFromCPU(ChunkCoord, LOD, MeshData)
    │   └→ batched upload on the render thread (ProcessBatchUpdate_RenderThread), with a crossfade
    │
    └→ the chunk's seams restaled and queued; collision queued if in range
```

**What a submit costs the game thread (G294, 2026-11-26).** Each part of a submit has its own scope in an Insights trace:
`VoxelSubmit_Renderer` (the renderer's whole call) and inside it `VoxelSubmit_Convert` (`ConvertToVoxelVertices` with the
bounds), `VoxelSubmit_FindRegion`, `VoxelSubmit_RegionChunk` (the region component's), `VoxelSubmit_ChunkInfo`,
`VoxelSubmit_StartFade`, `VoxelSubmit_MeshCards` (the `FVoxelChunkMesh` and its Lumen cards), `VoxelSubmit_Nanite`,
`VoxelSubmit_Retire`, `VoxelSubmit_Proxy` (the chunk primitive's proxy), `VoxelSubmit_CancelFade` and `VoxelSubmit_Bounds`;
beside it in the chunk manager `VoxelSubmit_FindPending`, `VoxelSubmit_Scatter`, `VoxelSubmit_SeamHold`,
`VoxelSubmit_SeamRegistry`, `VoxelSubmit_Water` (the pull and the water tile, `WATER_SYSTEM.md`), `VoxelSubmit_FreeMesh`
and `VoxelSubmit_Loaded`; the region's flush has `VoxelSubmit_FlushPrimitives`. In a traced teleport onto fresh ground on
VoxelDemo (931 submits, 435 of them a mesh and the rest an empty chunk's removal) the renderer's part was 59 to 66 ms of
the submits' 583 to 619, 70 µs a submit: the region's work 50 ms (115 µs a mesh; of it the fade's start 60 µs, the proxy
16 µs, the retire 4 µs, the bounds 4 µs, the mesh with its prebuilt cards under 1 µs), the conversion 11 ms (25 µs a
mesh), and the primitives' flush 16 ms over the frames (outside the submit). What the submits did cost there was the
water's (390 to 417 ms, `WATER_SYSTEM.md`, "What the water costs a mesh submit"), now 159 to 166. On a block world
(`Review_Cubic`, 947 submits, 483 meshes) the conversion was 93 to 94 ms a teleport, 192 to 195 µs a mesh: a cubic mesh
has more vertices, and the conversion wrote them into a fresh allocation on the game thread.

**The render vertices on the mesh worker (G294).** The conversion is pure, so the chunk's mesh job runs it on its
worker beside the Lumen cards (`FChunkMeshData::PrepareRenderVertices`, the one conversion,
`FChunkMeshData::ConvertToVoxelVertices`, which `ConvertToVoxelVertices` here calls too): `FChunkMeshData::RenderVertices`
and `RenderBounds` ride the mesh to the submit, and the job drops the attributes only the conversion read (normals, UVs,
colours, blends; the positions and indices stay). The submit moves them in (`HasRenderVertices`) and converts a mesh that
came another way, and `FVoxelSubmitCounters` counts both. The job prepares only for a renderer that takes them
(`IVoxelMeshRenderer::TakesPreparedVertices`, true here) and never on a dedicated server, whose renderer still converts
at the submit; `voxel.Mesh.PrepareRenderVertices 0` converts at the submit as before. The same bytes reach the region:
the conversion now starts each vertex's two packed words from zero (bits 28-31 of the material word, which nothing reads,
held whatever the allocation held), and `Streaming.PreparedVertices.SmoothSameData` and `.CubicSameData` stream a plane both ways, dig,
and find every chunk's vertices, indices, bounds and drawn triangles the same, each chunk drawing from its own render
region's primitive exactly the triangles it was submitted with (`Meshing.PreparedRenderVertices`: each
mesher's prepared vertices byte for byte against the conversion). A queued mesh holds its positions and its render
vertices (40 bytes a vertex) where it held the mesher's arrays (36 to 48), and a result superseded, discarded or
deduplicated before its submit frees them with its mesh.

**A seam bucket's render vertices on its seam worker (T6c, F1, 2026-12-22).** A seam job converts its mesh the same way after
its cards (`voxel.Seam.PrepareRenderVertices`, 1; the same conditions as the chunk's) but keeps the mesher's arrays,
and the bucket's merge appends the slots' render vertices and unites their boxes in slot order
(`MergeVoxelSeamSlots`); `UpdateSeamMeshFromCPU` moves them in and hands the box to the region
(`UVoxelRegionComponent::UpdateSeamMeshFromCPUData`'s prepared bounds), so neither the conversion nor the box's pass
runs on the game thread. A bucket that came another way is converted as before; `FVoxelSubmitCounters` counts both
(`SeamPreparedTaken`, `SeamConverted`), and the renderer's stats print them. `GetSubmittedSeamHashes` and
`UVoxelRegionComponent::GetSeamDrawInfo` give the tests each bucket's submitted bytes and what its primitive draws. The
scheduling side and the measured result are in [STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md) ("Scheduling and the job").

---

## Debugging

| Command | What it shows |
|---------|---------------|
| `voxel.MeshFade.Stats [fades] [x y z]` | Fades, holds, the proxy's fade states; what the last frame drew of a chunk |
| `voxel.Water.ResendTiles` | Sends every water tile to its region again |
| `voxel.Stream.AuditResidency` | Renderer chunks and seam buckets with no tracked owner |
| `voxel.World.FarFieldStats` | The far field's patches and memory |

- **Missing chunks**: check the chunk's render region exists and holds it (`GetChunkDrawInfo`), and whether the proxy
  was recreated (`ConsumeLostRenderData`)
- **A swap that does not show**: judge an edit from above, not at the crosshair, where the held tool covers the cell
  (G74)
- Use RenderDoc to check the vertex factory's bindings and buffers
