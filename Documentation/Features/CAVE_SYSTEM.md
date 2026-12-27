# Cave System

> State as of 2026-12-26 (the terrain variety plan's T7a: "Entrances" on block worlds, and "The floor" on block worlds
> and at a depth of 0, 2026-12-25; its T5c, 2026-12-16: "The layers' rules" and "The floor"; its T5b: "Entrances"; the
> rest as of code review CR5, 2026-11-02).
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
9. On a world with cave entrances, a chunk a tunnel reaches: the tube's carve and its wall material, which leaves an
   ore voxel its ore ("Entrances", below), then the flags.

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

On a heightmap world, smooth or block, with an underground depth (`UVoxelWorldConfiguration::UndergroundDepth`, D228;
`WORLD_MODES.md`, "The underground depth") the world's floor is its lowered bound, `GetWorldBounds().MinZ`, and the
caves end above it: nothing opens under the floor and no layer is cut open at the stream's bottom.

**At a depth of 0** a world has no floor: a layer that reaches the bound carves through it and opens onto the space under
it, where nothing is loaded (G400, G575). A player who walks off into such a hole falls through unloaded space, dies as
out of the world 20,000 uu under the world's lowest terrain and respawns on the surface 5 s later with the items; the
corpse stays on the ledge it left (seen on a block world: about 130 m in about 5 s; the same on the GPU and the CPU
generator, and with a dedicated server and a client). Two warnings at a world's start name the layers likely to
open the bottom, on a plane or an island, smooth or block:

- **A layer with no greatest depth** (G400): each one the world generates
  (`UVoxelWorldConfiguration::CollectSettingsWarnings`). No tracked world raises it. The class-default cave
  configuration's Cheese layer sets no greatest depth, so a new world with caves on, no depth and a default cave
  configuration raises it at load. Test `VoxelWorlds.Core.WorldConfiguration.CaveDepthWarnings`.
- **A layer whose greatest depth reaches under the bound** (G575, D444):
  `FVoxelWorldModeFactory::CollectCaveBoundWarnings`, in VoxelGeneration because VoxelCore cannot ask for the bounds; the
  chunk manager logs it once its world mode is made. A generated layer warns when
  `ReferenceZ - (MaxDepth + DepthFadeWidth) x VoxelSize` is under `GetWorldBounds().MinZ`. `ReferenceZ` is the water
  level where the world has one, else `SeaLevel + BaseHeight`; the fade counts because the layer carves on through it. The
  ground is taken as standing at `ReferenceZ`, so a layer under lower ground than that can pass the bound with no warning,
  and one that warns may meet no cave there. The threshold is the bound, while the hole opens where the loaded chunks
  end: the streaming window reaches a chunk under the bound, rounded to a layer (in the world of G575 the bound is
  Z -12000, the loaded chunks end at Z -19200 and the fall began from a ledge at Z -19035), so in that respect the
  warning is on the cautious side. The sentence names the layer's reach, the greatest depth and the fade together.
  `Review_Cubic`, whose caves end 45 m down, raises neither; it is the only tracked world at a depth of 0 that was
  started and checked for this warning. Test `VoxelWorlds.WorldModes.Floor.CaveBoundWarnings`.

An island that sets a depth warns that its caves run under its boundary wall, naming the depth as held (at most 1000 m;
G399; `CollectSettingsWarnings`, the same test as the first; no tracked world raises it).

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
`.FloorReader` (the single-voxel reader against the chunk in the fade), both on a smooth and on a block world; the parity
cases "Caves floor", "Caves floor blocks" and "Entrances floor"; the extra digest's case `floor`.

## Entrances

Cave entrances (the terrain variety plan's T5b, D227 and D241; `Documentation/TERRAIN_VARIETY_PLAN.md`, section 6.6) are
seeded tunnels from the surface, each ending in a cave of the layers: at most one a cell of a lattice, placed on the
steepest ground the cell offers. Since the plan's T5e (D245, D246; section 6.6.1) a tunnel arrives only where the cave's
floor lies within a short drop of the tube's floor, so a walker can step down into the cave and back up, and each
candidate is walked on several headings, the deepest arrival kept. Since T5f part 2 (the rule's version 3; D247, D250,
D251) an arrival that ends in a pocket is refused, and a cave that cuts a tunnel's floor off the rule's floor lines is
part of the cave, accepted. The tunnel is a carve of its own beside the caves: the cave math above is not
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
| `Candidates` | 32 | 1 to 32 | how many places a cell tries, the steepest first |
| `Probability` | 1 | 0 to 1 | the chance that a cell has an entrance at all |
| `DescentAngle` | 30 | 10 to 60 | how steeply a tunnel descends, in degrees under the horizontal |
| `MaxLength` | 20000 | 600 to 60000 | the longest a tunnel runs before it reaches a cave, in uu |
| `Width` | 350 | two voxels to 1600 | the tunnel's width (its radius R is half) |
| `SlopeMin`, `SlopeMax` | 0, 90 | 0 to 90 | the slopes, in degrees, a mouth may open on |
| `IntoSlopeMinAngle` | 10 | 0 to 90 | from this slope a tunnel heads up the slope, into the rising ground |
| `ArrivalDrop` | 100 | half a voxel to 400 | the most a cave's floor may lie under or over the tube's floor where the tunnel meets it, in uu (under a pawn's jump of about 113 uu) |
| `Headings` | 8 | 1 to 8 | how many headings each candidate is walked on, the deepest arrival kept |
| `ClearRadius` | 600 | 0 to 3000, and to `MaxLength` less 800 uu (G441) | the radius, in uu on the ground's plane, of the capsule along the tunnel's first 8 m inside which scatter places nothing on the ground (D249; 0: nothing cleared) and, on a block world, no voxel tree is planted (D435) |
| `ClearFeather` | 0 | 0 to 3000, and so that `ClearRadius` plus it is at most `MaxLength` less 800 uu | the width, in uu on the ground's plane, of a band past `ClearRadius` in which scatter thins toward the capsule's edge: a point's spawn weight times the smoothstep of how far into the band it lies (G417; 0: the hard edge of before) |

How the cost scales away from the defaults (arithmetic from `GetCellsInReach`, not measured): a chunk waits for the
cells within its reach, a span on each axis of the chunk's side and four voxels plus twice (`MaxLength` + R + two
voxels), so about (that span / `CellSize`) squared cells, rounded up to whole cells: 4 to 9 at the defaults (a chunk of
3200 uu, voxels of 100 uu), 81 to 100 at a `CellSize` of 5000, and 625 to 676 with a `MaxLength` of 60000 as well.
Each cell is a context gathered on the game thread, `voxel.World.CaveEntrances.CellsPerFrame` a tick, and each chunk's
rows and each single-voxel read walk the cells in reach.

The defaults of `Candidates`, `Width` and `Headings` are the user's (2026-12-17, under D246), measured on the plan's two
candidate worlds (8 by 8 km, 715 cells; section 9 of the plan). Before the floor rule, 16 candidates held 484 cells with
a mouth on plain land and 487 on relief, 24.0 % and 72.1 % of them on ground of 15 degrees or more (from 5.5 % and
27.8 % at one candidate). The floor rule refuses many headings, and at a 4 m tube, 5 headings and 16 candidates the
cells fell to 453 and 450 and the steep shares to 15.7 % and 55.3 %; of the variants measured only 3 m and 3.5 m tubes
at 8 headings and 32 candidates kept both within the plan's band (2 % of the cells, 2 points of the share). At the
defaults, under the rule's version 2: 487 cells and 24.6 % on plain land, 485 and 72.0 % on relief. Under version 3
(T5f part 2): 484 cells and 22.7 % on plain land, 482 and 68.3 % on relief, relief's share 1.7 points under the band's
range of 69.96 to 73.96 %; the user accepted version 3 as measured (D251). Most of the fall is the two corrected
measures (G425, G426: relief 68.7 % with the pocket refusal off), the refusal itself moving the share by +0.05 points
on plain land and -0.48 on relief. `Candidates` and `Headings` sit at their
limits. A cell's rule then takes 4.07 ms at the median (13.76 at the 90th percentile) on plain land and 13.35 ms (41.86)
on relief (the survey's measure; version 2), against 0.111 and 0.580 ms by the same measure before the floor rule; it
runs once a cell, on a worker. Version 3's cost is under "A cell's site", below. The moved
defaults move the values of a cave configuration asset that never saved its own.

They apply (`FVoxelCaveEntrances::AppliesToWorld`) to an infinite plane or an island, meshed smooth or as blocks (blocks
since the plan's T7a, D435; "On a block world", below), whose caves are on (the world's `bEnableCaves`, a cave
configuration whose own `bEnableCaves` is set, at least one enabled layer). A planet ignores them, and so does a world
with no enabled cave layer: `CollectSettingsWarnings` gives one warning for each case, and the world has no store and no
term. Where they apply and are on, the save fingerprint gets the term `CaveEntrances=3:<crc>` (`GetFingerprintTerm`: the
version, 2 since the floor rule moved the sites and 3 since T5f part 2's pocket refusal and its two corrected measures
moved them again, and a CRC of the sanitised settings' `Describe`, which holds the bound and the headings but not
`ClearRadius` or `ClearFeather`), so a save made without them, with other settings or under an earlier version of the
rule, is refused. On a block world the raise follows the term, `:L<voxels>` (`:L2` at a voxel of 75 uu; nothing where
the raise is 0), so a save made with another raise is refused too. A block world whose cave configuration already had
entrances on was ignored, with a warning, before T7a and had no term; it has one now, so a save of it made before is
refused (the file is kept). No tracked block world has entrances on. `ClearRadius` changes no voxel on a smooth world;
on a block world with voxel trees it changes which trees a chunk plants, and it is still not in the fingerprint, as the
tree settings (the density, the templates) are not: a save loads over a changed radius, and trees come or go about the
mouths. A world with entrances off has no term, and its fingerprint is the one it had. The cave layers are not in the
fingerprint (no cave setting is): a world that changes its layers moves its mouths, as it moves its caves, without the
fingerprint moving.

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
  and the generated height elsewhere; under water it is the bed. A block world with the relief reads the same continuous
  top, not the made top of its blocks (G595); on the candidate with everything on 429 sites were checked and none failed,
  and the three mouths looked at, where the relief moves the ground 150 uu or more, were open to it.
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
- **The order.** The candidates that pass are walked from the steepest down (ties by the lower k); the first with any
  heading that arrives, and since version 3 an arrival that is not a pocket, is the cell's site (D241 holds). A cell
  none of whose candidates arrives has no site.
- **The heading** is seeded (`360 x` a hashed number); where the slope is `IntoSlopeMinAngle` or more it is the uphill
  direction of the ground's gradient with a seeded jitter of 15 degrees either way, so the tunnel goes down into the
  rising ground. It is computed in single precision: the gradient is cast to float before the arctangent.
- **The headings** (D246). A candidate is walked on `Headings` headings: index 0 is the heading above, index i is turned
  by 40 degrees times ceil(i / 2), to one side for odd i and the other for even (`VoxelCaveEntranceRules::HeadingTurnDegrees`),
  each with a wander phase of its own (the candidate's phase plus 37 times the index). Of the headings that arrive, the
  one whose arrival lies deepest under the generated height at its column is the candidate's tunnel; ties go to the lower
  index. Since version 3 (D247, G418) the arrivals are taken deepest first, ties by the lower index, and the first that
  `FVoxelCaveEntrances::IsPocket` does not answer `Pocket` is kept; a candidate all of whose arrivals are pockets is
  refused as `Pocket` and the cell goes on to its next candidate (`VoxelCaveEntranceRules::bRefusePockets`, on; the
  context's `bRefusePockets` lets a test or the survey clear it). The check reads only the cell's own inputs, so a cell
  gives the same site alone, twice or after its neighbours. At the defaults, under version 2, 237 of 487 cells on the plain candidate keep their steepest candidate (240 of 485 on relief),
  against 468 of 484 before the floor rule: the steep share holds because more candidates and headings are tried, not
  because the steepest arrives.
- **The walk.** From the mouth, steps of 150 uu at `DescentAngle` under the horizontal, the heading wandering up to 20
  degrees either way by `FMath::PerlinNoise1D` of a seeded phase plus the length walked over 4000 uu (the quotient
  taken in single precision), while the length is at most `MaxLength` + 1. At each step, in order: under the world's floor
  (`GetWorldBounds().MinZ`) the candidate is dropped (`Floor`); the voxel there without caves and entrances is asked
  (`GenerateVoxelAt` with no caves), and three steps in the open in a row, counted from the third step, drop it
  (`Surfaced`); a step with less than 500 uu of ground over its tube's roof must pass the column rules at its column
  (`ShallowStep`), so a tunnel may pass 5 m or more under a road, a pad, a lake's bed or the sea's, never nearer; a step
  that is solid without the caves and air with them is a step in a cave, an arrival only where the floor below allows.
  A walk that reaches none is `TooLong`. Tunnels do not see each other.
- **The floor** (D245). Every read is of the grid voxel the chunks hold (`VoxelCaveEntranceLattice`: the voxel of index G
  stands at `WorldOrigin` + G times the voxel size), never of a point between voxels: a rock shell thinner than a voxel
  over a cave is rock to an exact point and a hole in the chunk. At every half step (`StepLength` / 2) the tube's floor is
  probed under the centre line and, with `VoxelCaveEntranceRules::bProbeTubeSides` (on), at half the radius to either
  side on the round floor (the radius times the root of 3/4 under the axis). The first voxel under the floor that the
  tube does not carve is an opening where it is air with the caves: onto a cave where it is rock without them, onto the
  open where it is air without them. Its column is then read down a voxel at a time and the drop measured from the floor
  to the first solid voxel's top face. A drop over `ArrivalDrop`, onto a cave or the open, refuses the heading
  (`CaveDrop`, `OpenDrop`); an opening onto a cave within it is an arrival through the floor; one onto the open within it
  is passed over. At a step in a cave the cave's floor must lie within the bound under the tube's floor
  (`NoCaveFloor`) and must not stand over it by more (`CaveFloorHigh`). An opening under the first half step, with no
  step before it to end at, refuses the heading (`FirstHalfStep`). A through-floor arrival is read again with the tube
  the tunnel ends with (no next segment carves) and must open up its column into it. The scan stops at the bound, so the
  bound is met in steps of a voxel (75 uu on the plan's candidates and on the test fixture). A going-on step is probed
  with the next segment as a ray, which can refuse a heading the end's tube would accept: it costs headings, not
  correctness. Since version 3 a middle arrival's drop (an opening met at the half step past the tube's last point) is
  measured from the end cap's real bottom, the lowest point the end tube's carve removes in the opening's grid column,
  found by bisection (G425; under version 2 from a floor 50 uu or more under it, so the real drop passed `ArrivalDrop`
  by 4 to 87 uu at the fixture's 66 middle arrivals). That lowest point is found on the bare capsule, without the world
  floor's fade, so near a world floor the drop it measures is lenient (G450). The walk's test of a tube voxel
  (`VoxelCaveEntranceCarve::CarvesToAir`, `VoxelCaveEntranceCarve::LeavesAir`) takes the world floor's fade as the
  chunk does (G426), and so do `FVoxelCaveEntrances::ProbeFloor`, the full-width read and the survey's read of the
  chunks (through `FVoxelCaveEntrances::GetFloorFadeAt`); on a world with no floor nothing changes.
- **A refused heading** has its kind (`EVoxelCaveEntranceFloorRefusal`) for the survey; a candidate none of whose headings
  arrives keeps `NoFloor` if the floor refused any of them, else the first heading's reject.
- **The site** (`FVoxelCaveEntranceSite`): the mouth, its slope and heading, the heading's index, whether it arrived
  through its floor, the arrival, its depth under the generated height, the length, and the tube's axis (`Points`: the
  mouth lifted by R, then each step to the arrival; through the floor the arrival is the cave's voxel under the opening
  and `Points` end at the step over it). A cell's result (`FVoxelCaveEntranceCell`) also keeps each candidate's reject
  and slope for the survey.

What a tunnel arrives in, at the defaults on the plan's candidates, under version 2: 261 of 487 plain sites and 249
of 485 relief sites arrive through the floor (under version 3, 162 of 484 and 168 of 482: G425 refuses most middle
arrivals); the arrivals lie 35.6 m deep at the median on plain land (39.7 m on relief), and 14 dry ones
of 60 m or more in the window (20 on relief), against 51 (55) before the floor rule: a deep arrival usually stood in a
tall cave, which the rule refuses. The tunnels are 69.0 m long at the median (75.0 m), and 25 (21) arrive under water.
Under version 2 the rule asked for a floor, not for a cave that goes on: 9 plain tunnels and 19 relief ones ended in a
pocket of cave air that reaches no further than R + 2V from the axis (G418). Since the plan's T5f there is one pocket definition (G419):
`FVoxelCaveEntrances::FillPocket`, a 6-connected fill on the voxel grid from the arrival's nearest voxel over any
cave-air test, answers `Open` (a cave voxel past R + 2V of the tube's axis), `Pocket` (the fill ran out of cave air
first), `Capped` (it held its cap of voxels first) or `NotCaveAir` (the start is not cave air).
`FVoxelCaveEntrances::IsPocket` is that fill over the single-voxel reader without the tunnels, and the tests run it over
the CPU's chunks too: the two agree at every site of the fixture's windows (`PocketChunks`). The cap grows with the
tube (`VoxelCaveEntranceRules::PocketFillCap`) and is held to a ceiling of 16384 voxels
(`VoxelCaveEntranceRules::PocketFillCeiling`, G430), so a fill on a small voxel answers `Capped` where the formula's cap
would have let it tell. The fill stops as soon as it holds the cap, so a verdict can change from `Open` to `Capped` only
at the cap. On the fixtures (a cap of 575 voxels held) a fill looked at 58 voxels at the median and 179 at the most;
how near the cap a fill came was not recorded. Since version 3 the rule asks it (above): no site of either
candidate's window ends in a pocket (15 plain and 19 relief candidates refused as `Pocket`; with the refusal off 18 and
21 sites would), and none of the fixture's windows does (`Pockets.Refused`).

What a pocket check costs, for a rule that would refuse pockets (the fixtures' 361 sites, one call a site on its kept
arrival, headless, serial): 66 µs a call at the median and 262 µs at the greatest, against 0.879 ms for a median cell's
rule at 8 headings. The bound from the fill's code is about 4.1 to 4.9 ms a call (at most five times the cap and two
voxels looked at, two reads each) and about 1.06 to 1.27 s a cell (8 headings by 32 candidates, every arrival a thin
fill at the cap, every one refused); nothing measured comes near it. Not measured: the voxels a fill holds and the
arrivals a cell has.

What the refusal costs, as built (`VoxelWorlds.Generation.CaveEntrances.Timing`: the same 100 cells, 32 candidates and 8
headings, without and with the refusal alternated in one process, the flag set on every run, eight pairs kept): a
cell's rule 0.963 ms at the median without it and 1.055 ms with it, a ratio of 1.095 against the plan's limit of 1.10,
the refusal slower in every pair by 0.05 to 0.11 ms; none of the 100 cells needed a second check on its site's
candidate. The true ratio is at that or a little over it: a candidate refused as a pocket before the site's also pays
a check, which the count leaves out, and the arm without the refusal is the new code with its flag off, which still
collects and sorts the arrivals. In the editor (one survey of each candidate's window, not alternated, so reported and
not judged) a cell's median went from 3.93 to 4.58 ms on plain land and from 13.53 to 15.73 ms on relief against
version 2 (+16.5 % and +16.2 %), of which the refusal is +4.0 % and +1.4 % (against the same play's survey with
`pockets=0`).

**The tube's floor across its full width** (G433; the survey's `check=`). `FVoxelCaveEntrances::ProbeFloorWidth` reads a
checked site's floor in the generated chunks across the tube's whole width: a column at every voxel across at each
station, cut where no solid voxel (rock with the caves and without the tunnels) lies within the drop's bound and a
voxel's tolerance under the floor. So a hole shallower than 1.75 m under the floor (at `ArrivalDrop` 100 uu and a voxel
of 75 uu) is not a cut. It has two measures, the floor in the column read (the round floor, the lowest point the carve
removes there) and the floor under the axis (the centre measure), and classes each cut: underground (the opening's voxel
is rock without the caves: a cave's) or at the surface; at the join (under 1.5 m back from the arrival) or before it;
on the rule's three lines (`on_probed_lines`, 0 on every window read) or within half the radius on none of them
(`between_lines`). Columns beside the tube are not read (`outside_tube`), a column under two stations is read once
(`shared_columns`), and a site whose opening matches both or neither of the rule's floor points is counted
(`arrival_ambiguous`, `arrival_unmatched`). `at_join` is the designed opening's surroundings, not a count of defects,
and the split at the join holds only for the sites that are not `arrival_unmatched`. It is a diagnostic and fails
nothing. A whole window of the plan's candidates (715 cells, `check=1000`) takes 246 s on plain land and 277 s on
relief; the counts are in the plan's section 9 (T5f parts 1 and 2: under version 3, 93 of 484 plain sites and 108 of
482 relief sites have a cut by the round measure, all of them deeper than 1 m, 2.79 and 2.33 m at the median). Such a
cut is accepted (D250; G433 closed): a cave that cuts a tunnel's floor off the rule's three floor lines is part of the
cave, which is what an entrance is for. The rule adds no line, nothing fills the cut, and no smooth ramp in or out is
promised; a mechanic that helps a stuck player, or leaves them to their fate, is later work. A route gate may end at
an understood drop, a cut this read lists for the site. The read keeps only the deepest cut of each measure a site and
no tube points, so a cut's place is rebuilt on the straight line from the mouth to the arrival (G451). The read, the
rule's own probe and `FVoxelCaveEntrances::ProbeFloor` measure the floor as the axis less R, while in a vertical column
the carve's floor lies R / cos(descent) under the axis (27 uu lower at the default 30 degrees): the rule errs strict,
never loose (G434, open under D250 with G436).

### The store, and a chunk held for its cells

`UVoxelChunkManager::Initialize` makes the world's store after the world mode (`FVoxelCaveEntrances::Create`: null on
every world the settings do not apply to or turn off) and puts it on every generation request
(`FVoxelNoiseGenerationRequest::CaveEntrances`) and on the scatter manager; `Shutdown` drops it. On a world without a
store nothing below runs: the request's pointer is null, no cell is gathered or computed and the queue holds nothing.

- **The hold.** `ProcessGenerationQueue` asks, before it marks a chunk generating, whether every cell in the reach of
  the chunk's box grown by two voxels is stored (`RequestCaveEntranceCells`; a cell's reach is its square grown by
  `MaxLength`, R and two voxels). On a world with voxel trees (a block world only) that box is grown further in X and Y
  by the trees' source reach, the chunks a tree that reaches this one may be planted in
  (`UVoxelChunkManager::GetCaveEntranceHoldBox`), so a chunk and its neighbours refuse the same trees. If not, the
  request is put back with the queue's other deferred requests and the chunk stays `PendingGeneration`. The loop goes on
  to the requests behind it, but it stops once 48 requests are put back in a tick (a limit shared with the requests
  deferred for a generation still in flight), and the put-back requests are inserted again in the queue's sorted order,
  so the same front is popped first the next tick: with 48 or more held at the front, ready requests behind them wait
  until the front's cells are stored. So a chunk never generates before the tunnels that can reach it are known,
  whatever the order chunks come in. It is latency, not starvation: every job started stores its cell, and the front
  clears as they land.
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
  330 cells in 272.3 KB, 845 bytes a cell (before the floor rule). A cell's computation took 0.035 ms at the median
  before the floor rule and 0.865 ms at the defaults (2.052 at the 90th percentile; headless, the test fixture's voxel
  of 75 uu); on the plan's candidates 4.07 and 13.35 ms at the median (above).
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
two voxels meets the chunk's box, by cell (Y, then X) and then along the tunnel; on a block world each kept segment is
followed by its raised copies ("On a block world", below). A cell in the chunk's reach that is not
stored is left out with an error, logged once a store; the hold makes that a bug, and none was logged in the plan's
streamed sessions, suites and gates. A chunk with no row does none of what follows.

At a voxel, with P its position less the chunk's origin in single precision, `VoxelCaveEntranceCarve::SegmentDistance`
takes for each segment `AB = B - A`, `T = saturate(dot(P - A, AB) / max(dot(AB, AB), 1e-6))` and
`length(P - (A + AB * T)) - R`, and the distance is the least over the rows. On the CPU (G393) a chunk's build also
keeps each row's box, the segment's box grown by R, two voxels and a small margin, and
`FVoxelChunkEntranceSegments::DistanceAt` skips a row whose box does not hold the voxel: the carve uses the distance only
under two voxels, so every value it uses is the same (`Generation.CaveEntrances.ChunkHash` equal before and after;
`.RowBoxes`: 245502 points, 0 differing, 99.10 % of the pairs skipped). It is exact while the carve's voxel size is no
larger than the store's, as it is today. The other builds (the single-voxel reader's, scatter's) leave the boxes empty
and test every row. The shader has no twin of it. Where it is under two voxels the density
becomes the lesser of itself and the tube's (`VoxelCaveEntranceCarve::Apply`: the terrain's own
`SignedDistanceToDensity` of the distance). The voxel size in the carve is the world's base voxel size at every LOD.
The carve sits after the cave carve of every material path and before the flags are derived, so a voxel solid before
the caves and air after the tube carries the cave and underground flags as a cave's does, and the water fill keeps a
tunnel under the water level dry, on the CPU and the GPU (`Generation.CaveEntrances.Dry`; the parity test's
`under_level` case).

**The wall material.** After the carve a voxel still solid within 1.5 voxels of the tube takes `CaveWallMaterialID`
when the request has caves on and the cave configuration has `bOverrideCaveWallMaterial`, after the ores and with no
minimum depth (the lip is at the surface), on both generators. A voxel an ore vein gave its material keeps its ore: an
ore is never replaced by a cave wall material, at a tube's wall as at a noise cave's, where the ores run after the
override (tests `Generation.CaveEntrances.WallOres`, `Generation.Caves.WallOres`). Without the override the tube's wall keeps the material
the column's depth gives it, which near the mouth is the surface's (G398: the island's tubes showed grass).

**On the GPU** the carve is a variant of the density shader of its own (`FGenerateVoxelDensityCS::FCaveEntrances`,
`VOXELGEN_CAVE_ENTRANCES`, `CaveEntrances.ush`), chosen for every chunk of a world with a store
(`GPU_PIPELINE.md`). Pinned by `Generation.GPUvsCPUCaveEntranceParity`.

### On a block world

Since the terrain variety plan's T7a (D435, D445) a plane or an island meshed as blocks generates the entrances its cave
configuration turns on. The rule, its checks and its values are the smooth world's. In the headless fixture the sites
are the smooth twin's (`Generation.CaveEntrances.BlockSites`: 287 of 287). In a world they may not all be: over
the candidate's 8 km the plan's spike found 456 of the twin's 457, the one difference likely water and not traced
(`Documentation/TerrainVariety/T7A_BLOCK_SPIKE.md`, section 4.3); the block world built now has the spike's 456, and was
not compared with the smooth twin again. Three things are a block world's own.

- **The raise.** Blocks round a tube's top down to whole steps, which leaves places too low for a standing player (176
  uu) at the default width. So the rows of a block world hold each segment again, raised a voxel at a time
  (`VoxelCaveEntranceRules::BlockHeadroomVoxels`: the least number of voxels that covers 150 uu, and never more than fit
  in the rule's `ShallowCover` of 500 uu: 3 voxels at 50 uu, 2 at 75 and 100, 1 at 200 and at 500, none over 500). Every
  column the tube opens gains that many open blocks over its top; the floor, the width and the sites do not move. It is
  more rows and no other formula, the same for both generators, so neither the carve nor the shader has a block path.
  The cap keeps a ceiling from breaking out of the ground over a column the rule did not test for water and
  conditioning. The rule, `FVoxelCaveEntrances::ProbeFloor`, the survey's checks and
  `VoxelCaveEntranceCarve::CarvesToAir` read the tube without the raise. A smooth world's store has none, and its rows
  are what they were.
- **What it gives.** In the fixture's window (`.BlockHeadroom`, every 25 uu along the centre lines, 34 uu about them)
  the least room between floor and ceiling is 375 uu at a voxel of 75 uu and 300 at 100; without the raise 225 and 100.
  At the place where the plan's spike stopped a walker (mouth steep1 of the candidate world) it is 375 uu on the centre
  line and 300 over the step, where the spike had 225 and 150. The raise also makes an opening taller and its cutting
  longer: at the six mouths looked at, 11 to 41 ground columns open to the sky where the tube alone would open 8 to 29.
- **At a voxel of 100 uu the room is bounded, not guaranteed** (G585). A block is carved by its lower corner, so a side
  block can keep a corner up to 6.1 uu inside a standing player's circle: at 16 of 18,786 samples read, and one of 1,259
  partly open samples has under 200 uu of room. It is the tube's width, not the raise (19 samples without it); a wider
  `Width` removes it. At 75 uu there is none. The centre line itself is never solid at either size.
- **Voxel trees keep off a mouth** (`SCATTER_SYSTEM.md`, "Voxel Tree Injection"): no tree is planted whose trunk's base
  voxel lies within `ClearRadius` of the segment scatter clears about. `ClearFeather` thins no tree. The crown is not
  tested, so one rooted outside the radius can hang over an opening (G586).

The collar of cave wall material within 1.5 voxels of the tube is drawn on blocks too. The candidate worlds of these
measurements have blocks of 75 uu, one seed, a `ClearRadius` of 300 uu and a `ClearFeather` of 600.

### Who reads a tunnel

- The two generators, from the chunk's rows.
- The single-voxel reader, `FVoxelSurfaceQuery::GenerateVoxelAt` with the store: the rows of the stored cells near the
  point, the point as their origin, the same carve after the caves. It answers the density only: a tunnel's wall
  material is the chunk's. Its readers: `UVoxelChunkManager::IsUnderGeneratedGround` (an arrow's stop over ground not
  yet cooked, which the character plugin takes on a world with the 3D relief or with cave entrances; `CHARACTER_SYSTEM.md`),
  and scatter's voxels past a chunk (`FScatterExtractionContext::CaveEntrances`, set only where a stored tunnel reaches
  the chunk's columns grown by two voxels). Both read a block world's raise, as the chunks have it.
- The voxel tree injector and the tree queries on a block world, the mouths' clear segments from the stored cells
  (`FVoxelCaveEntrances::GatherClearSegments`, `UVoxelChunkManager::GatherTreeClearings`). A tree query over ground
  whose cells are not stored yet (no chunk loaded near it) can name a tree that will be refused when its chunk
  generates.
- Scatter's cleared area about a mouth (G396, D249; `SCATTER_SYSTEM.md`): a capsule of `ClearRadius` from the mouth to
  8 m along the tunnel's first step in the ground's plane (`ScatterEntranceClearLength`), for the sites of the stored
  cells whose capsule reaches a chunk's columns, read from the store and not from the chunk's rows. `ClearRadius` is
  held to `MaxLength` less 800 uu so that the cells a chunk waits for hold every such site (G441). Past the capsule,
  `ClearFeather`'s band thins scatter toward its edge (G417), and the sites gathered for a chunk are those whose capsule
  and band reach it.
- A reader sees a tunnel only where its cells are stored: nothing computes a cell for a reader. The cells in reach of a
  loaded chunk are stored; an arrow over ground whose cells no request has asked for yet stops at the generated ground.
- The tunnel's own walk asks for the voxel without caves and without entrances.
- The far field beyond the voxel window carves none; a chunk of the window shows the tunnel at every LOD.
- The map shows no mouth, and no POI or marker reads the sites yet.

### What it costs

Measured on the plan's candidate with entrances on against the same world with them off (the plan's section 9):
the GPU generator, which a played world uses, showed no difference in the chord bench (its P95 26.70 against 26.66 ms;
the bench resolves about 10 %), the start was no slower (3.0 against 2.95 s), and scatter's extraction a chunk was the
same. The CPU generator took 20.3 % longer on a chunk a tunnel crosses (131.78 to 158.62 ms; 13.7 rows a chunk), over
the plan's 15 %, because the distance was taken over every row at every voxel; with the row boxes (above) it takes
6.05 % longer (the median of three runs) and 5.23 % at the defaults of T5e, and 0.2 % on a chunk no tunnel reaches. The
single-voxel reader costs 0.66 µs more a call near tunnels and 0.32 µs more far from them (measured before T5e). After
a teleport far away the landing came about 0.1 s later in the median (not significant over four pairs) and a cell's
context took 25 to 50 ms of the game thread once (G394). With the floor rule (the plan's T5e, the plain candidate, one
editor, eight alternated pairs): T5e's defaults against T5b's (a 4 m tube, 5 headings, 16 candidates), the landing
0.477 against 0.463 s (+3.0 %, the new lower in 4 of 8 pairs), the first chunk 0.376 against 0.319 s (+18 %), the start
2.815 against 2.79 s; 8 headings against 1 on the chord bench, no measurable cost (the frame P95's median +0.6 %).
`voxel.World.CaveEntrances.CellsPerFrame` at 8 against 2: the landing 0.398 against 0.432 s in the median, 8 lower in 4
of 8 pairs, under the six pairs the plan asked to move the default; it stays 2 (G394).

**On a block world** (T7a, 2026-12-26; the candidate with blocks of 75 uu, a depth of 200 m and voxel trees, against its
twin with the entrances off; one machine, no other editor or suite running; the plan's section 9 has the tables):

- **The frame** on a flight of 400 m at 15 m/s past five mouths, GPU generator, eight pairs: P95 19.43 ms off and 19.83
  on, P99 23.37 and 24.43. The pairs' own spread is larger than the difference, so its size is not settled; the
  entrances were higher in 7 of 8 pairs at both. The median is held at 60 a second and shows nothing. Loaded chunks and
  voxel memory: no difference found (the pairs resolve about 9 chunks and 11 MB).
- **A far teleport to a mouth** on the GPU generator: the ground 2 frames later (12 against 10 in the median; 0.03 to
  0.05 s in a play's mean). The time until every mesh is in is not settled.
- **The mesh:** 4.6 % more triangles in the 19 chunks six tunnels cross (255,764 against 244,498), 0.11 % or less over
  the loaded window.
- **The CPU generator**, which a dedicated server uses: 135.7 ms a crossed chunk without entrances, 142.9 with the tube
  alone, 151.4 with the raise (headless, 64 chunks, which take in those a tunnel only clips). In the world a chunk with
  the tunnel through its middle takes 37 ms more (26 to 52) on about 138, one a tunnel crosses beside it 15 more, one no
  tunnel crosses nothing found. The raise triples the rows (2,352 against 769) and about doubles what the tube costs.

Not measured: the frame inside a tunnel or across many mouths, a landing on the CPU generator, a crossed chunk's own GPU
and meshing times, and what the wider hold box costs by itself.

### Tests and consoles

Headless: `VoxelWorlds.Generation.CaveEntrances.*`, in three files since T5f (G429). `VoxelCaveEntranceTests.cpp`: the
settings and the fingerprint, the carve, the dry tube, the wall, a chunk's border, the reader, a world without sites, a
timing measure, the row boxes (`ChunkHash`, `RowBoxes`), a block world's raised rows (`HeadroomRows`; `Dry` and `Reader`
run on a smooth and on a block world). `VoxelCaveEntranceRuleTests.cpp`, the rule's: over a window
and at its edges, the steepest candidate and candidate 0, the regions, the shallow steps, the headings (`Headings`), the
floor read again by code that shares none of the walk's (`Floor`), a tunnel reaching a cave (`ReachesCave`, which counts
and logs the pockets and fails only at 5 % of a window's sites by `IsPocket`'s count), the pocket check's four answers
(`PocketStates`), the two pocket fills compared at every site (`PocketChunks`), the fill's ceiling (`PocketCeiling`),
the kept rank (`KeptRank`) and since version 3 the refusal (`Pockets.Refused`: both windows computed with it off and
on, no site a pocket with it, every other site the same) and a block world's sites against its smooth twin's
(`BlockSites`). `VoxelCaveEntranceFloorTests.cpp`: the floor and the arrival
read in chunks the CPU generator makes (`FloorInChunks`), the floor across its full width (`FloorWidth`), a middle
arrival's drop from the cap's bottom with a walk again at the bound (`FloorMiddleArrival`, which rests on one site of
the window, cell (3, 9)) and the walk's test of a tube voxel against the chunk in the floor's fade
(`FloorFadeAgreesWithChunk`), and a block tunnel's room for a standing player at voxels of 75 and 100 uu with the raise
and without it (`BlockHeadroom`). `VoxelTreeClearingTests.cpp` has the clear segments (`ClearSegments`) and the trees
they refuse (`VoxelWorlds.Generation.Trees.MouthClearing`). The helpers they share are in
`VoxelCaveEntranceTestHelpers.h`, with the fixture's main window computed once for the tests that read it, each
checking the window's `Describe` and seed against its own context. And `VoxelWorlds.Streaming.CaveEntrances.*`
(`VoxelCaveEntranceStreamingTests.cpp`: the context, the hold, two orders of chunks, the synchronous request, the
readers, the listing, a world without entrances, a teardown with a job in flight, the hold, the two orders and the
readers on a smooth and on a block world; and `TreesOffMouths`, the trees about every mouth of a window and two orders
of chunks); each file's header lists its tests. In the editor: `Generation.GPUvsCPUCaveEntranceParity`
(`TESTING_STRATEGY.md`). The consoles: `voxel.World.CaveEntrances.List` and `voxel.World.CaveEntrances.Survey`
(`Documentation/EDITOR_CONSOLE_GUIDE.md`); the List prints each site's `wet=` (its arrival under water) and the Survey's
file carries `arrival_wet`; since T5e the Survey takes `drop=`, `headings=` and `sides=`, its `check=` reads the tube's
floor in the generated chunks at the centre and half the radius either side, and it counts the arrivals through the
floor, the floor's refusals by kind and the pockets by state. Since T5f its `check=` also reads each checked site's
floor across its full width (the site's `floor_width` and the summary's, above), and it counts the sites not on their
cell's steepest valid candidate by that candidate's slope class (`not_steepest`: under 15, 15 to 30, 30 to 45 and 45
degrees up, through `FVoxelCaveEntrances::GetKeptRank`) and those of them that fell under 15 degrees from 15 or more
(`not_steepest_lost_15`, G431): at the defaults 176, 57, 5 and 12 and 27 lost on the plain candidate, 42, 52, 74 and 77
and 40 lost on relief (version 2). Since T5f part 2 its `pockets=0|1` (1 by default) computes the window's cells
without the pocket refusal, the world's store untouched, echoed as `pockets` in the line and in the file's settings;
its floor read takes the world floor's fade. No headless test covers the key: it was read in a play of each candidate.
`voxel.World.VoxelAt` prints a resident voxel's density, material, biome and flags at a point (below, "The route"). The cleared area's tests are scatter's (`VoxelWorlds.Scatter.CaveEntrances.ClearRing`,
`.ClearCapsule`, `.ClearRadiusSetting`, `.ClearFeather`, `.ClearFeatherSetting`).

## The route

`voxel.World.Caves.Route` asks whether a player can walk from a cave mouth, or from any point, down through the
generated caves, and how deep. It is a diagnostic (not in shipping builds), run in a play of a plane or an island
with caves on, and it blocks the game thread for its run. **On a block world it reads the smooth density, not the
blocks** (as `voxel.World.Caves.RouteCheck` does; D435 leaves the port for later), so its route can lead into a block: a
walk of it stalled in tunnels that the pawn passes on a route taken from the blocks (G587). Take its answer there as a
hint. Since the terrain variety plan's T5f (D248; G416, G420) it measures with the pawn's capsule at a grid of 0.25 m,
counts a fall from the last grounded cell and reads each cell's water as the game would show it; the route gates of the
plan's section 6.6.1 are read by it (since T5f part 2, with `dry=2`: G435; the numbers in the plan's section 9), and a
walk decides only a site it cannot settle (its start not found, or the search capped).

- **The cells.** The box is cut into cubes of `grid=` metres (0.25 by default; 0.75 before T5f), on the lattice of
  cells from the world's origin. A cell is open where `FVoxelSurfaceQuery::GenerateVoxelAt`, with the world's
  conditioning, water and cave entrance store gathered once for the box, finds air at its centre more than one voxel
  under its column's generated ground (the relief's top on a relief world), at or above the world's floor and, under
  `dry=1` (the default) or `dry=2`, not closed by the wet rule below.
- **The clearance.** A cell is passable when every cell of its clearance is open. By default the clearance is the
  pawn's capsule, `radius=` 0.34 m and `height=` 1.76 m (its full height; the player's capsule is 34 uu by 88 uu half
  height): the cells whose centres lie in a vertical capsule standing on the cell's bottom face
  (`FVoxelCaveRoute::CapsuleCells`), so a path cell is the pawn's feet cell. That is 35 cells at a grid of 0.25 m (five
  columns of seven), 4 at 0.5 m and 2 at 0.75 m: at grids of 0.5 m and coarser the capsule is one column wide and its
  width is not checked, so the gates are read at 0.25 m only. The capsule is sampled at cell centres, so a wall between
  two centres is missed by up to half a cell (G456: at a stall on the relief candidate of the terrain variety plan's
  T6a, rock 28 uu off the axis on a diagonal column; the reference line keeps this stencil, the hold rule set below
  does not). `clear=<k>` takes instead the cube of k cells each way about a cell (a
  path cell its centre), as before T5f: every key keeps its old meaning then, but `fall=`, `grid=`'s default and the
  wet rule.
- **The starts.** `mouth=<x>,<y>` takes the site whose mouth is nearest. With the capsule its starts are the tunnel's
  points lowered to the tube's floor (less the tube's radius, plus half a cell), then the mouth's axis point and the
  arrival, and the search (`FVoxelCaveRoute::SearchFromStarts`) takes the first start whose route leaves it by 2 m or
  reaches the goal, else the deepest. With `clear=` the start is the first passable point of the tunnel, from the mouth
  on. A start in rock is snapped to a passable cell within four. A point, or `pawn` (with the capsule the pawn's feet:
  its location less half the height), is one start.
- **The search** (`FVoxelCaveRoute::Search`, VoxelGeneration, a pure function over an open test) floods the passable
  cells from the start, the lowest first, to the deepest (the cell with the least Z), or with `target=` to the first that
  far under its ground, and takes a shortest path back. `max=` caps the states popped, per start (4,000,000 by
  default; the file's `nodes_all` sums the starts). A search that ends at the cap still gives a deepest cell, and with
  `fall=` over 0 may give no path at all: the shortest-path pass takes at most 400 million states, and a search capped at
  16 million nodes reaches more (G437). A capped call holds the game thread for minutes: 3 to 3.5 minutes at 16
  million nodes on the plan's plain candidate, the editor's working set rising from about 6.3 GB to about 10 GB during
  it, and the editor answers nothing meanwhile.
- **The support rule** (on by default, `support=1.5` m) keeps the route where a player can stand. A cell is grounded
  when a cell that is not open lies within the support's depth under its clearance, under the capsule's feet cell or
  under the cube (`FVoxelCaveRoute::IsGrounded`, which looks in the cell's own column). A step down is always taken; a
  step up only onto a grounded cell; a level step onto a grounded cell, or over cells that are not grounded while the
  level steps since the last grounded one stay within `gap=` (1.5 m: a gap strided over, or stepping off an edge); the
  route ends on a grounded cell. A support of S cells bounds an unbroken climb to S - 1 cells, so a support of one cell
  is raised to two with a Warning. With the capsule `fall=<m>` limits the fall since the last grounded cell, level steps
  over air between kept (`bFallSinceGrounded`), so `support=0` is refused and nothing runs; with `clear=` it limits a
  run of steps down, as before, and `support=0` turns the rule off. `rise=` limits a run of steps up (0: none). The
  metre keys are rounded down to cells, at least one when over 0. Without the rule a route runs level through the air
  over a void, which no player walks.
- **The hold rule set** (`hold=1`; D254, the terrain variety plan's T6a route search). A rule set that models the pawn
  (capsule radius 34 uu, half height 88 uu, step height 50 uu, jump apex 113 uu), beside the reference line, which it
  does not change. `hold=1` sets `support=1.25` (a climb of at most 4 cells, 1.0 m, under the jump's apex), `stand=0.5`
  (the step height), `gap=0.5` (what the capsule bridges) and `margin=0.34` wherever the line gives none. It splits
  the support rule's grounded test in two. A cell is near a floor when its centre column holds a floor within the
  support. It is stood on when its centre column holds a floor within the stand (`StandCells`) and every edge column
  (`EdgeColumns`, from `FVoxelCaveRoute::MakeEdgeColumns`: the 21 columns within the capsule's radius and the margin,
  68 uu) holds a floor between the cell's height and `EdgeDepthCells` under it, the stand's cells and the fall's (6 at
  `fall=1`; at `fall=0` there is no edge rule, with a Warning). A step down is always taken; a step up only onto a cell
  near a floor; a level step onto a cell stood on, or over at most the gap of cells not stood on; the fall counts from
  the last cell stood on, and the route ends on one. So a path can step down a small step, and it keeps one radius
  clear of a drop deeper than the allowed fall. With the fields at their defaults (`StandCells` 0, no edge columns) both
  tests are `IsGrounded` and every result is as before. `stand=` and `margin=` can be given alone; a stand over the
  support, and `hold=1` or `margin=` with `clear=`, are refused and nothing runs. The search reads no floor outside its
  box, so a cell whose edge columns reach past the box's sides is not stood on (the console gathers the reader that far
  past the box; the search's box is not widened). The
  line and the file give `hold`, `stand_m`, `margin_m` (null without the edge rule) and `exposed_path_cells` (path
  cells with a floor within the stand that the edge rule kept from being stood on); the file also `stand_cells`,
  `edge_columns` and `edge_depth_cells`. The hold line is the reference line with `hold=1` (`cave_qa.HOLD_ROUTE_KEYS`):
  D229's targets are read by it, the entrance gates by the reference line.
- **The stencil under hold** (G456, D255). `hold=1` takes the capsule's stencil from
  `FVoxelCaveRoute::CapsuleCellsTouched` with the pawn's step height: every cell whose cube the capsule reaches (the
  3 x 3 columns from Z 0 to 6 and the centre cell at Z 7, 64 cells at the grid of 0.25 m), less the cells the touch adds
  whose cube's top face lies at or under the step height over the feet (Z 0 and Z 1 of the four diagonal columns: a lip
  the pawn steps over), so 56 cells; every cell `CapsuleCells` holds stays. A hold file carries `stencil_cells`
  "touched" and `stencil_step_m` 0.50 beside its unchanged `stencil`; a file without them was searched with
  `CapsuleCells`. The stencil errs strict: the open rule takes one sample at a cell's centre, and the stencil counts a
  closed sample as rock that fills its cube, so the Z 7 cell asks for air 187.5 uu over the floor face against the
  capsule's 176 uu, and a level passage needs about 1.9 to 2.0 m (G464).
- **The replay** (`voxel.World.Caves.RouteCheck <file>`, `FVoxelCaveRoute::CheckPath`). A stored path, a route file
  or an overhang walk file (one with a `cliff` key) in `Saved/Caves/`, is replayed under a rule set, and the first cell
  the rules refuse is named with its reason (`not_a_step`, `not_passable`, `climb`, `gap`, `fall`, `rise`,
  `end_not_stood`) and its detail: for `not_passable` the stencil's closed offsets; for the rest whether the centre
  column has a floor within the stand and within the support, whether the cell alone is stood on and the edge rule
  holds it, its water, and how far under the stencil the first floor lies. The rules are the file's, with each key the
  line gives (`hold`, `stand`, `margin`, `support`, `gap`, `fall`; a `hold=` given first takes the other four to that
  hold's values); the stencil follows the hold it is checked under. The world is read as the command that wrote the
  file read it. `from=<index>` replays from that path cell on. The check runs the search's own step rules, so a path the
  search finds checks clean under the same parameters (`Hold.Check`); at the box's sides it is less strict than the
  search, since it grows its own box. It logs one `[RouteCheck]` line and writes `<file>_check_<tag>.json`;
  `cave_qa.route_check` drives it.
- **The collision at a point** (`voxel.World.CollisionAt <x> <y> <z>`, G456). A line trace on the pawn capsule's
  channel against the voxel readers' column at the point (the resident chunk, the chunk generated again, the route's
  cells), with the chunk's level of detail and collision state, the pawn's capsule swept down the span, and each voxel
  of the column. Its resident and generated columns are the nearest of the voxel lattice, up to 37 uu off the point, so
  on a steep wall read its `route_floor_z` (G460).
- **The wet rule** (G416, G435). `dry=` takes exactly 0, 1 or 2; any other text is refused and nothing runs. `dry=0`
  reads no water; `dry=1` closes a cell the game would not show dry; `dry=2`, the gates' rule since T5f part 2, closes
  a cell shown wet and opens a cell whose water is not shown, counting it. Each cell has one of three answers, the
  file's `wet`: 0 dry, 1 wet, 2 not shown. A cell above every water level is dry; under one it takes
  the water flag of the voxel nearest its centre in its chunk generated on the CPU from the streaming's request (the
  fill keeps caves dry), and for dry air under the water the water pull's rule over the chunks generated decides: air
  that meets water across a chunk's face fills, under any column, as the game's pull floods it. The flood behind that
  stops at 64 chunks, and one flood costs about 11.5 s; a cell it leaves unsettled is not shown (2), closed under
  `dry=1`, opened under `dry=2`, and counted (`wet_unresolved_path_cells`, `wet_unresolved_cells_asked`, with the floods
  and the asks of chunks not generated). Since T5f part 2 the cells the search asked whose water was not shown are
  also kept as lattice cells, each counted once and read as the search ends, before the path's reporting asks more:
  the line and the file give `unresolved_open` (the path's cells among them; 0 under `dry=0` and `dry=1`) and
  `unresolved_asked` (all of them, closed under 1 and opened under 2; 0 under `dry=0`), the file lists their centres
  in `unresolved_cells` (sorted by the lattice's X, then Y, then Z, at most 4000, `unresolved_cells_truncated` when
  cut) and marks each path cell's `unresolved`, and the Warning under `dry=2` names how many were opened. A site whose search asked a cell not shown and whose route does not reach is "not shown", not
  a failure. Its limits: the water of the CPU's generation only, a sea only (no lake or brook body), no GPU fill. On the
  plan's two candidates the flood's cap decided most of the route gates under `dry=1` (G435); the numbers both ways
  are in the plan's section 9 (T5f part 1). Under `dry=2` a route rests on the cells it opened, and what the game holds
  there is read with `voxel.World.VoxelAt <x> <y> <z>` (G440): the voxel nearest the point on the route's lattice
  from the world's origin, as its resident chunk holds it with its edits (the game's point query at any LOD; the line's
  `lod=` is informational), with `resident=0` and nothing more where the chunk holds no voxel data; it generates
  nothing and refuses a number in exponent notation. T5f part 2 read it on both candidates: `water=1` at the sea and
  over a wet mouth's arrival, and every cell opened as unresolved on the paths of every wet mouth's route dry (3039 on
  plain land, 7535 on relief). The unresolved path cells of the mouths that are not wet, and the asked cells past a
  file's 4000, were not read (G449).
- **The check.** `check=<n>` compares n path cells, spread along the path, with the voxel nearest each in its chunk
  generated on the CPU from the streaming's own request, and counts the cells that chunk holds solid; at the voxel's
  grid and `clear=1` the count must be 0. A cell whose chunk was not generated is counted apart (`check_unchecked`). With
  the capsule the path cell itself is checked, the stencil's lowest cell.
- **The file.** `Saved/Caves/<configuration>_<tag>.json`: the parameters, the start, the deepest cell, the path's
  length, its tallest drop (`longest_fall_m`), its narrowest cube, the check, and each path cell with its depth, its
  open cube, `wet`, whether it is grounded and how far down its floor lies; since T5f also `stencil` ("capsule r=<m>
  h=<m>" or "cube <k>"), `start_index` (the start taken, -1 for none), `starts` (the starts tried, in order),
  `nodes_all`, `wet_rule` ("cell") and the counts of the cells not shown. A run with cells not shown logs a Warning.
- **The walk.** `vox.WalkRoute` (the game module's) walks a pawn along that file as a player walks, with movement input
  and jumps only, and logs its jumps, its falls and how far it got. It reads the file's `stencil`: a capsule route's
  path cell is the pawn's feet cell and a cube route's the centre of its cube, and the waypoints are lifted to match.
  Since T5f (G415) a walk ends as a player lets go of the keys, at an arrival, a stall, `stop` or a new walk: its input
  and a held jump are released and the movement brakes by its own rules; the pawn is not stopped on the spot. Since the
  terrain variety plan's T6a route search `close=1` follows the path closely, a waypoint every 0.5 m passed within
  0.5 m (else every 1.5 m, within 1.2 m); with no `close=` a walk is close exactly when the file's top-level `hold` is
  1, which an overhang walk file does not carry (it has `hold` inside `params` only, G465).

What it costs (the plan's T5f on its two candidates, the reference line `grid=0.25 dry=1 half=400 down=260 target=150
fall=1`): 1177 s for the 103 dry mouths within 2 km on plain land and 1124 s for the 102 on relief, most of it in the
wet rule's floods; a search that asks no cell under the water ends in seconds, one that runs several floods takes most
of a minute, and two searches on each candidate ended at the cap of 4 million nodes (60 to 67 s each on plain, 74 to 78 s on
relief).

Under `dry=2` (T5f part 2) a candidate's 212 searches (106 mouths within 2 km, `fall=1` and `fall=0`) took about 67
minutes on plain land and 62 on relief.

**The classes of a gate read** (the plan's section 6.6.1, D248, D250; read from the route files, not by the console, and
computed by `classify_route` in `Scripts/qa/cave_qa.py`):
a mouth takes the first class that holds. No leave: no start, or no path cell 2 m or more from the path's first cell.
Reach: the route's deepest cell at the arrival's depth less 2.6 m or deeper. Drop: not reach, and the deepest cell
within 2 m horizontally of a cut by the round measure deeper than 1 m that the survey's full-width read lists for the site (the understood drop;
the thresholds are the gate read's working definition, not the user's). Capped: the search ended at its node cap.
Other: the rest. The gate counts reach and drop among the mouths that can leave.

What the route does not say: whether a player can come back up. A route down may take drops a player cannot climb
(the pawn's jump reaches about 1.1 m); the way back is a search of its own, from the deep end with one-cell climbs or
from the mouth with one-cell drops (`rise=` or `fall=` at the grid), and a walk of it. Nor whether a walk holds its
last metres: on plain land the route of the mouth in cell (-1, 0) ends in a staircase over air beside a shaft, which
the support and gap rules accept; the pawn reached 41.31 m, drifted about 2.5 m off the line and fell 20 m into the
shaft, and from the route's end it could not climb back (G448). The hold rule set answers that: on the regions
candidate every path it found that the pawn walked was held, with no fall (G448 and G455 closed; the plan's section 9,
"T6a, the route search holds"). What it gives up there: its deepest route reaches 100.08 m, and the reference line's
routes to 150 m cross dips and pits 8 to 19 m deep that the pawn falls into and cannot climb out of.

Tests: `VoxelWorlds.Generation.Caves.Route.*` (`VoxelCaveRouteTests.cpp`, the search and the support rule on fields of
cells written in the test, and since T5f the capsule's cells against the analytic capsule at three grids and a
corridor it passes and one it does not (`.Capsule`), the fall since the last grounded cell (`.FallSinceGrounded`) and
the starts on a tube's floor at four grids (`.TubeStart`); since the T6a route search the hold rule set (`.Hold.Stand`,
`.Hold.Gap`, `.Hold.Edge`, `.Hold.Climb`, `.Hold.Off`, `.Hold.Check`, `.Hold.Columns`, `.Hold.Stencil`, `.Hold.StepCells`,
`.Hold.StepLip`, `.Hold.StepWall`); its header lists them); `VoxelWorlds.Streaming.CaveRoute.*`
(`VoxelCaveRouteOpenRuleTests.cpp`: the open rule on the entrance tests' plane at a depth of 200 m, the sky, the
ground's skin, rock, a cave, the floor (`.OpenRule`); the wet rule per cell on a raised sea and the pull's rule on
hand-written chunks (`.WetRule`); the wet rule against the streamed game's water, 1,038,146 air voxels all agreeing,
234,155 of them flooded (`.WetRuleStreamed`); since T5f part 2 the open rule on a cell the flood cannot settle, closed,
opened and ignored, counted once (`.WetRuleUnresolvedOpen`), and the unresolved list's order, cap and the strict
`dry=` parse (`.UnresolvedList`)); `VoxelWorlds.Streaming.VoxelAt.Line` (`VoxelAtLineTests.cpp`: the line `voxel.World.VoxelAt`
prints, each flag alone and a chunk with no data); and the game module's `VoxelEngine.Debug.RouteWalk.*`
(`Source/VoxelEngine/Private/Testing/RouteWalkTest.cpp`: the route file's stencil read, the waypoints, a waypoint's lift by stencil, `vox.TP` under
a held view, the close walk `.Close`); the headless suite runs them with its other roots, or alone with `run_suite.ps1 -Filter VoxelEngine.Debug.RouteWalk`.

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

`DemoCaveConfig` (`VoxelDemo`'s until the terrain variety plan's T6c, and every review, planet, cubic and seam test
configuration that references it) holds tunnels and caverns:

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
Since the plan's T6c (D262) it is `VoxelDemo`'s: `VoxelDemoCaveConfig`, a copy of `DemoCaveConfig` that
`Scripts/setup_demo_world.py` writes from its `VALUES` with these four layers, `bOverridesOnlyDeepen`, the cave mouths
and the wall's own rock (material 2 from 10 voxels down), in a world at an underground depth of 200 m; the script also
takes a control file's `caves.layers` for a candidate. The values (depths in voxels of 0.75 m):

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
