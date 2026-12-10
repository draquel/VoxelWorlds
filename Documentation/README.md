# VoxelWorlds Documentation Index

> State as of 2026-11-02 (code review CR5). Terms: `Documentation/GLOSSARY.md`.

Every document under `Documentation/`. Start with [ARCHITECTURE.md](ARCHITECTURE.md), then the Features doc of the
system you work on. The project root holds the vocabulary (`Documentation/GLOSSARY.md`), every console command and cvar
(`Documentation/EDITOR_CONSOLE_GUIDE.md`) and the open findings (`Documentation/FINDINGS.md`).

- **Features** describe each system as the code is: the current truth.
- **Guides** are how-tos and conventions.
- **Research** holds open design work and the measurement references.
- **Frozen** plans are history, each section true on its date; their results are in the Features docs.
- **Research/Archive** holds finished or superseded plans, each with a status line naming where its truth went.

## Overview

| Document | Contents |
|----------|----------|
| [ARCHITECTURE.md](ARCHITECTURE.md) | The modules, the runtime pieces, a chunk's life, edits, voxel reads, surfaces, the far field; the design decisions (GPU generation and CPU meshing, seam ownership, regions, no Nanite, RVT, runtime PCG, World Partition for actors only) |

## Features

| Document | Contents |
|----------|----------|
| [STREAMING_AND_SEAMS.md](Features/STREAMING_AND_SEAMS.md) | The chunk manager's pipeline: seam ownership, voxel snapshots and shells, collision cooking, far compression, residency and its audit |
| [LOD_SYSTEM.md](Features/LOD_SYSTEM.md) | `IVoxelLODStrategy` and the distance bands: the voxel window per column or chunk, hysteresis and 2:1 balance, horizons, the cut-over, LOD off for cubic |
| [WORLD_MODES.md](Features/WORLD_MODES.md) | Infinite plane, island and spherical planet: the interface, each mode's generation, edge, streaming and scale, block worlds, valleys, the terrain shape (the steep face's density, the 3D relief), mode parity |
| [DATA_STRUCTURES.md](Features/DATA_STRUCTURES.md) | The core value types and the version fingerprints that protect saved data |
| [GPU_PIPELINE.md](Features/GPU_PIPELINE.md) | Generation on the GPU: the density pass, the post-passes, the readback, CPU parity |
| [NOISE_LIBRARY.md](Features/NOISE_LIBRARY.md) | `FVoxelNoise` and `NoiseFBM3D`: the hashed, split-origin noise every field of every mode uses |
| [BIOME_SYSTEM.md](Features/BIOME_SYSTEM.md) | Biome selection by temperature, moisture and continentalness, materials by depth, dithered blend zones |
| [CAVE_SYSTEM.md](Features/CAVE_SYSTEM.md) | Cave layers (cheese, spaghetti, noodle) carved after the terrain, per biome |
| [ORE_VEINS.md](Features/ORE_VEINS.md) | Ore vein placement, global and per biome |
| [UNDERGROUND_CLASSIFICATION.md](Features/UNDERGROUND_CLASSIFICATION.md) | Which voxels and scatter points are underground, and the scatter surface mask |
| [WATER_SYSTEM.md](Features/WATER_SYSTEM.md) | Water flags, the fill pass, the cross-chunk pull, edit-driven floods, water tiles and their mesher, the seas |
| [DUAL_CONTOURING.md](Features/DUAL_CONTOURING.md) | The Dual Contouring mesher: QEF, fitted normals, LOD crossings, seams |
| [MARCHING_CUBES_MESHING.md](Features/MARCHING_CUBES_MESHING.md) | The Marching Cubes mesher: LOD stride, geomorph, the transition ribbon, seams |
| [RENDERING_SYSTEM.md](Features/RENDERING_SYSTEM.md) | `FVoxelMeshRenderer`, render regions, the scene proxy, the terrain on Nanite (a world's option), a world's shadow method, crossfades, water tiles |
| [MATERIAL_SYSTEM.md](Features/MATERIAL_SYSTEM.md) | The material registry and atlas, saved texture arrays, the master material, hardness, the far field's material blend |
| [EDIT_LAYER.md](Features/EDIT_LAYER.md) | Edits, brushes, undo and redo, system edits outside the history, persistence |
| [SCATTER_SYSTEM.md](Features/SCATTER_SYSTEM.md) | Scatter extraction from the voxels, placement, the scatter horizon, HISM regions, voxel trees, edit readers |
| [MAP_SYSTEM.md](Features/MAP_SYSTEM.md) | Map and minimap tiles, the tile store's budgets, the globe, the edit overlay |
| [SURFACE_NAVIGATION.md](Features/SURFACE_NAVIGATION.md) | The `VoxelNavigation` module: A* over the surface without a navmesh, the tile cache, frames, block steps |
| [EDITOR_TOOLS.md](Features/EDITOR_TOOLS.md) | The `VoxelWorldsEditor` module: the field preview panel and actor |

## Guides

| Document | Contents |
|----------|----------|
| [QUICK_START.md](Guides/QUICK_START.md) | Build the plugin, place a world, run the tests |
| [TESTING_STRATEGY.md](Guides/TESTING_STRATEGY.md) | The test suites, headless and in-editor runs, the gate for meshing, generation and rendering |
| [CODING_STANDARDS.md](Guides/CODING_STANDARDS.md) | Conventions: Blueprint types, deprecated engine APIs, naming |
| [MASTER_MATERIAL_SETUP.md](Guides/MASTER_MATERIAL_SETUP.md) | Building `M_VoxelMaster` and its material functions |
| [PCG_BIOME_DECORATION_SETUP.md](Guides/PCG_BIOME_DECORATION_SETUP.md) | Setting up biome-keyed runtime PCG decoration (sampler, dispatcher, per-biome graphs) |
| [TERRAIN_LINES.md](Guides/TERRAIN_LINES.md) | A road, a cutting or a trail from a spline in a level: the Voxel Terrain Line actor, its values, what its warnings mean. A river and a lake placed the same way: the Voxel River and Voxel Lake actors |

## Research

| Document | Contents |
|----------|----------|
| [STREAMING_PERFORMANCE.md](Research/STREAMING_PERFORMANCE.md) | The streaming bench (`voxel.Bench.Run`), its report, the bench gate scripts, the levers measured |
| [PERFORMANCE_TARGETS.md](Research/PERFORMANCE_TARGETS.md) | The demo's measured baseline and thresholds; the February design targets as history |
| [TRAVERSAL_LIMITS.md](Research/TRAVERSAL_LIMITS.md) | How far a player can travel and how big a world can be: each limit and its state |
| [PCG_DECORATION_ARCHITECTURE.md](Research/PCG_DECORATION_ARCHITECTURE.md) | Open: the runtime PCG design; phases 3-6 built, 7 (reactivity) and 8 (coexistence) open |
| [DC_MATERIAL_BLEND_PLAN.md](Research/DC_MATERIAL_BLEND_PLAN.md) | Open: soft material borders on Dual Contouring meshes, scoped and deferred |
| [LUMEN_OFFSCREEN_TERRAIN_SPIKE.md](Research/LUMEN_OFFSCREEN_TERRAIN_SPIKE.md) | The D-VP4 spike (2026-11-03): ray tracing geometry and distance fields for Lumen off screen (F3.3), measured; the recommended path and its plan |
| [LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md](Research/LUMEN_TERRAIN_SURFACE_CACHE_PLAN.md) | Frozen (G116, closed 2026-11-05 as an engine limit): Lumen's surface cache for the terrain; why the static draw path needs a primitive per chunk mesh, the steps to it and to the cards |
| [RUNTIME_NANITE_RESEARCH.md](Research/RUNTIME_NANITE_RESEARCH.md) | Closed (2026-11-16, the spike dropped 2026-11-18): runtime Nanite for the terrain, as Voxel Plugin 2 does it; what UE 5.8 allows, what it would buy (VSM, the render thread, tessellation), the costs; the spike's results and why it was dropped are in `Documentation/RUNTIME_NANITE_SPIKE_PLAN.md` in the parent |
| `Research/Bench/` | JSON bench reports cited by the world modes review (D7, G6, KI12, M1, M4-M6, reviews A and B, SP1-SP2, the vertical window) |
| [Research/Archive/](Research/Archive/) | Finished or superseded: the build phases, the start-here package, the edit layer's February spec, engine integration, geomorph, the LOD seam investigation, the map accuracy plan, the scatter review and claim suppression, seam ownership, Transvoxel, the voxel QA follow-ups (R22-R24), the custom vertex factory research and plan |

## Frozen plans

| Document | Contents |
|----------|----------|
| [WORLD_MODES_REVIEW_PLAN.md](WORLD_MODES_REVIEW_PLAN.md) | Frozen 2026-11-02. The cubic, island and planet reviews, spherical Phases 1-6, mode parity, G1-G86, D1-D41 |
| [VISUAL_POLISH_PLAN.md](VISUAL_POLISH_PLAN.md) | Frozen 2026-11-02. VP1-VP5: the sky, terrain materials, shadows, flicker, LOD ribs |
| [SPHERICAL_PLANET_REQUIREMENTS.md](SPHERICAL_PLANET_REQUIREMENTS.md) | Frozen 2026-11-02. The planet's requirements, phases and Z-up audit |

## Other

- `Images/R22`, `Images/R23`, `Images/R24`: before and after shots for the voxel QA follow-ups.
- `Presentation/`: two HTML pages, an architecture explainer and a seven-slide 16:9 deck (it prints to PDF through headless Edge), brought up to date 2026-11-05.
