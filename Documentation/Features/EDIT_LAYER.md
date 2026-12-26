# Edit Layer System

> State as of 2026-12-25 (the terrain variety plan's T7a, block worlds with a floor; its T5c, 2026-12-16, a player's edit under the world's floor; G334, which path a prepared map's write takes, asked ahead; G317, a chunk's layer map prepared off the game thread; G291, a chunk's Set voxels in one call; G273,
> edits on network clients). Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelCore (`VoxelEditTypes.h`, `VoxelEditManager.h/.cpp`); the chunk manager (VoxelStreaming) reacts to edits.

## Overview

The edit layer modifies voxel terrain at runtime with add, subtract, set and paint edits, keeps an undo and redo
history, and saves the edits to a file. The February design specification is archived as
[EDIT_LAYER_SPEC_2026-02.md](../Research/Archive/EDIT_LAYER_SPEC_2026-02.md); the code is the reference.

## How it is built

The edit layer is an **overlay** on the generated voxels:
- `UVoxelEditManager` keeps one `FChunkEditLayer` per edited chunk, a sparse `TMap<int32, FVoxelEdit>` by voxel index
  (about 44 bytes a voxel with its share of the buckets: 3.0 MB for a dungeon chunk of 68,468 voxels, 560 bytes for 7).
  The map is iterated in the order its voxels went in, which is the edits file's order and every reader's.
- Edits are never written into the generated data; a reader merges them with `FVoxelEdit::ApplyToProceduralData()`.
- An edit's mode is `EEditMode` (`Set`, `Add`, `Subtract`, `Paint`). `Add` and `Subtract` are relative (`DensityDelta`),
  `Add` and `Paint` carry `BrushMaterialID`, `Set` carries the whole voxel (`NewData`).
- `SaveEditsToFile` / `LoadEditsFromFile` write a binary file with the magic `VETI`, version 4: each chunk's edits and its
  replicated voxels (below); versions 2 and 3 still load, with no voxel marked.
- The game module's `AVoxelDemoActor` drives edits from the mouse and keyboard; `bUseDiscreteEditing` (or a cubic world)
  edits single blocks.

### How a new edit combines with the edit already on a voxel

`UVoxelEditManager::ApplyEditInternal` keeps one edit per voxel. When a voxel already has one:

| Existing edit | New edit | Result |
|---------------|----------|--------|
| Add / Subtract | Add / Subtract | One relative edit with the summed delta; a sum of 0 removes the edit (or becomes a Paint when the new Add carries a material) |
| Set (absolute) | Add / Subtract / Paint | A Set whose voxel is the new edit applied to the existing voxel: a dig under a POI pad takes density from the pad, not from the procedural terrain under it. Undo restores the pad's Set (below) |
| anything | Set | The new Set replaces it |
| Add / Subtract | Paint | The Paint replaces it (the delta is lost) |

Until 2026-10-14 a relative edit on a Set voxel replaced the Set, so the voxel fell back to procedural data minus
the delta; one dig under a pad standing over air removed the aimed voxel and its four face neighbours, which had
only received the brush falloff (world modes review G2). Tests: `VoxelWorlds.Edit.Composition.*`.

### What `OnChunkEdited` tells its listeners

`OnChunkEdited(ChunkCoord, Source, EditCenter, EditRadius)` fires once per edited chunk when an operation ends (and for
an undo, redo, clear or load). The centre and radius are the operation's brush (`ApplyBrushEdit`), and a redo reports
the operation's again; an operation of single-voxel edits (a POI's terraform, a dungeon stamp, water propagation), an
undo, a clear and a load report the zero vector and 0. While it is broadcast, `GetBroadcastEditBounds` gives the
chunk-local bounds of the voxels the edit changed in that chunk, so a listener can tell which layers it reached (scatter's readers, world modes review G33),
or which voxels to look at (water propagation scans them for voxels the edit opened to the sea, G58; the movement
component's embed check, G55).
Until 2026-10-20 the centre and radius stayed set after a brush, so every later operation of single-voxel edits reported
the last brush's (G53): navigation invalidated around the old dig instead of the terraform, and collision's edge and
corner re-cook (G32) judged the wrong sphere. Tests: `VoxelWorlds.Scatter.EditReaders.Rule`.

### What an edit re-meshes

The chunk manager's handler for `OnChunkEdited` re-meshes the chunk the edit changed and restales its seams
(`MarkChunkDirty`), and re-cooks the collision of the chunk and its face neighbours (a cook reads its 26 neighbours'
voxels). A chunk mesh is built from the chunk's own voxels and edit layer, and a seam from its participants', so nothing
else needs a re-mesh. Until 2026-10-20 the handler also re-meshed the six face neighbours, which rebuilt the same meshes
and all their seams (world modes review G56). An edit that reaches a
chunk already on its way to a mesh restales its seams too, and if that mesh is on a worker (built before the edit) the
chunk re-meshes when it lands (G57; before, both stayed stale). `voxel.Edit.MeshWork [reset]` logs the meshing work since
a reset. Tests: `VoxelWorlds.Streaming.EditRemesh.Plane`, `.Planet`.

### Undo and redo

Every operation between `BeginEditOperation` and `EndEditOperation` (or the one `ApplyEdit` and `ApplyBrushEdit` start
themselves) is one undo step of at most `MaxUndoHistory` (100). It records, for each voxel it changed, the voxel's chunk
and the whole edit the voxel held before and after (`FVoxelEditChange`, 112 bytes, none for the generated voxel), and when
it ends the source, brush centre and radius it broadcast. The history (undo and redo) also keeps within
`voxel.Edit.UndoHistoryMB` (32 MB; 0 = no budget): past it the oldest operations are dropped, the newest always kept
(`GetHistoryMemoryUsage`; world modes review G68).

- **Undo** puts each voxel's previous edit back, or removes the edit when there was none, last change first, in the
  voxel's own chunk; it broadcasts each chunk it changed as a System edit with no radius (the restored voxels re-mesh,
  re-cook and re-extract their scatter, the chunks that read them too, and water propagation scans them).
- **Redo** puts each voxel's edit back as the operation left it, first change first, and broadcasts each chunk with the
  operation's own source, centre and radius, so a player brush clears scatter in its sphere again and a system edit
  re-extracts the chunks that read it.
- **Cancel** (`CancelEditOperation`) restores the open operation's voxels as an undo does.
- An operation begun with `bAddToUndoHistory` false takes no undo step and leaves the redo stack as it is; it is
  broadcast like any other. Water propagation's flood is one (it follows from the edit that let the water in): undoing
  that edit puts its voxels back as they were before it, the flood there with them, and its redo floods again. Water the
  flood put beyond the edit's voxels stays.
  The world's own generation is outside it too (G68): dungeon stamps (`UDungeonVoxelStamper`) and their entrances
  (`UDungeonEntranceStitcher`; the runtime campsite levelling that was the third went in code review CR1, D-CR17), so
  an undo takes back the player's own last edit, never a POI. Until 2026-10-22 they were undo steps: on `Review_Planet_L` four POI operations
  around a site held 94 MB of history, and an undo took back the last of them. As with the flood, undoing a player's
  edit made before a stamp puts back that edit's voxels as they were before it, the stamp's there with them.
- A clear (`ClearChunkEdits`, `ClearAllEdits`) is outside the history; a load (`LoadEditsFromFile`) clears it.
- `FVoxelEdit::OriginalData` deleted in CR1 (CORE-12): the edits file is version 3 without it (version 2 still loads).

Until 2026-10-20 the record was the operation's list of edits with their `OriginalData`: undo took the first of the
operation's chunks holding an edit at the voxel's local index and set `OriginalData` on it (removing it when that was
air), redo wrote every edit into the operation's first chunk and broadcast only that chunk with the current source and no
radius. So a brush across a chunk face came back in one chunk, a voxel's previous relative edit (a dig under a dig), a
previous Set to air and an edit removed by cancelling deltas did not come back, and a system edit redone as a player's
re-extracted no scatter. Water propagation's flood was an undo step of its own, and its undo removed the dig at the voxels
it had reached (world modes review G60; history: `WORLD_MODES_REVIEW_PLAN.md` §19.17). Tests: `VoxelWorlds.Edit.UndoRedo.Records`,
`VoxelWorlds.Streaming.WaterPropagation.Undo.Plane`, `.Planet`; `Streaming.EditRemesh.*` edits 6 and 7 and
`Scatter.EditReaders.{Plane,Planet}` undo and redo too.

### A chunk's Set voxels in one call (G291)

`ApplySetVoxelsInChunk(ChunkCoord, Voxels, bKeepChangeRecord)` writes many Set voxels of one chunk (chunk-local
positions, `FVoxelChunkSetVoxel`) inside the open operation, or one it begins and ends for the call (in the history, as a
brush's). It ends as `ApplyEdit` with `EEditMode::Set` at each voxel's centre, in order, would: the same edits in the
same order (the edits file byte for byte), the validator asked per voxel with the current source (the call's refusals in
`GetLastRejectedEditCount`), the Local rule per voxel (a Local operation leaves a marked voxel, a replicated one marks
what it writes), one broadcast per chunk with the same bounds, the same replicated change. What it saves: the chunk's
layer looked up once and reserved for the call, one lookup a voxel instead of three, no world-to-chunk conversion, the
operation's bounds and chunks grown once, and, with `bKeepChangeRecord` false, the 112-byte change record. The record is
dropped only for an operation outside the history and Local: undo and redo read it, a replicated operation's change is
sent from it, and nothing else does but a cancel, so a caller that drops it gives the cancel up (`CancelEditOperation`
then leaves those voxels written and logs an error; the operation counts them, `FVoxelEditOperation::UnrecordedChanges`,
so it is not empty). A position outside the chunk is refused with a warning, never written into a neighbour.

The caller is a planned dungeon stamp's chunk (`UDungeonVoxelStamper::ApplyPlannedChunks`, G280): every voxel a Set,
Local, outside the history, never cancelled. Measured before the change (`VoxelWorlds.Edit.ChunkWrite.Cost`, a 32^3 chunk headless): `ApplyEdit` a voxel at a time was 0.115 µs a voxel, the insert into the layer 26 % of it, the change record 21 %, the bounds, the layer lookup and the world-to-chunk conversion about 9 % each; in one call it is 0.025 µs (4.5 times faster; 0.035 µs keeping the record). On `VoxelDemo` in the editor (`Scripts/qa/stamp_ab.py`: one editor, the A/B's cvar 1 and 0 by turns, eight fresh worlds, the dungeon by the spawn and the tiled dungeon 7.7 km away in each) the densest chunk of a stamp, 68,468 and 69,693 voxels, is 2.4 to 5.6 ms (median 2.7) against 11.7 to 15.5 (median 13.6), where `EndEditOperation`'s broadcasts were 0.3 ms of it; the stamp takes 2 ticks instead of 3 or 4; the stamp digests are the same on both paths, in every cycle and as before the change.

**Prepared off the game thread (G317).** The one call still built the chunk's new map on the game thread: for
`VoxelDemo`'s densest stamp chunk, 68,468 voxels, about 3 MB of elements and buckets, 2.4 to 6.2 ms from one fresh world
to the next. A probe of the call in the editor (the layer's reserve and the inserts timed apart, the thread's cycles
against the wall clock, the process's page faults, the hash's chains) found the time all in the reserve (0.26 to 0.77 ms)
and the inserts (1.8 to 4.6 ms) with the thread running 96 to 100 % of it, no page fault in nearly every call, a mean chain
of 0.2, and inserts no faster after a pass that touched the reserved memory first: a pass bound by memory, whose speed
follows the memory traffic of the moment. Headless (`VoxelWorlds.Edit.ChunkWrite.Spread`) the same write is 1.2 to 2.0
ms alone, 4 to 7 ms beside threads faulting fresh pages and 7 to 10 ms beside threads streaming over a large buffer with
no fault at all. So the map is now made where the voxels are worked out: `UVoxelEditManager::PrepareChunkSetVoxels`
(any thread: the map `ApplySetVoxelsInChunk` would build in an empty layer, the same voxels in the same order, reserved
for the same count, in an `FVoxelPreparedChunkSet`), called by a dungeon stamp's plan on its worker for every chunk;
`ApplyPreparedSetVoxelsInChunk` moves it into the chunk's layer where nothing could tell the two apart: the layer absent
or empty with no marked voxel, an operation outside the history and Local whose caller drops the record, and the
validator letting every voxel through (asked per voxel, unless `IVoxelEditValidator::AcceptsEveryEdit` says every edit
of the source passes: the POI claims' validator does for System edits). Anything else, or `voxel.Edit.ChunkSetWrite`
below 2, writes the map's voxels through `ApplySetVoxelsInChunk` (a chunk a player dug before its stamp: the Local rule
needs the marks). The layer, its memory, the edits file, the broadcasts and the counts are the same either way.
Which of the two a call takes is one rule, `UVoxelEditManager::WouldMovePreparedSet` (G334; game thread): the write
asks it, and a caller may ask it before the write with the same chunk, map, record and source. A dungeon stamp does, to
predict a move (a few hundredths of a millisecond) and a one-pass write (milliseconds for a dense chunk) each from its
own measured rate (`POI_SYSTEM.md` §8, "Each chunk predicted by its path").
Measured (`Scripts/qa/stamp_ab.py --values=2,1`, one editor, two runs of sixteen fresh worlds by turns, the editor's first
session apart): the densest chunk's write 0.00 to 0.04 ms against 2.38 to 3.59 (medians 0.01 to 0.03 against 2.46 to
3.11); a stamp's longest tick 1.6 to 3.7 ms (median 1.9 to 2.2: the entrance stitch's plan is the longest step now)
against 3.1 to 4.4, none over `poi.Dungeon.StampBudgetMs` against 0 to 1; 1 to 2 ticks against 3 to 4; done 2 to 64 ms
after the plan arrives (median 11 to 13) against 53 to 184 (median 74 to 79). The plan takes 7 to 9 ms more on its worker
(median 64 and 82 ms against 58 and 73 for the two dungeons), and holds the maps from the plan's arrival until each chunk
is written (6.7 MB for the tiled dungeon's 153,638 voxels, for the stamp's 2 to 64 ms; they become the layers). The stamp
digests are the same at both values and as before, in every world.

`voxel.Edit.ChunkSetWrite` 2 (the default) moves prepared maps; 1 writes in one pass (G291) and nothing is prepared; 0
puts the voxels through `ApplyEdit` one at a time, in the same operation (the A/B). Tests:
`VoxelWorlds.Edit.ChunkWrite.SameAsPerVoxel` (the stamp's operation, the same keeping the record, a replicated one in
and outside the history, and the A/B's path, each against `ApplyEdit` on the same input: the edits file, the counts, the
broadcasts, the replicated changes, undo and redo), `.Refusals` (an empty call, every voxel refused, a position outside
the chunk, a chunk far from any layer, an uninitialized manager, no open operation, a cancel with and without the
record), `.Cost` (the time of each step of `ApplyEdit` and of the call, a log), `.Spread` (the call, the prepared call and the map
alone into a fresh layer, repeated, alone and beside threads loading memory: a log); `VoxelWorlds.Edit.PreparedChunkSet.SameAsChunkWrite`
(fifteen cases each way: dense, sparse, a layer emptied, voxels outside the chunk, a validator letting through or asked or
refusing some, a player's replicated dig first, a layer holding a Local edit, the record kept, in the history, replicated, no operation open, the
cvar's other values: the same edits file, counts, broadcasts, replicated changes, layer memory, merge and undo, and which
moved), `.WouldMove` (in every one of those cases `WouldMovePreparedSet` says what the write then did, both paths
taken; and asked alone: an untouched chunk, the record kept, a chunk a replicated dig marked, its neighbour, a map not
prepared); `Dungeon.Stamp.ChunkWrite` (the stamp end to end at the three values on a plane, a planet and a block world),
`Dungeon.Stamp.DenseChunkWrite` (the stamp's write of a dense chunk at most a quarter of the one call's: 0.004).

Other writers of many voxels a call, left as they are: a brush (`ApplyBrushEdit`: relative edits composed with what a
voxel holds, across chunks, replicated and undoable, so its record stays; the layer lookups and the bounds are what it
could save), the entrance stitcher (`UDungeonEntranceStitcher`: Set, Local, outside the history, a few thousand voxels in
columns across chunks, so the new call needs its writes grouped by chunk first, which changes their order in a layer),
the one-frame stamp (`poi.Dungeon.StampOverTicks 0`, the A/B of G280), a felled voxel tree and water propagation's flood
(replicated, hundreds of voxels), and a loaded edits file and a client's replicated message, which write the layer
directly already (no validator, no record).

### The cylinder brush's axis (spherical Phase 4, SP-F8)

`FVoxelBrushParams::Axis` is the Cylinder shape's axis. Zero (the default) means the world's local up at the brush
centre: +Z on heightmap worlds (the old arithmetic, the same voxels: `Edit.Brush.CylinderAxis`) and the radial direction
on a planet, so a dig there is a shaft along local up. A tilted axis widens the voxel box the brush visits by √2.

### A player's edit under the floor

On a plane or an island with an underground depth, smooth or block (the terrain variety plan's T5c and T7a, D228, D435;
`WORLD_MODES.md`, "The underground depth"), the chunk manager gives the edit manager the world's floor,
`GetWorldBounds().MinZ` (`SetWorldFloor`; a world at a depth of 0 gives none, `HasWorldFloor` false, and
nothing below changes). `IsUnderWorldFloor` is true where a position's Z is under it. An edit whose source is `EEditSource::Player` at such a position is refused wherever the
validator is asked, before the validator: `CanEditAt`, `ApplyEdit`, `ApplyBrushEdit` a voxel at a time,
`ApplySetVoxelsInChunk`, and a prepared map (`WouldMovePreparedSet` is false for a player's map that reaches under the
floor, so it goes through the per-voxel write). A refusal is counted and logged as a validator's veto ("Brush edit: 6
voxels modified, 1 rejected by edit protection" for a brush that straddles the floor). A validator that accepts every
edit does not lift the floor. `System` and `Editor` edits (a POI's stamp, a flatten), an undo and the replicated path
are not asked. The game layer refuses a request whose target voxel is under the floor before the brush runs, by one
predicate the client also asks before it sends; a player's dig on a block world is a timed break, which the server
refuses at its start by `CanEditAt` (VoxelCharacterPlugin's `CHARACTER_SYSTEM.md`, "Voxel editing").
Tests `VoxelWorlds.Edit.Floor.Player`, `.System`, `.Off`, `.WithValidator` and `VoxelWorlds.Streaming.Floor.EditManager`.

### Edits on network clients (G273)

Until 2026-11-23 an edit changed the server's layer alone: a client never saw a dig, its own or another player's
(`Documentation/EDIT_REPLICATION_PLAN.md`, D187-D192). The server now sends each changed voxel's edit, not the brush, so a
client's layer cannot drift from the server's (a relative edit on a voxel held differently, a claim only the server's
validator knows):

- **What replicates.** An operation has a class (`EVoxelEditReplication`, `SetEditReplication`, captured at
  `BeginEditOperation` like the source). `Replicated`, the default: a player's dig or placement, a felled voxel tree, water
  propagation's flood, and the undo or redo of one. `Local`: what every machine makes for itself from the seed, the
  dungeon's stamp and entrance stitch (the POI bridge sets it around them). A voxel a replicated operation changed is
  marked in its chunk's layer (`FChunkEditLayer::ReplicatedVoxels`, kept when the edit is removed), and a `Local` operation
  never writes over a marked voxel, on the server or a client: a dig into a dungeon wall survives the stamp a client makes
  after the dig reached it, and the server's own re-stamp after a restart. The marks are in the edits file (version 4).
- **Revisions.** Each replicated change bumps its chunks' revision (`GetReplicatedRevision`; a clear and a load too) and,
  when anything listens, broadcasts `OnReplicatedChange` before `OnChunkEdited` with each chunk's changed voxels and their
  edits now (`FVoxelReplicatedChange`). `GatherReplicatedChunk` gives a chunk's whole replicated state.
- **The bytes.** `FVoxelEditWire` (VoxelCore): the source, brush centre and radius, then per chunk its kind (`Delta`, or a
  whole chunk's `FullFirst` and `FullMore` parts) and per voxel its index and edit (mode, delta, brush material, voxel),
  Oodle-compressed when that is smaller (a few bytes a voxel). A bad, cut or foreign message is refused.
- **The transport.** `UVoxelEditReplicationComponent` (VoxelStreaming), on the game layer's player controller: on the
  server, for a remote player, a change goes at once as a reliable client RPC for each chunk the client holds at the
  change's previous revision (`FVoxelEditSendState::TakeLive`); every chunk the client lacks or holds older goes whole,
  nearest the player first, at `voxel.Edit.Net.CatchUpKBps` (64) and only while the connection is not saturated
  (`PickCatchUp`). A client that joins late and every client after a restart (the server loads the edits file) take that
  path. A message holds at most `voxel.Edit.Net.MaxVoxelsPerMessage` voxels (2048). Every edited chunk reaches every
  client, whatever its distance (D190): a chunk it streams in later holds its edits. Its map draws a tile's overlay
  from the tile's loaded chunks, so for the edits far from it the server sends its map's overlays as well, once the
  client's edits are in step (`IsClientInStep`; the game layer's `UVCMapExplorationComponent`, D193).
- **On the client.** `ApplyReplicatedMessage` writes each voxel as the server's (no history, no validator) and broadcasts
  each chunk with the server's source, centre and radius, so its re-mesh, re-cook, scatter, navigation and map overlays
  follow as for a local edit. A whole chunk's first part removes the client's marked voxels there first. A network client
  runs no water propagation of its own (the server's flood arrives). The client does not predict its dig (D191): it shows
  one round trip later.
- `voxel.Edit.Net [X,Y,Z ...]` logs each play world's edits and marked voxels, each controller's side (in step, behind,
  messages, bytes), and each world's voxel at the places given.

Not replicated: the undo history (a client has none of its own), and an old save's edits (version 3 and before: no voxel
marked) until an edit changes them again. Tests: `VoxelWorlds.Edit.Replication.*` (the bytes, live edits on a plane and
a planet, the catch-up, the Local stamp, the saved marks); `VoxelEngine.Replication.Edits` (a dedicated server and two
clients in PIE, the in-editor gate); `Scripts/qa/edit_replication.py` (dedicated and listen: the other client's terrain
and map, a reconnect, a restart).
