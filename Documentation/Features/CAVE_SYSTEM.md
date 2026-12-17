# Cave System

> State as of 2026-12-16 (the terrain variety plan's T5c: "The layers' rules" and "The floor"; its T5b: "Entrances";
> the rest as of code review CR5, 2026-11-02).
> Terms: `Documentation/GLOSSARY.md`.

## Overview

Caves are carved by subtracting density from the terrain each world mode generates, so the same carve serves all three
modes (InfinitePlane, IslandBowl, SphericalPlanet; cubic worlds on either heightmap mode):

```
FinalDensity = max(0, BaseDensity - CaveDensity * 255)
```

The carve composes with the SDF convention (above 127 solid), and the edit layer, collision, scatter and ores need
nothing of their own for it.

### Pipeline position

Per voxel, in the CPU generator (`FVoxelCPUNoiseGenerator`) and the density shader (`GpuCaveCarve`) alike:

1. Terrain height (or a planet's terrain altitude) and the density from the SDF.
2. Depth below the surface, in voxels (along local up on a planet).
3. The biome blend; the leading biome's ID (`BIOME_SYSTEM.md`).
4. **Cave carving**, for solid voxels below the surface, where `CalculateCaveDensity` > 0.
5. The material: biome, depth, underwater.
6. Height material rules.
7. The cave-wall material override (optional).
8. Ore veins (only voxels still solid: a carved voxel is air).
9. On a world with cave entrances, a chunk a tunnel reaches: the tube's carve and its wall material ("Entrances",
   below), then the flags.

## Cave Types (`ECaveType`)

- **Cheese**: large caverns. One 3D fBm field; where it exceeds `Threshold` the voxel carves, with a smooth falloff
  (`CarveFalloff`). `Frequency` sets the size (lower is larger), `Threshold` how common they are (higher is rarer).
- **Spaghetti**: winding tunnels. Two independent fBm fields (the second at `SecondNoiseSeedOffset` and
  `SecondNoiseFrequencyScale`); a tunnel forms where both are within [-`Threshold`, `Threshold`] of zero, so
  `Threshold` sets the tunnel width.
- **Noodle**: the Spaghetti algorithm with a tighter threshold and higher frequency: thin passages.

## Configuration

### UVoxelCaveConfiguration (data asset)

| Property | Default | Description |
|----------|---------|-------------|
| `bEnableCaves` | true | the asset's own switch |
| `CaveLayers` | three layers (`InitializeDefaults`, below) | composable layers |
| `BiomeOverrides` | none | per-biome scale and minimum depth |
| `UnderwaterMinDepth` | 0 | minimum depth below a seabed where the column's terrain is under the sea (0 = off) |
| `bOverridesOnlyDeepen` | false | the biome overrides and `UnderwaterMinDepth` only raise a layer's minimum depth, never lower it (D244; "The layers' rules", below) |
| `bOverrideCaveWallMaterial` | false | a material on still-solid voxels partly carved near a cave |
| `CaveWallMaterialID` | 2 | that material |
| `CaveWallMaterialMinDepth` | 10 | minimum depth for the override, in voxels |

A world carves caves when `UVoxelWorldConfiguration::bEnableCaves` is set and `CaveConfiguration` names an asset whose
`bEnableCaves` is set; without an asset nothing carves.

`InitializeDefaults()` gives a new asset three layers: Cheese (frequency 0.00025, threshold 0.33, from 27 voxels down,
fade 6, vertical scale 0.6), Spaghetti (0.0002, threshold 0.5, 10 to 30 voxels) and Noodle (0.0003, threshold 0.16, 2 to
15 voxels, fade 3, vertical scale 0.45).

### FCaveLayerConfig

Each layer carves independently; layers compose by union (the largest carve).

| Property | Default | Description |
|----------|---------|-------------|
| `bEnabled` | true | enable this layer |
| `CaveType` | Cheese | the cave type |
| `SeedOffset` | 0 | added to the world seed |
| `Frequency` | 0.005 | base noise frequency (lower = larger; the editor takes 0.00001 to 0.1) |
| `Octaves` | 3 | fBm octaves |
| `Persistence` | 0.5 | amplitude step per octave |
| `Lacunarity` | 2.0 | frequency step per octave |
| `Threshold` | 0.5 | carve threshold (suits Cheese; see below for tunnels) |
| `CarveStrength` | 1.0 | maximum carve [0, 1] |
| `CarveFalloff` | 0.1 | edge smoothness |
| `MinDepth` | 5.0 | minimum depth below the surface (voxels) |
| `MaxDepth` | 0.0 | maximum depth (0 = unlimited) |
| `DepthFadeWidth` | 4.0 | fade width at both depth limits |
| `VerticalScale` | 0.5 | the noise is sampled at Z times this: below 1 stretches the caves vertically (taller, steeper), above 1 flattens them; world Z on a heightmap, the altitude along local up on a planet (`FSphericalPlanetWorldMode::ScaleAltitude`) |
| `SecondNoiseSeedOffset` | 7777 | the second field's seed (Spaghetti, Noodle) |
| `SecondNoiseFrequencyScale` | 1.2 | the second field's frequency ratio |

### FBiomeCaveOverride

| Property | Default | Description |
|----------|---------|-------------|
| `BiomeID` | 0 | the biome |
| `CaveScale` | 1.0 | carve multiplier (0 = no caves) |
| `MinDepthOverride` | -1.0 | replaces the layers' `MinDepth` (-1 = keep); with `bOverridesOnlyDeepen`, raises it only |

## Implementation

`UVoxelChunkManager::BuildChunkGenerationRequest` copies `bEnableCaves` and `CaveConfiguration` into the
`FVoxelNoiseGenerationRequest`.

**CPU.** `FVoxelCPUNoiseGenerator::SampleCaveLayer` samples one layer's carve; `CalculateCaveDensity` applies each
generated layer ("The layers' rules", below) with its depth window and fades, the biome override (the first match) and
`UnderwaterMinDepth`, takes the union and the biome scale, then the floor's fade ("The floor", below). Every world
mode's generator calls it after the base density. `FVoxelCaveQuery` answers "how carved is this point" with the same
math without a chunk (editor field views, gameplay).
`UVoxelCaveConfiguration::AnyLayerReachesDepth` lets a reader skip the biome lookup outside every generated layer's
window.

**GPU.** The generated layers go to the density shader as packed vectors (at most `VOXELGEN_MAX_GPU_CAVE_LAYERS`, 4),
the biome overrides as a small table (`CaveBiomeOverrideData`). `GpuCaveCarve` in `GenerateVoxelDensity.usf` is the twin
of `CalculateCaveDensity` for every world mode; `CaveGeneration.ush` holds the carve-from-noise tails
(`CheeseCarveFromNoise`, `TunnelCarveFromNoise`). Only the sample position differs: `VerticalScale` along Z on the
heightmap branch, along local up on a planet (`SphericalPlanet.ush`). The GPU applies the biome overrides and
`UnderwaterMinDepth` as the CPU does since G18 (before it, GPU heightmap worlds carved under the sea and in biomes
scaled to 0; the fix bumped `GenerationVersion` to 2). Pinned by `Generation.GPUvsCPUCavesParity` (the core carve, the
overrides, a cave scale of 0.5, a chunk under the sea with and without `UnderwaterMinDepth`) and
`Generation.GPUvsCPUSphericalParity`.

**Readers past a chunk.** Scatter extraction reads the voxels just past a chunk's faces from the generator, and carves
them the same way: the voxel over a heightmap chunk's top layer at any depth (G28) and a planet chunk's voxels past its
+X, +Y and +Z faces (G72), so cave floors at chunk faces get their points (`SCATTER_SYSTEM.md`).

## The layers' rules

Three rules make a deep configuration safe (the terrain variety plan's T5c, D243 and D244;
`Documentation/TERRAIN_VARIETY_PLAN.md`, section 6.7). A configuration with at most four enabled layers and the flag
off generates the voxels it generated before them.

**The generated layers (D243).** A world generates the first `VOXELGEN_MAX_GPU_CAVE_LAYERS` (4) layers of `CaveLayers`
with `bEnabled`, in array order, on both generators. `UVoxelCaveConfiguration::GetGeneratedLayers` decides it, and
every reader takes its answer: `CalculateCaveDensity` counts the enabled layers as it goes and stops before a fifth
(so do the CPU generators, `FVoxelSurfaceQuery::GenerateVoxelAt`, scatter, the cave entrances' walk and the editor's
field view, which call it), `AnyLayerReachesDepth`, and the GPU's two packers (`BuildNoiseOrigins`,
`BuildDensityShaderParameters`). Before, a fifth enabled layer carved on the CPU alone. A configuration over the limit
is reported with one sentence (`DescribeLayersOverLimit`, naming the asset and the layers left out): an Error on
`LogVoxelStreaming` once when a world starts (also with the caves off: the sentence judges the configuration), an entry
in the world configuration's settings warnings, and an error from the asset's data validation in the editor. Test
`VoxelWorlds.Generation.Caves.LayerLimit`; the parity case "Caves five layers".

**An override only deepens (D244).** With `bOverridesOnlyDeepen` (off by default) a biome's `MinDepthOverride` and
`UnderwaterMinDepth` can only raise a layer's minimum depth. The override is formed as before (the biome's, raised to
or replaced by `UnderwaterMinDepth` under the sea; under 0 when there is none), then combined with the layer's
`MinDepth` by `UVoxelCaveConfiguration::CombineMinDepth`: with the flag off the override replaces it, as before; with it
on the greater of the two is taken. A conditioning line's minimum then raises it as before. The shader takes the flag
as `CaveOverridesOnlyDeepen`. With the flag on, the save fingerprint gains `CaveOverridesDeepen=1` where the world's
caves are on and the named configuration's own `bEnableCaves` is set. On the plan's deep draft under the sea, with the
flag off every layer starts 25 voxels (18.75 m) under the sea bed, the caverns included; with it on the narrow tunnels
still start there and the caverns stay 60 m and more down (the plan's section 9, T5c). Tests
`VoxelWorlds.Generation.Caves.OverridesDeepen` and `.Fingerprint`; the parity cases "Caves overrides deepen", "Caves
deepen under the sea" and, on a planet, "Planet overrides deepen".

**A layer that cannot reach a chunk costs nothing.** On the CPU heightmap path a chunk computes, before its voxel loop,
which generated layers cannot add to any of its voxels (`FVoxelCaveLayerSkip::Compute`, from the chunk's column
heights, its Z range and the relief's amplitudes): a layer is skipped when the chunk's greatest depth is under the
layer's least minimum depth less its fade and a voxel, or its least depth is over the layer's `MaxDepth` plus its fade
and a voxel. The least minimum depth (`GetLowestMinDepth`) is the least of the layer's own, every override of 0 or
more and `UnderwaterMinDepth` with the flag off, and the layer's own with it on; on a column with the 3D relief the
caves' depth shift is taken in. The mask goes to `CalculateCaveDensity`, and a chunk no layer reaches makes no cave
call; the entrance tube, the water fill and the classification passes run as before. The skip changes no byte:
`voxel.Gen.CaveLayerSkip 0` turns it off for a comparison. The planet's path and the GPU have no skip (the GPU's time
a chunk does not grow with depth). On VoxelDemo's terrain a chunk 200 m and more down, which today's caves do not
reach, took 84.2 to 85.0 ms with the skip off and 80.4 to 81.5 ms with it on, the same as with the caves off (80.7 to
81.3 ms); on the deep draft's chunks the change was -0.9 to +0.3 %, the cost being in the layers that reach. Tests
`VoxelWorlds.Generation.Caves.ChunkSkip` (1950 chunks of named classes, each compared byte for byte with the skip off)
and `.SkipTiming` (the times, logged as `[CaveSkipTiming]` lines; no time asserted).

## The floor

On a heightmap world with an underground depth (`UVoxelWorldConfiguration::UndergroundDepth`, D228; `WORLD_MODES.md`,
"The underground depth") the world's floor is its lowered bound, `GetWorldBounds().MinZ`, and the caves end above it:
nothing opens under the floor and no layer is cut open at the stream's bottom. A world at a depth of 0 has no floor and
generates what it did; there a layer with no maximum depth can carve down to the bound and open onto the space under it
(G400).

- **The request.** `FVoxelNoiseGenerationRequest::bCaveFloor` and `CaveFloorZ`, filled in one place,
  `FVoxelWorldModeFactory::FillGenerationRequest`, both from the chunk manager's world mode (its
  `GetUndergroundDepth()` and `GetFloorZ()`, the bound the plane and the island keep when they are built).
- **The fade.** At a voxel, the height over the floor in voxels (`Above`) multiplies the carve, after the biome's scale
  and before the clamp, by `smoothstep(0, 1, Above / 8)` (`VOXELGEN_CAVE_FLOOR_FADE_VOXELS`), and at and under the floor
  nothing carves; from 8 voxels up the carve is untouched. `FVoxelCPUNoiseGenerator::GetCaveFloorFade` and the shader's
  `GpuCaveFloorFade` form it the same way (the floor's offset from the chunk taken in double, `CaveFloorOffsetZ` and
  `CaveFloorEnabled` in the shader). A chunk whose highest voxel is at or under the floor skips every layer.
- **The entrance tube** is clipped at the floor by the same fade, on the CPU, the GPU and the single-voxel reader: its
  walk rejects a step by the centreline alone, and the tube's radius reached under a floor set near an arrival.
- **The readers.** `FVoxelSurfaceQuery::GenerateVoxelAt` takes the floor from its world mode (`GetFloorZ()`, kept, so a
  call does not work the bounds out again); `FVoxelCaveQuery`'s
  `SampleCaveDensityAt` takes it as an argument, which the editor's cave field view fills.
- **Edits.** A player's edit under the floor is refused (`EDIT_LAYER.md`, "A player's edit under the floor").

Under the floor every voxel is solid and equal to the same chunk with the caves off; more than 8 voxels over it the
density, material and biome are the same world's at a depth of 0 (every byte from more than 10 voxels up: the
underground flag of a solid voxel follows cave air within 2 voxels, and the fade band's air is gone). That holds, and is
tested, without cave entrances (on dry ground and under a sea). With entrances on, the tunnels themselves can differ: the
entrance walk drops a tunnel whose centreline steps under its context's `FloorZ`, which the chunk manager fills with
`GetWorldBounds().MinZ`, the lowered bound at a depth and the lowest ground at 0, so a tunnel the world at a depth of 0
drops can exist at a depth and carve voxels far over the floor. Tests `VoxelWorlds.Generation.Caves.Floor` and
`.FloorReader` (the single-voxel reader against the chunk in the fade); the parity cases "Caves floor" and "Entrances
floor"; the extra digest's case `floor`.

## Entrances

Cave entrances (the terrain variety plan's T5b, D227 and D241; `Documentation/TERRAIN_VARIETY_PLAN.md`, section 6.6) are
seeded tunnels from the surface, each ending in a cave of the layers: at most one a cell of a lattice, placed on the
steepest ground the cell offers. The tunnel is a carve of its own beside the caves: the cave math above is not
changed, and inside the tube the layers' minimum depth and the 3D relief's cave depth shift do not apply, so a mouth
opens at the surface on plain and on relief ground. `FVoxelCaveEntrances` (`VoxelGeneration`) holds the rule, a world's
store of cells and a chunk's rows. Off by default: a world that has not turned them on generates the voxels, digests
and parity lines it did, and its save fingerprint has no new term.

### The settings and the worlds they apply to

`UVoxelCaveConfiguration::Entrances` (`FVoxelCaveEntranceSettings`, category "Caves|Entrances"). Every value is read
through `Sanitized`, which holds it in range (the last column) and swaps a slope range given upside down:

| Property | Default | Held to | Description |
|----------|---------|---------|-------------|
| `bEnableEntrances` | false | | the switch |
| `CellSize` | 30000 | 5000 to 400000 | the side of a lattice cell, in uu: a cell holds at most one entrance |
| `Candidates` | 16 | 1 to 32 | how many places a cell tries, the steepest first |
| `Probability` | 1 | 0 to 1 | the chance that a cell has an entrance at all |
| `DescentAngle` | 30 | 10 to 60 | how steeply a tunnel descends, in degrees under the horizontal |
| `MaxLength` | 20000 | 600 to 60000 | the longest a tunnel runs before it reaches a cave, in uu |
| `Width` | 400 | two voxels to 1600 | the tunnel's width (its radius R is half) |
| `SlopeMin`, `SlopeMax` | 0, 90 | 0 to 90 | the slopes, in degrees, a mouth may open on |
| `IntoSlopeMinAngle` | 10 | 0 to 90 | from this slope a tunnel heads up the slope, into the rising ground |

How the cost scales away from the defaults (arithmetic from `GetCellsInReach`, not measured): a chunk waits for the
cells within its reach, a span on each axis of the chunk's side and four voxels plus twice (`MaxLength` + R + two
voxels), so about (that span / `CellSize`) squared cells, rounded up to whole cells: 4 to 9 at the defaults (a chunk of
3200 uu, voxels of 100 uu), 81 to 100 at a `CellSize` of 5000, and 625 to 676 with a `MaxLength` of 60000 as well.
Each cell is a context gathered on the game thread, `voxel.World.CaveEntrances.CellsPerFrame` a tick, and each chunk's
rows and each single-voxel read walk the cells in reach.

The default of `Candidates` is 16, measured on the plan's two candidate worlds (8 by 8 km, 715 cells; section 9 of the
plan): the share of entrances on ground of 15 degrees or more rises from 5.5 % at 1 candidate to 24.0 % at 16 on plain
land and from 27.8 % to 72.1 % on relief, and the entrances per km² of land from 10.6 and 10.4 to 13.7 and 13.8, as
more cells find a candidate on land whose tunnel reaches a cave. A cell's rule then takes 0.08 ms at the median on
plain land and 0.47 ms on relief.

They apply (`FVoxelCaveEntrances::AppliesToWorld`) to an infinite plane or an island meshed smooth whose caves are on
(the world's `bEnableCaves`, a cave configuration whose own `bEnableCaves` is set, at least one enabled layer). A planet
and a block world ignore them, and so does a world with no enabled cave layer: `CollectSettingsWarnings` gives one
warning for each case, and the world has no store and no term. Where they apply and are on, the save fingerprint gets
the term `CaveEntrances=1:<crc>` (`GetFingerprintTerm`: the version and a CRC of the sanitised settings' `Describe`), so
a save made without them, or with other settings, is refused. The cave layers are not in the fingerprint (no cave
setting is): a world that changes its layers moves its mouths, as it moves its caves, without the fingerprint moving.

### A cell's site

The lattice is squares of `CellSize` in world X and Y from the world's zero (not from `WorldOrigin`). A cell's site is a
pure function of the seed, the settings, the generated ground and caves, and the conditioning and water gathered over
the cell's gather bounds (`GetCellGatherBounds`: the square grown by `MaxLength`, 2000 uu, R and two voxels); never of
another cell, of the order cells are computed or chunks generate in, or of the thread (`ComputeCell`). The fixed
values are in `VoxelCaveEntranceRules`.

- **Candidates.** Candidate k (0 to `Candidates` - 1) is hashed from the world's noise seed, the cell and k into the
  cell's inner 80 % (`CandidatePoint`). A cell has no site when a number hashed from candidate 0 is at or over
  `Probability`.
- **The ground** of a column is the relief's top (`FVoxelSurfaceQuery::GetReliefTop`) on a world with the 3D relief
  and the generated height elsewhere; under water it is the bed.
- **The column rules**, for a candidate's column and for every shallow step's (below): (a) where the column has water
  (any body, the sea included), its ground stands at least 200 uu over the water's surface (`UnderWater`); (b) no water
  body's footprint lies within 2000 uu (`FVoxelWaterLevels::GetDistanceToBodies`, `WaterBody`); (c) no conditioning
  lies within R + 500 uu: no non-radial zone of strength over 0 whose weight reaches that near, and no line whose reach
  (its widest half width plus its falloff, or its clear width where wider) comes that near (`Conditioning`). Rule (c)
  takes a line at its widest reach, so beside a line that narrows it rejects columns a per-point test of the line's
  profile would pass, never the reverse. The sea counts as water over every column of a plane, so rule (a) keeps every
  mouth and every shallow step 200 uu over sea level.
- **The slope** is taken from central differences of the ground two voxels either way in X and Y; a candidate outside
  `SlopeMin` to `SlopeMax` is rejected (`Slope`).
- **The order.** The candidates that pass are walked from the steepest down (ties by the lower k); the first whose walk
  reaches a cave is the cell's site. A cell none of whose candidates reaches one has no site.
- **The heading** is seeded (`360 x` a hashed number); where the slope is `IntoSlopeMinAngle` or more it is the uphill
  direction of the ground's gradient with a seeded jitter of 15 degrees either way, so the tunnel goes down into the
  rising ground. It is computed in single precision: the gradient is cast to float before the arctangent.
- **The walk.** From the mouth, steps of 150 uu at `DescentAngle` under the horizontal, the heading wandering up to 20
  degrees either way by `FMath::PerlinNoise1D` of a seeded phase plus the length walked over 4000 uu (the quotient
  taken in single precision), while the length is at most `MaxLength` + 1. At each step, in order: under the world's floor
  (`GetWorldBounds().MinZ`) the candidate is dropped (`Floor`); the voxel there without caves and entrances is asked
  (`GenerateVoxelAt` with no caves), and three steps in the open in a row, counted from the third step, drop it
  (`Surfaced`); a step with less than 500 uu of ground over its tube's roof must pass the column rules at its column
  (`ShallowStep`), so a tunnel may pass 5 m or more under a road, a pad, a lake's bed or the sea's, never nearer; a step
  that is solid without the caves and air with them is the arrival. A walk that reaches none is `TooLong`. Tunnels do
  not see each other.
- **The site** (`FVoxelCaveEntranceSite`): the mouth, its slope and heading, the arrival, its depth under the generated
  height, the length, and the tube's axis (`Points`: the mouth lifted by R, then each step to the arrival). A cell's
  result (`FVoxelCaveEntranceCell`) also keeps each candidate's reject and slope for the survey.

A tunnel reaches a cave at the first step whose point is air with the caves: on the test fixture 1 tunnel in 290
opens into a pocket of 41 voxels of cave air and 3 into pockets under 200 voxels, and in a played world a tunnel can
cut into a cave whose ceiling comes within its carve, leaving a gap across its floor (G395).

### The store, and a chunk held for its cells

`UVoxelChunkManager::Initialize` makes the world's store after the world mode (`FVoxelCaveEntrances::Create`: null on
every world the settings do not apply to or turn off) and puts it on every generation request
(`FVoxelNoiseGenerationRequest::CaveEntrances`) and on the scatter manager; `Shutdown` drops it. On a world without a
store nothing below runs: the request's pointer is null, no cell is gathered or computed and the queue holds nothing.

- **The hold.** `ProcessGenerationQueue` asks, before it marks a chunk generating, whether every cell in the reach of
  the chunk's box grown by two voxels is stored (`RequestCaveEntranceCells`; a cell's reach is its square grown by
  `MaxLength`, R and two voxels). If not, the request is put back with the queue's other deferred requests and the
  chunk stays `PendingGeneration`. The loop goes on to the requests behind it, but it stops once 48 requests are put
  back in a tick (a limit shared with the requests deferred for a generation still in flight), and the put-back
  requests are inserted again in the queue's sorted order, so the same front is popped first the next tick: with 48
  or more held at the front, ready requests behind them wait until the front's cells are stored. So a chunk never
  generates before the tunnels that can reach it are known, whatever the order chunks come in. It is latency, not
  starvation: every job started stores its cell, and the front clears as they land.
- **A cell's job.** For a missing cell with no job in flight the game thread makes its context
  (`MakeCaveEntranceContext`: the world mode, the noise, the caves, the store's own sanitised settings, the conditioning
  and the water gathered whole over the cell's gather bounds through the world's height, the water's box grown as the
  3D relief asks) and a worker computes the cell and stores it. `voxel.World.CaveEntrances.CellsPerFrame` (2) jobs start
  a tick at most (a count a tick, not a rate in time) and `voxel.World.CaveEntrances.MaxCellJobs` (4) run at once; the
  nearest chunks' cells start first because the queue asks in its own order. The jobs start only from the queue's
  loop, so none starts on a tick when generation is saturated (`ProcessGenerationQueue` returns before the loop when
  the generation jobs in flight are at their limit). A cell computed twice gives the same result and the first stored
  is kept. The job holds the store and its context, never the chunk manager, and `Shutdown` waits for it.
- **The synchronous request.** `GetGenerationRequestForChunk` (the diagnostics' request) computes the missing cells on
  the calling thread first (`EnsureCaveEntranceCells`), and so does `ListCaveEntrances` for the cells meeting its bounds.
- **The counts.** `GetCaveEntranceStats` (`FVoxelCaveEntranceStats`): the requests put back, the cell jobs started and
  seen stored, the cells computed on the calling thread, the longest and the summed game-thread milliseconds of the
  jobs' contexts, and the jobs in flight now and at most. `voxel.World.CaveEntrances.List` prints them.
- **The store is never emptied** during a world's life. After a flight of 20.4 km over the plan's candidate it held
  330 cells in 272.3 KB, 845 bytes a cell; a cell's computation took 0.035 ms at the median and 0.158 ms at most
  (headless, 100 cells).
- **What a site depends on.** The conditioning and the water bodies registered before the cell's context was
  gathered. On a world with entrances the first contexts are gathered before any generation request is built (the
  first requests wait for their cells), and a stored cell is kept for the world's life: a source registered after a
  cell job started or a cell was computed on the calling thread is not in those cells, and a mouth or a tunnel may
  stand in it. The chunk manager warns of such a source and counts it late (`GetNumLateConditioningSources`) as it
  does a source registered after the first generation request, and its warning then names the cells; nothing computes
  the cells again. A world without a store warns as before, on the requests alone
  (`Streaming.CaveEntrances.LateSource`).

### A chunk's rows and the carve

Each generator builds the chunk's rows from the request's store (`FVoxelChunkEntranceSegments::Build`), as it builds a
chunk's conditioning-line rows: two `FVector4f` a segment of a tube's axis, `[A - ChunkOrigin, R]` and
`[B - ChunkOrigin, 0]` relative to the request's `GetChunkWorldPosition()`, kept when the segment's box grown by R and
two voxels meets the chunk's box, by cell (Y, then X) and then along the tunnel. A cell in the chunk's reach that is not
stored is left out with an error, logged once a store; the hold makes that a bug, and none was logged in the plan's
streamed sessions, suites and gates. A chunk with no row does none of what follows.

At a voxel, with P its position less the chunk's origin in single precision, `VoxelCaveEntranceCarve::SegmentDistance`
takes for each segment `AB = B - A`, `T = saturate(dot(P - A, AB) / max(dot(AB, AB), 1e-6))` and
`length(P - (A + AB * T)) - R`, and the distance is the least over the rows. Where it is under two voxels the density
becomes the lesser of itself and the tube's (`VoxelCaveEntranceCarve::Apply`: the terrain's own
`SignedDistanceToDensity` of the distance). The voxel size in the carve is the world's base voxel size at every LOD.
The carve sits after the cave carve of every material path and before the flags are derived, so a voxel solid before
the caves and air after the tube carries the cave and underground flags as a cave's does, and the water fill keeps a
tunnel under the water level dry, on the CPU and the GPU (`Generation.CaveEntrances.Dry`; the parity test's
`under_level` case).

**The wall material.** After the carve a voxel still solid within 1.5 voxels of the tube takes `CaveWallMaterialID`
when the request has caves on and the cave configuration has `bOverrideCaveWallMaterial`, after the ores and with no
minimum depth (the lip is at the surface), on both generators. Without the override the tube's wall keeps the material
the column's depth gives it, which near the mouth is the surface's (G398: the island's tubes showed grass).

**On the GPU** the carve is a variant of the density shader of its own (`FGenerateVoxelDensityCS::FCaveEntrances`,
`VOXELGEN_CAVE_ENTRANCES`, `CaveEntrances.ush`), chosen for every chunk of a world with a store
(`GPU_PIPELINE.md`). Pinned by `Generation.GPUvsCPUCaveEntranceParity`.

### Who reads a tunnel

- The two generators, from the chunk's rows.
- The single-voxel reader, `FVoxelSurfaceQuery::GenerateVoxelAt` with the store: the rows of the stored cells near the
  point, the point as their origin, the same carve after the caves. It answers the density only: a tunnel's wall
  material is the chunk's. Its readers: `UVoxelChunkManager::IsUnderGeneratedGround` (an arrow's stop over ground not
  yet cooked, which the character plugin takes on a world with the 3D relief or with cave entrances; `CHARACTER_SYSTEM.md`),
  and scatter's voxels past a chunk (`FScatterExtractionContext::CaveEntrances`, set only where a stored tunnel reaches
  the chunk's columns grown by two voxels).
- A reader sees a tunnel only where its cells are stored: nothing computes a cell for a reader. The cells in reach of a
  loaded chunk are stored; an arrow over ground whose cells no request has asked for yet stops at the generated ground.
- The tunnel's own walk asks for the voxel without caves and without entrances.
- The far field beyond the voxel window carves none; a chunk of the window shows the tunnel at every LOD.
- The map shows no mouth, and no POI or marker reads the sites yet.

### What it costs

Measured on the plan's candidate with entrances on against the same world with them off (the plan's section 9):
the GPU generator, which a played world uses, showed no difference in the chord bench (its P95 26.70 against 26.66 ms;
the bench resolves about 10 %), the start was no slower (3.0 against 2.95 s), and scatter's extraction a chunk was the
same. The CPU generator takes 20.3 % longer on a chunk a tunnel crosses (131.78 to 158.62 ms; 13.7 rows a chunk), over
the plan's 15 %, because the distance is taken over every row at every voxel (G393, likely, not confirmed), and 0.2 %
on a chunk no tunnel reaches. The single-voxel reader costs 0.66 µs more a call near tunnels and 0.32 µs more far from
them (G393). After a teleport far away the landing came about 0.1 s later in the median (not significant over four
pairs) and a cell's context took 25 to 50 ms of the game thread once (G394).

### Tests and consoles

Headless: `VoxelWorlds.Generation.CaveEntrances.*` (`VoxelCaveEntranceTests.cpp`: the settings and the fingerprint,
the rule over a window and at its edges, the carve, a tunnel reaching a cave, the dry tube, the wall, a chunk's border,
the reader, a world without sites, a timing measure) and `VoxelWorlds.Streaming.CaveEntrances.*`
(`VoxelCaveEntranceStreamingTests.cpp`: the context, the hold, two orders of chunks, the synchronous request, the
readers, the listing, a world without entrances, a teardown with a job in flight); each file's header lists its tests.
In the editor: `Generation.GPUvsCPUCaveEntranceParity` (`TESTING_STRATEGY.md`). The consoles:
`voxel.World.CaveEntrances.List` and `voxel.World.CaveEntrances.Survey` (`Documentation/EDITOR_CONSOLE_GUIDE.md`); the
List prints each site's `wet=` (its arrival under water) and the Survey's file carries `arrival_wet`.

## The route

`voxel.World.Caves.Route` asks whether a player can walk from a cave mouth, or from any point, down through the
generated caves, and how deep. It is a diagnostic (not in shipping builds), run in a play of a plane or an island
meshed smooth with caves on, and it blocks the game thread for its run (on the demo terrain, a box 800 m across and
260 m down at a cell of 0.75 m: 0.03 s to reach 150 m, and 1.4 s more to check 40 of the path's cells).

- **The cells.** The box is cut into cubes of `grid=` metres (0.75 by default, the demo's voxel), on the lattice of the
  world's voxels when the grid is the voxel size. A cell is open where `FVoxelSurfaceQuery::GenerateVoxelAt`, with the
  world's conditioning, water and cave entrance store gathered once for the box, finds air at its centre more than one
  voxel under its column's generated ground (the relief's top on a relief world), at or above the world's floor and,
  with `dry=1` (the default), under no water. A cell is passable when the cube of `clear=` cells each way about it is
  open (1 by default: 2.25 m at the demo's grid, a player's room).
- **The search** (`FVoxelCaveRoute::Search`, VoxelGeneration, a pure function over an open test) floods the passable
  cells from the start, the lowest first, to the deepest, or with `target=` to the first that far under its ground,
  and takes a shortest path back. `mouth=<x>,<y>` starts at the first passable point of the tunnel of the site whose
  mouth is nearest; a start in rock is snapped to a passable cell within four.
- **The support rule** (on by default, `support=1.5` m) keeps the route where a player can stand. A cell is grounded
  when a cell that is not open lies within the support's depth under its clearance cube (`FVoxelCaveRoute::IsGrounded`).
  A step down is always taken; a step up only onto a grounded cell; a level step onto a grounded cell, or over cells
  that are not grounded while the level steps since the last grounded one stay within `gap=` (1.5 m: a gap strided
  over, or stepping off an edge); the route ends on a grounded cell. A support of S cells bounds an unbroken climb to
  S - 1 cells, so a support of one cell is raised to two with a Warning. `fall=` limits a run of steps down (0: none),
  `rise=` a run of steps up. Without the rule a route runs level through the air over a void, which no player walks.
- **The check.** `check=<n>` compares n path cells, spread along the path, with the voxel nearest each in its chunk
  generated on the CPU from the streaming's own request, and counts the cells that chunk holds solid; at the voxel's
  grid and `clear=1` the count must be 0. A cell whose chunk was not generated is counted apart (`check_unchecked`).
- **The file.** `Saved/Caves/<configuration>_<tag>.json`: the parameters, the start, the deepest cell, the path's
  length, its tallest drop (`longest_fall_m`), its narrowest cube, the check, and each path cell with its depth, its
  open cube, water, whether it is grounded and how far down its floor lies. `vox.WalkRoute` (the game module's) walks
  a pawn along that file as a player walks, with movement input and jumps only, and logs its jumps, its falls and how
  far it got.

What the route does not say: whether a player can come back up. A route down may take drops a player cannot climb
(the pawn's jump reaches about 1.1 m); the way back is a search of its own, from the deep end with one-cell climbs or
from the mouth with one-cell drops (`rise=` or `fall=` at the grid), and a walk of it.

Tests: `VoxelWorlds.Generation.Caves.Route.*` (`VoxelCaveRouteTests.cpp`, the search and the support rule on fields of
cells written in the test; its header lists them) and `VoxelWorlds.Streaming.CaveRoute.OpenRule`
(`VoxelCaveRouteOpenRuleTests.cpp`, the open rule on the entrance tests' plane at a depth of 200 m: the sky, the ground's
skin, rock, a cave, the floor).

## What a deep configuration costs

Two diagnostics, neither in shipping builds:

- `voxel.World.Caves.ChunkCost [x y | pawn] [depths=0,50,150,250] [reps=5] [tag=cost]`: for each depth under a
  column's ground, the chunk holding that point, generated from the streaming's own request on a private CPU generator
  on the game thread, reps times as it is and reps times with caves off (the request's caves and its entrance store
  off), alternated after one untimed generation of each: the median of each, their ratio, the layers the chunk skip lets
  through (`voxel.Gen.CaveLayerSkip`) and the air voxels of each. It writes `Saved/Caves/<configuration>_<tag>.json`.
- `voxel.Stream.GenTimes 1` records, for every chunk generation the streaming stores, the time from its dispatch to its
  result, by generator (CPU or GPU) and by the chunk centre's depth class under its column's generated ground (above,
  0-50, 50-100, 100-200, 200+ m); `voxel.Stream.GenTimes.Report [reset]` prints the count, the median, the 90th percentile
  and the extremes of each (`UVoxelChunkManager::GetGenerationTimeCensus`; `STREAMING_AND_SEAMS.md`, "Generation"). The
  time includes the job's queueing and, on the GPU, the poll that finds the readback done.

What the terrain variety plan's tuned configuration (below) measured on the demo terrain (the plan's section 9, T5d):
on the CPU, 1.35 to 1.91 times the same chunk without caves under the ground (the worst the 50 m chunks that meet three
layers at once), and no more at a ground chunk that is mostly air; on the GPU, one window fill each, the median 1 to 8 %
over the same terrain with `DemoCaveConfig`; in the chord bench, the frame's 95th percentile about 20 % higher, with a
wide spread between rounds. A layer samples its noise for every solid voxel in its depth window, so a chunk's cost
grows with the windows its depths overlap.

## Tuning Guide

- **Larger caves**: lower `Frequency` (e.g. 0.001); for Cheese raise `Threshold` slightly; raise `VerticalScale` over 1
  for flatter caverns, lower it under 1 for taller ones.
- **More caves**: lower `Threshold` for Cheese, raise it for Spaghetti and Noodle; add layers.
- **No surface openings**: raise `MinDepth`, and `DepthFadeWidth` for a softer start.
- **Per biome**: an `FBiomeCaveOverride` with `CaveScale` 0 removes caves from a biome; `MinDepthOverride` pushes them
  deeper.

### A layer that fills its depth window

A layer whose noise carves most of space fills its depth window as one cavern, with pillars where the noise leaves
rock: a Spaghetti or Noodle threshold near 0.5 (the struct's default, which suits Cheese) or a low Cheese threshold.
Its roof is then the window's fade, not the noise:
- The carve is multiplied by a smoothstep over depths `MinDepth - DepthFadeWidth` to `MinDepth`, and a voxel stays
  solid while the carve is under about 0.5. So where the noise carves fully, the roof lies
  `MinDepth - DepthFadeWidth / 2` voxels under the terrain everywhere, parallel to it (flat under flat ground). The
  floor lies `MaxDepth + DepthFadeWidth / 2` down.
- Under the sea, `UnderwaterMinDepth` replaces `MinDepth` per column, so the roof steps down along the coast.
- Under a conditioning line with a minimum cave depth (`FVoxelConditioningLineSurface::MinCaveDepth`; `WORLD_MODES.md`,
  "The surface under a line") every layer's minimum depth is at least the line's on its core, easing back to the
  layer's own across the line's falloff, so a road has no hole in it. It only deepens: applied after the biome
  override and the underwater depth, as the larger of the two (`CalculateCaveDensity`'s `MinDepthUnderLines`, the
  shader's `GpuCaveCarve`), on the CPU, the GPU and in the single-voxel reader (`FVoxelSurfaceQuery::GenerateVoxelAt`).
  Test `VoxelWorlds.Generation.ConditioningLine.CaveUnderLine`.

`VoxelDemo`'s cave configuration was such a layer until 2026-10-20 (Spaghetti at 0.5, depths 20 to 45): the flat
ceilings 1,350 uu under the ground were its roof, not an artefact (G34).

### The demo configuration

`DemoCaveConfig` (`VoxelDemo`, and every review, planet, cubic and seam test configuration that references it) holds
tunnels and caverns:

| Layer | Enabled | Threshold | Frequency | Depth (voxels) | Fade | Vertical scale |
|-------|---------|-----------|-----------|----------------|------|----------------|
| 0 Cheese | yes | 0.33 | 0.00025 | 27 to 60 | 6 | 0.6 |
| 1 Spaghetti | yes | 0.15 | 0.0002 | 20 to 45 | 4 | 0.5 |
| 2 Noodle | no | 0.16 | 0.0003 | 2 to 15 | 3 | 0.45 |

`UnderwaterMinDepth` 25 (both layers start 25 voxels under a seabed), biome 3 cave scale 0. Nothing carves within 16
voxels (1,200 uu) of the ground, so there are no openings at the surface; enabling the Noodle layer would add them.
Under the demo's land about 15% of the rock 16 to 49 voxels down is cave, in 44% of the columns. The Cheese layer's
`MaxDepth` 60 matters: without a floor its caverns went on as deep as the world streams and gave chunks of uniform
rock a surface (about 180 more chunks drawn, 17 to 28% more triangles); with it the caverns fade out by 66 voxels.
History: `WORLD_MODES_REVIEW_PLAN.md` §19.15.

### Tuning a deep configuration

The terrain variety plan's T5d tuned a deeper configuration for the demo terrain at an underground depth of 200 m: a
walkable way from a mouth to 150 m down, and no dark specks seen from the air that the demo's own caves do not make.
It is not applied to `VoxelDemo` yet (the plan's T6); `Scripts/setup_demo_world.py` takes it as a control file's
`caves.layers`. The values (depths in voxels of 0.75 m):

| Layer | Type | Threshold | Falloff | Frequency | Depth (voxels) | Fade | Vertical scale |
|---|---|---|---|---|---|---|---|
| 0 | Noodle | 0.08 | 0.06 | 0.0003 | 40 to 60 | 3 | 0.45 |
| 1 | Spaghetti | 0.15 | 0.1 | 0.0002 | 40 to 120 | 4 | 0.5 |
| 2 | Cheese | 0.25 | 0.05 | 0.00025 | 80 to 293 | 6 | 1.5 |
| 3 | Cheese | 0.3 | 0.2 | 0.00008 | from 240 | 8 | 0.8 |

With `bOverridesOnlyDeepen` on and `UnderwaterMinDepth` 25. What the tuning found:

- **A route needs caverns joined at a player's clearance.** The draft's caves under the tunnels joined only through
  squeezes narrower than the clearance cube. The Cheese layer's lower `CarveFalloff`, lower `Threshold` and
  `VerticalScale` over 1 (wider, flatter, more joined caverns, with floors the support rule calls ground) took the
  route from 73.8 m to 150 m.
- **The specks seen from the air come from caves near the ground.** A layer starting a few metres down shows as holes
  on the coarse meshes at a distance; one starting 15 to 25 m down opens into the walls of ravines and steep faces,
  where the ground falls below the cave (a layer's depth is counted from its own column's ground). Starting the
  shallow layers at 30 m took them away.
- **A layer's window moves as a pair.** Moving `MinDepth` past `MaxDepth` empties the window; move both.
- **Tunnels and noodles meet.** Thick noodles in a window a cave entrance's tunnel crosses stop the tunnel short; a
  lower Noodle threshold (thinner noodles) kept the tunnel's way open.
- **A walker still drops where a tunnel meets a cave** with a ceiling within the tunnel's carve (G395): 20.6 m and 8.8
  m at two of the demo's mouths.

## Underground Classification

Cave carving sets `VOXEL_FLAG_UNDERGROUND` on carved air. After generation, `ApplyUndergroundClassificationPass` (and
its GPU post-pass) extends the flag to further underground air (a column scan) and to solid boundary voxels
(neighbour propagation). Scatter definitions choose where they spawn by `SurfaceLocationMask`
(`EScatterSurfaceLocationFlags`: `Surface`, `Underwater`, `Underground`), read from these flags. See
[UNDERGROUND_CLASSIFICATION.md](UNDERGROUND_CLASSIFICATION.md).

## Performance

- Caves sample noise only for solid voxels (`Density >= 127`) below the surface; a disabled configuration costs
  nothing. On the CPU a heightmap chunk no generated layer can reach makes no cave call ("The layers' rules").
- With the demo configuration CPU generation costs about 8% more a chunk than with the single cavern layer it
  replaced.
