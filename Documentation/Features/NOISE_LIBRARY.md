# Noise Library Reference

> State as of 2026-11-02 (code review CR5).

## Overview

One noise serves every field of every world mode (terrain, continentalness, temperature, moisture, caves, ores):
`FVoxelNoise` on the CPU (`Source/VoxelGeneration/Public/VoxelNoise.h`) and `NoiseFBM3D` on the GPU
(`Shaders/Private/VoxelNoise.ush`), the same float algebra in the same order. It has four noise types, combined by
fBm, on a hashed integer lattice sampled from a split origin, so it has no period and keeps its precision at any
distance from the world origin. Planets have sampled it since spherical Phase 6; heightmap worlds (InfinitePlane,
IslandBowl, cubic on either) since the world modes review's MP4 (decision D39); CR3 renamed it from its planet
name.

The classic table noise heightmap worlds sampled before MP4 (Ken Perlin's 256-entry permutation, which repeats every
256 noise units, at absolute float positions) survives only as the tests' control,
`Source/VoxelGeneration/Tests/VoxelClassicNoiseControl.h` (`ClassicFBM3D`).

## Noise Types (`EVoxelNoiseType`)

| Type | What it is | Output | Use |
|------|-------|-----------------|-----|
| `Perlin` | gradient noise | [-1, 1] | general terrain |
| `Simplex` (default) | gradient noise on the simplex lattice, the continuous kernel (below) | [-1, 1] | terrain, climate, caves |
| `Cellular` | Worley F1: distance to the nearest feature point | F1 x 2 - 1 | bubbly, cell-like shapes |
| `Voronoi` | the cell edge distance F2 - F1 | (F2 - F1) x 2 - 1 | cracked, fractured shapes, flat cell interiors |

Cellular and Voronoi share one 3x3x3 feature-point search (`FVoxelNoise::Cellular`, `NoiseCellular`). The type
integers are `VOXELGEN_NOISE_TYPE_*` in `Shaders/Shared/VoxelGenerationShared.ush`, which C++ and the shaders share.

## fBm Composition

```
Total = 0; MaxValue = 0; Amplitude = 1; Frequency = Params.Frequency
for each octave i (Octaves, at most 16):
    Total    += Sample(Position * Frequency) * Amplitude
    MaxValue += Amplitude
    Frequency *= Lacunarity
    Amplitude *= Persistence
Result = MaxValue > 0 ? Total / MaxValue : 0
```

The result is normalised: about [-1, 1] whatever the octaves and the persistence, and callers scale it themselves (the
terrain by `HeightScale`, caves and ores against their thresholds). Until G88 the parameters had an `Amplitude`, the first
octave's weight, which divided out and did nothing; at 0 it gave 0 / 0. It went, and the sum of the weights is now at
least 1 unless `Persistence` is negative, the guard's only case (`VoxelWorlds.Noise.FBMNormalised`).

### Parameters (`FVoxelNoiseParams`)

| Parameter | Default | Effect |
|-----------|---------|--------|
| `NoiseType` | `Simplex` | the noise type |
| `Seed` | 0 | 0 = the world seed |
| `Octaves` | 6 | detail layers (1-16) |
| `Frequency` | 0.001 | scale of features in 1/uu (lower = larger) |
| `Lacunarity` | 2.0 | frequency step between octaves |
| `Persistence` | 0.5 | amplitude step between octaves |
| `bRidged` | false | ridged fBm: each octave's sample n becomes (1 - \|n\|)^2 and the normalised sum [0, 1] is mapped to [-1, 1] |

`FVoxelNoise::MakeFieldParams` builds the 2-octave fields that callers make themselves (climate, continentalness).

### Ridged fBm

`bRidged` turns the zero crossings of every octave into crests. With a world's terrain parameters it gives mountain
ranges with sharp ridges and wide valleys; the continentalness height-scale curve keeps them to the interior.
- **CPU:** `FVoxelNoise::RidgedOctave` and `FinishFBM`, in both `FBM3D` forms and in `ReferenceFBM3D`.
- **GPU:** `NoiseFBM3DRidged`, called at the terrain's three calls (the region variant's form loop, the plain variant
  and the planet). Its last argument is a ridged mode, not a flag: `VOXELGEN_RIDGED_OFF` (0) the plain sum,
  `VOXELGEN_RIDGED_CLASSIC` (1) the ridged sum on the classic gradient table, `VOXELGEN_RIDGED_TURNED` (2) the ridged
  sum on the turned table (below, "Creases"). The terrain's `NoiseRidged` is the mode the CPU uploads: 0 for a world
  that is not ridged, 1 for a ridged planet, 2 for a ridged heightmap world (only Simplex reads a table, so on another
  noise type 2 gives the sum 1 gives).
- Every other field (caves, ores, climate, continentalness) builds its own parameters and calls `NoiseFBM3D`, which is
  the ridged form with ridging off, so ridging reaches only the terrain.
- It is a flag, not an `EVoxelNoiseType`. A new type would have split on the cube lattice and then sampled as Simplex.
- The range stays [-1, 1], so the height bounds are unchanged.
- The mean is higher than the standard fBm's (about +0.3 with 6 octaves at persistence 0.5): a world that turns it on
  lowers `BaseHeight` to keep its sea level.
- Tests: `VoxelWorlds.Noise.Ridged` checks the range, the double reference and the split origin; GPU and CPU agree in
  `GPUvsCPUClimateShapingParity`.
- **Per region.** With the biome configuration's erosion field (`WORLD_MODES.md`, "Relief per region") the height
  reads the terrain noise in both forms, the world's and the ridged one, and blends them by the erosion's ridge weight,
  so a world that is not ridged has ridged ground where the field is high (the default ridge curve: from erosion 0.7
  up). The ridged form is the terrain's own parameters with `bRidged` forced on (`FInfinitePlaneWorldMode`; the
  shader's `GpuHeightmapHeightAt` passes `VOXELGEN_RIDGED_TURNED` for it). It samples the same points as the world's
  form, but on a Simplex world it reads the turned gradient table and the plain form the classic one, so the two forms
  are two different fields, not two shapes of one: where the ridge weight is between 0 and 1 the blend lays them over
  each other (`WORLD_MODES.md`, "Relief per region", "Known").
- **Creases (G378, D235).** The cause: the heightmap samples the noise on the plane z = 0, and six of the classic twelve
  gradients (the edge midpoints of a cube), the rows of mixed sign such as (1, -1, 0), are the normals of the simplex
  lattice's face planes x - y = k, y - z = k and x - z = k, each orthogonal to three of the lattice's seven edge
  directions; the other six are at least 13.6 degrees off every edge. A corner whose gradient is its face's normal is 0
  on the whole plane and changes sign across it, so where every corner in the kernel's reach has such a gradient the
  noise is exactly 0 on a patch of the plane. Any flat sample plane cuts those patches in straight segments, which also
  coincide between octaves, and the ridged octave (1 - |n|)^2 turns each into a crease: a kink in the slope with no step
  in the height. Moving the sample plane off the lattice (z = 0.25 was measured) only slides the lines a quarter of a
  lattice unit, and does not move the family x - y = k at all, which contains the z axis.
  - **The rule.** A heightmap world's ridged sum on Simplex reads a second table, `EVoxelSimplexGradients::Turned`: the
    classic twelve, row by row, turned by one fixed rotation, the quaternion (w, x, y, z) = (-0.041592073, 0.848428654,
    0.498931851, -0.171772894). The rows keep their length (the square root of 2), so the noise's spread and the
    kernel's scale stay. `FVoxelNoise::HeightmapGradients` is the one rule (`Turned` where the parameters are ridged,
    else `Classic`), read by `FInfinitePlaneWorldMode::SampleTerrainNoise2D` on the CPU and by the `NoiseRidged` upload
    on the GPU (only the Simplex kernel reads it); the rows are defined once, `VOXELGEN_SIMPLEX_GRAD3_TURNED_ROWS` in
    `Shaders/Shared/VoxelGenerationShared.ush`, which C++ includes too. The shader's one Simplex reads a table of 24
    rows (`NoiseGrad3`, the classic twelve then the turned) at a base of 0 or 12. Every other field, the plain form and
    every planet read the classic table, with the bits they had; the other noise types read no table and do not move.
  - **The rotation.** Picked by a seeded search as the rotation whose gradients stay furthest from orthogonal to all
    seven edge directions of the simplex, with the six gradient axes' directions on a horizontal plane at least 20
    degrees apart: the least |cos| of a turned gradient to an edge is 0.1295 (7.4 degrees off orthogonal; the classic
    table's is 0) and the axes on the plane are at least 23.8 degrees apart. One octave's zero contour traced over 16
    by 16 lattice units, in every direction: straight runs of 0.75 units or more, 6 and 11 on the classic table (two
    seeds; longest 1.69 and 1.36 units), 0 and 0 on the turned (longest 0.55 and 0.58).
  - **What stays.** Short straight pieces of up to about 0.6 lattice units, in the six directions of the turned axes:
    within about 0.16 units of a lattice point only that corner is in the kernel's reach (derived, not measured: the
    nearest corners lie 0.866 units apart and a corner's weight reaches 0.707, the square root of 0.5, and 0.866 less
    0.707 is about 0.16), and one corner's zero set is a plane. The plain form has the same. A table of 64 directions
    measured the same floor (longest 0.55 and 0.58), so a larger table buys nothing. In the world these show as crests
    of tens of metres that end in bends (on the terrain variety plan's T3 candidate about 140 m and 170 m at the
    longest). Ridged Perlin, Cellular and Voronoi heightmap worlds and ridged planets keep the classic table and were
    not examined for creases (G446).
  - **Saves.** A world that reaches the turned table has other voxels, so its fingerprint gains `RidgedNoise=2`
    (`WORLD_MODES.md`, "Saves"); `GenerationVersion` does not move.
  - **Tests.** `VoxelWorlds.Noise.RidgedCreases.Table` pins the cause (no turned gradient near orthogonal to a simplex
    edge; the rows' length); `.Octave` traces one octave's zero contour and measures its straight runs in every
    direction on both tables; `.Profile` crosses the T3 candidate's two crease lines with its noise at every octave,
    kinked on the classic table and smooth on the turned; `VoxelWorlds.Generation.RidgedNoise.Heightmap` checks which
    table each heightmap sum reads, bit for bit; `.Fingerprint` checks the term against `ReachesRidgedNoise` and that
    the old string is refused; `VoxelWorlds.Noise.Ridged` checks that the default table is the classic one. The plain
    sum's bits are held by the generation digests and the GPU parity record.
    GPU and CPU agree on both tables in `GPUvsCPUClimateShapingParity` and `GPUvsCPUTerrainRegionsParity` (its
    `ridged_world` case).

## How it samples

- **Hashed lattice.** A lattice cell's gradient or feature point comes from an integer hash of the cell
  (`FVoxelNoise::LatticeHash`, `VoxelHash::Lattice`; GPU `VoxelLatticeHash` in `Shaders/Shared/VoxelHash.ush`, the mix
  the ore `Rarity` test shares), cells wrapping mod 2^32: no period (`VoxelWorlds.Noise.PlanetHashNoPeriod`).
- **Split-origin sampling.** A sample point is an origin plus a small float offset. Per octave the origin is scaled by
  the octave's frequency in double and split into an integer cell and a float fraction (`FVoxelNoiseSplit`; simplex in
  its skewed lattice, the others in the cube lattice). The CPU splits each sample point itself
  (`FVoxelNoise::FBM3D(Position, Params)`); the GPU gets one split origin per chunk and field (`NoiseOrigins`, built by
  `BuildNoiseOrigins` in `VoxelGPUNoiseGenerator.cpp`) and adds the voxel's offset from the chunk's anchor: a planet's
  anchor is the chunk's centre on the datum sphere, a heightmap chunk's its origin corner (the 2D fields at (X, Y, 0),
  each cave layer at (X, Y, Z x VerticalScale), each ore at the corner through its streak map). Within 10^-5 of a
  double reference (`FVoxelNoise::ReferenceFBM3D`) at origins up to 10^9 noise units (`VoxelWorlds.Noise.SplitOrigin`,
  `VoxelWorlds.Noise.HeightmapNoise`).
- **Continuous Simplex (G43).** The classic corner weight (0.6 - d^2)^4 reaches past the simplex, so a corner's
  contribution dropped out where a sample crossed into the next simplex: steps of up to 0.0064 of the noise's range,
  every octave's at once on the planes x = y, y = z and x = z (on a planet the cube sphere's face edges, hundreds of uu
  on a 1,000 km planet; about a quarter voxel along X = Y on a heightmap world). The kernel is that weight less its value
  and slope at d^2 = 0.5, v^2 (v^2 + 0.4 v + 0.06) with v = 0.5 - d^2, the sum scaled by 33.25 instead of 32 for the
  same spread: no step, a continuous slope, within 1.2% rms of the classic noise (correlation 0.9996)
  (`VoxelWorlds.Noise.SimplexContinuous`, `VoxelWorlds.WorldModes.Planet.FaceEdgeContinuity`,
  `VoxelWorlds.WorldModes.Plane.NoiseCreases`). The classic kernel is the tests' control
  (`VoxelClassicNoiseControl::HashedSimplexClassicKernel`); the GPU shader has the continuous kernel alone since G97
  removed its classic leg.

### Where each field samples

- **Planet**: terrain, continentalness, temperature and moisture at the direction's point on the datum sphere; caves at
  the planet-relative position with the altitude scaled (`ScaleAltitudeRelative`); ores at the planet-relative position.
- **Heightmap**: the 2D fields at (X, Y, 0); caves at the position with Z scaled; ores at the position.
- **Ores, every mode**: the position squashed along one direction per ore type for a streak (`GetPlanetOreSamplePoint`,
  a linear map), and the `Rarity` test an integer hash of the position rounded to whole uu (`OreRarityHash`), so the
  GPU's float and the CPU's double agree (`ORE_VEINS.md`).

## GPU/CPU Consistency

The CPU splits each sample point itself; the GPU splits a per-chunk origin and adds each voxel's offset, so the two
differ by float rounding only. The `VoxelWorlds.Generation.GPUvsCPU*Parity` tests hold every world mode's densities
within 2 steps on 99% of the voxels with materials, biomes and flags equal (`GPU_PIPELINE.md`).

## Versions

Changing this noise changes every world's terrain, so it bumps a generation version (`DATA_STRUCTURES.md`, "Version
fingerprints"): `PlanetGenerationVersion` 5 for the planet noise (D21, D22) and 6 for the continuous kernel (G43, D27);
`GenerationVersion` 3 for MP4's move of the heightmap worlds onto it. Every save from before is refused and kept on
disk. A change that moves only some worlds takes a fingerprint term instead, present on those worlds alone: the
turned table of the ridged sum (D235) is `RidgedNoise=2`, so a save of a world that never reaches the ridged form loads
as before.

## Usage

```cpp
// Terrain-style field
FVoxelNoiseParams Params;
Params.NoiseType = EVoxelNoiseType::Simplex;
Params.Frequency = 0.001f;
Params.Octaves = 6;
float Value = FVoxelNoise::FBM3D(Position, Params);   // FVoxelCPUNoiseGenerator::FBM3D forwards here

// Cave-style threshold
FVoxelNoiseParams CaveNoise;
CaveNoise.Frequency = 0.003f;
CaveNoise.Octaves = 3;
if (FVoxelNoise::FBM3D(ScaledPos, CaveNoise) > Threshold) { /* carve */ }

// Large origin plus a small offset (what the GPU does per chunk)
float Near = FVoxelNoise::FBM3D(ChunkAnchor, FVector3f(VoxelOffset), Params);
```
