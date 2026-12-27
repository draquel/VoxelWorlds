# Surface Navigation (VoxelNavigation module)

> State as of 2026-11-24 (G281: a search spread over frames; the hydrology plan's H5: the cost query; G73: the search's cost at scale). Terms: `Documentation/GLOSSARY.md`.

Pathfinding over the voxel terrain without an engine navmesh. Built for surface NPCs (game feature 10), usable by
anything that needs "how do I walk from A to B over the terrain" — on loaded chunks and beyond them.

## Why not Recast

A runtime navmesh would have to re-rasterise the tri-mesh chunk collision inside the collision radius (200 m in the
demo) every time a chunk cooks, knows nothing about terrain that has no collision yet, and voxel chunks / scatter
already opt out of navigation. The terrain, however, is a function: the generated surface exists everywhere
(`UVoxelChunkManager::GetGeneratedSurfacePoint`), and the edit-merged surface exists wherever a chunk is loaded
(`QueryEditMergedSurfacePoint`). A 2.5-D grid over those two queries gives a cheap, deterministic pathfinder.

## Pieces

| Piece | File | Role |
|-------|------|------|
| `FVoxelSurfaceNavParams` | `Public/VoxelSurfacePathfinder.h` | Cell size (150 = two demo voxels), `MaxStepRise` (100: ~34° per cell, a wide margin under a capsule's walkable angle because voxel terrain is locally steeper than the cell average), water level + `MaxWadeDepth`, slope cost, `MaxNodes`, `MaxSearchRadius`, goal snapping, partial routes. |
| `FVoxelSurfacePathfinder` | `Public/VoxelSurfacePathfinder.h` | Pure A* over cells. Height comes from a `TFunction` sampler, blocked cells from an optional query, and cells that cost more to enter from another (`FCostQuery`, the hydrology plan's H5: a trail between POIs crosses a river reach at a cost; a route goes round such cells when the way round is cheaper and crosses them by the fewest when it is not, and the string-pulling never straightens a route through one; unset, a search is what it was): unit-testable without a world. 8-connected, no corner cutting, octile heuristic, slope-weighted cost, string-pulled output, nearest-walkable goal snap, partial route to the closest cell when the budget runs out, an early stop when the goal is in a pocket out of reach (below). |
| `FVoxelNavFrame` | `Public/VoxelSurfaceNavigationSubsystem.h` | A search's frame: the identity on a heightmap world (one region holds every cell), a region's tangent frame on a planet (below). |
| `UVoxelSurfaceNavigationSubsystem` | `Public/VoxelSurfaceNavigationSubsystem.h` | World subsystem (Game / PIE). Finds the chunk manager, caches heights per cell in 32 × 32 tiles per region (edit-merged when loaded, analytic otherwise; analytic cells re-sample when their chunk loads, edited cells drop on `OnChunkEdited`), blocked boxes + temporary blocked cells, cvars, stats, debug drawing. Every search, projection and walkability test runs in the frame of its start's region. |

### Walkability rule

A step between neighbouring cells is allowed when both cells are above `WaterLevel − MaxWadeDepth` (the sea's one
plane in world Z, wherever `WorldOrigin` is: G19, `Navigation.Plane.SeaWithOrigin`), neither is
blocked, and `|Δheight| ≤ MaxStepRise` (× √2 on diagonals). Every cell outside the world mode's bounds is blocked
(`UVoxelChunkManager::IsInsideWorld`; world modes review WM-I2), water on or off: past an island's `R + FalloffWidth`
generation writes only the seabed, which with water off would otherwise read as walkable ground. Diagonals additionally need both orthogonal neighbours
steppable. Cost = run × (1 + SlopeCostScale × rise / run). Surface only: caves, overhangs and bridges do not exist
for the pathfinder (one height per column).

**Block worlds** (cubic meshing on a heightmap; world modes review WM-C7, decision D29): walkers step one block
(`UVCMovementComponent`), so the grid follows the blocks. `FVoxelSurfaceNavParams::bBlockSteps` makes one cell per block
column (`CellSize` = the voxel size, `GridOrigin` = `WorldOrigin`, so cell centres are block-column centres), the heights
the block tops the chunk manager's surface queries return there, `MaxStepRise` one block (+ 1) with no √2 on diagonals,
and a diagonal needs both cells beside it walkable and within a step of either end (no corner cut past a pillar). The
node budget grows with the cells per area (`MaxNodes` × (150 / V)²), so a search covers the ground it covers at 150 uu
cells. With the smooth rule at 150 uu cells, cell centres two blocks apart turned a one-block staircase into a 150 uu
rise (refused), while the isosurface it sampled made a two-block step a slope it could take, so nav and movement
disagreed (KC7). A route over block cells expands about three times the nodes of the same route over 150 uu cells (four
times the cells per area); since G73 a block search costs less than a smooth one did before it (Costs, below). Test:
`Navigation.Cubic.BlockSteps`.

### The search (G73)

- **One record per cell.** A search keeps every cell it touches in `FVoxelSurfacePathfinder::FCellGrid`: pages of
  32 × 32 records (height, walkable, cost so far, parent, closed) found through a map with the last page remembered, and
  pooled per thread. A cell is sampled and judged walkable (water, blocked, the world's edge) once per search; a node's
  eight neighbours are one lookup each. The search it replaced kept heights in a `TMap` and asked the blocked query and
  the map again for every step test, about 16 lookups per orthogonal neighbour and 40 per diagonal.
- **Ties to the node nearer the goal.** The open list orders by cost so far plus 1.001 × the octile heuristic: of
  nodes with the same estimate the one nearer the goal is expanded first (on open ground the whole band of ties between
  start and goal was expanded), and a route is at most 0.1% longer than the cheapest.
- **A goal out of reach.** A search that has expanded `PocketCheckNodes` (1,024) nodes without reaching the goal floods
  from the goal over the cells one can step between by the rise alone (no corner rules, so the flood reaches at least
  every cell the goal can be reached from); when the flood runs out within `PocketCells` (512) without meeting the start,
  the goal is in a pocket (a pillar's top, a walled hollow, cells walkers marked blocked about a target) and the search
  stops with the partial route (`FVoxelSurfacePathStats::bGoalInPocket`). It used to spend its whole budget: 16,384
  nodes on a block world, 4.4 ms warm and 200 ms with cold cells, every time a wolf that could not reach the player
  asked again.
- **A sampling cap.** One search samples at most `voxel.Nav.MaxSamplesPerSearch` (1,024) cells from the chunk manager;
  the subsystem's sampler returns NaN for the rest and the pathfinder leaves them out of that search
  (`FVoxelSurfacePathStats::bSamplesCapped`); a later search samples them. A cold cell costs 10-25 µs (a noise
  evaluation for the column's estimate, a column of about 70 edit-merged voxels, a second noise evaluation for the
  generated surface where the chunk is not loaded), so the cap bounds a cold search's hitch at about 20-25 ms (at 2,048 one took 45 ms; searches that need more than
  1,024 fresh cells are rare: none to three in a 20 s bench at up to 96 NPCs).

### A search over frames (G281)

A walk on `VoxelDemo` (2026-11-24: ten minutes from a fresh world, the weather locked, `voxel.Nav.LogSlowSearchMs 2`) ran
25 searches of 2 ms or more, two of them over 5 ms (6.2 and 11.6 ms; the profiling that filed G281 had one of 16 ms in a
frame): every one an NPC's wander or flee leg of 9 to 66 m over ground no search had sampled, 93 to 97% of its time
spent sampling cells (about 13 µs a cell, up to 857 cells). The node work is small; the frame's cost is the cold cells.

So a search may go on over frames. `FVoxelSurfacePathfinder::BeginSearch`, `AdvanceSearch` (with a test asked after
each node) and `GetSearchResult` are `FindPath` in three steps, and `FindPath` is the three with nothing to stop the
search: a search stopped between two nodes keeps its cells, costs, parents and open list, and taken up again it expands
the same nodes in the same order, so it ends with the same route. The subsystem's `StartPathSearch` runs a search at once
while the frame's budget lasts (`voxel.Nav.SearchBudgetMs`, 2 ms: every search of the frame together, those that run to
their end in `FindPathWithStats` counted too); one not ended waits, and the subsystem's tick takes the waiting searches up
in the next frames, in the order they began (a new search waits behind them), each within what is left of its frame's
budget. `PollPathSearch` hands a search's route over once it has ended; `CancelPathSearch` drops one. A search keeps its
sampling cap over all its frames; one whose region's cache was dropped in between (the cell size changed,
`InvalidateAll`, a planet region expired) begins again. The cells it samples in a later frame are sampled later: on a live
world what a search begun then would read. VoxelCharacterPlugin's NPCs search this way (`UVCVoxelPathProvider::StartPath`;
what an NPC does meanwhile: `CHARACTER_SYSTEM.md`, "NPCs"); `FindPath` and `FindPathWithStats` (the roads, the console's
benches) still run to their end at once.

The walk again, the budget 0 (every search at once, as before) and 2 ms by turns in one editor, two runs of five minutes
a side: the longest frame of a search 6.17 and 3.23 ms against 2.07 and 2.04 (the longest search 7.25 ms, over three
frames); 18 of 1,096 searches carried (10 and 8 a run), 21 frames of waiting in all, none over three frames. On the
block world's chase (`npc_bench.py --cubic --counts=96 --ring=700`: 96 wolves 4 to 10 m out) the searches toward a
player the wolves cannot reach, 10 to 13 ms and 4,700 to 8,800 nodes each, ran over six or seven frames of 2.0 to 2.2 ms,
where with the budget 0 a frame's searches took up to 7.8 ms; the game thread's P50 and P99 at 12 to 96 NPCs on either
world were no worse with the budget than without.
`voxel.Nav.Stats` gives the counters (`FVoxelSurfaceNavCounters::SearchesCarried`, `FramesCarried`),
`voxel.Nav.LogSlowSearchMs` a line for each slow search.

### Subsystem API

- `FindPath(From, To, OutPoints)` / `FindPathWithStats(...)`: synchronous, budgeted (`voxel.Nav.MaxNodes`, 4096;
  `voxel.Nav.MaxSamplesPerSearch`, 1024). Spread requests over frames (an NPC repaths a few times a second at most, and
  waits after a partial route: `AVCNPCAIController::PartialRepathSeconds`).
- `StartPathSearch(From, To)`, `PollPathSearch(Handle, ...)` (`EVoxelPathSearchState`: Running, Done, Unknown),
  `CancelPathSearch(Handle)`, `GetRunningPathSearchCount()`: the same search within the frame's search budget, carried to
  the next frames (G281, above; C++ only).
- `GetCounters()`: the searches, nodes, cells sampled and the seconds spent searching, sampling and in
  `ProjectToSurface` / `IsWalkableAt` since the world began (`FVoxelSurfaceNavCounters`; the game module's
  `vox.NPCBench` reads them per frame).
- `ProjectToSurface`, `IsWalkableAt`, `AddBlockedBox` / `RemoveBlockedBox`, `BlockCellsTemporarily` (a stuck walker
  marks where it failed for a few seconds), `InvalidateAll` / `InvalidateBox`.
- `SetDebugFocus` + `voxel.Nav.Debug 1` draws the grid (green = loaded surface, yellow = analytic, red = water,
  magenta = blocked or outside the world); `DrawPath` draws a route for N seconds.

### CVars

`voxel.Nav.CellSize` (150), `voxel.Nav.MaxNodes` (4096), `voxel.Nav.MaxStepRise` (100), `voxel.Nav.MaxWadeDepth`
(60), `voxel.Nav.MaxRadius` (20000), `voxel.Nav.MaxSamplesPerSearch` (1024), `voxel.Nav.SearchBudgetMs` (2; the A/B of
G281: 0 = every search at once), `voxel.Nav.LogSlowSearchMs` (0), `voxel.Nav.Debug` (0). Commands:
`voxel.Nav.Path` (a route from the player, drawn), `voxel.Nav.Bench [routes] [distance] [seed]` (routes from the player,
each cold then warm, timed; a `[NavBench]` line), `voxel.Nav.Stats` (the counters; a `[NavStats]` line).

### Costs

`voxel.Nav.Bench 24 6000 1` (24 routes 15-60 m from the bench site (25000, 12000), each cold then warm; the old
search and the new one in one build, adjacent runs, 2026-11-04):

| World, rule | Cold mean | Warm mean | Warm P50 | Nodes mean |
|---|---|---|---|---|
| VoxelDemo, smooth (150 uu) | 10.05 → 5.35 ms | 0.442 → 0.130 ms | 0.448 → 0.104 ms | 288 → 287 |
| Review_Cubic, block (75 uu) | 11.97 → 7.10 ms | 1.509 → 0.619 ms | 1.428 → 0.283 ms | 913 → 898 |

Cold is dominated by sampling (375 cells a route on the smooth world, about 1,100 on the block world); a column's voxels
are read with one chunk lookup per chunk since G73 (`UVoxelChunkManager` surface queries; the same voxels, about 17%
less per cell), the rest is the terrain's noise. The block world's warm mean includes routes whose cold run hit the
sampling cap and sampled the rest warm. Tiles stay cached until invalidated; the cache is dropped when the cell size
cvar changes. The NPCs' game-thread cost at 12 to 96 creatures, and what limits it (movement, not navigation):
VoxelCharacterPlugin `CHARACTER_SYSTEM.md`, "NPCs at scale".

On a world with the 3D relief (`WORLD_MODES.md`, "The 3D relief") a cell beyond the loaded chunks reads the relief's
top (`HeightForCell`'s analytic fallback reads `GetGeneratedSurfacePoint`, and `ProjectToSurface` the same), so a path
over unloaded ground meets the ground the voxels will have (the terrain variety plan's T2b). It costs about 13 times the
height a column (3.3 us against 0.26), but cold routes are dominated by the cells that are loaded: alternated in one
editor on the default relief world, the cold route medians were 13.195 ms on the height and 13.095 on the top over 30
routes, 13.92 and 14.00 on the 17 that hit the sampling cap.

A route over unloaded ground alone costs more with the top, because every cell pays for it. Alternated with
`voxel.Relief.ReadersOnHeight` in one play each, headless (2026-12-27; a cell's time holds the look-up in both):

| World, ground not loaded | On the height | On the relief's top (blocks: the made top) |
|---|---|---|
| A block relief world (75 uu blocks, amplitude 1,800), a cell | 1.1 to 1.2 us | 3.9 us |
| VoxelDemo (smooth), a cell | 2.62 us | 9.78 us |
| VoxelDemo, a cold route's mean | 0.96 ms | 3.74 ms |

The two arms find different routes, so the cost of a read is the time a cell, not the route's. The block world's row was
measured again after its read stopped computing a normal it does not use: before, 5.3 to 5.9 us against about 1.3 on a
busier machine, so the ratio (4.1 to 4.3 before, 3.2 to 3.4 now) is the better comparison. The smooth world's read did
not change, and its rows are from the first run.

### Consumers

VoxelCharacterPlugin's `UVCVoxelPathProvider` (an `IVCPathProvider`) wraps the subsystem; `AVCNPCAIController` creates
one on possess when no provider was set, so surface creatures path over the voxels while dungeon enemies keep their
grid provider. The surface spawner uses `IsWalkableAt` to reject spawn points.

### On a planet (spherical Phase 4, SP-G4)

A search runs in the tangent-plane frame of the **region** its start lies in (`FVoxelNavFrame::MakePlanet`): regions are cells
of a cube-sphere grid about 19,200 uu across (21 along a face edge on `Review_Planet`); a frame is gnomonic at the
region centre on the datum sphere, east and north from the tangent frame (north toward +Z), and frame coordinates (x, y)
map to the world through the direction of O + x·E + y·N from the centre (`ToFrame` refuses points past 60°). The
pathfinder is unchanged: its height is the cell's **altitude** (`QueryEditMergedSurfacePoint` along the cell's direction,
the analytic surface as the fallback), its water the altitude plane `WaterRadius − PlanetRadius` (exactly the sea
sphere's depth along local up), its output turned back into world points.

- One height cache per region frame, dropped after a minute unused; chunk loads and edits invalidate by each cached
  tile's 3D bounds. An edit that gives no centre (a system edit: a dungeon stamp, a region edit, an edit load broadcasts
  the zero vector and radius 0) invalidates the edited chunk's bounds, on every world mode; a box's corners deep inside
  the planet project into no frame, and a rectangle larger than the cache visits only the cached tiles in it (spherical
  Phase 6, G47: the planet's centre projected into each region's frame spanned the planet, and a stamp on the 1,000 km
  test planet held the game thread for minutes).
- Blocked boxes are 3D on a planet (a cell is blocked when its surface point is inside the box), temporary blocks 3D
  spheres; `ProjectToSurface` and `IsWalkableAt` work along local up; the debug grid and routes are drawn along it.
- A heightmap world runs the same code in the identity frame: one region that never expires, blocked boxes by their XY
  footprint (`FVoxelNavFrame::BlocksInSpace` is false), heights in world Z (`Navigation.Plane.SubsystemUnchanged`: the
  subsystem over a plane chunk manager gives the route the heightmap-only code gave, bit for bit).

NPC AI steers in the gravity frame (VoxelCharacterPlugin `FVCGravityFrame`), so routes on a planet are followed on the
tangent plane.

### Tests

`VoxelWorlds.Navigation.Flat`, `CliffDetour`, `Water`, `BudgetAndBlocks`, `WorldBounds`, `PocketAndSampleCap`,
`SearchInSteps` (a search stopped after every node, or every seven, gives `FindPath`'s route and stats round a wall, to a
pocket, past the node budget, across cells with no height, with a cost query; G281) (`Tests/VoxelNavigationTests.cpp`): pure pathfinder over lambda heightfields (`PocketAndSampleCap`: a goal on a pillar
stops the search at the pocket check, a goal behind a long wall does not, NaN cells are left out); `WorldBounds` blocks the cells outside an island footprint over flat dry ground
(water off), as the subsystem does. On planets (`Tests/VoxelNavigationPlanetTests.cpp`): `Navigation.Planet.RegionFrames`
(round trips, cells within 2% of their size 33 km out), `.Path` (at 45° and across a cube-face edge: waypoints on the
surface, the goal reached, the region cache reused, walkability by the sea sphere), `.Blocks`, `.PathAtScale`;
`Navigation.Plane.SubsystemUnchanged`, `Navigation.Plane.SeaWithOrigin`, `Navigation.Plane.SearchOverFrames` (six searches
at one node a frame end in the order they began with the routes found at once; a cancelled search is gone; the budget 0
ends a search where it begins); `Navigation.Cubic.BlockSteps`
(`Tests/VoxelNavigationCubicTests.cpp`).

### Related streaming fix

`voxel.Collision.ResweepSeconds` (VoxelStreaming, default 1 s): the collision decision sweep only considers loaded
chunks and used to run only when the pawn moved, so a pawn that stood still right after a teleport (save restore,
`vox.TP`) kept collision only under its own feet — creatures could not spawn and anything walking there would fall
through. The sweep now also re-runs periodically while stationary.

### Not built

Searches on a worker (tile sampling must stay on the game thread for the edit-merged query; a search spreads over frames
on the game thread instead, G281), hierarchical
search for routes beyond `MaxSearchRadius`, jump / drop links, swimming. A coarser block search (150 uu cells with
block-aware edges sampling the columns between, G73's first idea): not needed once a block search cost less than a smooth
one had; it would remove the threefold nodes, at the price of a second step rule to keep in agreement with movement.
