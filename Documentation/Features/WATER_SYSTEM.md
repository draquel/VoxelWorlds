# Water System Architecture

> State as of 2026-11-22 (the valleys plan's V3 to V5: "Valley rivers", under "On a Planet"); 2026-11-19 (G229: a lake's
> sheet cut to its shore, in "Lakes and river reaches drawn"); 2026-11-16
> (the hydrology plan's H1 to H8: "Lakes and river reaches", "A chunk's water columns",
> "Lakes and river reaches drawn", "The river and the lake placed by hand" and "Ponds and brooks from the seed", under
> "On a Planet"; the water plan's W1, 2026-11-13: the material paragraphs; its W2: "The water levels"; the rest as of
> code review CR5, 2026-11-02).
> Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelCore (flags, the sea, the water levels), VoxelGeneration (fill pass), VoxelMeshing (water mesher), VoxelStreaming (propagation, tiles, the far ocean, the meshes of lakes and river reaches), VoxelRendering (rendering)

## Table of Contents

1. [Overview](#overview)
2. [Architecture Diagram](#architecture-diagram)
3. [Water Flag Storage](#water-flag-storage)
4. [Water Fill & Propagation](#water-fill--propagation)
5. [Water Meshing](#water-meshing)
6. [2D Water Tile System](#2d-water-tile-system)
7. [Rendering Pipeline](#rendering-pipeline)
8. [Configuration](#configuration)
9. [Data Flow](#data-flow)
10. [Design Decisions](#design-decisions)

---

## Overview

The water system renders water surfaces where water-flagged air voxels exist in the world. Rather than using a single infinite water plane, the system generates per-tile water meshes that conform to the actual water boundaries, enabling correct water rendering in caves, overhangs, and island shorelines.

### Key Capabilities

- Per-voxel water flag storage in `FVoxelData::Metadata`
- CPU column-scan water fill pass during terrain generation
- BFS flood-fill propagation when terrain edits expose air adjacent to water
- 2D tile-based water meshing (decoupled from 3D terrain chunks)
- 3-cell dilation at shorelines to tuck water under terrain
- Greedy rectangle merging for minimal quad count
- Separate water material (Single Layer Water; a translucent one draws too)
- One query for every reader of the water: the water levels (`FVoxelWaterLevels`: the sample at a position, the range
  over bounds, the sea)
- Lakes and river reaches as bodies of the water levels, gathered by bounds from the chunk manager: generation floods
  them to their own levels on the CPU and the GPU, every reader of the water sees them, and each is drawn by one mesh
  of its own (the tiles, the far seas and the shell stay the sea's)

---

## Architecture Diagram

```
UVoxelWorldConfiguration
    ├── bEnableWaterLevel
    ├── WaterLevel (world Z height)
    └── WaterMeshMaterial (a Single Layer Water material)

FVoxelData::Metadata (per-voxel)
    └── Bit 4: VOXEL_FLAG_WATER

VoxelGeneration
    └── ApplyWaterFillPass() ← Column-scan during chunk generation

VoxelStreaming
    ├── UVoxelWaterPropagation ← BFS flood fill on terrain edits
    ├── FVoxelWaterTiles       ← The 2D tiles: masks, dirty queue, meshing
    └── UVoxelChunkManager
        ├── PropagateWaterFromNeighbors() ← Cross-chunk boundary propagation
        ├── UpdateWaterTileContribution() ← Partial mask from chunk (FVoxelWaterTiles::Contribute)
        ├── RemoveWaterTileContribution() ← On chunk unload (FVoxelWaterTiles::Remove)
        └── ProcessDirtyWaterTiles()      ← Time-sliced mesh generation (FVoxelWaterTiles::ProcessDirty)

VoxelMeshing
    └── FVoxelWaterMesher (static utility)
        ├── BuildColumnMask()             ← bool[ChunkSize²] from voxel data
        └── GenerateWaterMeshFromMask()   ← Dilate + greedy merge + emit quads

VoxelRendering
    └── IVoxelMeshRenderer (interface)
        └── FVoxelMeshRenderer
            └── UVoxelRegionComponent
                └── FVoxelSceneProxy (second render pass)
```

---

## Water Flag Storage

**File**: `VoxelCore/Public/VoxelData.h`

Water state is stored per-voxel in `FVoxelData::Metadata` (byte 3 of the 4-byte voxel):

```
Metadata byte layout:
  Bits 0-3: Ambient Occlusion (0-15)
  Bits 4-7: Flags nibble
    Bit 4 (flag 0): VOXEL_FLAG_WATER  = 0x01
    Bit 5 (flag 1): VOXEL_FLAG_CAVE   = 0x02
    Bit 6 (flag 2): VOXEL_FLAG_UNDERGROUND = 0x04
```

### Helper Methods

```cpp
bool HasWaterFlag() const;        // Check water flag
void SetWaterFlag(bool bHasWater); // Set/clear water flag
static FVoxelData Water();        // Create water voxel (air + water flag)
```

### Key Semantics

- Water voxels are **air** (Density < 127) with the water flag set
- Solid voxels never have water flags — they represent terrain under water
- The `VOXEL_FLAG_UNDERGROUND` flag distinguishes cave interiors where water may not propagate
- GPU generation runs the CPU fill pass's phases as compute shaders (`WaterColumnSeedCS`, `WaterLineSeedCS` on a planet, `WaterFloodSweepCS` / `WaterFloodSweepRadialCS`; `Shaders/Private/VoxelPostPasses.usf`), so both generators flag the same voxels
- A chunk's descriptor holds, beside its generated voxels, a summary of its six faces for the pull across them (G307:
  `FVoxelChunkFaceSummary`, `VoxelCore/Public/VoxelChunkFaceSummary.h`): per face a bit a voxel of its dry air (air
  without the flag) and of its water-flagged voxels, each mask held as none, all or its bits. It describes the voxels
  only, never the water's level. Generation builds it off the game thread (the CPU generation's worker, the tree
  injector's, and for a GPU readback a worker once the voxels are stored: `LaunchFaceSummaryBuild`, installed only on the
  array it read). Every write of the array drops it (`FChunkDescriptor::GetVoxelDataMutable`, `SetVoxel`,
  `SetVoxelByIndex`, `DetachVoxelArray`, `SetResidentVoxelData` without one, `AllocateVoxelData`, `ClearVoxelData`), and the
  pull's own flood installs it again with the voxels it flagged (`WithWaterAdded`). The residency changes (a uniform
  collapse, far compression, their expansions) keep it, since the voxels stay the same. Edits, a save's edits and an
  edit-driven flood live in the edit layer, which neither the pull nor the summary reads. A chunk without one (generated
  with `voxel.Water.FaceSummary 0`) gets it built on the game thread at its first pull

---

## Water Fill & Propagation

### Initial Fill Pass (Generation Time)

**File**: `VoxelGeneration/Private/VoxelGenerationPostPasses.cpp`

During chunk generation, `FVoxelCPUNoiseGenerator::ApplyWaterFillPass()` runs three phases:

1. **Column seed** (in a chunk holding the water level or wholly under it): a column open from the chunk's top down to
   `WaterLevel` takes the water flag from there down to the first solid or cave-flagged voxel. In a chunk wholly under the
   level the scan starts at the chunk's top layer, so a column whose top voxel is air is open sea: a heightmap column is
   solid below its surface and air above it, caves aside, and caves are barriers here (G129; before it such a chunk had no
   water of its own and `PropagateWaterFromNeighbors` flooded all of it on the game thread when its mesh landed, up to
   17 ms a chunk under `SmoothTerrain_Island`'s lakes)
2. **Flood**: a BFS spreads the flag through non-cave air below the sea
3. **Clear** the cave flags (a temporary barrier: caves below the sea stay dry)

Where a lake or a river reach may reach the chunk the pass reads a level per column in place of the one level ("A
chunk's water columns", below): each column seeds from its own level, and the flood passes a voxel at or under the
level over its own column.

### Cross-Chunk Boundary Propagation

**File**: `VoxelStreaming/Private/VoxelChunkManager.cpp`
**Method**: `PropagateWaterFromNeighbors()`

Called at each mesh submit of a chunk, before its water tile update. Ensures consistent water flags across chunk boundaries:

1. For each of 6 face neighbors (+X, -X, +Y, -Y, +Z, -Z):
2. Check boundary voxels: if our voxel is dry air below water level AND neighbor has water flag
3. Seed the voxel and BFS flood fill within the chunk
4. Returns true if any propagation occurred (the faces it flooded and the voxels, on request)

Step 2 reads no voxel since G307: the face's dry air on this side (the chunk's face summary, "Key Semantics" above) is
ANDed with the water on the neighbour's, and only the bits left are tested against the water's level
(`VoxelWaterPullFaces::SummaryFace`; reading the voxels is `ScanFace`, the same seeds in the same order: the bit order is
the scan's, B outer and A inner). A chunk whose summary is still on its way from a worker has its faces scanned.

"Below water level" is the sea's test at the voxel, or, in a chunk a lake or a river reach may reach, the voxel
against the level over its own column (`UVoxelChunkManager::IsVoxelUnderWater`, "A chunk's water columns" below), so
the pull floods to the levels generation's fill did.

It reads and writes the chunk's **generated** voxels (`FChunkDescriptor`), not the edit layer. Water an edit-driven
flood put in the edit layer crosses chunk faces through `UVoxelWaterPropagation` instead (the chunk-arrival face scans
below, G59). Before it writes flags it drops the chunk's edit-merged snapshot (`GetVoxelSnapshot`), which it does not
version, so the water tile reads them. A resident chunk's snapshot shares its array (G71); dropped first, the write clones
the array only while a seam job or a cook still holds it, and that reader keeps the voxels it took.

**The second pulls (world modes review G70).** A chunk pulls once when its mesh lands, and a chunk wholly under the sea
got all of its water that way (since G129 on the plane and G132 on a planet it has its open sea from generation), so
water that reached it only through a neighbour that flooded after it pulled never came:
which voxels flooded depended on the order the chunks finished meshing in. Now a chunk's water rising queues its face
neighbours that have already pulled (`bWaterSettled`) and reach below the sea to pull again (`QueueWaterRepulls`): across
every face when its water first settles (its generated water arrived with it), else across the faces its pull flooded.
`ProcessWaterRepulls` runs the queue each tick within about a millisecond, first in first out, on Loaded chunks only (a
chunk queued for a mesh or meshing pulls when that mesh lands, and its voxels are not written while a job may read them);
a pull that floods refreshes its water tile and queues on. The flood so reaches every dry air voxel below the sea connected
to the sea through loaded chunks, whatever the order (before G70 each chunk pulled once). `voxel.Water.Stats` reports the
second pulls (`GetWaterRepullStats`). Tests: `Streaming.Water.PullOrder.Plane`, `.Planet`.

**What the water costs a mesh submit (G294, 2026-11-26).** The pull and the tile's mask run on the game thread inside
each submit (`OnChunkMeshingComplete`), and they, not the renderer, were most of what a submit cost: in a traced teleport
onto fresh ground on VoxelDemo (931 submits, the `VoxelSubmit_*` and `VoxelWater_*` scopes) the submits took 583 to 619
ms, 390 to 417 of it the water's, and of that 300 to 323 ms the tile's column mask, 0.76 to 0.82 ms at each of the 393
submits of a chunk under the sea's level. Both walks read a 64-voxel chunk's 1 MB of voxels with a slice's stride (16 KB)
between steps: the mask walked up each column to its first water, the pull's four side faces along their columns. Both
walk in the array's order now: the mask a slice at a time, each voxel read as its packed word into a word a column so
the loop vectorizes, and the face scan a row at a time (the seeds come in another order and flood the same voxels). The
masks and the flood are the same, voxel for voxel (`Meshing.Water.ColumnMaskOrder`, and
`Streaming.Water.PullOrder.StridedScansSame`: the plane's sea and a lake streamed with each walk, 48 chunks and 736,658
and 496,112 flags each, none different); `voxel.Water.StridedScans 1` walks as before, for an A/B. Alternated in one
editor, three teleports a side: the submits 350 to 366 ms against 583 to 619 (a submit 376 to 393 µs against 627 to
665), the mask 206 to 222 µs against 763 to 823, the same 931 submits and 393 masks. The face scan gained less (202 to
205 µs a pull against 235 to 249): its X faces read a cache line a voxel in either order, and it runs about 1,300 times a
teleport, the submits' pulls and the second pulls' (G307, below). A planet has no water tiles, and its pull costs more (319
to 337 µs a pull against 406 to 431 before, 2,200 to 2,300 pulls a teleport on `Review_Planet`: its sea is a sphere, so the
Z clamp of the faces does not apply); a block world's mask and pull as the plane's (`Review_Cubic`: the mask 157 to 166
µs against 685).

**The faces' summaries (G307, 2026-11-29).** None of those pulls seeded: since G129 and G132 the sea comes with
generation, so the face scan read about 4,500 faces a VoxelDemo teleport to find nothing. Counted
(`voxel.Water.PullCensus`): of the 4,467 faces its 1,309 pulls tested, 2,017 held dry air under the water's level on the
chunk's side (dry caves, and air below the sea's height under land, which the level test cannot tell from the sea's own),
32 held water across, 7 both, and 75 voxels were tested against the level; on `Review_Planet` 9,363 faces, 4,672, 1,692
and 876, 20,238 level tests; at a lake 4.5 km out on VoxelDemo (level 6,886, 4.95 ha) 2,939 faces, 1,052, 441, 264; at a
valley river 5.7 km out one second pull seeded, 14 voxels on one face, a flood of 197. Queueing a second pull only across
a face whose water changed would have read the face all the same. So the pull now reads no voxel to find its seeds: it
ANDs the chunk's face summary of dry air with the neighbour's of water ("Key Semantics" above) and tests the level at
the bits left (`VoxelWaterPullFaces::SummaryFace`), the same seeds in the same order as the scan (`ScanFace`); the flood is
unchanged. The summaries are 1.06 to 1.56 MB for the 914 to 1,144 chunks VoxelDemo's and the planet's sessions held, 1.2
to 1.6 KB a chunk (a mask a face held as none, all or its bits; 512 B a mask of bits on a 64-voxel chunk). A build reads
the six faces, about 0.2 ms a 64-voxel chunk from memory (the X faces a cache line a voxel), on the generation's worker,
or for a GPU readback on a worker after the install; the game thread waits for none (built in the readbacks' uniformity
pass, the game thread waited for it there: 95 ms more of that pass a VoxelDemo teleport). A chunk whose summary is still
on its way has its faces scanned: about 2 % of the faces a teleport (190 of 10,334 on VoxelDemo, 272 of 16,599 on the
planet). `voxel.Water.FaceSummary 0` scans as before and builds none; `voxel.Water.FaceSummaryVerify 1` compares every pull's
seeds with the scan's (0 of 3,016 and of 4,099 pulls differed in a teleport, 0 at the lake and the river). The two
alternated in one editor, three traced teleports a side (`play_trace.py`, `Scripts/qa/water_pulls.py`): on VoxelDemo the
face scans 155 to 161 ms a teleport (118 to 124 µs a pull) against 4.3 to 5.3 (3.3 to 4.0 µs), `ProcessWaterRepulls` 511 to
532 µs a tick for about 8 s against 19 to 21, the submits' water 141 to 145 ms against 118 to 120; on the planet 510 to 518
ms (221 to 224 µs) against 35 to 42 (15 to 18 µs: the faces scanned while a summary was on its way), the second pulls 971
to 999 µs a tick for about 10 s against 70 to 79, the submits' water 159 to 163 ms against 59 to 65. The readbacks' pass
the same (18 to 31 ms a teleport either way), the same 931 and 1,053 submits, the same pulls; the frame's P95 over the
teleport's first ten seconds within the spread (22.2 to 24.6 ms against 22.0 to 25.0). At the lake the face scans 117 to 122 ms
against 4.6 to 4.7. Walking, a player gains little: on VoxelDemo the scans were 199 to 222 ms a minute (about 0.06 ms
a frame) and 1.4 to 2.2 % of the frames at or over P99, against 6.4 to 6.9 ms and 0.06 to 0.2 %; on the planet 191 to 198
against 11; the walk's frame P95 and P99 within their spread either way. Before the change, in a session of
its own, the scan was 210 to 218 µs a pull on VoxelDemo and 320 to 333 on the planet: its loop now lives in `ScanFace` and
runs faster in the same reads (118 to 124 and 221 to 224 µs), which the A/B's 0 side measures. The flags are the same
voxel for voxel (`Streaming.Water.PullOrder.FaceSummarySame`: the plane's sea with a dig that opens the seabed across a
chunk face, a fill, a sealed basin and the edits' save and load; a sea over caves, whose pulls seed 14,594 voxels; a lake,
a block world's sea, the planet's sea and a lake on it), and the summaries' seeds the scan's
(`Streaming.Water.PullFaces.SummaryMatchesScan`: no water across, all water, a waterline, a body above the sea, random
voxels; `Core.FaceSummary.*`: the bits against the voxels, the flood's update, every write of the descriptor).

**The tile's mask with the summary (F3, 2026-12-22).** The tile's column mask still read a chunk's voxels on the game
thread at each submit (`VoxelWater_TileMask`): on the terrain variety plan's regions world (B, roads on) 0.12 to 0.14 ms
a frame of a minute's traverse, 0.35 to 0.46 ms in its slowest 5 % of frames. The face summary now holds the mask too:
its build on the generation's worker runs the same scan (`FVoxelChunkFaceSummary::BuildWetColumns`, the one copy of the
column's test, which `FVoxelWaterMesher::BuildColumnMask` calls), for a chunk not wholly above its tile's level on a
world with water tiles; the pull's flood brings it up to date (`WithWaterAdded` with the voxels after the flood), and
`UpdateWaterTileContribution` copies it (`CopyWetColumns`) for a chunk without edits, whose voxels are the summary's.
A chunk with edits, or whose summary holds no mask (none yet, or built on the game thread), scans as before. On B 1,475
of 1,483 masks a traverse came from the summaries, 8 scanned; the summaries 2.79 MiB for 1,286 chunks against 2.49 (2,274
B a chunk against 2,033: 512 B a mask on a 64-voxel chunk); the worker's pass 373 µs a chunk, 336 of them and 125 ms in
a traverse. Alternated in one editor, four counted rounds a side (the first of five discarded): the scope 0.0019 to
0.0024 ms a frame against 0.119 to 0.139, 0.003 to 0.009 ms in the slowest 5 % against 0.35 to 0.46, the submits' water
0.010 to 0.013 ms a frame against 0.129 to 0.151. The frame's P95 25.7 to 30.3 ms against 27.6 to 29.7 and P99 28.5 to
35.6 against 33.3 to 34.0: the pairs' P95 differences (-0.6 to 2.7 ms) are larger than the scope's share of the slow
frames and within the spread, so the frame's differences are not attributed to the fix (neither a gain nor a loss of
the frame is shown). `voxel.Water.TileMaskFromSummary 0`
scans as before; with `voxel.Water.FaceSummaryVerify 1` each mask read from a summary is scanned too and compared (0 of
1,475 on B, 0 of 260 on a dedicated server and 0 of 896 on its client differed), the counts in `voxel.Water.Stats`. The
masks are the scan's (`Core.FaceSummary.WetColumns`: random voxels, uniform chunks, water at the top and bottom slices,
the flood's update; `Streaming.Water.TileMaskFromSummary`: a sea over caves streamed with the switch off and on, the same
masks and the same tile meshes, and a shaft dug through the seabed whose re-meshes scan).

### Edit-Triggered Propagation

**File**: `VoxelStreaming/Public/VoxelWaterPropagation.h`
**Class**: `UVoxelWaterPropagation`

When terrain edits (dig, subtract) expose air adjacent to existing water, this system propagates water flags via bounded BFS.
Every read is of the **edit-merged** voxel (`UVoxelChunkManager::GetVoxelAt`: the generated voxel
with the chunk's edit layer applied), so a dug voxel reads as air and a filled one as solid. Voxels are keyed by their
global index in the chunk grid (relative to `WorldOrigin`), and "below the sea" is tested at the voxel's sample point as
generation's fill pass tests it.

**Seeding** (`OnChunkEdited`, scanned in the next `ProcessPropagation`):
- Only voxels the edit changed can be seeds (edits make no water): the chunk-local bounds of the voxels it changed in the
  chunk (`UVoxelEditManager::GetBroadcastEditBounds`). Every edit reports them, so a brush, an operation of single-voxel
  edits (a POI's terraform, a dungeon stamp, `voxel.Edit.System`), an undo, a clear and a load all seed alike. Outside a
  broadcast the brush's box is used, else the whole chunk.
- The box is clipped to below the sea (the plane cuts its top; a box wholly above the sphere is dropped) and queued per
  chunk (a chunk broadcast again joins its box). The scans run at the start of `ProcessPropagation` within
  `MaxScanReadsPerFrame` voxel reads (32,768), so a large edit under the sea is spread over frames.
- A seed is a changed voxel that can receive water (below the sea, in a chunk whose water is in place, air without the
  flag) with a 6-connected **water-flagged air** neighbour. A filled voxel keeps the water flag of the sea it filled (`Add` keeps the
  metadata) but is solid, so it is no source: a cavity dug under a fill plug stays dry.
- A chunk's water must be in place (`UVoxelChunkManager::IsChunkWaterSettled`): it has voxel data and has submitted a
  mesh since the data arrived, which runs `PropagateWaterFromNeighbors`. A chunk wholly under the sea has its open sea
  from generation (G129 on the plane, G132 on a planet), and the pull adds what reaches it across its faces. An edit of a chunk that is
  not settled (a POI's terraform or a dungeon stamp at stream-in, a save's edits, a chunk generated but not meshed yet)
  waits: its box is kept until the chunk manager calls `OnChunkWaterSettled` at that mesh submit (once per arrival of
  the chunk's voxel data), then queued.
- **Chunk arrival** (G59): a flood stops at a chunk whose water is not in place, and a dig's scan finds no water there;
  so when a chunk's water settles, `OnChunkWaterSettled` also queues the faces it shares with chunks whose water is in
  place, where either chunk has edits and the face reaches below the sea. The scan (`ScanPendingFaces`, after the edit
  boxes within the same read budget) takes each pair of voxels across the face with an edit on either side: one dry air
  below the sea, the other water-flagged air, makes the dry one a seed. A flood that stopped at the chunk continues into
  it, and a pocket dug beside it floods from the water it loaded with. A pair neither edit touched holds the generated
  water, as `PropagateWaterFromNeighbors` left it.
- The propagation's own batches are not scanned: their voxels took the flag, and their neighbours are already its
  frontier (a new seed also restarts the flood's budget, so scanning them would never let a capped flood stop).

**Processing** (`ProcessPropagation`, called per frame):
- Pop from the FIFO queue, set the water flag, enqueue valid neighbours
- The flag is set on the voxel **as it is**, edits included (`EEditMode::Set` of the edit-merged voxel plus the flag): a
  dig keeps its density and material, and no voxel goes back to its generated value
- Nothing is read or written in a chunk whose water is not in place (an unloaded chunk reads as air, and water written
  there would carve its ground away when it loads; one not meshed yet lacks the sea's flags, which the flood would copy
  into the edit layer): the flood stops at it
- Bounded by `MaxVoxelsPerFrame` (default 512) for smooth "water filling" effect
- Total limit of `MaxPropagationVoxels` (default 8192) per flood event
- Each frame's flags are one system edit operation (the source the caller had set is restored after it); its broadcast
  marks the chunks dirty as any edit's does. It waits while another edit operation is in progress
- That operation stays **out of the undo history** (`BeginEditOperation(..., bAddToUndoHistory=false)`: no undo step, the
  redo stack kept). The flood follows from the edit that let the water in: undoing that edit puts its voxels back as they
  were before it, the flood there with them (an undo restores each voxel's previous edit, `FVoxelEditChange`), and its
  redo floods them again. Water the flood put beyond the edit's own voxels (a cave or a sealed pocket it opened) stays:
  nothing drains it
- In a world with a lake or a river reach every "below the sea" above is "at or under the level over the voxel's own
  column" (`UVoxelChunkManager::IsVoxelUnderWater`): a dig inside a body's footprint and under its level floods when
  it reaches the water, outside the footprint it stays dry, and nothing drains (the hydrology plan's D149). The seed
  clip takes the range over the edit's box and the face test the range over the face (a lake may stand over one end of
  it). The flood is made when the world has a sea, a lake or a river reach: with the sea off and a lake too
- `GetStats()` counts scans, reads, seeds (`FaceSeeds` of them from the face scans, `FaceScansQueued` faces), floods and
  flooded voxels, and times the scans (`ScanSeconds`, `MaxFrameScanSeconds`); `voxel.Water.Stats [x y | pawn]` logs them
  and the water tile's column there (`UVoxelChunkManager::GetWaterTileColumn`: the chunk layers that mark it wet); the log
  line `Water propagation done: N voxels flooded from M seeds` ends each flood

Until 2026-10-20 both steps read the generated voxels without the edit layer (`GetGeneratedVoxelAt`): a voxel the
player dug still read solid, so a dig under the sea never flooded, and a flood would have set each voxel to its generated
value plus the flag, undoing an edit there; only brushes were scanned, a flagged fill counted as water, an unloaded chunk
read as air, and keys ignored `WorldOrigin` (world modes review G58). Tests: `VoxelWorlds.Streaming.WaterPropagation.Plane`, `.Planet`.

**The flood's water elsewhere (G59).** A flood's water lives in the edit layer. The 2D water tiles build a chunk with
edits from its edit-merged voxels (`UpdateWaterTileContribution`, below), so a channel dug inland from the shore below sea
level draws its water surface once it floods; and the chunk-arrival face scans above carry a flood into a chunk that
loads after it. Until 2026-10-20 both read the generated voxels only (world modes review G59). Tests: `VoxelWorlds.Streaming.WaterPropagation.ChunkArrival.Plane`, `.Planet`, `.Tiles.Plane`.

**The flood and undo (G60).** Until 2026-10-20 each frame's flood batch was an undo step of its own, and the edit
manager's undo record kept only each voxel's previous value: the flood replaces a dug voxel's relative edit with a Set
whose previous value was the dig's unset one, so the first undo after a dig under the sea (the demo test actor's Z) took
the flood back and removed the dig at every voxel it had reached, leaving the dig's partly dug voxels; the second undo
took the rest (world modes review G60). A save keeps the flood as edits in its
`.edits.bin`; loading it floods nothing again (the flooded voxels are water already). Tests:
`VoxelWorlds.Streaming.WaterPropagation.Undo.Plane`, `.Planet`, `VoxelWorlds.Edit.UndoRedo.Records`.

### On a Planet (spherical SP-B8)

The three steps above test "below the sea" with `FVoxelSeaSurface` (VoxelCore): the `WaterLevel` Z plane in
heightmap worlds, the sphere of `WaterRadius` around the planet centre on a planet (`FVoxelSeaSurface::FromConfig`).
Generation runs `ApplyRadialWaterFillPass` on planets: chunks the sea sphere crosses seed the open sea along digital
lines in the chunk's local down direction (the column scan's rule: the part above the sea must be clear from where
the line enters the chunk, then air takes the flag down to the first solid or cave voxel), a BFS spreads through
non-cave air inside the radius, and the cave flags clear. A chunk wholly under the sea seeds every line from where it
enters it, as a heightmap chunk under the level does (G132): a planet's terrain is solid under its surface and air above
it along local down, caves aside. Before G132 such chunks had no water of their own and `PropagateWaterFromNeighbors`
flooded them on the game thread when their meshes landed (2.9 ms a frame on average and 12.5 at P95 along
`SmoothTerrain_Planet`'s equator). The 2D water tiles below are XY grids at `WaterLevel`, so they are off on planets
(`UVoxelChunkManager::UsesWaterTiles`).

**The water levels: one query for every reader (the water plan's W2, 2026-11-13; SP-E1 before it).** Nothing reads
the configuration's `WaterLevel` or `WaterRadius` but the configuration, its validation and one builder
(`FVoxelWaterLevels::FromConfig`, the one caller of `FVoxelSeaSurface::FromConfig`). Every reader asks the water
levels, `FVoxelWaterLevels` (VoxelCore): an immutable snapshot of the bodies of water over some bounds, a value cheap
to copy to a worker, with three ways in, by what a reader does:

| A reader that | Asks | Who |
|---|---|---|
| tests a point | `Sample(Position)`: whether a body covers the column, which body, its surface level there, the position's depth (positive under the surface, `FVoxelSeaSurface::GetDepth`'s sign; `NoWaterDepth`, -1e9, with no water), the surface's normal and, for a river reach, its flow. The cheap forms for a reader that runs per voxel or per vertex: `GetDepth`, `IsUnder` (at or below the surface: the flood's own test, exact where a sphere's depth sign is not), `IsAbove` and `Crosses` for a box | swimming, breath, the underwater view and the crossing effects (`FVCTerrainQueryHelper`), the spawn search, the NPC deep-water test, scatter's underwater class, the navigation's cell test (`FVoxelSurfaceNavParams::IsUnderwater`), `GetSurfaceOrSeaLevel`, the descent prefetch, the cut-over's surface under the viewer, the water pull and the edit-driven flood (per voxel), the surface's material in the far field, the map and the PCG sampler (`FVoxelSurfaceQuery`), a map pixel where a lake or a river reach lies over its tile, a voxel tree where one lies over its chunks, the debug commands |
| copies one level for an area | `GetRange(Bounds)`: `bAny` (a body lies over or under a column of the box), `bUniform` (one level over it: the scalar is the truth there; false wherever a lake's or a river reach's footprint may reach the box), the lowest and highest level, and the bounds asked, so a copy of a level always says where it holds | a chunk's generation request (and through it both generators and the shaders), the LOD window's slab per column and a planet's near layers over the near disk, the pull's and the flood's seed clip over their box, a water tile over its column, a map tile and its edit overlay while their range is uniform, a navigation region's frame on a planet, the POI placement's water line and the planet's sky over the whole world |
| draws the sea itself | `GetSea()`: the sea body's surface, `FVoxelSeaSurface` | the far field's sea, the island's far ocean, a planet's ocean shell, the demo actor's fallback plane |

A **water level** is a surface's height in the world's own vertical measure: world Z on a heightmap world, the
distance from the planet centre on a planet (so the sea's is `WaterLevel` or `WaterRadius`). It is not an altitude,
which is measured from the world mode's datum; a planet reader that wants the sea as an altitude subtracts the datum
radius, in double, as it always did. The snapshot carries the frame its levels are measured in (`FVoxelWaterFrame`:
plain Z, or the planet's centre and datum radius), so a body is evaluated with the sea off too.

In heightmap worlds the sea is the plane at its level in world Z, wherever `WorldOrigin` puts the chunk grid: the
terrain's heights are world Z, generation floods air at or below the level, and the tiles draw there. Every plane test
works in world space, the water pull and the edit-driven flood included (world modes review G19: some consumers used
`WaterLevel + WorldOrigin.Z` until 2026-10-23; test `Streaming.Plane.OneSeaPlane`). On a planet it is the sphere.

W2 changed no output: with the sea alone every range is uniform and every sample is the sea's own arithmetic (tests
`Core.WaterLevels.SeaOnPlaneAndPlanet`, `Core.WaterLevels.NoWater`, `Streaming.Water.LevelsQuery`; the gates in
`Documentation/WATER_EPIC_PLAN.md`, W2's result). Two rules keep a later change of a body's level possible (the water
plan's D112; no level changes today): a reader holds a body as a record or asks again, never a level it has baked in
for good, and every copy of a level names the bounds it was taken over (a request is one chunk's, a tile's level is its
column's, the LOD slab's is cached per column and dropped when the bodies change).

**Lakes and river reaches (the hydrology plan's H1, 2026-11-15).** A body of water beyond the sea is a record with a
**footprint**, the columns it may hold water over (`FVoxelWaterBody`: an id that is not the sea's 0, a kind, a level,
the bounds its water lies in, and the footprint). Water is in a column of the footprint where the generated ground
lies under the level; the footprint does not draw the shore, it keeps the body's level off other low ground nearby.

- **A lake** (`FVoxelWaterLake`, `FVoxelWaterBody::MakeLake`) has one level and a footprint that is a grid of cells:
  in world XY on a heightmap world (`Make`; `MakeFromOutline` takes the cells whose centres lie inside a drawn polygon,
  grown by one cell), in the plane tangent to the datum sphere at the lake's centre on a planet (`MakeOnSphere`: a
  direction's cell is its datum point's offset from the centre's along the plane's two axes; `MakeFromOutlineOnSphere`
  takes an outline's corners as directions, puts the centre at their middle and the corners on that plane as a
  direction's cell is read, and keeps the cells inside, grown by one). Both outline forms take a filter, asked of each
  cell inside the outline at its centre: a hand-placed lake keeps the cells whose ground lies under its level.
- **A river reach** (`FVoxelWaterReach`, `FVoxelWaterBody::MakeReach`) is a polyline, upstream to downstream, each
  vertex a position (world XY, or a unit direction on a planet), a bed level, a surface level and the footprint's half
  width (the bed's half width and its falloff). Its level at a place is the surface level interpolated on the nearest
  segment, so the surface is level across the river and slopes along it. The nearest segment is found by the search a
  conditioning line uses (`FVoxelPolylineBounds`, VoxelCore: the blocks of segments with their bounds, the nearest
  place on a segment, the earlier segment on a tie), and a reach merges coincident vertices by the line's own rule, so
  a reach and a bed made from the same vertices are read at the same place along the same segment (test
  `Streaming.Water.Bodies.BedAndReach`: the reach's bed level is the line's target at every point of the footprint, on
  a plane and a planet).
- **The sample** takes the bodies whose footprints cover the position's column and answers with the highest level
  among them: a pond inside a larger lake where it stands higher, a river reach over the lake or the sea it runs into
  until it comes down to that body's level. The sea's level stands until a body is strictly higher, and of two bodies
  at one level the lower id answers. Over a river reach the normal is the local up tilted against the slope and the
  flow is the direction downstream, along the surface, times the reach's speed (`GetFlowSpeed`; nothing reads the
  flow until the plan's H6). A sample on a reach made with the steep mark (`FVoxelWaterReach::IsSteepMarked`: a brook
  down a ravine's wall, "Brooks at a ravine" below) whose surface falls there more steeply than
  `FVoxelWaterReach::SteepSlope` (1, a rise over a run) is `FVoxelWaterSample::bSteep`: the game layer takes it for no
  water (no swim, no current, no lift; `CHARACTER_SYSTEM.md`, "The current"); the mesh, the map and generation's water
  columns do not read it.
- **The range** over a box holds the levels of the sea and of every body whose footprint may reach the box's columns
  (a lake by its cells, a river reach by the blocks of its segments), and is uniform only when no such body does.
- **The cheap forms** are the sea's own arithmetic while the snapshot holds the sea alone (`IsSeaAlone`), and with a
  body the sample's depth and its sign (`IsAbove` and `Crosses` conservatively, by the bodies' levels over the box).
- **The distance to a body's footprint** (`GetDistanceToBodies(Position, MaxDistance)`), on a heightmap world: the
  horizontal distance from a point to the nearest lake, pond or river reach (not the sea), 0 inside one and
  `MaxDistance` where none is nearer; a lake's footprint is its cells, a river reach's its polyline with its half width
  at the nearest place, and only the bodies whose bounds grown by `MaxDistance` hold the point are measured. The 3D
  relief reads it for its keep weight: the relief returns from 0 at a body's edge over the relief's `WaterMargin`
  (`WORLD_MODES.md`, "The 3D relief"), so a lake's or a river's bed is left as the height makes it. On a world with the relief a
  chunk's generation request gathers the bodies over its box grown by that margin, so a chunk near a body carries the
  body though its own water is one level, and a reader of the chunk's voxels gathers as wide
  (`FVoxelRelief3D::GrowWaterGatherBox`; scatter's `UVoxelChunkManager::GatherWaterLevelsForChunkReader`, the chunk's box
  grown by two voxels and the margin); `UVoxelChunkManager::FindChunkWaterReader` still makes a reader only where one
  level does not hold over the chunk's own box, which gives each of its own columns the same level as the request's
  rows.

**Gathering by bounds.** The chunk manager holds the bodies added to it (`AddWaterBody`: a hand-placed river or
lake) and a list of sources (`AddWaterBodySource`, `IVoxelWaterBodySource`: `GatherWaterBodies(Bounds, Need,
OutBodies)` and `GatherWaterBodiesOnSphere`, the twin of `IVoxelTerrainConditioner`), in `FVoxelWaterBodySources`, the
twin of `FVoxelConditioningSources`. Both register on `OnInitialized`, before the first generation request, as
conditioning does; one registered later is warned about and counted with the late conditioning sources. The gathers
take the need the line gathers have (`EVoxelConditioningGather`, now in VoxelCore: `Complete` for a reader that must
agree with the generated voxels, `Ready` for one whose region is too wide to wait for a body).

| Entry | Gives | Who |
|---|---|---|
| `SampleWater(Position)`, `GetWaterDepth`, BlueprintPure `GetWaterDepthAt` | the point gather: the sample of the body over a position. With no body in the world it is the sea's own arithmetic; with one, the snapshot of the place (a cell a chunk across, gathered `Complete`) is kept for the 16 places asked last, so a sample stays a lookup | the swimmer, the breath, the underwater view and the crossing effects, a floating item and a body (through the character plugin's bridge), the spawn fallback, the NPC deep-water tests, the navigation's cell, the cut-over's surface under the camera, `GetSurfaceOrSeaLevel`, the island's seabed samples, the debug commands |
| `GatherWaterLevelsAt(Position)` | that place's snapshot, for a reader that takes a few samples close together | `QuerySurfacePoint`, the surface NPC spawn check |
| `GatherWaterLevels(Box, Need)`, `GatherWaterLevelsOnSphere`, `GatherWaterLevelsForChunk` | a snapshot of the sea and the bodies whose footprints may reach the box's columns (its XY on a heightmap world, the cap it subtends on a planet); with no body in the world, the sea's | a chunk's scatter extraction and the voxel trees over a chunk and the chunks around it (`Complete`); a far-field patch's build, a map tile and its edit overlay, the spawn search (`Ready`); the PCG sampler (the need its conditioning takes) |
| `GetWaterRange(Box, Need)` | the range of that gather, with no snapshot made where the world has no body | the LOD window (`IVoxelLODStrategy::SetWaterRangeGather`: a column's slab `Complete`, a planet's near disk `Ready`) |
| `GetWaterLevels()` | the sea's snapshot, over the whole world: for what means the sea itself | the water tiles, the far field's sea, the far ocean, the shell, the planet sky, the POI placement's water line, and a generation request's one level |
| `GatherWaterLevelsForChunk(ChunkCoord)`, `IsVoxelUnderWater(ChunkCoord, Local)` | the levels a chunk generates with, and whether a voxel is at or under the level over its own column, as the fill tests it | a chunk's generation request (the bodies it carries), the water pull, the edit-driven flood |

When a body is added, or a source announces one it worked out after a `Ready` gather missed it
(`NotifyWaterBodiesChanged(Region)`, `NotifyWaterBodiesChangedOnSphere`), the chunk manager drops the point gather's
snapshots and the LOD window's column slabs, rebuilds the far field's patches there and fires `OnWaterBodiesChanged`
with the region (a body's footprint as a box or a cap, or everywhere for a source). The map draws the tiles the region
meets again, and the character plugin's bridge passes it to the framework's `UCGFWaterSubsystem::NotifyWaterChanged`.
`voxel.Water.Stats` lists the sea and the bodies added to the world, whether a source is registered, and the point
gather's counters.

**What each reader does with a level that varies** (the plan's section 5.5): a map pixel is water when its ground
lies under the level over that pixel, and its depth shade is from that level (the tile's edit overlay takes a level a
column); the navigation's cell asks the world's sample at the cell, in a planet's region frame too, and water deeper
than the wade depth blocks a walker as the sea does; a voxel tree is tested against the level over its own column by
the injector and by the tree query alike (`FVoxelTreeInjector`'s `WaterOver`), so no tree stands in a pond; scatter's
underwater class, the far field's and the PCG sampler's surface material are the sample's over the point; the LOD
window keeps a column's chunks up to the highest level over it. The water tiles, the far field's sea sections, the far
ocean and the shell stay the sea's. Generation, the pull and the flood read a level per column ("A chunk's water
columns", next), so a lake's voxels carry the water flag and the swimmer, who asks the voxel's flag first, swims in
one. A body is drawn by its own mesh ("Lakes and river reaches drawn", below), and a tile's mask holds the sea's
columns only.

**A chunk's water columns (the hydrology plan's H2, 2026-11-15).** A generation request copies one level, the range
over the chunk, and that stays so wherever the range is uniform: every chunk of a world with no body, and every chunk
no body's footprint may reach. Where a lake or a river reach may reach the chunk, the request also carries the water
levels gathered over it (`FVoxelNoiseGenerationRequest::WaterBodies`, from `GatherWaterLevelsForChunk`, complete, as
its conditioning), and the generators build the chunk's water columns from them, `FVoxelChunkWaterColumns`
(VoxelGeneration): the level over each XY column on a heightmap world, or over each down-line on a planet
(`FVoxelDownLines`, the lines the post-passes walk: a planet chunk has no columns; a line takes the level over its
first voxel in the chunk), with a value for no water. One function builds the list (`Build`) and every reader of "is
this voxel under the water here" reads it, as with a chunk's conditioning line segments:

- **The CPU generator.** The density loop compares a column's terrain with its own level for the underwater
  materials and the caves' underwater minimum depth, so a lake's bed is an underwater bed; the fill seeds each column
  from its own level and floods a voxel at or under its own column's level.
- **The GPU.** The dispatch uploads the same float4s once: the density pass reads them as `WaterColumnData`, and the
  fill runs four kernels that read them in place of the one level ([GPU_PIPELINE.md](GPU_PIPELINE.md), "The water
  over a column", "Stage 2"). The kernels of a chunk with one level are as they were.
- **The pull and the flood.** `UVoxelChunkManager::IsVoxelUnderWater` asks `FVoxelChunkWaterReader`, which makes
  the same rows a column at a time, the first time a voxel of the column is asked about, from the same gather; the
  chunk manager keeps the readers of the 64 chunks asked last and drops them when the bodies change. A chunk no body
  may reach is answered by the sea's own arithmetic.

A row holds the level twice, in the two forms the generators compare with (world Z on a heightmap world; on a planet
the level as an altitude over the datum for the terrain, and the level less the chunk anchor's distance from the
centre for a voxel, both formed in double), and a lake's **minimum cave depth** (`FVoxelWaterBody::MinCaveDepth`, 0
by default): over the lake's footprint no cave opens above that depth, as under a conditioning line, in both
generators and in `FVoxelSurfaceQuery`'s cave test. A river reach has none: its bed's line carries the caves' depth.

What follows from a level per column: water stands in a column of a body's footprint where the ground is under the
level and nowhere else, so low ground beside a lake stays dry and a lake ends in a wall of water where its footprint
ends over ground under its level (a footprint reaches past the water by the bank's width, so a well-made body has
none). Where the sea stands in a column of the footprint the higher level answers. A chunk under a lake takes the
lake's water from its top layer, as a chunk under the sea does (G129), and a chunk over it takes none. On a small
planet a down-line wanders from the radial by a voxel or two across a chunk, so the footprint's edge in the voxels
follows the lines, not the sphere: the fill, the pull and the flood agree with each other exactly, and with the point
gather's sample but along that edge.

H2 changed no output: no world has a body, a request without one builds no list, and the gates read as the base (the
plan's H2 result). Tests: `Generation.WaterColumns.Fill` (made ground: a column inside, the shore, low ground
outside the footprint, a chunk the footprint crosses into, the chunks under and over the lake, a cave beside the
water, with the sea off, under the ground and a voxel under the lake; a river reach along a channel),
`Generation.WaterColumns.Planet` (a row a down-line against the sample at each voxel; the reader's rows are the
list's; the fill), `Generation.WaterColumns.OneLevel` (a chunk generated column by column from a lake that covers
none of its columns is the chunk generated from the one level, byte for byte); `Generation.GPUvsCPUWaterBodiesParity`
(a lake and a river reach on its bed on a plane and a planet, a lake with a minimum cave depth over caves, a lake with
the sea off, the chunk under a lake; in the editor); `Streaming.Water.PullOrder.LakePlane`, `.LakePlanet` (the pull's
order with a lake in the sea's place); `Streaming.WaterPropagation.Lake.Plane`, `.Planet` (a streamed world with the
sea off and a lake: generation against the columns, a dig in the lake's bed fills, a pit outside the footprint stays
dry, a channel fills as far as the footprint goes).

**Lakes and river reaches drawn (the hydrology plan's H3, 2026-11-15; D147).** Each lake and each river reach is
drawn by one mesh of its own, made from its record, with an underside; the sea's drawing does not know them.

- **The geometry** (`FVoxelWaterBodyMesh::Build`, VoxelStreaming; no engine object, so a test reads it). A lake on a
  heightmap world is a level sheet over its footprint's cells, merged into rectangles; on a planet a quad a cell on
  the sphere of the lake's level, the cells sharing their corners (`FVoxelWaterLake::GetGridPoint`). A river reach is
  a ribbon: two vertices a reach vertex, half the footprint's width to either side of it at the vertex's surface
  level, so the ribbon is level across the river and slopes along it as the sample's level does; at a bend the two
  edges are mitred (to twice the half width at most). Without more, the sheet covers the whole footprint and the
  ground hides it where the ground stands over the level, as the sea's sheet is hidden by a coast. A lake made by a
  maker that reads the ground (the hand-placed lake and the generated pond, below; not on a block world, whose
  cells are its columns) carries the natural ground at its cells' corners and centres
  (`FVoxelWaterLake::WithGround`, G229), and its sheet is cut to the shore: a cell whose corners and centre all lie
  under the level and a margin (`FVoxelWaterBodyMesh::ShoreMarginVoxels`, a tenth of a voxel; none at a corner on
  the footprint's outline) is drawn whole, and a cell of the shore as four triangles (two corners and the centre),
  each cut where the ground, linear between them, rises over the level and the margin, the cut points shared with the
  cells beside it. The outline takes no margin because on a gentle shore the ground at the level and a margin can lie
  past the footprint's cell of shore, and a sheet drawn out to the outline there shows its steps again: the sheet
  reaches the outline only where the ground there lies under the level (a rim narrower than a cell). A cut piece
  thinner than a ten-thousandth of a cell is left out: on a planet three points nearly in line on the grid's plane
  make a triangle on the sphere whose facing the sphere's curve decides. Up close the ground hides the sheet
  past the shore whether it is cut or not; beyond the voxel window the far field's coarser ground does not, and an
  uncut sheet showed its footprint's square cell of shore along the edge (G229): a cut one shows the shore's own line,
  no further up it than the margin. A river reach's ribbon is not cut (from far its edges are toothed where the far
  field's ground crosses it, and it reads as one line). A vertex is an offset from the mesh's
  origin (the lake's middle, the reach's middle vertex), so the floats stay small on a far body. The first texture
  coordinate counts voxels (across and along a reach; the grid's two axes on a lake), the second holds the water
  material id and, on a reach, its flow speed; a reach's tangent is the direction downstream and its normal the local
  up tilted against the slope. The underside is the top's vertices with the triangles turned and the top's normals,
  as on the sea sphere.
- **The components** (`FVoxelWaterBodyMeshOwner`, the chunk manager's `WaterBodyMeshes`): one procedural mesh
  component a body, the top a section that always shows and the underside one that shows while the camera is under
  that body's surface inside its footprint (the body's own sample at the camera, as the far seas use the camera and
  not the streaming viewer). A lake takes the configuration's `WaterMeshMaterial`, a river reach its
  `RiverMeshMaterial` (the lake's while that is unset). The bodies drawn are those a gather (`Ready`) finds within
  the far field's distance of the viewer (four chunks at least): they are gathered when the bodies change
  (`OnWaterBodiesChanged`'s cause) and when the viewer has moved an eighth of that distance, a body whose record is
  the same keeps its component, and one beyond the distance loses it. Nothing is made on a dedicated server, in an
  editor world, or with neither material set (`UVoxelChunkManager::DrawsWaterBodies`). `voxel.Water.BodyMeshes 0`
  hides them; `voxel.Water.Stats` counts them. With the chunk manager's tick budget (G282, `voxel.Stream.TickBudgetMs`) a body's mesh is built on the thread
  pool and its component made within the budget, the nearest first (one valley river's mesh took 10 to 14 ms of a tick on
  VoxelDemo); without one, in the tick as before.
- **The tiles stay the sea's.** A tile's column mask takes a chunk's flagged columns; where the chunk has water
  columns of its own (a body may reach it), a column counts only when its level is the sea's
  (`UpdateWaterTileContribution`), so no tile draws under a lake or a river and the sea's tile beside a river mouth is
  as it was. The far field's sea sections, the far ocean and the shell read the sea alone, as before.
- **The river's look.** The master water material has a static switch, `RiverFlow` (off on the sea's instances, so
  their shader is the one without it): with it on the ripples drift along the mesh's tangent, downstream, at the
  reach's speed from the second texture coordinate (the material's `RiverSpeed` while a reach carries none), at full
  strength whatever the wind. The instances and the configurations' `RiverMeshMaterial` are made by the parent
  project's water material script.

Tests: `Streaming.Water.BodyMesh.Lake`, `.BodyMesh.Reach` (the geometry against the record on a plane and a planet:
the level at each vertex, the sheet over every footprint cell and no other, the head and the mouth, the planet's
vertices on the sphere of the level, the winding, the underside); `.BodyMesh.LakeShore` (a lake in a bowl whose
ground its footprint carries, on a plane and a planet: the ground read back, every point under the level under the
sheet and none over the level and its margin, the sheet's area the bowl's at the level and the margin where the
uncut sheet's is the cells', the cut points shared; a shallow bowl whose ground at the level and the margin lies past
the footprint: no corner of the outline over the level drawn); `Streaming.Water.BodyMeshes.Plane`, `.Planet` (a
streamed world with a lake and a river reach: a mesh a body with its material, the underside by the camera's place,
the switch, a body kept across a change elsewhere, no tile layer wet in the lake's column while a sea column's is,
nothing drawn without a material, the dedicated server's rule).

**The river and the lake placed by hand (the hydrology plan's H4, 2026-11-15; D144).** Two components turn a spline
on their actor into a body, as `UVoxelTerrainLineComponent` turns one into a line (`WORLD_MODES.md`, "The hand-placed
line"; the how-to is `Guides/TERRAIN_LINES.md`, "A river and a lake"): `UVoxelRiverComponent` on `AVoxelRiverActor`
("Voxel River" in the Place Actors panel) and `UVoxelLakeComponent` on `AVoxelLakeActor` ("Voxel Lake"), both
`UVoxelWaterBodyComponent` (VoxelStreaming). The actors are in the level on every machine and are not replicated; a
body registers at BeginPlay when the voxel world has started, else on `UVoxelChunkManager::OnInitialized`, before the
first generation request, and from then on it is a body like any other: generation floods it, the readers answer
it, a mesh draws it.

- **The order.** A river is made against the water it meets, so the first body of a world to register makes the ones
  that come before it register first (`RegisterBody`): every lake before any river, and of two rivers the one with
  the higher `Order`, then the one whose actor's name sorts first. The order is the level's alone, the same on every
  machine and whichever actor began play first. A body's id is a hash of its actor's and its component's names
  (`GetWaterBodyId`; never the sea's 0).
- **A river** (`BuildRiver`) samples its spline with the terrain line's own sampler
  (`UVoxelTerrainLineComponent::BuildLineParamsFromSpline`, with a lower-only line of the river's widths: a vertex
  every two voxels, the corners rounded where the spline breaks the bend bound), reads at each vertex the natural
  ground on the line, the lowest natural ground of its two banks (from the floor's edge to the footprint's, a voxel
  apart; a bank that lies in another body counts as that body's surface) and the level of the body the vertex lies
  in (every body of the water levels gathered over the river is asked: a river reach wherever its footprint covers
  the place, a lake or the sea where the ground is under its level; the highest), and gives the vertices a profile
  with `FVoxelConditioningLineShape::MakeRiverProfile`, the lower-only twin of `MakeProfile` (below). From the
  vertices the profile keeps it makes the **bed**, a lower-only conditioning line whose targets are the bed's
  heights and whose half width is the floor's (a unit where the river narrows to nothing), with the component's
  `Surface` (a band, the caves' depth, a clear width) and an id as a terrain line's (`GetLineId`), and the **river
  reach**, the same vertices with the bed's and the surface's levels and a footprint of the floor and one bank
  (`FVoxelWaterReach::Make`, with `FlowSpeed`). The bed is added first (`AddConditioningLine`), then the body.
- **The profile** (`MakeRiverProfile`: the plan's section 5.3; plain positions and heights, pure). The surface is what
  was asked for, lowered where it must be and never raised: the ground along the line averaged over
  `SmoothingDistance` and never over the ground itself, less `SurfaceBelowGround`, or at the spline's height the
  spline's own heights. Then, from the head down: (1) it never rises, a vertex over one upstream of it is lowered to
  it; (2) it stays `BankMargin` under the lowest ground of the banks, and from a low bank on; (7) inside another body
  it lies a tuck (10 uu) under that body's level, so that body answers there; and in a world with a sea no surface
  lies under the sea's level less the tuck (ground under the sea holds the sea's water whatever a river says, so a
  river down a beach goes no lower). The bed is the surface less `Depth`
  times a taper: (4) from nothing at a head to full over `HeadLength`, unless the first vertex lies in a body (a river
  that leaves a lake starts at the lake's level at full width, and its bed notches the rim: rule 6); (3) to nothing
  again over the last `HeadLength` of a river whose last vertex lies in no body, which is an end on land and is
  warned about. (5) Of the vertices inside the body a river ends in, and inside the one it starts in, the three next
  to the land are kept, so the mesh ends under that body's surface. (8) Where the bed's grade at a vertex that turns
  is over what the bend bound leaves there, the bed's higher end is lowered (a pass from the end, one from the
  start), by no more than the river's depth there again: the surface stays and the water is deeper, a head still
  starts from nothing, and a line made from the bed keeps the bound's second part through the bends of a river that
  is not steep and tightly curved at once (one that is keeps the line's bend warning). The result counts what was
  lowered (rises of the given heights, low banks, beds deepened), the deepest cut and the fall.
- **A lake** (`BuildLake`) reads the natural ground a voxel apart along its closed spline (an open one is closed
  straight from its last point to its first), takes its level (`LevelMode`: the lowest ground along the outline less
  `LevelMargin`, so the drawn rim holds; or the actor's own height) and makes the footprint from the outline with the
  filter above: the cells inside whose ground lies under the level, grown by one cell (`CellSizeVoxels`, 4). So the
  footprint is the water and a cell of shore, as the plan's section 5.1 asks of a maker of footprints, and the sheet
  no wider: it carries the natural ground at its cells' corners and centres, so the sheet is cut to the shore (G229,
  above; not on a block world). The record's depth is the deepest cell read and a chunk; `MinCaveDepth` (8) is the body's. No ground
  moves. A lake with nothing under its level adds no body.
- **What they say** (`GetBodyWarnings`, logged as "Water body <actor>: ..."): what was done about the spline's bends
  (the terrain line's sentence); a spline at its own height that rises downstream or stands over a bank, with how
  many vertices and by how much; a river that ends on land; the limits the bed's line breaks (the cut and fill cap
  above all: a river that follows the terrain cuts through a rise), but for the narrow core and band a head and a
  dry end have on purpose; a lake with no water; an outline whose own ground lies under the level (the water ends in a wall
  there); ground under the level in the footprint's grown cells outside the outline (a rim narrower than a cell);
  an outline that is not a closed loop. A body is added whatever they say.
- **What they read.** The natural ground, as a terrain line does, so the same on every machine and whatever else
  registers: a road's cut and fill or a pad beside a river is not seen. And the bodies the chunk manager holds when
  the body is made: the lakes and the rivers before it in the order, and a source's (the generated ponds and
  brooks of a world that has them, below: the network is registered before any actor's component).

Tests: `Generation.RiverProfile.Rules` (made ground: a slope, a low bank, a rise of the ground, given heights that
rise or stand over the banks, a mouth, a head in a lake, the sea's floor), `.Bends` (the bed's grade through a curve
on a steep slope, against the engine's own bend check; the limit on how far a bed is deepened); `Core.WaterLevels.Lake` (an outline on a planet, the kept cells);
`Streaming.HandPlacedWater.Plane`, `.Island`, `.Planet`, `.Cubic` (a river down a course of the natural ground to
the sea and a lake round a hollow, as actors: the order, the profile's rules read back from the record and the
ground, then a streamed world whose voxels hold both bodies' water and whose sample is the lake's and the river's
with its flow), `.Rules` (a spline that climbs, an end on land, a head in a lake, a tributary, a lake over its
outline and one with no water, a river that begins play before the world, two worlds making the same river);
`Map.WaterBodies.HandPlaced.Plane`, `.Planet` (the map's pixels over both); and in the game module
`VoxelEngine.Water.HandPlaced.Plane`, `.Island`, `.Planet`, `.Cubic` (the pawn swims in the lake and is carried
down the river, following its surface down; an item floats in each).

**Ponds and brooks from the seed (the hydrology plan's H7 and H8, 2026-11-16; D145, D146, D151).** A world whose
configuration names a hydrology configuration (`UVoxelWorldConfiguration::HydrologyConfiguration`, a
`UVoxelHydrologyConfiguration` asset holding `FVoxelHydrologySettings`) has lakes and river reaches generated from its
seed and its natural ground, with no terrain change but the beds: springs run downhill, a run long and gentle enough
is a river with its bed, and a hollow one meets fills as a lake. In every world mode (`FVoxelHydrology::IsEnabled`):
the plane and the island since H7, a planet and a block world since H8 ("On a planet", "On a block world", below). A
world that names none has no generator, no source and no term in its fingerprint: it is what it was.

- **The generator** (`FVoxelHydrology`, VoxelGeneration: pure functions of the seed and a ground function,
  `FVoxelHydrologyGround`). The natural ground is read on a grid of cells (`CellVoxels`, 8), aligned to the world
  (`FVoxelHydrologyGrid`: a cell's place, its neighbours, a step's length, the lattice's squares).
  - *Springs.* A square of `SpringSpacingCells` cells holds one candidate, placed by a hash; it is a spring when it
    stands `MinSpringHeight` over the sea (`GetSpring`). The count of brooks goes with the square of the spacing, and
    the game layer places no POI on a body: 48 cells is the default (a square of 288 m on the demo), since a spring
    every 24 cells left 4 of 9 cities and 4 of 15 villages around the demo's start without a site.
  - *Descents.* A spring's water steps to the neighbour with the steepest fall, cell by cell. At a pit it takes the
    pit's lake and goes on from the lake's way out; it ends in the sea, in a lake with no outlet, or as no river when
    it is longer than `MaxRiverLength` (`TraceSpring`, a `FVoxelHydrologyTrace`). The way on from a cell is the cell's
    alone, whichever descent comes to it: inside a hollow it is the hollow's own way to its saddle (a breadth-first
    walk from the cell before the saddle), and from a saddle it is the steepest fall where that leads out of the
    hollow, else the cell the flood found beyond it. A descent that comes into a hollow over the hollow's own saddle
    is cut back to the saddle and goes on by the outlet, and so is one whose step from another lake's saddle lands in
    the hollow: two hollows that meet in one saddle cell at one level, the first's water spilling into the second
    (G231, fixed 2026-11-17: 65 cells with two ways on in the streamed world test's network before it, none after).
    A descent is a river when it ends in the sea or in a kept lake,
    is `MinRiverLength` long at least, and falls no more than `MaxMeanGrade` over its length.
  - *A pit's lake* (`MakeLake`, a `FVoxelHydrologyLake`): one flood from the pit, lowest cell first. While it climbs,
    the cells it has taken are the hollow under the level it has reached. When it takes a cell under that level it has
    passed a saddle and goes on over the ground beyond: if that ground runs away (it reaches the sea, falls further
    than a lake may be deep, or is wider than a lake may be) the saddle is the rim; if the flood climbs out of it
    again, it was one more hollow of the same lake. So two pits in one hollow give one lake, from either pit, and no
    lake needs another made first (the spike's rule needed the lakes below, and left rivers without an end). A hollow
    deeper than `MaxLakeDepth` holds a lake that deep with no outlet; one wider than `MaxLakeCells` or longer than
    `MaxLakeSpanCells` holds the largest hollow under the caps, with no outlet. Where a flood closes a lake depends
    on the pit it started from, so a closed lake is the one the flood from its own lowest cell finds (the flood goes
    again from there, up to four times while it finds a lower one): every pit of a capped hollow whose flood comes to
    that cell has the same lake, and two pits of one hollow give one lake or two that share no cell (G233, fixed
    2026-11-17; before it two pits of one wide hollow gave two lakes with their own levels, which overlapped).
  - *A lake's water* comes from a second flood on a grid of two voxels a cell, inside the hollow and one cell round
    it: the generator's cell (6 m on the demo) is coarser than a rim is wide, and water stands in every column of a
    footprint whose ground lies under the level. The fine flood's rim is the lowest ground every way out of the
    hollow's surroundings crosses (never over the hollow's own rim); the footprint is the cells it took under the
    level and one fine cell round them; the level is `LakeLevelMarginVoxels` under the rim and under every ground on
    the footprint's edge, read a voxel apart. Off a block world the footprint carries the natural ground at its
    cells' corners and centres, for the sheet to be cut to the shore (G229, "Lakes and river reaches drawn"). On a
    heightmap world the fine flood keeps the lake's cells in arrays over the box of the hollow's surroundings and reads
    the ground once a place: the shore's centres are the flood's cells and its corners the edge's points, a height taken
    again only where the place's coordinates are the same bits (`MakeFineBody`, G318, "What it costs"); a planet's fine
    grid lies on a tangent plane and its flood keeps hash maps. A lake
    is a body when its water is `MinLakeDepthVoxels` deep and covers
    `MinLakeArea`. A lake is found by any descent that comes to its pit, a river's or not. A hollow that descents reach
    at two pits is made once (G326): the network keeps a lake by its pit and the hollow it was made for by its lowest
    cell (`FVoxelHydrologyHollow`), and a second pit's lake takes the first's: the whole lake when a flood of its
    chain is to start at a cell a lake's last flood started at, its own lowest cell (the floods are the cell's and
    the ground's alone, so that flood would find that lake and end the chain), else the body alone once its own floods
    found the same hollow (`FVoxelHydrology::IsSameHollow`: the lowest cell, its ground, the rim, the closure and every
    cell; the body reads nothing else), the shape shared, not copied. Every lake is field for field the one its pit
    makes alone; in a build that works each out once (`voxel.Water.Hydrology.WarmUpOnce`) the hollow is claimed as a
    lake is by its pit, so two threads make its body once (`voxel.Water.Hydrology.LakeByHollow`, "What it costs").
  - *River systems* (`BuildSystem`, a `FVoxelHydrologySystem`): the rivers that end at one mouth form a tree, and a
    river reach is a chain of it between a spring, a join, a lake and the mouth. A reach's floor is as wide as the
    springs that drain through it (`HalfWidthVoxels`, wider by `HalfWidthGrowth` a doubling, to `MaxHalfWidthVoxels`).
    Each chain is shaped as a line (a vertex every two voxels, its corners spread until no vertex turns more than the
    bend bound allows, through its two ends, which stay), reads its ground, its banks and the bodies it meets as a
    hand-placed river does (`FVoxelRiverCourse`, shared with `UVoxelRiverComponent`) and takes the river profile
    (`MakeRiverProfile`). A chain that other chains end at starts at the lowest surface they arrive with, so the
    surface never rises from one reach to the next, and a chain that ends at a join lies a tuck under the reach it
    joins over its last bank's width. A reach comes to the lake it ends in at that lake's level (the profile's
    `MinSurface`, as for the sea). A system is whole or not at all: when a bed breaks the bend bound it is made again
    with its corners spread wider and its pools deeper (three tries), and when a bed would lie deeper than
    `MaxCutVoxels` or still breaks the bound, the system has no reach. The lakes stay.
  - *Any region finds the same bodies* (`BuildRegion`): a descent depends on the ground within the longest river's
    length of its spring, a lake on its pit, a system on the springs within that length of its mouth; a region works
    out the springs within twice that length of itself. Ids come from cells: a reach's from its chain's first cell, a
    lake's from its lowest cell and its size, a bed's line id from the chain's first cell, over every road's and
    trail's between POIs and under a hand-placed line's of order 0.
- **On a planet** (H8). A region is a cap (`FVoxelConditioningRegion::OfCap`), a place a unit direction, a height an
  altitude over the datum (the ground is the planet's own altitude function, read along the radial), and a body's
  level the datum radius more.
  - *The grid* is a cube sphere's (`FVoxelCubeSphereGrid`): as many cells along a face's edge as bring a cell nearest
    to `CellVoxels` voxels at a face's middle, in whole lattice squares, so a square's cells lie on one face. A cell is
    an atlas coordinate and its place its middle's direction. Its neighbours are the cells it shares a side or a
    corner with on the sphere, found by index across a face's edge (`FVoxelCubeSphereGrid::GetAdjacentCell`: two
    faces' cells meet edge to edge along the edge they share): eight of them, seven for the three cells round each of
    the cube's corners, and the same relation from both sides. A step is as long as the arc between the two cells'
    middles, and the steepest fall is by that length (a cube sphere's cells are not all one size). So a descent, a
    flood and a river are the same cells whichever face's region asks, which is what the plan asked of H8 first.
    `Neighbour`, the step along a face's own plane, lands within rounding of a cell's border near a cube's corner
    and is not used.
  - *A lake's width* is measured east and north of its pit on the plane tangent there, in cells' widths. *A lake's
    water* is worked out on the plane tangent at the hollow's lowest cell, the plane its footprint lies in
    (`FVoxelWaterLake::MakeOnSphere`): a fine cell belongs to the generator's cell its direction lies in.
  - *A river system's chains* are shaped on the datum sphere (each sampled and spread point brought back to it), the
    banks are read across the line on the tangent plane (`FVoxelRiverCourse::ReadBanks` with the vertices' ups), and
    a reach and its bed are a planet's: directions, the bed's targets altitudes, the reach's levels distances from
    the centre. A bed's line id counts an atlas coordinate from 0.
- **On a block world** (H8; `FVoxelHydrologyGround::bBlocks`: cubic meshing on a heightmap). The descents and the
  hollows read the natural height, as on a smooth world: block tops are the same height over whole terraces, and a
  descent over them would find a pit at every step.
  - *A lake's water is whole blocks.* The fine flood runs on the block columns (a fine cell is a column, read at
    its lower corner as the generators read it) and on their block tops (`FVoxelBlockSurface::BlockTopForHeight`), so
    the rim holds at its own block's height with no margin: the water's top is the lowest block top on the way out,
    and no higher than the lowest column beside the footprint. The body's level lies a tenth of a voxel under that
    top, inside the layer whose blocks are the water's top ones (a level on a layer's boundary would flag the layer
    over it: the fill takes the layer a level lies in), and the sheet is drawn there.
  - *A bed steps a block a column at most* (D151), as a road's line does: the river profile holds the bed's grade to
    `FVoxelHydrology::GetBlockBedGrade` (`FRiverProfileParams::MaxBedGrade`: a segment steeper than that has its
    higher end lowered, with no limit of its own; the surface stays, the water there is deeper, and the cut's cap
    judges the result), and the engine's own check of a line on a block world (`FVoxelConditioningLineLimits::bBlockWorld`)
    refuses a system whose bed still breaks it.
- **The network** (`FVoxelHydrologyNetwork`, VoxelStreaming) keeps what is worked out: a descent by its spring's
  square, a lake by its pit and its hollow by its lowest cell, a system by its mouth, and by tile (`TileCells` cells)
  the bodies and beds that reach it.
  It is the world's source of generated bodies (`IVoxelWaterBodySource`) and of their beds (`IVoxelTerrainConditioner`,
  lines only), made by the chunk manager in `Initialize` and registered before `OnInitialized` fires, so a hand-placed
  river meets a generated lake and the game's POI layer reads the generated bodies. A complete gather works a missing
  tile out then and there (counted: `SyncTiles` on the game thread once the world streams); a gather for a reader that
  takes what is at hand queues it for the worker and the tile is announced when it arrives with a body
  (`UpdateHydrology`: the far field and the map draw again there); a gather over more tiles than a reader of the voxels
  asks for gets what is kept. The chunk manager warms the tiles within `WarmUpViewDistances` view distances of where
  the world will first stream before it returns from `Initialize`, in parallel, and has the worker keep that disc and
  the wider one of `FarViewDistances` worked out around the viewers. `HoldsWaterBodies` says whether a region's tiles
  are kept: the game layer asks it before it places for a reader that takes what is at hand. What such a reader is
  still waiting for past that disc the game layer asks for by region (`RequestRegion`, G232: its roads and pads far
  from the viewers): the worker walks the region's tiles itself, so the asking thread does nothing more, and queues
  those that are not kept, the nearest to a place first, up to a limit per ask. `GetLoad` gives the cache's size and
  what is queued without walking the cache (`GetStats` walks every tile), so the asker can wait for an idle worker.
  A reader about to test many small places it knows ahead has their tiles worked out together
  (`IVoxelWaterBodySource::PrepareWaterBodies`, G297: the POI layer's road warm-up at a world's start, for the boxes
  its blocks' sites will ask for): every region's missing tiles, each once, in one parallel build, the springs'
  descents in batches small enough to spread over every worker (a build waits for its slowest batch, and a few dozen
  tiles in batches of 16 squares left most workers idle). On VoxelDemo's start the 88 tiles the sites need cost 1.8 s
  worked out a site's gather at a time on the game thread, about 0.6 s so, and 0.33 to 0.35 s since G318 (the slowest
  single descent 0.38 s then, 0.09 to 0.10 s now).
  The default for another source is a complete gather over each region in turn. Regions on a planet are not taken.
  Such a build is a build that waits, as the start's warm-up is, and works the same way (below, "What it costs").
  On a planet (H8) a tile is a cell of a cube sphere grid of its own, about `TileCells` cells wide, and its region
  the cap round it; the gathers, the warm-up, the announcements and `HoldsWaterBodiesOnSphere` take caps. What costs
  nothing on a plane (the tiles of a box are a rectangle) is a flood through the tiles' neighbours there, so three
  things keep a planet of any size cheap: a cap wider than a gather's limit is given up by its area, before any tile
  is looked at; a warm-up that does not wait hands its disc to the worker, which goes through its tiles; and a cap
  inside a disc a warm-up has gone through whole is held without a look at its tiles (else tile by tile, as far as
  the first that is not kept). A reader of the levels' range over a wide cap at every update (the LOD window's near
  disk: `GetPlanetNearLayersCeiling`) gets it from each kept tile's own range, with no body listed
  (`IVoxelWaterBodySource::GetLevelRangeAtHandOnSphere`, through `UVoxelChunkManager::GetWaterRange`), and keeps it
  for the viewer's cell of the slab grid: listing and sorting the thousands of bodies of a 50 km planet's near disk
  several times a frame held a frame for seconds.
- **Drawing.** A generated body is drawn as any body is, by a mesh of its own (H3), but only near the viewer: a lake
  within `LakeDrawDistance` (6 km) and a river reach within `ReachDrawDistance` (2.5 km), and neither further than the
  far field draws the ground. A world that generates hydrology has thousands of bodies inside the far field's 20 km,
  most of them brooks under a pixel wide there, and a mesh each for all of them cost the demo 14 to 20 ms every time
  the meshes were made again; the bodies within the two distances cost 1 to 2.4 ms. The meshes are made again when
  tiles arrive with bodies, no more often than every 30 frames. Past its distance a lake is the far field's ground
  with no water on it, and a brook its bed. A river or a lake placed by hand in such a world is drawn as far as in
  any world.
- **The fingerprint.** `FVoxelWorldModeFactory::MakeFingerprint` ends with `Hydrology=<version>:<hash of the settings
  that decide the bodies>` in a world that generates hydrology (`FVoxelHydrology::Version`, 2 since G231 and G233;
  `FVoxelHydrologySettings::GetGenerationHash`), so its saves made without it, or with other settings, are refused.
  The generation version does not move: a world that names no hydrology configuration generates what it did.
- **What it costs.** On the demo at the default lattice a tile (0.15 km2) takes about 0.3 ms of one core to work
  out (the descents, the floods, the systems' profiles), four times that at a spring every 24 cells; the bodies of a
  region depend on the ground 1.6 km round it at the default longest river. A world's start works out the tiles
  round it (32 on the demo, the chunk manager's warm-up) and, for the game layer's placement, those within 11 km
  (2,644, the POI layer's), each in one build that waits, before the roads' warm-up, which reads the bodies of its
  searches' boxes (prepared regions, above). A build that waits traces the springs' descents first, 16 lattice
  squares a batch on the task workers, each batch keeping the ground heights it reads, then works out each tile's
  region, which builds the river systems of the mouths near it; it returns when the last of either is done.
  *The start's build (G312).* Until G312 every thread that missed a lake, a river system or a valley river piece
  worked it out and the first stored was kept: the demo's start built its 408 river systems 728 to 769 times (8.2 to
  11.0 s of the threads in its tiles' pass), and every tile looked its few hundred descents up under the network's
  one lock (a block world's 2,644 tiles spent 2.9 s of the threads in those lookups, an island's 3.0 s). Now a build
  that waits works each lake, system and valley river piece out once (the first thread that misses one claims it and
  the others that want it wait for its store; working one out reads nothing kept, so no thread waits while it holds
  a claim; `voxel.Water.Hydrology.WarmUpOnce`), and its tiles read the descents it traced from a copy taken when the
  descents are done, without the lock (`WarmUpTilesUnlocked`, `FTracedCache`). Each record is a pure function of its
  key and the first stored was always the one kept, so the network is the same, field for field
  (`voxel.Water.Hydrology.Digest`; `Streaming.Hydrology.BuildOnce`: a plane, a plane with valleys and a planet warmed
  eleven ways, from 16 a batch on every thread to a square a batch and one thread). With both switches at 0 and 1 by
  turns in one editor (`Scripts/qa/warmup_ab.py`, fresh worlds): the demo's warm-up 1,275 to 1,451 ms against 1,117 to
  1,153 (its tiles' pass 450 to 555 against 235 to 248), the pawn standing 2.87 s against 2.60 (medians of five); the
  review block world's 420 to 460 against 287 to 295, standing 1.26 s against 1.09; the review island's 175 to 181
  against 19; the review planet's 100 to 105 against 80 to 81 (its first build 89 to 93 against 80 to 89; standing 1.25 s against 1.21). What was left was the descents': on the demo
  0.8 to 0.9 s, 12.7 to 14.6 s of the threads, of which each lake's second flood on the fine grid (`MakeLakeBody`, a
  ground height every two voxels) was 10.7 s, and the slowest single descent 0.3 to 0.45 s (G318, below). Smaller batches do
  not help: 4 squares a batch cost 13 % more of the threads and were slower, and spreading them
  (`voxel.Water.Hydrology.WarmUpBatchSquares 0`, as prepared regions are) leaves the demo's 2,644 tiles at 16 a batch
  and gave its small first build nothing (its time is one descent's chain of lakes). A dedicated server process
  threads no `ParallelFor` (`FApp::ShouldUseThreadingForPerformance`: its task workers stay idle), so it runs its
  builds that wait on 4 threads of the build's own beside its game thread, made for the build and ended with it
  (`voxel.Water.Hydrology.WarmUpServerThreads`, 4 since D203; read only in a dedicated server process: PIE, a listen
  server, a `-game` client and the headless suite build on the task workers whatever it says). The demo's server
  process (`Scripts/qa/server_process.py`, the default and 0 alternated): its four builds that wait 2.63 to 2.71 s of
  its start (the warm-up 1.58 to 1.64 s) for 11.0 to 11.3 s of the threads, against 8.37 to 8.45 s (5.66 to 5.73 s)
  on its game thread alone; its map loaded in 3.47 to 3.57 s against 9.21 to 9.34, so its first player joins 5.7 to
  5.8 s sooner; the process holds about 40 threads before the build and after it, 4 more while it runs; the same digests
  of every build and the same survey on the server and its client. 0 gives the serial build back and a deployment
  sets its own number, both on the server's command line
  (`-ini:Engine:[ConsoleVariables]:voxel.Water.Hydrology.WarmUpServerThreads=<n>`; 16 threads 2.13 s for 23.2 to
  23.6 s of the threads, worth it only on a machine that hosts one server).
  *A lake's second flood (G318).* The demo's start warm-up made 980 lakes, 408 of them deep and wide enough on the
  generator's grid for the fine flood (192 kept as bodies, the others dropped after it), and the fine floods were 10.4
  to 11.7 s of the descents' 12.5 to 13.9 s of the threads; the floods on the generator's grid 0.9 s. Counted inside
  them (`voxel.Water.Hydrology.LakeBench`, below): 85 % ground reads, 5.6 million of them (2.3 million the flood's, 0.4
  million the edge's, 2.9 million the shore's), each 1.5 µs on the warm-up's 18 workers against 0.4 µs on one thread
  alone; the rest the flood's hash maps and the footprint's set. Two causes, two changes, neither changing a body. (1)
  Every ground read of a world with valleys looks up the valleys' reach of its tile (`FVoxelValleyNetwork::ApplyToHeight`),
  under one read lock and with a reference counted on the shared reach: alone the carve is 0.05 µs a read, with 18
  workers reading 2.3 µs, the lock's and the count's cache line passed from core to core. A thread now keeps the tile
  it read last and reads it again with neither (`voxel.World.Valleys.ReachPerThread`; `WORLD_MODES.md`, "Valleys"):
  0.03 µs with every worker reading, a whole ground read 0.45 µs against 0.9, the same heights to the bit. It speeds
  every reader of the ground on the workers, the tiles' river systems too. (2) On a heightmap world the fine flood keeps
  its cells in arrays and reads each place once (`voxel.Water.Hydrology.LakeFineGrid`; above, "A lake's water"): the
  shore's reads 1.4 million against 2.9, the edge's 0.25 against 0.38, no cell out of its box; a lake holds 9 bytes a
  cell of its box while it is made (12,900 cells, 116 KB, a lake of the demo's start on average; the largest of a played demo world's 3,138 lakes 249,000 cells, 2.2 MB), nothing
  after. With both switches at 0 and 1 by turns in one editor (`Scripts/qa/warmup_ab.py`, fresh worlds, four starts a
  side): the warm-up 1,031 to 1,131 ms against 439 to 470, its descents 807 to 898 ms against 301 to 322 (12.5 to 13.9
  s of the threads against 4.3 to 4.5; the fine floods 10.4 to 11.7 s against 3.0 to 3.1, the slowest single descent
  368 to 397 ms against 90 to 99), its tiles' pass 224 to 246 ms against 136 to 148 (3.9 to 4.3 s of the threads
  against 2.3 to 2.5), the road warm-up's second round of prepared regions 478 to 500 ms against 225 to 240 (its
  slowest descent 233 to 251 ms against 93 to 101), the roads' warm-up 748 to 783 ms against 410 to 432, and the pawn
  standing 2.56 s against 1.44 (medians; the PIE start 2.28 s against 1.17). The editor's first start, not counted, stood
  at 11.2 s on the old path and 9.9 s on the new, its warm-up 1,158 ms against 444. A dedicated server process (`Scripts/qa/server_process.py`, the sides alternated, alone and with a client): its four
  builds that wait 1.59 to 1.60 s of its start against 2.71 to 2.75 (the warm-up 967 to 971 ms against 1,633 to 1,655,
  3.1 s of the threads against 5.9 to 6.0), its map loaded in 2.35 to 2.36 s against 3.46 to 3.51. The same
  network either way: every build's digest at each switch's value, the surveys `AFC8A5F5`, `42F283BE` and `F7C71A2F`,
  and every lake of the network made again on both paths compared field for field (`LakeBench compare`: VoxelDemo's
  3,138, the review block world's 1,446, the review planet's 99; `Generation.Hydrology.FineGridBodies`
  over a plane, a plane with valleys, an island, a block world and a planet, three seeds each).
  `FVoxelHydrology::Version` stays 2. What is left in the descents is the ground the fine flood must read, 2.3 million
  places on the demo's start (1.3 s of the threads).
  *A hollow reached at two pits (G326).* Lakes were kept by pit alone, so a hollow that descents reach at two pits was
  made twice, both floods, the same body both times. A played demo world's network (3,355 lakes, made again by
  `LakeBench` with the old path's network) held 63 such repeats, their bodies 1,531 ms of the fine floods' 13,041 ms
  on the workers (12 %, as G318 counted on a smaller one, 43 of 2,332); their floods on the generator's grid 12 ms of
  2,932. Where a repeat is known: one before any flood (its pit is the cell a lake's last flood started at), three after
  their first flood (a closed lake's chain comes to such a cell), 59 only after their own floods (an open lake's flood
  from another pit counts other cells: the body alone is the same), so what there is to save is the body. Now the
  second pit takes the first's (above, "A lake's water"; `voxel.Water.Hydrology.LakeByHollow`, 0 the old path, read at
  each lake). On the demo's start the warm-up's 980 lakes hold 15 repeats (408 fine floods become 395, the bodies 2.8
  s of the threads against 3.0 to 3.1) and the smaller builds' batches lose the body their two pits made one after the
  other: alternated in one editor on fresh worlds (`Scripts/qa/warmup_ab.py`, four starts a side), the first warm-up
  99 to 103 ms against 128 to 130, the road warm-up's second round of prepared regions 150 to 160 ms against 228 to
  239 (its slowest batch 98 to 107 against 179 to 190), the roads' warm-up 305 to 317 ms against 411 to 422 and the
  pawn standing 1.29 to 1.31 s against 1.44 to 1.46; the big warm-up 441 to 445 ms against 442 to 455, inside its
  spread. The repeats' shapes (14.9 MB on a played demo world) are shared, not copied. The same lakes: every lake of
  the networks played on the demo, the review block world and the review planet field for field with the one its pit
  makes alone (`LakeBench`, 4,289, 1,882 and 99), the surveys `AFC8A5F5`, `42F283BE` and `F7C71A2F`,
  `Generation.Hydrology.HollowFromAlone` and `Streaming.Hydrology.HollowNetwork`; `Streaming.Hydrology.HollowThreads`
  asks for a hollow's two pits from two threads at once. The review block world's start has no repeat, its played
  network 7 (78 ms); the review planet none. `FVoxelHydrology::Version` stays 2.
  Each build that waits logs how its time divided
  ("Hydrology: a build that waited": the descents, the slowest batch and descent, the tiles, the systems built, what
  was worked out again, the waits) and what its lakes cost ("... its lakes": the floods, the fine floods and their ground
  reads, outside shipping builds), and `voxel.Water.Hydrology.BuildDigest 1` adds the digests of its tiles and of the
  cache; `voxel.Water.Hydrology.LakeBench` makes every lake a network keeps again from its pit (`compare`: both fine
  floods, each field for field with the network's; `probe`: what one ground read costs alone and with every worker
  reading; with each run, the lakes a network that keeps them by their hollow takes from one made before, checked
  field for field; `Scripts/qa/lake_bench.py`). `voxel.Water.Stats` reports the network (tiles, springs, rivers, systems, lakes, who worked the tiles
  out, what was worked out twice); `voxel.Water.Hydrology.Survey` works a window out, reads every river reach back against the plan's rules and
  logs a digest two machines compare; `voxel.Water.Hydrology.TraceSync 1` logs who had a tile worked out on the game
  thread.

Tests: `Generation.Hydrology.Lakes` (made ground: a hollow on a slope, two pits in one hollow, a hollow that spills
into a lower one, the depth, width and span caps, a dip too shallow; no column of water against a footprint's edge),
`.Regions` (rolling ground with a sea: two regions that overlap, a region round both and a run with a cache another
region filled give each body with the same record; every river reach against the rules; a cap no bed keeps refuses
every system whole), `.Fingerprint`, `.EdgeOverGround` (the survey's edge rule on four made cases); `Streaming.Hydrology.Network` (the gathers by need, the worker, the
announcements, the warm-up, the counters), `.BuildOnce` (G312: a build that waits makes the same network whatever its
batching, its threads and its switches, on a plane, a plane with valleys and a planet, and prepared regions the same;
once-only works nothing out twice), `.World` (a streamed plane: the network there at the registration, a
generated lake's and a river reach's voxels flagged and sampled, no tile worked out on the game thread along a walk);
in the POI layer `POI.WaterBodies.Source`. For H8: `Core.CubeSphere.AdjacentCells` (every cell's neighbour has the cell
among its own, eight of them but seven round a cube's corner; the cap gather against a count of all cells);
`Generation.Hydrology.Planet` (a made planet: a hollow on a face's edge and one at a cube's corner each one lake with
no column of water against its footprint's edge; two caps that overlap across the edge, a cap round both and a run
with a cache give each body with the same record; the rules, with river reaches that run across the edge),
`.Blocks` (a block lake's water whole blocks and watertight in blocks; over ground with a cliff no bed steeper than
a block a column, beds lowered for it); `Streaming.Hydrology.Planet`, `.Cubic` (a streamed planet and a streamed
block world: a generated lake's and a river reach's voxels flagged and sampled, a gather over a cap, no tile worked
out on the game thread along a walk). The gate in a play world is `Scripts/qa/hydrology_gate.py`.

**Valley rivers (the valleys plan's V3, 2026-11-22; D179).** A world with valleys (`WORLD_MODES.md`, "Valleys") and
hydrology has a river on the floor of every valley, which the brooks run into. A traced river is one system a mouth,
whole or not at all; a valley has no length bound, so its river is made a link at a time.

- **A piece a link** (`FVoxelHydrology::BuildValleyRiver`, `VoxelHydrologyValleys.cpp`; a system with
  `bValleyRiver`, its mouth the link's cell, one reach). The link's curve from the network (`FVoxelValleySegment`s,
  upper node to lower; a head's from half the link on, where its floor is whole) is cut back at both ends to a
  straight chord into its node, rounded to a radius the winding fits inside, wound across the floor (the room is
  `RiverWinding` of the floor's half width less the river's and the bank, `RiverHalfWaves` half waves, nothing at the
  two nodes), and rounded again to the bend bound's turn (`FVoxelConditioningLineShape::RoundCorners`). A node's
  corner is split between the piece in and the piece out and rounding keeps a line's ends, hence the chords; the
  footprint and the bed are round at the node and cover the corner's outside. Where the winding still folds on a
  tight bend and the course breaks the bound, the piece winds over half the room, a quarter, then none: no piece is
  refused, a valley is never dry. The width is the segment's river half width (by drainage, the network's).
- **Its surface** is the floor or the ground there, whichever is lower, less `SurfaceBelowGroundVoxels`, held from
  falling under a tuck under the sea, and never rising: from its upper node's level to its lower node's, so the
  pieces meet at each node at one place and one level, and a piece into a coast ends a tuck under the sea. A node's
  level is the same whichever piece asks: its own floor or ground (whichever is lower) less the margin, and no
  higher than the level of any valley link into it, so it never stands over a node upstream (since V4: taken from the
  node's own ground alone, a node a neighbouring valley's drowned mouth had cut low left a piece of the demo 1.7 m
  under the next). A head starts at its own first place and no lower than the node it runs to. A coast's
  floor lies `MinFloorHeight` under the sea, so a valley comes down to a drowned mouth (a flat at the sea's very level
  is neither sea nor land, and a river reaching it would end on land), and a piece into a coast keeps only the
  `BodyVertices` past the shore that a brook keeps inside the body it ends in (and ends at the last of them still under
  the sea, where the seabed rises over the water again past the shore); a head with no more than two places on land is
  no river (a valley of one link at a coast, its head half way along where the ground is already under the sea:
  refused as "a valley river that starts in the sea"). A piece that another comes into is kept however short, at the
  sea's level from its start, and the piece into it ends at that level (G268: refused, it left the piece above ending
  on land; kept at its node's level, it dropped to the sea over the sea's own water). A head
  starts from nothing over `HeadLength`. The bed is the surface less the depth, lowered through the bends as a
  brook's (rule 8, `FVoxelConditioningLineShape::HoldBedThroughBends`, shared with `MakeRiverProfile`), a lower-only
  line with the brooks' band and cave depth. The reach's id is `MakeValleyReachId` (the seed and the link), its bed
  line's `MakeValleyBedLineId`, apart from the brooks'.
- **The brooks.** A descent that comes into a valley river's water ends there (`EVoxelHydrologyEnd::ValleyRiver`):
  the river is made as one that ends in the sea, its reaches meeting the valley river's pieces near its mouth as
  water. `TraceSpring` gathers the pieces within the longest river of the spring. A descent that comes onto a valley's
  floor (within a segment's `FloorHalfWidth` of its centre curve: `FVoxelValleyNetwork::FindFloorAt`, the point query's
  buckets) ends at that floor's piece too, led straight across the floor to its water a cell at a time, each step to
  the neighbour nearest the piece's nearest vertex from the cell it leaves, so the way on from a floor cell is that
  cell's alone and two descents never disagree there; a walk that comes back to a cell the descent has been on (a
  hollow's saddle on a flat floor, or the river's water a little past its floor where its course runs straight into
  a node) ends the descent at that cell's first visit (G267, G268: on a floor level across the steepest way on ran
  down the valley beside the river for up to a kilometre, and on floors dead flat at `MinFloorHeight` over the sea a
  descent wandered and turned back on itself, its system refused). A brook ending in water whose level falls along the
  chain's tail in it, as a valley river's does downstream, is bounded under by the tail's highest level less the tuck,
  where the reach enters it, not by the level at the tail's last point further down (G268). A cell is the sea's when
  its ground lies strictly under the sea's level, as the sea covers it (`FVoxelHydrologyHeights::IsSea`; G268: a
  valley floor falling through the sea's level put a cell's float altitude at the level itself).
- **The network** keeps the pieces by link (`IVoxelHydrologyCache::FindValleyRiver` / `StoreValleyRiver`) beside
  the systems; a region (`FVoxelHydrology::GatherValleyRivers`, `BuildRegion`) holds the pieces of the links whose
  segments reach it. A piece depends on its link alone, so any region, tiling or cache gives it the same record.
- **Drawn** out to `ValleyRiverDrawDistance` (6 km; `FVoxelWaterBody::DrawDistance`, which a body's source may set
  and the chunk manager's body meshes read before the kind's distance), a brook's 2.5 km being too short for a river
  seen from the hills.
- **On a planet** (the valleys plan's V5) a piece is worked on the datum sphere: the network's points lie on it (its
  centre's frame), every point of the course is brought back onto it after each sampling, rounding and winding (a mean
  of points on a sphere lies under it, as a brook's chain is shaped), the winding runs across the course on the plane
  tangent at each point (up x along), the vertices are directions and the levels the altitude plus the datum radius,
  the bed a planet line (`bRadial`) whose check reads a segment's sag. A node's neighbours are the lattice's on the
  sphere (`FVoxelValleyNetwork::GetNeighbour`), so a node's level is the same from both sides of a face's edge. A
  region is a cap (`GatherValleyRivers` takes the conditioning's region, a box or a cap; a cap's links by the chord
  round its middle), and a descent ends in a piece's water by `SampleOnSphere`.
- **On a block world** a piece's bed steps a block a column at most, as a brook's does: after the bends a segment
  steeper than `GetBlockBedGrade` has its higher end lowered, from the end up and from the start down; the course and
  the surface are the smooth world's, and the bed's check is the block world's (`bBlockWorld`).
- **The fingerprint** is the valleys' term (`FVoxelValleyNetwork::Version` 2 since V3, 3 since G268's fix: the same
  settings make other bodies); a world with no valleys makes the bodies it did.

Tests: `Generation.Hydrology.ValleyRivers.Pieces` (made hills falling to a sea, the network carved: every valley link
has its piece or would start in the sea, no surface rises, a piece meets the piece below at the node and never under it, a head starts from
nothing, a piece into a coast ends a tuck under the sea, the course keeps to its valley's floor, no bed breaks a
line's limits, every head leads to the sea), `.Regions` (two regions that overlap and a run with a cache give each
valley river the same id and vertices), `.Brooks` (descents end in a valley river, and every brook's end lies in
water at its level, less at most the tuck, as does every valley river's round three mouths); in the game module
`VoxelEngine.Valleys.Demo` reads the same rules on VoxelDemo's own valleys within 4 km of its spawn (the joints
there are what the made hills did not have). On a made planet (`.Planet`): every valley link but those that start in
the sea has its piece, its vertices directions, no surface rising, the pieces meeting at the nodes (across a face's
edge too) and never under one another, heads from nothing, mouths a tuck under the sea, no bed note; two caps that
overlap give the pieces they share the same. On a block world (`.Blocks`): no bed steps more than a block a column, the
engine's check finds nothing, and the pieces are the smooth world's but for a bed lowered. The survey (`voxel.Water.Hydrology.Survey`) counts the pieces and reads
them back against the same rules as any reach; `hydrology_gate.py --valleys [--swim=river]` plays a world with
valleys given in memory, and VoxelDemo has them since V4.

**Brooks at a ravine (the terrain variety plan's T4c, 2026-12-13 to 12-14; D238).** On a world with ravines
(`WORLD_MODES.md`, "Ravines") a brook that meets one runs down its floor, as water would; a world without ravines makes
the brooks it did, to the bit.

- **The descent** (`TraceSpring`). A descent that comes to a cell on a ravine (`FVoxelValleyNetwork::FindRavineAt` at
  the cell's place) that it has not followed yet follows the ravine's line to its lower end: from the cell it came to,
  to the ravine's cell at or past that cell's arc (`VoxelHydrologyRavines::FindRavineEntry`), then cell by cell down
  the line (`FRavineCells`, `MakeRavineCells`: the cells the centre line passes, sampled a quarter cell apart, each a
  neighbour of the one before, a cell the line comes back to ending the loop there, so the way on from a cell is the
  cell's alone whichever descent comes to it), its length the line's. It ends on the way where any descent ends (the
  sea, a valley river, the longest river, a cell it has been on); else it goes on from the ravine's last cell by the
  usual rules. Where a lower ravine lies across the line, the run ends at the cell before and the descent comes onto
  that ravine there, as onto any; a ravine is never followed twice. The trace keeps each cell's ravine and arc
  (`FVoxelHydrologyTrace::RavineOf`, `RavineArc`, and the ravines followed, `Ravines`).
- **The reach's line** (`VoxelHydrologyRavines::MakeChainLine`). A chain's cells off a ravine are rounded as any
  chain's; a run of two cells or more on one ravine's line is laid on that line, the ravine's centre line
  (`FVoxelValleyNetwork::GetRavineLine`), from its first cell's arc to its last's (on to the ravine's end when the
  chain goes on past it). It is reached from the rounded line before it by a stretch (`MakeStretch`): straight down
  the wall from the rim to the wall's foot, a straight lead over the floor of up to two spacings, a circular arc onto
  the centre line's direction (of the bend bound's radius over 0.95, `GetStretchRadius`, or a wider one from
  `StretchRadiusLadder` on a floor that falls steeply, taken only with a lead of a spacing at least), and an ease of
  the offset left onto the line (`GetEaseLength`). A spring on a ravine starts on the line itself. Leaving a run, the
  line goes on in the run's last direction for a lead (`ExitLead`), and the places after it are rounded holding that
  direction, so the turn off the run is made past its end. A chain that joins another on a ravine comes over the rim,
  runs straight down the wall and ends in the joined reach's water.
- **The attempts.** A system is made up to three times (`BuildSystem`), the rounding's corner and the exit's lead one,
  two and four cells: on the first, every stretch comes down the wall square to the centre line; on the others on the
  approach's own heading. A stretch refused, or a run after which the places cannot be rounded holding its heading, is
  laid on the last attempt as the run's rounded cells instead, once per run ("unlined": `FVoxelHydrologyRavineRun`,
  the system's `NumRavineRuns` and `NumRavineRunsUnlined`); on the others the attempt fails and the next is taken.
- **The profile and the banks.** Each vertex carries its zone (`FVoxelConditioningLineShape::ERiverProfileZone`: Open
  off a ravine, Wall between the floor's half width and the outer half width, Floor on the floor;
  `FRiverProfileParams::Zones`). A river that follows the ground averages the ground at a vertex over the vertices of
  its own zone alone, and not at all at a Wall vertex, so neither the rim nor the floor pulls the surface across the
  wall. The banks are read by zone (`FVoxelRiverCourse::ReadBanks`, its zoned form, `ERavineBankRules::Mended`): on
  the floor across the whole footprint, as on any reach; off a ravine with a bank sample that lies on one left out, so
  a ravine beside a brook is not its low bank, except at the vertex directly next to a Wall vertex (the rim, where the
  line goes over the edge), which reads them; on a wall across the core alone, and the water there is the core's
  width, not the core and the bank. So the water falls down the wall as a sheet and runs on the floor at its depth. A
  stretch comes down the wall square to the centre line or on its approach's heading, not on the wall's fall line, so
  the face falls away across the footprint; with the bank read over the water's width the surface lies its margin
  under the lower side's ground at the water's edge, rather than the sheet standing proud of the rock at its downhill
  edge (G390; until the plan's T6c a Wall vertex read no bank, its bank its own ground, and the rim left the ravine
  out). The bed's line is unchanged: its core and its bank falloff.
- **The tiers and the fall-back (G390).** The mended read lowers a surface on a wall, and a bed under it may then be
  cut past the cap; the rim's read may bend a bed past the bend bound. So the rules come in three tiers, tried in
  order (`FVoxelRiverCourse::ERavineBankRules`): `Mended` (the wall and the rim, above), `WallsOnly` (the wall mended,
  the rim leaving the ravine out as every other Open vertex does), and `Version2`, the rules of `RavineVersion` 2 (a
  Wall vertex's bank its own ground, its water the full width, the rim leaving the ravine out). A chain whose profile
  cuts past the cap is made again with each later tier and kept with the first that passes. The level a chain hands
  down is its first profile's, kept after that profile's own fall-back; a chain that ends at a join is made again to the
  level of the reach it joins and may fall back only then, so its reach records the later tier while the level it
  handed down came from the earlier tier's first profile (the reach below still starts at the lowest level that
  arrives, and this reach is made to that level). A system a tier does not make on an attempt, for the cap or any other fault, is
  made again on that attempt, whole, from the next tier, every chain on a ravine starting there; the last is version
  2's. So every system version 2 kept is kept: on each attempt the system is made, or made as version 2 made it. A
  reach records the tier it was made with and its chain's zones (`FVoxelHydrologyReach::BankRules`, `::Zones`), a
  system the tier it was made from (`FVoxelHydrologySystem::BankRules`); the survey gives the tier per reach and per
  edge point and the counts per tier. A fall-back logs a line naming the system's mouth, the chain's first cell and
  the tiers (`LogVoxelGeneration`). Off the ravines (no zones) nothing of this runs, and a world without ravines does
  not move by a bit.
- **What is left (G390's residue).** The zones are the chain's (`MakeChainLine`), by its distance from the ravine's
  centre line; where a vertex lies on the wall by place (`FVoxelValleyNetwork::FindRavineAt`) but its chain does not
  call it Wall (at the wall's foot, where the line comes onto the floor), its water keeps the full width and its edge
  can stand proud of the wall: on the test fixture (`Ravines.Reaches`, three seeds) 20 such vertices on the
  reaches of a mended tier, the worst edge 1342.5 uu over the ground (the rim vertex of a reach made with the walls
  alone, Open by its chain and on the wall by place), both under the test's ceilings. A reach that fell back to `WallsOnly` keeps a proud
  rim vertex, one to `Version2` the sheet of version 2. On the fixture 674 kept reaches on a ravine are made with the
  mended tier, 33 with the walls alone (8 systems made whole from that tier) and 7 with version 2's (no system made
  whole from it). The candidate's survey (`T6_Regions`, centre (-1, -20)) lists its steep points with their tier and
  zones: in its 2 and 8 km windows one, the rim vertex of the brook whose system fell back to the walls alone (194.1
  uu, reach 4080311269); in its 16 km window that one and an Open vertex of a mended reach, off the ravine by place and
  by its chain and next to no Wall vertex (365.1 uu, reach 3676797009, vertex 30), out of the rules' reach.
- **The steep mark.** A reach with a vertex on a wall is made with the mark (`FVoxelWaterReach::Make`'s
  `bInSteepMarked`), and its stretches steeper than `SteepSlope` read as `bSteep` in a sample (above): the sheet down
  the wall is no water to the swimmer, the current or a floating item. A swimmer carried down a ravine brook stops
  swimming at the lip and stands there on the bed, and walks off under its input; an item over the sheet rests on the
  rock. A valley river, a hand-placed river and every brook off a ravine never carry the mark, so a hand-placed river
  on a world without ravines behaves as before whatever its fall.
- **Block worlds and planets.** Smooth heightmap worlds alone: a planet has no ravines, and a block world's descents
  never follow one, so its brooks over its ravines are made as before T4c.
- **The survey** (`voxel.Water.Hydrology.Survey`) adds, on a world with ravines, the descents that came onto one, by
  where each run came onto its line (at the ravine's head, from the side, at its mouth) and how it ended (at the
  ravine's end, in the sea, in a valley river, at the cap or a cell met before, onto a lower ravine, otherwise), the
  systems with a run on one, refused or not, and their runs laid without the line, none of it in the digest. On the
  plan's T4 candidate over its 8 km window: 18 descents came onto a ravine (2 at the head, 16 from the side), 17 ended
  at the ravine's end and 1 in the sea, 5 systems had a run (7 runs, none unlined) and none was refused, of 52 (the
  plan's section 9 has the other windows and seeds).
- **A footprint's edges (G390).** The survey also reads every reach's surface against what holds it at its footprint's
  edges: at each vertex the two points `HalfWidth` across the line (on a planet in the tangent plane) inside the window,
  the natural ground there (`FVoxelHydrologyGround::StandingHeightAt`: the world mode's height with the valleys' and the
  ravines' carve, without the 3D relief (the hydrology reads the height, not the relief's top, D233), the bed or any
  other conditioning line, cave or edit; on a block world the top of the column's topmost block) and the other water there (the sea, or
  another body whose footprint covers the point, read as the end rule reads it: `FVoxelRiverCourse::GetBodyLevelAt`),
  and `FVoxelHydrology::EdgeOverGround`: the surface less the higher of the two, never under 0. The points over the
  command's `edge=` (10 uu by default) are `edge_over=`, the most any point stands over `edge_worst=`, both after
  `violations=` and in neither it nor the digest; the `.json` has `edge_over_steep` (those on a steep-marked stretch,
  a sheet on a ravine's wall) and 20 points, the steep ones first, then the worst. On the T6 regions candidate about its
  spawn (2026-12-21, `RavineVersion` 2): 9 points over in the 2 km window (the worst 581.2 uu), all on steep stretches
  where a brook comes down a ravine's wall at an angle; 12 in 3 km and 203 in 8 km (21 steep). With the banks read at a
  wall (version 3, 2026-12-22): 1 in 2 km (steep), 179 in 8 km (1 steep) and 3,409 in 16 km (2 steep), the same
  systems kept and refused (the steep ones are "What is left" above). VoxelDemo's world before T6c's save: 7, 502 and 1549, none steep,
  the worst 158.2, 190.9 and 225.0 uu; the 20 worst of each window are valley river pieces near the coast whose surface
  stands over the sea beside them. VoxelDemo saved at T6c (the regions candidate, 2026-12-23; the record
  `Documentation/CodeReview/Baselines/terrain_demo_2026-12-23/README.md`): 1 point over 10 uu in the 2 km window and
  4 in the 3 km window, the worst 194.1 uu in both.
- **The edges against the made ground** (T7a, D435). On a world whose readers answer with the 3D relief, smooth or block,
  the survey reads each edge point a second time against the made ground (`UVoxelChunkManager::GetGeneratedReliefTop`, on
  a block world the made top): `edges_over_made`, `edge_made_worst_uu` and the uncapped list `edge_made_list`, each point
  with the column's relief `amplitude` and its class. The made ground has the brooks' beds and every other conditioning in
  it, which the natural ground has not, so a point over the made ground alone need not be the relief's:
  `edges_over_made_no_relief` counts those at an amplitude of 0.001 uu or less, which the relief did not lower. On the
  candidate block world with everything on, over 6 km square: 794 of 14,543 points over the natural ground, 812 over the
  made ground, one of them the relief's (15 uu; its bank holds). 792 of the 794 are on six valley rivers near the sea, whose
  water stands up to 225 uu, three blocks, over the ground beside it with the relief on or off (G592). Test
  `VoxelWorlds.Streaming.Hydrology.MadeGround`.
- **The fingerprint** is the ravines' term (`RavineVersion` 3 since G390's banks on a wall and at the rim; 2 at T4c):
  the same ravine settings make other brooks.

Tests: `Generation.Hydrology.Ravines.Stretch` (the stretch on made lines, straight and curved: from the side square
to the line and on its own heading, from outside and inside a curve, at the head, against the line, at the mouth
refused; the zones, the turns within the bound, the line reached), `.Descent` (on made hills with ravines at the
plan's set B: every descent that comes onto a ravine follows its line, none twice, its arcs never falling within a run,
each run ending at the ravine's last cell unless the descent ended first), `.Reaches` (the same hills at three seeds:
each lined run's range on the centre line, the approach and the exit within their bounds, the steep mark on the
reaches with a vertex on a wall alone, the fallback leaving a run, the systems refused with a ravine run at most the
ceiling of G388 and each one that version 2 refused, the reaches and systems of each later tier under their
ceilings, and, by the chains' own zones, on the reaches made with a mended tier no footprint edge at a Wall vertex,
nor at a rim vertex of the full tier, more than 10 uu over the ground and other water there, none at the midpoint of a
Wall or Floor segment more than 112.5 uu, none at the midpoint of the lip at the rim more than 187.5 uu, and the
residue under its ceilings), `.Regions` (four quarters give the whole's systems and lakes), `.Off` (ravines off: no descent
carries a ravine record); `Generation.RiverProfile.Zones`, `.ZonedBanks`; `Core.WaterLevels.ReachSteep`;
`Streaming.Hydrology.RavineSurvey` (the survey's counts on descents made by hand); in the editor
`Generation.GPUvsCPURavineBrookParity` (a brook down a wall and on the floor, generated on the GPU and the CPU at three
LODs; `GPU_PIPELINE.md`); in the character plugin `VoxelCharacter.Water.Steep.Rule` and `.Plane`.

H1 changed no output: no world has a body, a gather with none is the sea's snapshot, and the gates read as the base
(the plan's H1 result). The cost of the point gather was measured by `Streaming.Water.Bodies.Plane` and `.Planet` in a
development editor: about 0.04 microseconds a sample on a plane and 0.07 on a planet with a lake over the place,
against 0.06 and 0.08 with the sea alone (which builds its snapshot from the configuration at each call). Tests:
`Core.WaterLevels.Lake`, `Core.WaterLevels.Reach` (the sample, the range and the cheap forms on a plane and a planet,
at a bend, at a join, at a mouth, a pond inside a lake); `Streaming.Water.Bodies.Plane`, `.Planet` (the gathers, the
point gather, a source, the announcement), `.BedAndReach`; `Map.WaterBodies.Plane`, `.Planet` (a pixel, and a pond
announced after the tiles were drawn); `Navigation.WaterBodies`; `Cubic.VoxelTrees.Lake`.

**The sea sphere (SP-E2).** A planet's sea surface is the chunk manager's `FVoxelPlanetOcean`: a cube sphere at
`WaterRadius` on the surface coordinate's tangent warp, its resolution set so no quad sags more than 8 uu under the
sphere (32 to 160 quads along a face edge; 160 on the 250,000 uu review planet, 153,600 quads), UVs in voxels along
each face (as the tiles count voxels), the water material id in UV1, drawn with `WaterMeshMaterial`. Two sections: the
top faces outward and always shows; the underside faces inward and shows only while the viewer is inside the sea radius
(the far ocean's rule). The underside keeps the top's outward normal, so a material tells "seen from below" by the view
direction against that normal, as it does on a tile's back face; no ray meets the shell twice from either side, so it
needs no sorting and no rebuild. `voxel.World.PlanetOcean 0` hides it. Where the analytic sea passes through dry ground (a cave below
sea level), the shell shows there too: it is a sphere, not a per-chunk surface.

**The far field's sea (spherical Phase 6, WM-BP9).** Where the shell's 160 quads a face edge would sag more than 8 uu
(`FVoxelFarField::ShouldDrawSea`: from about R 3.3 x 10^5, so the 50 km and 1,000 km test planets) the chunk
manager builds no shell and the far field's patches draw the sea ([LOD_SYSTEM.md](LOD_SYSTEM.md) "The Far Field"): each
patch a section at `WaterRadius` over its cells whose terrain reaches under the sea or within two voxels of it, an 8 x 8
grid a patch, UVs in voxels of arc along the face as the shell's (less a whole number of 1,024 per patch, so the floats
stay small), the water material id in UV1, `WaterMeshMaterial`; an underside for the patches near the viewer (four
levels above the band and finer), shown from under the sea. The sections refine with the quadtree (a patch's chord sag
counts in its error), so near the viewer the sea sags under a uu, and their vertices are offsets from each patch's
origin where the shell's were floats of size R (G40). They stay drawn over the voxel window, which has no water tiles on
a planet, and like the shell they show in a dry cave below sea level. `voxel.World.FarField 0` brings the shell back.
Above the voxel cut-over (WM-BP10) they are the only sea drawn, as they are the only terrain; whether the camera is under
the sea (the underside's test) is the camera's position, not the streaming viewer's.

---

## Water Meshing

**File**: `VoxelMeshing/Public/VoxelWaterMesher.h`, `VoxelMeshing/Private/VoxelWaterMesher.cpp`
**Class**: `FVoxelWaterMesher` (static utility)

### Operating Mode

**2D Tile Mode**: a two-step process used by the tile system (the per-chunk `GenerateWaterMesh` had no caller and was
deleted in CR1, MESH-24):

#### Step 1: Build Column Mask

```cpp
static bool BuildColumnMask(
    const TArray<FVoxelData>& VoxelData,
    int32 ChunkSize,
    TArray<bool>& OutMask);
```

- Input: chunk's voxel data (3D)
- Output: `bool[ChunkSize * ChunkSize]` — true if ANY voxel in that XY column is water-flagged air (not underground)
- Returns: whether any water was found

#### Step 2: Generate Mesh from Combined Mask

```cpp
static void GenerateWaterMeshFromMask(
    const TArray<bool>& ColumnMask,
    int32 ChunkSize,
    float VoxelSize,
    const FVector& TileWorldPosition,
    float WaterLevel,
    FChunkMeshData& OutMeshData);
```

### Dilation & Greedy Merge Algorithm

```
1. Dilate column mask by 3 cells in each direction
   - Extends water quads past actual water boundary
   - Tucks water under terrain at shorelines
   - DilationRadius = 3 (accounts for marching cubes surface offsets)

2. Greedy rectangle merging on dilated mask
   - Scan each position in the 2D mask
   - Extend width along X axis while cells are marked
   - Extend height along Y axis for the full width
   - Emit merged quad, mark cells as processed

3. Emit water quad per rectangle
   - 4 vertices at WaterLevel Z height
   - Normal: (0, 0, 1) straight up
   - World-space UVs for seamless tiling
   - MaterialID = 254 (water identifier)
   - 2 triangles (6 indices, CW winding)
```

### Output Format

Water meshes are output as `FChunkMeshData` with:
- Positions at water level Z
- Up-facing normals
- World-space UVs for tiling
- UV1 channel: `(254.0, 0.0)` for material identification
- Vertex color R channel: 254 (water MaterialID)

---

## 2D Water Tile System

**Files**: `VoxelStreaming/Public/VoxelWaterTiles.h` (`FVoxelWaterTiles`, the chunk manager's owner of the tiles since
code review CR4), `VoxelStreaming/Private/VoxelChunkManager.cpp` (the masks it builds)

### Concept

Water tiles are indexed by `FIntVector2` (XY chunk column), independent from 3D terrain chunks indexed by `FIntVector`. A single water tile aggregates water from all Z-level chunks in that column.

### Data Structures

```cpp
class FVoxelWaterTiles
{
    struct FTile
    {
        TMap<int32, TArray<bool>> PartialMasks;  // chunk Z -> ChunkSize² wet-column mask
        bool bDirty = true;
    };
    TMap<FIntVector2, FTile> Tiles;              // XY chunk column -> its water
    TArray<FIntVector2> DirtyQueue;
    TSet<FIntVector2> DirtySet;                  // O(1) duplicate check
};
```

`FVoxelWaterTileGrid` carries what meshing needs: the chunk size, voxel size, `WorldOrigin` and the sea plane
(`WaterLevel`, G19).

### Lifecycle

**Chunk loads or re-meshes** → `UpdateWaterTileContribution(ChunkCoord)`:
1. Build partial mask from chunk voxel data via `BuildColumnMask()`: the edit-merged snapshot when the chunk has edits
   (`GetVoxelSnapshot`; an edit-driven flood's water is in the edit layer, G59), else the generated voxels. It reads the
   voxels in the array's order (G294, "What the water costs a mesh submit" above; `BuildColumnMaskByColumn` is the walk
   before, for `voxel.Water.StridedScans`). A chunk without edits whose face summary holds its column mask (built on the
   generation's worker, `voxel.Water.TileMaskFromSummary`, F3) copies the mask from it instead and reads no voxel
2. `FVoxelWaterTiles::Contribute` stores it as the tile's `PartialMasks[Z]`, marks the tile dirty and queues it

**Chunk unloads** → `RemoveWaterTileContribution(ChunkCoord)` (`FVoxelWaterTiles::Remove`):
1. Remove Z's partial mask from tile
2. If no contributors remain, remove tile entirely from renderer
3. Otherwise mark dirty for re-evaluation

**Per tick** → `ProcessDirtyWaterTiles(MaxTilesPerFrame)` (`FVoxelWaterTiles::ProcessDirty`):
1. Pop tiles from dirty queue
2. OR-combine all partial masks into a single `ChunkSize * ChunkSize` mask
3. Call `FVoxelWaterMesher::GenerateWaterMeshFromMask()` (dilate + greedy merge)
4. Submit to renderer via `UpdateWaterTileMesh()`
5. If resulting mesh is empty, call `RemoveWaterTile()`

### Advantages

- Decouples water surface from 3D terrain chunk lifecycle
- Single water surface per XY column regardless of Z-level count
- Efficient 2D dilation and greedy merge
- Independent update rate from chunk streaming
- Seamless water at shorelines via dilation

---

## Rendering Pipeline

Water tiles are rendered through the `IVoxelMeshRenderer` interface alongside terrain chunks, by `FVoxelMeshRenderer` (the
only renderer since the PMC renderer was deleted in code review CR1).

### Interface Methods

**File**: `VoxelRendering/Public/IVoxelMeshRenderer.h`

```cpp
virtual void SetWaterMaterial(UMaterialInterface* Material) { }
virtual void UpdateWaterTileMesh(
    const FIntVector2& TileCoord,
    const FChunkMeshData& WaterMeshData) { }
virtual void RemoveWaterTile(const FIntVector2& TileCoord) { }
virtual void ClearAllWaterTiles() { }
```

Default implementations are no-ops, allowing renderers to opt-in to water support.

### GPU Renderer (FVoxelMeshRenderer)

**Files**: `VoxelMeshRenderer.h/.cpp`, `VoxelRegionComponent.h/.cpp`, `VoxelSceneProxy.h/.cpp`

Three-layer architecture matching the terrain chunk pipeline:

```
FVoxelMeshRenderer   (game thread API)
    ↓ SetWaterMaterial / UpdateWaterTileMesh / RemoveWaterTile / ClearAllWaterTiles
UVoxelRegionComponent     (game → render thread bridge via ENQUEUE_RENDER_COMMAND)
    ↓
FVoxelSceneProxy         (render thread — GPU buffers, draw calls)
    ↓ GetDynamicMeshElements — second pass with water material
```

With render regions (`RENDERING_SYSTEM.md`, "Render regions") a tile goes to the component of the region holding its
column's Z-0 chunk, which over a lake is air with no mesh: the proxy draws its water tiles with no chunk mesh (its
`GetDynamicMeshElements` once returned at the top without one, so a region holding only water tiles drew nothing: the
lake bed without water in a block of chunk columns at a region's corner, world modes review G77, fixed 2026-10-26),
and the component's bounds include the tile's box (`UVoxelRegionComponent::WaterTileWorldBounds`, `CalcBounds`) and
reach the render scene on the next tick (`RequestRenderBoundsRefresh`).
`voxel.Water.TileAudit [maxList] [chunkX chunkY]` checks
the tiles against the generated surface (every voxel column more than a voxel under the water plane should be wet) and
lists the worst chunk columns with their chunks' residency, edits, settled state, LOD and the stored against the rebuilt
mask (a stale mask against flags missing in the voxels) and, per tile, the renderer's side (the region component, its
bounds, the proxy's mesh and the frames since a main view drew it); `voxel.Water.ResendTiles` sends every tile's mesh
again; `Rendering.WaterTile.ComponentBounds` is the bounds' test.

**Scene Proxy Water Data** (render thread):
```cpp
TMap<FIntVector2, FVoxelChunkRenderData> WaterTileRenderData;
TMap<FIntVector2, TSharedPtr<FVoxelLocalVertexBuffer>> WaterTileVertexBuffers;
TMap<FIntVector2, TSharedPtr<FVoxelLocalIndexBuffer>> WaterTileIndexBuffers;
TMap<FIntVector2, TSharedPtr<FLocalVertexFactory>> WaterTileVertexFactories;
UMaterialInterface* WaterMaterial = nullptr;
FMaterialRelevance WaterMaterialRelevance;
```

**GetDynamicMeshElements**: After the terrain chunk loop, a second pass iterates `WaterTileRenderData` using the water material proxy:
- Same frustum culling as terrain
- `MeshBatch.CastShadow = false` (water doesn't cast shadows)
- `MeshBatch.bUseAsOccluder = false` (what is under the water shows through it)
- Counts toward the same mesh batch limit (`MaxMeshBatchesPerFrame`, 2,000)

**GetViewRelevance**: Water material relevance is OR'd with terrain relevance, so the scene proxy reports what the water
material needs: the Single Layer Water pass for such a material, the translucent pass for a translucent one. Nothing is
set by hand, and the water batch needs nothing of its own.

**Buffer creation**: Water vertices go through the same `FVoxelVertex → FVoxelLocalVertex` conversion pipeline as terrain, creating identical GPU buffer structures (the vertex stream, the positions alone under manual vertex fetch (G120), color SRV, tangent SRV, texcoord SRV, index buffer, FLocalVertexFactory).

## Configuration

**File**: `VoxelCore/Public/VoxelWorldConfiguration.h`

| Property | Type | Default | Description |
|----------|------|---------|-------------|
| `bEnableWaterLevel` | bool | false | Master toggle for the water system |
| `WaterLevel` | float | 0.0 | Water surface Z height (InfinitePlane/IslandBowl modes) |
| `WaterRadius` | float | 100000.0 | Water sphere radius (SphericalPlanet mode): the sea for generation and gameplay, and the sea sphere's radius |
| `WaterMeshMaterial` | UMaterialInterface* | nullptr | Material for every sea surface the engine draws: the tiles, the far-field sea, the island's far ocean, a planet's ocean shell (Single Layer Water, or translucent) |

### Material Requirements

The `WaterMeshMaterial` is one of:
- **Single Layer Water** (what this project draws, the water plan's D110): blend mode Opaque, the Single Layer Water
  shading model with its output node (absorption and scattering). It draws in the engine's water pass through the scene
  proxy's `FLocalVertexFactory` batches and through the procedural mesh and far-field patch components alike, with no
  code of its own (the proxy's combined relevance carries the flag).
- **Translucent**: draws in the translucent pass; lit by the translucency volume, it reflects less, and it sorts against
  rain and other translucent effects.

What such a material can and cannot rely on here:

- **The surface's normal is the up normal on every face it is seen from.** The tiles draw with back-face culling off
  (their back faces show from below), and the far-field sea's, the far ocean's and the shell's undersides are separate
  sections with reversed winding and the top's normal. "Seen from below" is the view direction against the vertex
  normal, not the two-sided sign.
- **There is no spare vertex channel.** The mesher's UV1 is dropped by `FVoxelMeshRenderer::ConvertToVoxelVertices` and
  rebuilt on the GPU from the material id; shore distance per vertex would need a vertex format change. Scene depth
  gives the shore per pixel: a Single Layer Water material reads the depth under the water with
  `SceneDepthWithoutWater` (an opaque material cannot read `SceneDepth`), and may sample custom depth and custom
  stencil, the only scene textures open to it.
- **The opacity pin of a Single Layer Water material is its top layer's coverage.** Left unconnected the sea is an opaque
  sheet of the base colour: foam goes in the base colour with its mask in opacity.
- **A planet's sea is 5 x 10^6 uu from the origin** (the 50 km planet): take a texture coordinate from the world position
  modulo a tile while it is still a large-world value (`frac(position / tile)` in graph nodes), not inside a Custom
  node, whose inputs are single precision; and project on the three world planes by the normal, since there is no one
  plane.
- **Geometry stays flat** (D109): swimming, the shoreline and the underwater test read the sea's level, so a material
  moves the normal, never the vertices.

When `WaterMeshMaterial` is null no water is drawn; the game module's demo actor (`AVoxelDemoActor::bShowWaterPlane`) draws a static plane at `WaterLevel` for such a world.

This project's water is the parent's content: the master `M_VoxelWater` (`/Game/PluginTesting/Materials/`) and its
instances `MI_VoxelWater_Demo`, `_Megascans` and `_Cubic` (`/Game/PluginTesting/Materials/Water/`), built by the parent's
`Scripts/setup_water_material.py` (the water plan's W1, 2026-11-13; before it every world drew the engine's Datasmith
`M_Water` and none the project's own, G184). Every world configuration under `/Game/PluginTesting` names an instance.
The master: two detail normals scrolled along `MPC_VoxelMaterial`'s `WindDirection` in two cross-faded phases, their
slope by `RippleStrength` (the weather fills both), fading with distance; shore foam from the water's depth, skipped
over a swimmer's body by custom depth; from below, no absorption inside Snell's window and an underside colour outside
it. The parent's `Documentation/WATER_EPIC_PLAN.md` (W1's result) has the look's parameters and the shots. A river
reach draws with `RiverMeshMaterial`: here an instance `MI_VoxelRiver_Demo`, `_Megascans` or `_Cubic`, a child of the
world's look with the master's static switch `RiverFlow` on ("Lakes and river reaches drawn").

### Lumen: Translucency Reflections

This applies to a translucent water material only (the engine's Datasmith `M_Water`, which every world drew before the
water plan's W1, is translucent, default lit); a Single Layer Water material takes its reflections in the water pass and
shows no such lines. With Lumen and a translucent water material, the water's reflections come
from Lumen's radiance cache unless front-layer translucency reflections are on. Lumen marks the probes translucent surfaces
need in a pass at 1/`r.Lumen.TranslucencyReflections.MarkDownsampleFactor` of the screen; at the engine default (4) a sea
seen at grazing angles skips probe cells along the view and shows thin dark lines under its horizon, at fixed screen rows,
most visible over deep water from a swimmer's or a boat's height (world modes review G16). Set
`r.Lumen.TranslucencyReflections.MarkDownsampleFactor=1` in the project's `DefaultEngine.ini` (`[SystemSettings]`), as this
project does: the mark pass costs about 0.02 ms more at 1280 x 720.

---

## Data Flow

### Full Pipeline: Chunk Load to Water Render

```
[1] Chunk Generation (CPU or GPU)
    ↓ The water fill pass — column seed, flood, cave flags cleared
    ↓
[2] Chunk Meshing (terrain mesh)
    ↓
[3] PropagateWaterFromNeighbors()
    ↓ Cross-chunk boundary BFS flood fill
    ↓
[4] UpdateWaterTileContribution()
    ├─ BuildColumnMask() → bool[ChunkSize²] (edit-merged for a chunk with edits)
    └─ FVoxelWaterTiles::Contribute → the tile's PartialMasks[Z]
    ↓ Mark dirty → enqueue
    ↓
[5] ProcessDirtyWaterTiles() (time-sliced, per tick)
    ├─ OR-combine partial masks
    ├─ GenerateWaterMeshFromMask()
    │   ├─ Dilate by 3 cells
    │   ├─ Greedy rectangle merge
    │   └─ Emit water quads (MaterialID=254)
    └─ MeshRenderer->UpdateWaterTileMesh()
        └─ ConvertToVoxelVertices → ENQUEUE_RENDER_COMMAND → GPU buffers
```

### Terrain Edit to Water Fill

```
[1] An edit (player dig, system batch, undo, redo, clear, load)
    ↓
[2] UVoxelWaterPropagation::OnChunkEdited()
    ↓ Queue the voxels the edit changed in the chunk (GetBroadcastEditBounds), clipped to below the sea
    ↓ (a chunk whose water is not in place: kept until OnChunkWaterSettled)
    ↓
[3] ProcessPropagation() (per frame)
    ├─ Scan the queued boxes (32,768 reads): edit-merged dry air with a water neighbour → seeds
    ├─ BFS flood fill from seeds (512 voxels)
    ├─ Set the flag on each voxel as it is (edit layer, EEditMode::Set), in an operation outside the undo history (G60)
    └─ The operation's broadcast marks the chunks dirty
    ↓
[4] Chunks remesh; their water tiles read the edit-merged voxels (G59)
    ↓
[5] A chunk whose water settles later (loads, or meshes for the first time)
    └─ OnChunkWaterSettled(): its faces with settled chunks, an edit on either side → seeds → [3]
```

---

## Far Ocean (Islands)

**Files**: `VoxelStreaming/Public/VoxelFarOcean.h` (geometry), `UVoxelChunkManager::RebuildFarOcean`

Water tiles exist only for loaded chunk columns, so an island's sea used to end at the edge of what was streamed and the
island floated in a void seen from outside (world modes review KI2). Since milestone M6 (WM-E1) a bounded heightmap world
with `bIslandFarOcean` draws the sea past that: a procedural mesh component on the world actor, at `WaterLevel` with
`WaterMeshMaterial` and world-space UVs as the tiles (one seamless surface), out to `IslandFarOceanDistance` past the edge.

- **From the bounds box outward.** Inside the island's bounds box the far field draws the land and the sea at
  `WaterLevel` (mode parity WM-MP1, decision D37, 2026-10-26: an edge patch's sea hidden with its terrain where the
  window's chunks and tiles are, so a tile and the far field never overlap); the far ocean's open sea starts at the box.
  The far field's sea uses the tiles' UVs too (world X and Y over the voxel size), one pattern across the three. (The
  grid water that covered unloaded columns inside the box while the far field was off went in code review CR1, D-CR13.)
- **Under it:** a seabed that continues the island's (`FIslandBowlWorldMode::GetSeabedHeight`), half a voxel under it
  so the loaded voxel seabed covers it.
- **From below:** the underside is a separate section shown only while the viewer is under the water plane (the tiles
  are drawn two-sided always).
- **Proxy recreation (G15):** the far ocean's mesh lives on its own component, so a recreated terrain scene proxy does
  not lose it; nothing needs re-sending.

Details, cvars (`voxel.World.FarOcean`, `voxel.World.FarOceanStats`) and the trade-offs: [WORLD_MODES.md](WORLD_MODES.md),
"Beyond the edge".

## Design Decisions

### Why 2D Tiles Instead of Per-Chunk Water?

**Decision**: Decouple water meshes from 3D terrain chunks using FIntVector2-keyed tiles.

**Rationale**:
- Water surface is inherently 2D (a single Z plane per XY column)
- Multiple Z-level chunks can contribute water to the same column
- Independent lifecycle from terrain chunk loading/unloading
- Simpler dilation and greedy merge on 2D data
- Avoids duplicate water quads at Z chunk boundaries

**Trade-offs**:
- Additional bookkeeping (partial masks, dirty queue)
- Water level must be flat per tile (no per-voxel water height variation)

### Why 3-Cell Dilation?

**Decision**: Dilate the water column mask by 3 cells before greedy merge.

**Rationale**:
- Marching Cubes and Dual Contouring shift the terrain surface by up to 1-2 voxels from the actual voxel boundary
- Dilation extends water quads under the terrain surface at shorelines
- Prevents visible gaps between water edge and terrain
- 3 cells provides sufficient overlap without excessive over-extension

### Why Separate Water Material?

**Decision**: Water uses a dedicated material, separate from terrain.

**Rationale**:
- Water requires Single Layer Water (or translucent) shading
- Terrain uses opaque materials with triplanar projection
- Separate materials allow independent optimization
- The water draws in its own pass (the engine's water pass, or the translucent pass for a translucent material)
- Material relevance (opaque, Single Layer Water, translucent) must be reported correctly to the renderer

### Why Bounded BFS Propagation?

**Decision**: Limit water propagation to `MaxVoxelsPerFrame` per tick.

**Rationale**:
- Large terrain edits could expose thousands of air voxels simultaneously
- Unbounded BFS would cause frame rate spikes
- Bounded processing creates a natural "water filling" visual effect
- Per-frame budget (512) keeps propagation cost under 0.5ms

---

## References

- [Rendering System](RENDERING_SYSTEM.md) — the renderer, render regions
- [Architecture Overview](../ARCHITECTURE.md) — System-wide architecture
- [GPU Pipeline](GPU_PIPELINE.md) — Compute shader generation pipeline

