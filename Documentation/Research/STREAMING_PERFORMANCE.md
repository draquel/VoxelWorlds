# Streaming Performance & Benchmarking

> State as of 2026-11-02 (code review CR5). Terms: `Documentation/GLOSSARY.md`.

How streaming performance is measured and tuned in VoxelWorlds, the command-line
knobs available, and the levers explored so far (what shipped, what's a tradeoff,
what's a dead end). Companion to [PERFORMANCE_TARGETS.md](PERFORMANCE_TARGETS.md)
(budgets) and [LOD_SYSTEM.md](../Features/LOD_SYSTEM.md) (the distance-band LOD strategy).

The streaming concerns this targets, in order of impact found: the mesh queue
growing under motion, re-mesh **thrash** (chunks re-meshed repeatedly), and
**lazy deletion** (chunks lingering far behind the viewer).

---

## The Benchmark Harness

A deterministic, repeatable measurement of the chunk manager's queue/scheduler
dynamics under motion plus a catch-up phase after the viewer stops. Built to
iterate on streaming perf intelligently rather than by feel.

**Scenario:** a fixed-velocity traverse at low altitude (so the leading
edge streams at LOD0), longer than the initially loaded radius, followed by a
**catch-up** phase that waits for the queues to drain to equilibrium after the
viewer stops. The path is a straight line by default; it can also be a waypoint
route or an orbit, at a fixed altitude or following the terrain. The benchmark teleports the player pawn along the path each tick
(with flying movement) so it never falls through un-meshed terrain, and turns its damage off for the run
(`AActor::SetCanBeDamaged`), so a route under water cannot drown it. After the report is written it puts the pawn
back at its start and holds it there, without gravity, until the chunk under its feet has collision and a trace
finds the ground (30 s at most); then it restores the movement mode and the damage flag.

**Code:** `Source/VoxelStreaming/{Public,Private}/VoxelStreamingBenchmark.{h,cpp}`
(`FVoxelStreamingBenchmark`: phases Warmup -> Traverse -> CatchUp -> Restore, per-frame
sampler, CSV+JSON report). Chunk-manager hooks live in `VoxelChunkManager`
(`SetBenchmarkView` deterministic streaming origin, thrash counters, unload
lag/distance instrumentation), ticked from `TickComponent`.

### Running it

**PIE (in-editor):**
```
voxel.Bench.Run [tag] [velocityUU] [distanceUU] [key=value ...]
```
A console command; targets the PIE/Game world's chunk manager and starts from the
player view. Example: `voxel.Bench.Run mytest 6000 60000` (6000 uu/s over 60000 uu).

Optional `key=value` arguments. Components are separated by `:` and route points by `/`,
because `-ExecCmds` splits on commas:

| Argument | Effect |
|----------|--------|
| `dir=X:Y[:Z]` | Straight-path direction (default +X) |
| `start=X:Y[:Z]` | Start here instead of the player view; Z defaults to 500 uu above the analytic surface |
| `route=X:Y[:Z]/X:Y[:Z]/...` | Fly a polyline from the start through these points. Distance 0 or omitted = the whole route |
| `orbit=CX:CY:R` | Fly a circle of radius R around (CX, CY), from the point nearest the start. Distance 0 or omitted = one lap |
| `follow=Alt` | Fly Alt uu above the analytic surface (`GetGeneratedSurfaceHeight`) instead of at a fixed Z. Heightmap world modes only |
| `warmup=Sec` | Max settle time before the traverse (default 10). The report's `warmupSec` is how long the initial load took, so a long warmup with distance 0 measures how long a whole finite world takes to build |
| `catchup=Sec` | Max drain time after the traverse (default 90) |
| `build=Label` | Build label recorded in the report |

Examples: an island chord, `voxel.Bench.Run chord 3000 500000 start=-250000:0 dir=1:0 follow=300`;
a perimeter loop, `voxel.Bench.Run loop 3000 0 orbit=0:0:200000 follow=300`; a full-residency
settle, `voxel.Bench.Run settle 0 0 warmup=300`.

**Config override (A/B world modes and meshing modes on one map):** `-VoxelConfig=<ObjectPath>`
on the command line, or the `voxel.World.ConfigOverride <ObjectPath>` console variable set in the editor
before pressing Play, replaces the voxel world actor's configuration at initialize
(`UVoxelWorldConfiguration::GetOverridePath`). While an override is active the world save key gets
the config's name appended, so override runs never load or overwrite the map's normal save.

**Headless (focus-immune, CPU generation):**
```
UnrealEditor-Cmd <uproject> /Game/PluginTesting/Tests/Voxel/VoxelWorldsTest -game -nullrhi \
  -VoxelForceCPU -unattended -ExecCmds="voxel.Bench.Run <tag> 6000 60000"
```
`-VoxelForceCPU` forces CPU generation (GPU compute cannot dispatch under `-nullrhi`; meshing is always on the CPU).
Let it run, then read the report. **Note:** `-ExecCmds` separates multiple commands
with **commas**, not semicolons.

**Bench gate (parent repository, `Scripts/qa/`):** `bench_gate.py <tag> [--benches=3] [--port=8081] [--only=<route>]`
drives a running editor through Claudius and runs each bench in a fresh PIE: the chord (`VoxelDemo`, 1,500 uu/s over
40,000 uu) and the great circle (`PlanetTest` from 30°N 20°E heading east) by default, island M's chord, climbs and
descents with `--only`. Reports are tagged `<tag>_<route><n>`. `bench_table.py <dirA> <tagA> <dirB> <tagB> [route ...]`
sets two builds' reports side by side per route (frame, manager and scatter P95, catch-up, peak chunks, seam and mesh
jobs, the far field's memory and cost, the viewport, memory peaks). Compare builds at the same PIE viewport (the far
field splits by screen-space error), and rerun a run that reads high beside a fresh run of the other build: the
machine's state moves every timing together (G82, G85).

**Report:** `Saved/VoxelBench/<timestamp>_<tag>.{csv,json}`.

### Report keys

| Key | Meaning |
|-----|---------|
| `peak{Gen,Mesh,Unload}Queue` | Deepest each queue reached |
| `peakLoadedChunks` | Peak resident chunk count |
| `frameMsP50/95/99`, `totalMsP50/95/99` | Frame time / chunk-manager work per frame |
| `farCompressMsP50/95/99` | The far-compression sweep's share of `totalMs` (traverse phase) |
| `farCompressEncodes` / `Installed` / `Stale` | Fresh compression encodes this session, async results installed (raw array dropped or form cached), and async results discarded because the chunk's array changed or the chunk left |
| `catchUpSec` | Time to drain to equilibrium after the viewer stops (the key UX metric) |
| `thrashRemeshCount` + `thrashLOD`/`thrashNeighbor`/`thrashDirty`/`thrashOther` | Mesh jobs launched for chunks that already had a mesh, attributed to the reason the chunk was queued, counted when the job launches (G5). A chunk meshed before the bench started counts too, so a bench started after the window has meshed counts the same re-meshes as one started cold (G14) |
| `unloadLagMean/MaxMs` | Enqueue -> actual-unload dwell (drain latency) |
| `unloadDistMean/MaxUU` | Viewer distance when a chunk is finally removed (lingering) |
| `effMaxAsyncGen` / `effMaxAsyncMesh` / `effMaxLODRemeshPerFrame` | Resulting scheduler caps (after overrides/adaptive throttle) |
| `run` | What was measured: map, world type, build label, engine, RHI, viewport, `-Voxel*` switches, config path and override, world and meshing mode, mesher, GPU generation (configured and active, `-VoxelForceCPU`), seed, voxel and chunk size, view distance, LOD band count, `lodEnabled` (effective: false for cubic), `farCompression` (the cvar), `WorldOrigin`, island or planet params, path shape and parameters |
| `warmupSec` / `warmupDrained` | How long the initial load took to settle, and whether it drained (vs hit the warmup timeout) |
| `memory` | Peak and end-of-run MB for voxel data, renderer GPU/CPU, collision, scatter and the process; `peakVoxelSystemsMB` (all voxel systems together); end-of-run resident/uniform/compressed/empty chunk counts |
| `auditFindings` / `auditReport` | `AuditResidency` at the end of catch-up, taken from where the run ended (0 = healthy) |

The CSV adds per-sample memory columns (`VoxelMB`, `EditMB`, `RendCPUMB`, `RendGPUMB`, `CollMB`,
`ScatMB`, `ProcessMB`, `ResidentN`, `UniformN`, `CompressedN`, `EmptyN`), refreshed every 0.25 s, and
per-tick far-compression columns (`FarCompMs`, `FarCompDispN` encodes started, `FarCompApplyN` async
results installed). `RTGeomN` and `BLASMB` (every sample) are the terrain's ray tracing geometries alive and their
acceleration structures (`FVoxelRayTracingCounters`, F3.3); the JSON's `memory` has `peakRayTracingMB` and `endRayTracingMB`.
`PrimN` and `PrimAddN` are the chunk primitives in the scenes and those added since the last sample (G116, 0 on the region
proxy's path); `RTBusyMs` is the render thread's own CPU time in its last frame, waits left out (`QueryThreadCycleTime`
over its frame, Windows), since `RTMs`, the engine's render thread time, reads 0 in the editor's PIE (each Slate window's
present sets it and resets the idle counters).

`RendGPUMB` (and the JSON's renderer GPU figures) is what the renderer's scene proxies and chunk primitives hold on the GPU: every chunk,
seam and water mesh and the ones crossfades retain, at the bytes uploaded (`FVoxelSceneProxy::GetMeshBufferBytes`,
since 2026-11-04, G119). Before that it was the mesher's vertices (`FVoxelVertex`, 28 bytes) and the indices of the
chunk meshes alone, a figure no buffer had: records older than G119 read low against newer ones, by about 2.5 times (the chord's peak 24.3 MB on main, 64.1 counted), and G120 (the positions alone in the vertex stream) took a third off the counted figure the same day (43.0); `RENDERING_SYSTEM.md`, "The Mesh Buffers".

### Methodology notes (important)

- **Unfocused-PIE frame times are unreliable.** When the PIE window is not the
  foreground window, UE's "Use Less CPU when in Background" throttle + Windows
  background deprioritization starve the game thread and the async pools. Measure
  frame time/throughput via the **headless** path (no editor window = no throttle)
  or with the PIE window deliberately focused. Queue metrics (peakMeshQ, thrash,
  unloadDist) are reliable either way.
- **Each run needs a cold start.** Back-to-back same-path runs are confounded:
  the first run's not-yet-deleted chunks still serve the re-traverse. Use a fresh
  PIE or process per run (`bench_gate.py` starts a PIE for each).
- Headless uses the map's **saved** config unless `-VoxelConfig=` overrides it, so
  PIE(GPU) vs headless(CPU) compare scheduler/queue dynamics, not identical per-job cost.
- **Which job holds the workers.** The bench reports the game thread's side. Every background job the streaming
  launches opens its own scope in an Unreal Insights trace: `VoxelWorker_Generate`, `VoxelWorker_InjectTrees`,
  `VoxelWorker_Mesh`, `VoxelWorker_SeamFace`, `VoxelWorker_SeamEdge`, `VoxelWorker_SeamCorner`,
  `VoxelWorker_Collision`, `VoxelWorker_ScatterPlacement`, `VoxelWorker_ScatterDistance`,
  `VoxelWorker_ScatterExtract`, `VoxelWorker_FarFieldBuild`, `VoxelWorker_FarCompress` and `VoxelWorker_Hydrology`
  (before, all of them showed as one unnamed task). The parent project's `Scripts/qa/play_trace.py --workers`
  sets their load per second, in threads, beside the game thread's frame. On VoxelDemo a teleport onto fresh ground
  ran about six threads of them for 10 s, 3.3 cooking collision (a cook's median 72 ms), and the frame averaged 34
  to 39 ms against 17 at rest; with `voxel.Collision.MaxAsyncTasks 1` it averaged 21 to 28 ms (G275).
- **A job's memory, not its thread, is what the game thread pays for** (G275, closed 2026-11-24). Every streaming job
  is a background-priority task on the engine's background workers, and jobs that only compute cost the frame nothing
  (six of them: 17.9 ms against 17.5). Jobs that move memory slow the game thread on its own core, through the cache
  and the memory bus all cores share: the Dual Contouring mesher's dense working arrays (48 MB a chunk mesh) were the
  burst's cost above, and the mesher now holds the surface's cells only (`DUAL_CONTOURING.md`, "Cost"). To tell which
  it is for a new load: `voxel.Stream.Probe <tag>` records per tick the frame and the chunk manager's tick by the
  clock and by the cycles the game thread spent on a processor (the same work longer with the same cycles: the thread
  was off its processor; with more cycles: the processor ran it slower), a fixed piece of arithmetic, of scattered
  memory reads and of allocation, a small `ParallelFor`, and the tick's sections; `voxel.Stream.ProbeLoad` runs
  synthetic jobs of one kind (`spin`, `mem`, `alloc`, `churn`) where the streaming's jobs run; the parent project's
  `Scripts/qa/stream_probe.py` runs both through a list of phases in one PIE and tables each phase, with the
  collision's arrival after each teleport. `voxel.Collision.CookStats` gives a cook's stages on its worker. In an
  Insights trace each section of the chunk manager's tick has a `VoxelTick_*` scope.
- **The cooks and the meshes of a teleport, by world** (G296, 2026-11-27). On `VoxelDemo` a teleport onto fresh ground
  launches 321 to 329 cooks, 5.4 to 6.1 thread-seconds (17 to 19 ms a cook with the empty ones, 12 to 13 of them the mesh
  and 5 the Chaos triangle mesh; about 28 ms a cook with a surface), beside its 931 to 957 chunk meshes (1.2 thread-seconds:
  most are drawn at LOD 1 and 2) and 9,026 to 9,167 seam jobs (15.1 to 16.0 thread-seconds). On `Review_Cubic` the cooks
  were 8.2 to 9.9 thread-seconds (25 to 29 ms a cook, 23 to 27 of them the cubic mesh) and the chunk meshes 26.4 to 26.6
  (947 to 1,013 at 26 to 28 ms each), the seam jobs 1.0. Since G311 (2026-11-30) the cubic chunk pass builds its face
  masks from bit rows of the chunk (`WORLD_MODES.md`, "Block worlds"): a teleport's 947 to 1,013 chunk meshes are 1.2 to
  1.3 thread-seconds (1.3 ms each, against 26 to 27 with `voxel.Mesh.CubicRowMasks 0` in the same editor) and its 324
  to 339 cooks 1.2 to 1.5 (3.8 to 4.5 ms a cook, 1.8 to 2.1 of them the mesh, 1.4 to 1.7 the triangle mesh); the seam
  jobs, which still read their two planes voxel by voxel, 1.0 to 1.1. The ground under the pawn after a teleport came
  0.18 to 0.19 s after it against 0.22 to 0.26; the view's last mesh and the last cook did not move (8.1 to 9.7 s and 5.5
  to 7.2 s: generation's). A cook does not take the drawn mesh (`STREAMING_AND_SEAMS.md`, "Collision cooking"): on the
  smooth worlds the shell's chunks are drawn at a coarser LOD than the collision's; on a block world it would save at most
  the mesh's 0.6 to 0.7 thread-seconds a teleport now (G296). The counters: `voxel.Collision.CookStats` (its reach lines),
  `voxel.Edit.MeshWork` and `voxel.Mesh.CubicStats`; the parent project's `Scripts/qa/cubic_cost.py` tables them per
  teleport.
- **The scatter's half-second after a teleport** (G295, closed 2026-11-27). Of what the chunk manager's tick budget
  holds since G282 (the far field's launches and removed components, the lakes' and river reaches' meshes, the collision
  components that left the shell), the scatter's distance pass and the applies of its extractions were outside it: the
  pass released the place left's types in one tick (on VoxelDemo 1.6 to 10.4 ms a teleport, on the block world 15.7 to
  28.3). They draw on it now, nearest first, a pass cut short resuming on the next tick (`SCATTER_SYSTEM.md`,
  "Distance Streaming Cleanup"): the scatter's own part of a tick at most 1.7 ms on VoxelDemo, 2.5 on the block world,
  the longest chunk manager tick after a block world's teleport 9.8 to 12.1 ms against 25.5 to 34.8, the scatter complete
  around the player after the same 6 to 7 s and the same applies, launches and submits. The submit's hand-off to scatter
  (G294's 77 to 80 ms a teleport) was a copy of each chunk's voxels; it gives the chunk's shared snapshot now: 9 ms a
  teleport. What was left was the renderer's flush, its instance adds and its HISM writes in one tick (G309).
- **The scatter renderer's tick after a teleport** (G309, closed 2026-11-29). The renderer's flush had two allowances, the
  adds' 2,000 instances (up to 2 ms where they make a type's first HISM in a region) and the writes' 2 ms budget, and a
  batch of releases alone was estimated at nothing (on the block world the place left's zero scales, up to 3.7 ms for one
  HISM). The adds, the writes and the trim pass now share the write budget from the tick's start, the adds first, the
  tick's first piece always done, and releases on a HISM no viewer sees wait for its last chunk and one clear
  (`SCATTER_SYSTEM.md`, "Batched HISM writes", "One allowance a tick"). The flush stays inside the scatter section and
  outside the chunk manager's tick budget: a teleport's frames at or over their P95 came after a flush of 2 ms or more
  in 0 to 8 of 27 to 30 before (the block world's the most), so the flush was never what made them, and holding the scatter
  to what the tick's budget left would have delayed its first instances for no frame (D203 not opened). The longest flush
  after a teleport 1.97 to 2.12 ms on VoxelDemo, the block world and the review planet against 2.4 to 4.0, its ticks of 2
  ms or more 0 to 4 a teleport against 1 to 23, the scatter complete when the scatter manager's own work is (its
  extractions; the renderer's queues drain seconds before) and the first instances near the player as soon.
- **A mesh submit's cost was the water's, not the renderer's** (G294, closed 2026-11-26). After G282 the submits of a
  teleport onto fresh ground were most of the tick for ten seconds, about 0.6 ms each, and taken to be the renderer's.
  With a scope on each part of a submit (`VoxelSubmit_*`, `VoxelWater_*`; `RENDERING_SYSTEM.md`, "What a submit costs
  the game thread"), a traced teleport on VoxelDemo split its 931 submits' 583 to 619 ms as the water 390 to 417 (the
  water tile's column mask 300 to 323 of it), the scatter's hand-off 77 to 80 (G295), the renderer 62 to 66, the seam
  registry about 29: the mask and the water pull walked each chunk's 1 MB of voxels a slice apart a step, a page a voxel.
  Both walk in the array's order now, with the same masks and flood (`WATER_SYSTEM.md`, "What the water costs a mesh
  submit"; `voxel.Water.StridedScans 1` is the walk before): alternated in one editor, three teleports a side, the
  submits 350 to 366 ms against 583 to 619, 376 to 393 µs a submit against 627 to 665. On a block world the vertex
  conversion was 93 to 101 ms of a teleport's submits and now runs on the mesh worker (`RENDERING_SYSTEM.md`, "The
  render vertices on the mesh worker"; `voxel.Mesh.PrepareRenderVertices 0` converts at the submit): `Review_Cubic`'s
  submits 702 to 711 ms against 308 to 320 with both changes. Over 14 s after each of three teleports a side the probe
  read the submit section at 0.51 to 0.53 ms a frame against 0.84 to 0.91, the tick at 3.10 to 3.18 ms against 3.45 to
  3.69, with the same submits a frame and the same cooks. `voxel.Stream.Probe` records
  the submit section's parts (`SubRendererMs`, `SubScatterMs`, `SubWaterMs`) and the parent project's `Scripts/qa/stream_probe.py`
  tables them per phase; its `Scripts/qa/scope_table.py` tables a trace's scopes (`play_trace.py --scopes`) by count, total and
  percentiles. What it left, the pull's face scan, is the next entry (G307).
- **The water pull's face scan read about 4,500 faces a teleport to seed nothing** (G307, closed 2026-11-29). After G294
  the scan was 0.2 ms a pull on VoxelDemo and 0.33 on a planet, about 1,300 and 2,300 pulls a teleport (the mesh
  submits' and the second pulls', `ProcessWaterRepulls` about 0.75 and 1.05 ms a tick for eight to ten seconds), and
  none seeded: since G129 and G132 the sea comes with generation, and of a VoxelDemo teleport's 4,467 faces 2,017 held
  dry air under the water's level on the pulling side (caves, air below the sea's height under land) and 32 water across.
  Each chunk's descriptor now holds a summary of its faces (a bit a voxel of dry air and of water, 1.2 to 1.6 KB a
  chunk), built off the game thread, and the pull ANDs two faces' bits: the same seeds in the same order
  (`WATER_SYSTEM.md`, "What the water costs a mesh submit"; `voxel.Water.FaceSummary 0` scans). Alternated in one
  editor, three traced teleports a side: VoxelDemo's face scans 155 to 161 ms against 4.3 to 5.3, `ProcessWaterRepulls`
  511 to 532 µs a tick against 19 to 21; the planet's 510 to 518 ms against 35 to 42, 971 to 999 µs a tick against 70 to
  79. A teleport's frame P95 and a walk's P95 and P99 did not move beyond their spread: walking the scans were about
  0.06 ms a frame (200 to 220 ms a minute), 1.4 to 2.2 % of the frames at or over P99. The parent project's
  `Scripts/qa/water_pulls.py` splits a trace's pulls into the submits' and the second pulls'.
- **The generation's apply was the collision manager's arrival check** (G310, closed 2026-11-30). Walking, the chunk
  manager's longest ticks held an apply stage of 5 to 7.6 ms (`ProcessCompletedAsyncGenerations`), outside the tick
  budget. The probe's apply columns and a trace's scopes split it: each such stage was a full drain of eight ordinary
  applies, the store, the uniform collapse and the face summaries' install next to nothing, the meshing queue's insert and
  the seam registry about 0.4 ms each, and 3 to 4.8 ms the collision manager's check of the cooked neighbours that had
  read the arriving chunk as air (`OnChunkVoxelDataAvailable`): their slabs read voxel by voxel and a far-compressed
  neighbour's snapshot decoded on the game thread (the meshing queue's prefetch launched that decode a moment before and
  the wait ran it inline). Those checks now take a uniform chunk's slab from its value and read the rest on a worker
  task an arrival, applied first in the collision manager's update of the same tick (`STREAMING_AND_SEAMS.md`,
  "Collision cooking"; `voxel.Collision.ArrivalShortcuts 0` is the old path): the same skips and re-cooks in the same
  tick, the update waiting for a task in 0 to 3 ticks of a run (1.4 ms at most). Alternated in one editor, the longest
  apply stage walking on VoxelDemo 1.9 to 2.5 ms against 6.6 to 6.9 (two walks of 200 s a side), the block world
  (`Review_Cubic`) 2.3 to 2.4 against 6.4 to 6.7 and the review planet 2.9 against 6.2 to 6.4 (two walks of 150 s a side),
  no apply stage of 4 ms or more against 1.2 to 2.4 a minute, VoxelDemo's ticks of 8 ms or more 0 to 0.3 a minute against
  1.8 to 2.4, its longest 8.0 to 8.2 ms against 9.5 to 10.4. After a teleport the applies were already short (a stage at
  most 1.2 to 2.5 ms; 0.4 to 1.4 now). The frame did not move: walking, of the frames at or over P95 0 or 1 in 590 held an
  apply stage of 4 ms or more and none over P99, so the long ticks fit in the frame's slack (P50 16.7 ms, P95 17.8 to
  18.7, P99 21.2 to 23.8 either way). The ground after a teleport (0.21 to 0.39 s), the last cook, a chunk's time from
  its generation to its first mesh submit (16 to 22 ms) and the window's completion did not move beyond the runs'
  drift, and `voxel.Collision.AuditNeighbors` found no stale cook on either side. `voxel.Stream.Probe` records the apply
  stage's parts and the parent project's `Scripts/qa/apply_ticks.py` tables them per phase.
- **A re-cook waited for the render thread** (G320, closed 2026-12-01). A re-cooked chunk's collision component was made
  under the name of the one it replaced, destroyed a moment before, so the engine destroyed the old object in place and
  the game thread waited for the render thread to pass its detach fence (`STREAMING_AND_SEAMS.md`, "Collision cooking").
  On `Scripts/qa/server_process.py`'s `-game` client (its frame about 10 ms, uncapped) 77 to 83 waits a session, median
  8.6 to 9.0 ms, longest 16.7 to 19.0, 567 to 651 ms a session; the frame after a wait took 19.2 ms at the median, and
  of a session's frames over 20 ms (about 34 in 10,300) 24 came within three frames of one. Alternated with
  `voxel.Collision.FreeNames` in three sessions a side (CSV profiles, about 30,700 frames a side): frames over 20 ms 101
  against 33, P99.9 23.1 against 20.2 ms, P99 16.3 against 15.7, frames over 33.3 ms 12 against 9 (none of them at a
  wait: the wait made frames of 19 to 26 ms, not the drops under 30 fps). In the editor's PIE (capped near 60 fps) a
  teleport's 70 to 121 waits were 0.1 to 1.5 ms at the median and up to 8, inside the frame's slack: the phases' P95
  18.5 to 19.4 ms either way. `Scripts/qa/recook_waits.py` reads a session's hitch lines, the collision manager's
  counters and the CSV's `VoxelCollision` columns.

---

## Tuning Knobs (command-line)

All parsed at chunk-manager `Initialize` (or LOD-strategy `Initialize`); pass on the
editor/game command line. Defaults reflect shipped behaviour.

| Flag | Effect |
|------|--------|
| `-VoxelForceCPU` | Force CPU generation (needed under `-nullrhi`). |
| `-VoxelConfig=<ObjectPath>` | Run a different `UVoxelWorldConfiguration` than the map's own (see "Config override" above). |
| `-VoxelMaxAsyncGen/Mesh/LODRemesh/Pending=N` | Override the scheduler caps. |
| `-VoxelPinScheduler` | Disable adaptive throttling (pin the caps). |
| `-VoxelLODScale=N` | Scale the LOD band boundaries within a fixed view distance (A/B the detail/thrash tradeoff). N<1 pulls fine-LOD reach in. |
| `-VoxelLODRefineHyst=N` / `-VoxelLODCoarsenHyst=N` | Override the asymmetric LOD hysteresis margins (chunk-widths). Lower refine = LOD0 lands sooner (more thrash); coarsen damps moving-away churn. Config: `LODRefineHysteresis` / `LODCoarsenHysteresis`. |

---

## Performance Levers & Findings

Measured headless at v6000 (a deliberately punishing fast low traverse).

| Lever | Status | Effect (v6000) |
|-------|--------|----------------|
| **Stale-cull passed-by chunks** | Shipped (always on) | **catch-up -47%**, thrash -13%, peak loaded -13% |
| **Geo deep-depth (stride+1)** | Shipped (always) | ~14% faster catch-up, watertight, softer boundary normals |
| **Drop premature LOD cascade** | Shipped | -6% thrash, simpler, more correct |
| LOD band scale (`-VoxelLODScale`) | Tradeoff dial | thrash ∝ sum of band radii; not a free win |
| Asymmetric LOD hysteresis (eager refine) | Shipped (config, default 0.25/0.5) | LOD0 lands ~at entry vs halfway across; +15% thrash, catch-up flat |
| Scheduler caps | Not the bottleneck | work-bound, not cap-bound (Mesh 4 vs 32 = no change) |
| LOD 2:1 balance + hysteresis | Already a damper | turning it off *raises* thrash +33% |
| Proactive queue sweep | Deferred | would bound peak queue *during* motion |
| **Far-chunk compression** (memory, not speed) | Shipped (default on; keyed on distance band, so cubic too) | settled voxel data ~1.1 GB -> ~130 MB at 400 m; encode costs ~14 ms manager P95 while moving (PIE) |

### Stale-cull (the headline win)

**Root cause of "lazy deletion":** unloading is already prompt (unload lag ~1.7ms,
the unload queue stays empty, and the unload decision runs every frame). The symptom
was that chunks weren't *reaching* the loaded-then-unloadable state in time: at speed,
a chunk queued while near doesn't finish meshing until the viewer is ~34k uu past it,
then it loads and instantly unloads. The engine was spending ~half the catch-up
window **meshing chunks the viewer had already driven past**.

**Fix:** when dequeuing a chunk to mesh, if it is now beyond the LOD strategy's unload
horizon (`GetUnloadDistance()` = `ViewDistance * UnloadDistanceMultiplier`), route it
straight to unload instead of meshing it — it would be deleted the instant it loaded
anyway. Safe and watertight by construction: culled chunks are beyond the unload
horizon (off-screen), equivalent to a normal region-edge unload. `IVoxelLODStrategy::
GetUnloadDistance()` (default -1 = disabled) gates it per strategy.

### Geo deep-depth default

A strided boundary cell reaches `stride` voxels into its neighbour, so the neighbour data read across a boundary is
`stride + 1` planes deep (`VoxelNeighborSlices::GetNeighborDepth`): the geometry-watertight minimum plus one plane for
one-sided boundary normals. The earlier `2 * stride` gave central-difference normals at boundaries and cost about 14%
of catch-up at v6000; its switches went in code review CR1. History:
[LOD_SEAM_INVESTIGATION.md](Archive/LOD_SEAM_INVESTIGATION.md).

### LOD band scale — a tradeoff, not a fix

For a planar traverse, total LOD-transition thrash scales ~linearly with the **sum of
band radii** (the fine-LOD reach). So "widening" bands outward *increases* thrash; the
only band-tuning thrash lever is pulling fine detail inward (coarser sooner), which is
a detail/render-distance tradeoff. Width-*equalizing* the bands was tested and
regressed (+39%). The current band layout is already near the tight end. The 2:1
adjacency balance + hysteresis (`FDistanceBandLODStrategy::RebuildBalancedLODCache`) is a churn **damper** — it
already removes ~25% of raw transitions and cannot be removed without reintroducing
LOD seams.

### Combined result

All three shipped levers together, vs the pre-session baseline (headless v6000):

| Metric | Before | After | Δ |
|--------|--------|-------|---|
| Catch-up after stop | 10.9s | 4.65s | **-57%** |
| Re-mesh thrash | 3590 | 2961 | -18% |
| Peak resident chunks | 883 | 685 | -22% |

### Far-chunk compression (memory)

Settled far chunks keep their ~1 MB voxel array only for rare reads (neighbour planes, re-meshes,
edits, point queries), so a budgeted sweep in `ProcessFarCompressionSweep` compacts them: all-air and
all-solid chunks collapse to one value, the rest are Oodle-encoded (`voxel.FarCompression.Codec`).
Any access decompresses transparently (`FChunkDescriptor::EnsureResident`) and keeps the encoded
buffer, so compacting the chunk again is free. Inspect with `voxel.FarCompression.Stats`; the bench
report's `memory{}` records end-of-run resident / uniform / compressed counts.

A chunk qualifies when it is `Loaded`, clean, settled for `voxel.FarCompression.IdleFrames` (300) and
**far**: its distance band's stride (`1 << LODLevel`) reaches `voxel.FarCompression.MinStride` (4).
With the LOD system on, the band is the chunk's LOD level; with it off (every cubic world) the LOD
strategy maps the chunk's distance onto the same bands (`IVoxelLODStrategy::GetDistanceBandLOD`). With
the demo bands that is everything beyond 14,000 uu, in both modes. See
[LOD_SYSTEM.md](../Features/LOD_SYSTEM.md) "LOD Off and Cubic Meshing".

**Reads of a compressed chunk stay off the game thread** (G65). A chunk compacted while far is read again as the viewer comes near: by its own re-mesh,
its neighbours' seam jobs, collision cooks and the water pull. Each of those reads used to expand it
in place on the game thread (about 0.3 ms at 64³), and the sweep compacted it again at once, so the
next reader expanded it again. Now the snapshot of a far-compressed chunk without edits
(`GetVoxelSnapshot`) is decoded by a worker task from a copy of its compact form
(`FVoxelCompactSource`), and the chunk stays compressed. Mesh jobs, seam jobs and cooks wait for the
task on their own workers; the water pull, the water tile and the scatter hand-off read the snapshot
on the game thread, which waits for it if it is still decoding. A chunk queued for a mesh or a cook
starts its 27-chunk neighbourhood's snapshots (`PrefetchVoxelSnapshotsAround`), so they are usually
ready when read. `voxel.FarCompression.Decodes` lists the expansions per reader and thread; the bench
records the game thread's share (`DecodeN`, `DecodeMs`, `decodeGTCount`, `decodeGTMsP99`) and the snapshot cache's memory
(`SnapMB`, `peakSnapshotMB`), which the voxel-data figures do not include.

**The snapshot cache's size** (G69). The cache holds the
working set of its readers (each entry is read ten times or more), so its lifetime (`voxel.Snapshot.MaxAgeTicks`, 128) is
not what bounds it. What bounds it is what each reader pins:

- A collision cook reads each of its 26 neighbours from a boundary shell (`FVoxelChunkShell`: the voxels within
  `VoxelNeighborSlices::GetNeighborDepth` of each face, one plane at collision LOD 0, 96 KB at 64³),
  not from the neighbour's whole snapshot.
- After the cook takes its own chunk's snapshot, the snapshot is dropped unless another reader took it too.
- Uniform chunks share one array per value.

On the great circles this took the cache's peak from 0.71-1.09 GB to 0.46-0.71 GB. `voxel.Snapshot.Stats` lists the cache by
kind, reader, age and distance; the bench records `SnapMB` (shells included) and `ShellMB`.

**Resident chunks are shared, not copied** (G71). A
chunk's resident array is held copy-on-write (`FChunkDescriptor::VoxelArray`): the snapshot of a resident chunk without
edits, which seam jobs, cooks and the water pull read, is the chunk's own array (`ShareVoxelData`), and so is the
far-compression encode's input. A write to the chunk (the water pull's flags, which drops the chunk's snapshot first)
clones the array only while a reader still holds it, and the reader keeps the voxels it took. A shared entry holds nothing
of its own while the chunk holds the array; `voxel.Snapshot.Stats` lists the shared entries and the clones. On the
great circles a third to a half of the cache had been such copies: its peak fell
to 0.31-0.50 GB, the peak with it and the far field to 0.88-1.08 GB. What remains is mostly far-compressed chunks decoded
for seam jobs (a seam shell deep enough for their rings would keep three quarters of a chunk at LOD 2).

**The sweep's frees go to a worker** (G344). Every 64 seam ticks the cache's age sweep (`SweepSnapshotCaches`) evicts
what no reader took for `voxel.Snapshot.MaxAgeTicks`; most of a walk's evicted snapshots are their array's last
reference (copies and decodes the chunk does not hold), and freeing them was the sweep's cost. In a packaged game it
freed 50 to 180 MB of 1 MB arrays in one tick and took 10 to 30 ms of the game thread (a 113 MB sweep 27.6 ms): on six
runs of `Scripts/qa/walk_frames.py --packaged` (`VoxelDemo`, a 240 s walk and a teleport, three at `t.MaxFPS 60` and
three uncapped) every seam tick of 5 ms or more fell on that one tick of 64, the longest 22 to 30 ms, and 33 of the 40
frames over 33.3 ms held one of 10 ms or more. An editor's PIE walk with the same scopes had no sweep over 1.7 ms. The
sweep now moves the evicted arrays and shells into one `UE::Tasks` task, chained after the previous sweep's, which drops
them on a background worker (`voxel.Snapshot.ReleaseOnWorker`, 1; 0 frees them in the sweep as before). What is evicted
and when is unchanged, so cache hits and seam meshes are too. On the same six runs: the sweep's longest 0.15 to 0.34 ms,
the seam tick's 5.0 to 7.1 ms (the finished meshes' drain, `ProcessCompletedSeamMeshes`), 10 frames over 33.3 ms and
none holding a seam tick of 10 ms or more; the near seams' ready-to-done p95 (32 ms capped, 19 to 21 ms uncapped) and
the seconds from the teleport until no seam completes (6.8 capped, 7.3 to 7.7 uncapped) as before. With the cvar
alternated every 20 s in one process the old path's sweeps reached 19.9 ms (capped) and 24.1 ms (uncapped), the new
path's 0.33 and 0.24 ms, with the same seam latency in both. The frees still cost what they did, now on a worker: the
release task's median 3.8 to 4.4 ms, its longest 31 to 37 ms, 1.5 to 2.3 s of one worker's time over a 5.5-minute
run. `voxel.Snapshot.Stats` counts where the sweeps' last references went and the longest sweep. The records:
`Saved/QA/g344/` and `Saved/QA/play_trace/g344*` of the change's worktree.

**Uniform chunks collapse as they are generated** (G67). A chunk whose every voxel is the same (sky, rock, open sea) used to
stay resident (1 MB at 64³) until the sweep found it idle (`IdleFrames`). After a teleport that put a third of the window's
voxel data in chunks with nothing in them for several seconds. Generation now finds them on its worker
(`FChunkDescriptor::ComputeUniformValue`, word blocks that stop at the first that differs; GPU readbacks are scanned as
they land, those of a tick in parallel, so the result still frees its generation slot that tick), and the chunk is
stored collapsed (`CollapseToUniform`, no `ContentVersion` change). Nothing expands it again: its
readers take the shared uniform snapshot (G69), and a point query answers its value (`GetVoxelResident`).

**The encode runs on a worker thread** (G6; the game-thread encode retired under CR1 D-CR2). An Oodle encode of
a 1 MB chunk costs about 3.5 ms in PIE and cannot be split, so the sweep does not run it on the game
thread. For each chunk that needs a fresh encode (at most `voxel.FarCompression.MaxScansPerTick`, 4,
per tick) it starts a background `UE::Tasks` task that runs `FChunkDescriptor::ComputeCompactForm` on
the chunk's own array, shared copy-on-write (G71: a write meanwhile clones it). At most
`voxel.FarCompression.MaxInFlight` (8) encodes are in flight. The next sweep installs each result
with `InstallCompactForm`, but only if the chunk's array is still the one that was encoded: dispatch
stamps the descriptor with a ticket (`AsyncCompactTicket`), and every write path and residency change
clears it. If the chunk stopped qualifying meanwhile (a re-mesh started, or it came closer), it keeps
its raw array and the result is cached as its compact form, which the sweep applies for free later.
Copies, in flight or pooled, count as voxel data in the memory stats.

Measured on VoxelDemo's 400 m config (history: `WORLD_MODES_REVIEW_PLAN.md` §12.7, §12.8): settled resident voxel data 134 MB smooth, 127 MB cubic (1,123 MB uncompressed). With
the encode on the game thread the sweep cost 10-14 ms of chunk-manager P95 while moving, in both
modes (finding G6 there). On a worker it costs 0.6-0.9 ms (one 1 MB copy per dispatch, about 0.2 ms
each in PIE), and manager P95 at 3,000 uu/s fell from 21.9 to 13.5 ms (smooth) and from 21.0 to
about 16 ms (cubic), with the same settled memory. The sweep is a bench section of its own
(`FarCompMs`, `farCompressMsP95`).

### Deferred

A **proactive** per-frame sweep of stale generation+mesh queue entries (rather than
only culling at dequeue) would additionally bound the queue *depth* during motion and
save the generation work spent on passed-by chunks. The shipped dequeue-cull reclaims
the mesh *work* (the catch-up win) but stale entries still sit harmlessly at the
low-priority front of the queue until reached.

---

## References

- [PERFORMANCE_TARGETS.md](PERFORMANCE_TARGETS.md) — frame/memory/streaming budgets
- [LOD_SYSTEM.md](../Features/LOD_SYSTEM.md) — distance-band LOD strategy, hysteresis, 2:1 balance
- [LOD_SEAM_INVESTIGATION.md](Archive/LOD_SEAM_INVESTIGATION.md) — deep neighbour data / watertightness
- [DUAL_CONTOURING.md](../Features/DUAL_CONTOURING.md) — the DC mesher the per-job-cost work tunes
