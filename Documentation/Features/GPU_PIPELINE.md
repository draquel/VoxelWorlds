# GPU Compute Pipeline

> State as of 2026-11-15 (the hydrology plan's H2: the water over a column, the column kernels; the rest as of code
> review CR5, 2026-11-02), with the terrain variety plan's variants since (the last, T5b's cave entrances, 2026-12-15),
> its T5c's cave rules and floor (2026-12-16) and its T7a's parity cases on a block world: the
> floor (2026-12-25) and the cave entrances (2026-12-26).
> Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelGeneration
**Dependencies**: VoxelCore

## Overview

The GPU pipeline generates each chunk's voxel data (density, biome and material, caves and ores, then the water and
underground post-passes) in one render graph and reads the finished voxels back. Only generation runs on the GPU. The
chunk meshers run on CPU workers (`MARCHING_CUBES_MESHING.md`, `DUAL_CONTOURING.md`); the GPU Dual Contouring and
Marching Cubes meshers, never dispatched by a world, were deleted in code review CR1, and scatter extraction reads the
voxels on the CPU since G27.

Every world mode generates on the GPU when it is allowed: `UVoxelWorldConfiguration::bUseGPUGeneration` (default true),
the `-VoxelForceCPU` switch, the `voxel.Stream.GPUGeneration` cvar (0 forces CPU without a restart) and the process: one
that cannot run the GPU path generates on the CPU by itself ("Where the GPU path cannot run", below). The chunk manager
chooses once, in `Initialize` (`UVoxelChunkManager::ChooseGenerator`, in that order, the first rule that says no naming
the CPU; `GetGeneratorChoice`), and logs one line: `Using GPU noise generator` or `Using CPU noise generator: <why>`. The
CPU generator (`FVoxelCPUNoiseGenerator`) computes the same voxels and is the reference the parity tests compare against.

## Module Configuration

Modules that use global shaders (`IMPLEMENT_GLOBAL_SHADER`) must load at `PostConfigInit` in the `.uplugin`, so the
shader system is initialised before the module loads. VoxelGeneration, VoxelMeshing and VoxelRendering do.

```json
{
    "Name": "VoxelGeneration",
    "Type": "Runtime",
    "LoadingPhase": "PostConfigInit"
}
```

A later loading phase crashes the editor at startup with access violations in `CreatePackage` or
`ProcessNewlyLoadedUObjects`.

### Header practice

To avoid static initialisation problems in GPU modules:

1. Forward-declare RDG types such as `FRDGPooledBuffer` in headers rather than including the render graph headers.
2. Include `RenderGraphBuilder.h`, `RenderGraphResources.h` and the like in `.cpp` files (or private headers such as
   `VoxelGenerationShaders.h`).
3. Use `RHIFwd.h` for RHI forward declarations in headers.
4. A header type that holds a forward-declared one in a `TRefCountPtr` (or deletes a raw pointer to it) declares its
   destructor there and defines it in the `.cpp`: an inline destructor needs the complete type in every file that
   includes the header, which a unity build supplies by accident and a `-DisableUnity` build does not
   (`FVoxelGPUNoiseGenerator::FGenerationResult`, G128).

## Shaders

| File | Contents |
|------|----------|
| `Shaders/Private/GenerateVoxelDensity.usf` | `MainCS` (`FGenerateVoxelDensityCS`), 4x4x4 threads, one thread per voxel |
| `Shaders/Private/VoxelPostPasses.usf` | the water and underground post-passes (below) |
| `WorldModeSDF.ush`, `IslandFalloff.ush` | the heightmap terrain and the island's edge falloff |
| `TerrainRegions.ush` | the curve tables' lookup (`GpuCurveTableSample`, `GpuCurveTableEval`) and the erosion field (`GpuErosionAt`): relief per region (`WORLD_MODES.md`) |
| `SphericalPlanet.ush`, `PlanetFrame.ush` | the planet branch, in the chunk's frame |
| `VoxelNoise.ush`, `VoxelNoiseCommon.ush` | the hashed split-origin noise (`NOISE_LIBRARY.md`) |
| `CaveGeneration.ush` | `GpuCaveCarve`, one carve for every world mode (`CAVE_SYSTEM.md`) |
| `BiomeMaterial.ush` | biome selection, the dithered blend, height rules, ores (`BIOME_SYSTEM.md`, `ORE_VEINS.md`) |
| `Shaders/Shared/VoxelGenerationShared.ush`, `VoxelHash.ush` | the enum integers, flag bits, strides and tables (C++ includes the same file), and the lattice hash (mirrors `VoxelHash.h`) |

The shader classes are declared in `Source/VoxelGeneration/Private/VoxelGenerationShaders.h` and implemented in
`VoxelGenerationShaders.cpp`.

## Pipeline Stages

### Stage 1: Density, biome and material

`MainCS` generates at the base voxel size whatever the chunk's LOD (the LOD stride is applied by the meshers, as on
the CPU). Per voxel, in the CPU generator's order:

1. **Terrain.** On a heightmap world (InfinitePlane, IslandBowl, cubic on either) the column's height
   (`GpuHeightmapHeightAt`, in the CPU's order, `FVoxelColumnHeights`): the terrain noise at the chunk's noise origin
   plus the column's offset (`NoiseOrigins`, MP4), continentalness, the island falloff, the valleys, the conditioning
   lines and zones; then the signed distance to the surface. With the steep-face density (`SlopeCorrectedDensity`,
   from the request's `bSlopeCorrectedDensity`; `WORLD_MODES.md`, "Terrain shape"), a voxel within
   `VOXELGEN_DENSITY_REACH_VOXELS` (8.07) voxels of the height works out the heights of its column's four neighbours
   too, one `[loop]` over `SlopeNeighbourOffsets` calling the same helper with the neighbour's column index (-1 and
   `ChunkSize` included, its position formed as a voxel's), and divides the distance by `SlopeDensityDivisor`
   (`WorldModeSDF.ush`, `FVoxelTerrainShape::SlopeDivisor`'s operations in the same order) before
   `SignedDistanceToDensity`; the depth under the surface, the materials and the caves keep the undivided distance.
   Two copies of the height are inlined (the centre's and the loop's): FGenerateVoxelDensityCS compiled in 0.56 s for
   SM6 (DXC) and 12.12 s for SM5 (FXC) after the change (the terrain variety plan's T1). On a planet the radial height along the voxel's direction
   (`SphericalPlanet.ush`), with the planet's lines and zones.

   **Relief per region** (`TerrainRegions.ush`; `WORLD_MODES.md`, "Relief per region"; the terrain variety plan's T3).
   `GpuHeightmapHeightAt` makes `FInfinitePlaneWorldMode::SampleTerrainColumn`'s operations in its order:
   continentalness, then with `ErosionEnabled` the erosion at the column (`GpuErosionAt`: the 2-octave field at the
   chunk's erosion origin plus the column's offset, equalised with `ErosionEqualize`) and the erosion's three tables
   there (`GpuCurveTableEval`, `FVoxelCurveBake::Eval`'s arithmetic), the terrain noise in the forms the ridge weight
   needs (the world's form and the ridged one, in one `[loop]` with one call site of the noise, so FXC inlines one
   copy; with the field off the loop runs the world's form alone; form 0 passes the uploaded `NoiseRidged`, form 1
   `VOXELGEN_RIDGED_TURNED`), the blend, then with `NoiseShapeEnabled` the shape
   curve weighted by the erosion's shape weight (1 without the field), and the height with the erosion's scale
   multiplier. It returns the erosion with the continentalness (`OutErosion`), which the biome blend's erosion gate
   reads.
   - **The tables.** `TerrainCurveTables`, a `StructuredBuffer<float4>`: `VOXELGEN_CURVE_TABLE_COUNT` (6) tables of
     `VOXELGEN_FINE_CURVE_SAMPLES` (256) floats, four to a float4, in the order of the `VOXELGEN_CURVE_TABLE_*`
     constants (`VoxelGenerationShared.ush`): the continentalness height offset and height scale (filled with the fine
     bake only), the erosion's height scale, ridge weight and shape weight, the shape curve. The biome configuration
     builds them (`BakedGpuCurveTables`, in `BuildGpuData`, through `UVoxelBiomeConfiguration::PackGpuCurveTable`, which
     pads a short table with its identity) when the fine bake, the field or the shape is on, and is empty otherwise;
     with none of them the parameter stands on an empty array's stand-in. The dispatch takes the configuration's tables
     when each table the shader reads holds its curve's baked samples, byte for byte, and otherwise packs them for the
     chunk and warns once a process (a configuration whose GPU data was not built again after a curve changed).
   - **The parameters.** `ErosionEnabled` and `NoiseShapeEnabled` (1 on a heightmap world whose configuration turns
     each on, 0 on a planet: `UsesGpuErosion`, `UsesGpuNoiseShape` in `VoxelGPUNoiseGenerator.cpp`), `ErosionSeed`
     (the world's seed plus `ErosionSeedOffset`), `ErosionFrequency`, `ErosionEqualize`, `ErosionNoiseOrigin`.
     `ContinentalnessCurveSamples` is 32 for the 32-sample bake (the shader reads the two 32-float arrays, as before) and
     256 with the fine bake (`GpuContinentalnessCurves` reads the first two tables behind one `[branch]`; its index and
     lerps unchanged).
   - **The ridged mode** (D235, G378). The terrain's `NoiseRidged` is a mode of three values, the
     `VOXELGEN_RIDGED_*` constants (`VoxelGenerationShared.ush`): 0 the plain sum, 1 the ridged sum on the classic
     gradient table (a ridged planet), 2 the ridged sum on the turned table (a ridged heightmap world; the upload in
     `VoxelGPUNoiseGenerator.cpp` reads `FVoxelNoise::HeightmapGradients`, the CPU's rule). `NoiseFBM3DRidged`
     (`VoxelNoise.ush`) passes a table base down the one Simplex: the noise shader's table `NoiseGrad3` has 24 rows,
     the classic twelve (`VOXELGEN_SIMPLEX_GRAD3_ROWS`) then the turned twelve (`VOXELGEN_SIMPLEX_GRAD3_TURNED_ROWS`),
     and mode 2 reads from row 12, modes 0 and 1 from row 0, so the classic path keeps its bits. No noise origin moved
     and no origin slot was added; the planet branch and the plain variant pass the uploaded mode as before
     (`NOISE_LIBRARY.md`, "Creases").
   - **The origin slot.** The erosion field's origin is added to `NoiseOrigins` last, and only with the field on
     (`BuildNoiseOrigins`), so every other field's slot is where it is without it.
   - **The variant.** The region terms are a permutation of the density shader, `FGenerateVoxelDensityCS::FTerrainRegions`
     (`VOXELGEN_TERRAIN_REGIONS`). The dispatch fetches the true variant where the request uses the erosion field or
     the shape curve (`DensityShaderPermutation`: `UsesGpuErosion` or `UsesGpuNoiseShape`) and the false one otherwise.
     The true variant is the code described above. The false variant compiles out every region term with `#if`: in
     `GpuHeightmapHeightAt` the erosion, the ridge blend, the shape step and the scale multiplier, and in
     `SampleGpuBiomeBlend` the erosion gate. Its height step and biome gate are the source from before the terms, and
     `OutErosion` is 0. The fine bake is not a region term and is the same in both. Without the variant, the terms' code
     moved the output of a world that turns none of them on, even though it was skipped at run time. In VoxelDemo the
     GPU's density moved by one step in a few voxels, and its scatter digest moved in two chunks. Three restructures of
     the height step (a branch of two calls, the base's call overwritten under a branch, the scale moved to the noise)
     each made the first two chunks the base's but moved three others. This is proven at the level of the output; the
     cause is inferred to be DXC's reassociation of the height scale, which the base uses once and the terms use a
     second time. No DXIL was read.

   `VoxelWorlds.Generation.GPUvsCPUTerrainRegionsParity` holds the two sides to each other (below). The density shader's
   compile with the change: about 2.6 s on SM6 (DXC) in the gate editor, the same as before it, timed before the shader
   had two variants (it now compiles both, not re-timed); SM5 is no longer a target (D211 (b)) and was not timed.

   **Conditioning lines** (`ConditioningLines.ush`; `WORLD_MODES.md`, "Conditioning lines"). The upload builds the
   chunk's segment list with the function the CPU generator uses (`FVoxelChunkLineSegments::Build`) and sends it as
   `ConditioningLineSegmentCount` and `ConditioningLineData`, a `StructuredBuffer<float4>` of 5 float4s a segment
   (`VOXELGEN_LINE_SEGMENT_STRIDE`, `FVoxelConditioningLine::SegmentStride`), as the height rules and ores travel:
   `[A.xyz, target at A] [B.xyz, target at B] [half width at A, half width at B, falloff, strength] [line index,
   blend, band material or -1, band depth] [band half width, minimum cave depth, 0, 0]`, positions relative to the
   chunk's origin corner on a heightmap world and to the anchor's point on the datum sphere on a planet. `GpuApplyConditioningLines` walks it in one flat loop
   with no attribute: per segment the nearest place on it and the squared distance, the nearest of a line's segments
   kept; when the line index changes, and after the last segment, the line before blends
   (`GpuBlendConditioningLine`: the distance, on a planet the arc under the chord with `asin` by its series as the
   planet zones take it, the half width and target interpolated along the segment, the zone's weight profile, the
   blend). The heightmap branch passes the voxel's offset in the plane, the planet branch `SurfaceOffset`. A chunk
   with no segment skips the call on one count test. `VoxelWorlds.Generation.GPUvsCPULineParity` holds the two sides
   to each other.

   **Valleys** (`Valleys.ush`; `WORLD_MODES.md`, "Valleys"). On a world with valleys the upload builds the chunk's
   valley segments with the CPU generator's function (`FVoxelChunkValleySegments::Build`, from the request's network)
   and sends them as `ValleySegmentCount`, `ValleySeaLevel` and `ValleyData`, 3 float4s a segment
   (`VOXELGEN_VALLEY_SEGMENT_STRIDE`): `[A.xyz, floor at A] [B.xyz, floor at B] [floor half width, valley half width,
   taper at A, taper at B]`, relative to the chunk's origin corner with every z 0 on a heightmap world, and on a planet
   (the valleys plan's V5) the ends' datum points less the anchor's, the conditioning lines' frame; the distance is the
   chord. `GpuApplyValleys` carves them into the natural height after the island's falloff, or into a planet's altitude
   at the voxel's datum point (`SurfaceOffset`, in `SphericalPlanet.ush`), before the lines: each segment's weight and
   floor, the deepest cut plus the highest fill, ground under the sea left alone (`VoxelValleyCarve`, operation for
   operation). A world with none uploads a count of 0. `VoxelWorlds.Generation.GPUvsCPUValleyParity` and
   `.GPUvsCPUValleyPlanetParity` hold the two sides to each other.

   **Ravines** (`Ravines.ush`; `WORLD_MODES.md`, "Ravines"). The same chunk list carries the ravine pieces that reach
   the chunk (`FVoxelChunkValleySegments::RavineData`), uploaded as `RavineSegmentCount` and `RavineData`, 3 float4s a
   piece in the valleys' frame: `[A.xy, predecessor's direction x, floor at A] [B.xy, predecessor's direction y, floor
   at B] [floor half width, outer half width, taper at A, taper at B]` (`VoxelValleyCarve::AppendRavineRows`; ravines
   exist only on heightmap worlds, so the z slots hold the unit direction of the piece before, (0, 0) on a ravine's
   first piece). `GpuApplyRavines` folds them into the valleys' height after `GpuApplyValleys`, except where the natural
   height lies under the valleys' sea level: each piece's weight and floor by the CPU's `RavineSegmentAt`, the deepest
   cut, only ever a lowering. Its segment step is a hand-kept copy of the CPU's, which is the valleys' step with the
   ravines' wedge rule (a piece's cap before its start counts only past the previous piece's end), not a function shared
   with `Valleys.ush` (G381). Since the terrain variety plan's T4c the fold also gives the weight of the piece whose
   cut is the deepest, and the variant gives the wall's material its depth (D240; `WORLD_MODES.md`, "Ravines"):
   `GpuHeightmapHeightAt` passes out the column's `RavineMaterialShift` (`GpuRavineMaterialShift`, the CPU's
   `VoxelValleyCarve::RavineMaterialShift` from the height before the ravines, their cut, that weight and the column's
   final height), and the layer depth the biome's layers and the world mode's material read is the material depth
   plus that shift over the voxel size, as the CPU generator's columns give it. The neighbours' heights the steep-face
   density reads do not compute it, and the variants without ravines are untouched.
   - **The variant.** The cut is a permutation of the density shader of its own, `FGenerateVoxelDensityCS::FRavines`
     (`VOXELGEN_RAVINES`), beside `FTerrainRegions`: four variants. The dispatch takes the true variant for every chunk
     of a world whose network has ravines (`UsesGpuRavines`: `HasRavines`), whether a ravine reaches the chunk or not, so
     two chunks of one world never differ by a variant's rounding; a world without ravines takes the false variant, which
     declares neither buffer nor the cut, so its output is the one it had before the ravines existed (G379). The true
     variant binds the two parameters for every chunk (a count of 0 and one zero row when the list holds none); a world
     without ravines creates and uploads no ravine buffer at all (`RavineData` is null for the false variant, which
     declares none; until T4c a one-row buffer was uploaded for every chunk and never read). In the gate editor
     the two variants compiled at the first launch with `Ravines.ush` took 0.80 to 0.88 s each, 0.84 s on average (the
     other two came from the cache; all four together were not timed).

   **Cave entrances** (`CaveEntrances.ush`; `CAVE_SYSTEM.md`, "Entrances"). The chunk's tube rows, built on the render
   thread with the function the CPU generator uses (`FVoxelChunkEntranceSegments::Build`, from the request's store of
   cells), are uploaded as `CaveEntranceSegmentCount` and `CaveEntranceData`, a `StructuredBuffer<float4>` of 2 float4s
   a segment of a tunnel's axis relative to the chunk's origin: `[A, radius] [B, 0]`. After the caves and the material
   (both material paths) and before the flags, `GpuCaveEntranceDistance` takes the least distance over the rows with the
   CPU's operations in the CPU's order (`VoxelCaveEntranceCarve::SegmentDistance`) at the voxel's offset from the chunk's
   origin (a block world's rows hold each segment's raised copies too, D435: more rows, about three times as many at a
   voxel of 75 uu, and the same shader); under two voxels the density becomes the lesser of itself and
   `SignedDistanceToDensity` of the distance, and a voxel still solid within 1.5 voxels takes `CaveWallMaterialID` where
   `CaveWallOverrideEnabled` is set (the CPU's condition: caves on and the configuration's override), or the deep rock
   where its rule holds (G407), except a voxel an ore vein gave its material (`bOreVoxel`, set where the ore is written
   and declared only in the variant with entrances), which keeps its ore as on the CPU: an ore is never replaced by a
   cave wall material. The voxel size is the base voxel size at every LOD (`EffectiveVoxelSize`). The cave and
   underground flags then follow from the density before the caves, so the post-passes keep a tunnel under the water
   level dry.
   - **The variant.** The carve is a permutation of its own, `FGenerateVoxelDensityCS::FCaveEntrances`
     (`VOXELGEN_CAVE_ENTRANCES`), beside `FTerrainRegions` and `FRavines`: eight variants. The dispatch takes the true
     variant for every chunk of a world whose requests carry a store (`UsesGpuCaveEntrances`), whether a tunnel reaches
     the chunk or not, so two chunks of one world never differ by a variant's rounding; there the two parameters are
     bound for every chunk (a count of 0 and one zero row when no tunnel reaches it). A world without entrances takes the
     false variant, which declares neither and compiles from the text it compiled from before (G379), and builds,
     binds and uploads no entrance buffer (`CaveEntranceData` is null). In the gate editor the four new variants
     compiled at the first launch with `CaveEntrances.ush` in about 0.92 s each (0.86 to 1.00 s); the four without it
     came from the cache, so their text had not changed. No base figure exists to set this against.

   The same walk leaves the surface under the lines at the voxel's column (`ConditioningLineSurface`, the CPU's
   `FVoxelChunkLineSurface`; `WORLD_MODES.md`, "The surface under a line"): the band's material and depth where the
   voxel's column lies on a line's band (the later line's where two overlap) and the largest of the lines' minimum
   cave depths, each times its line's profile there. A line of strength 0 has a profile and no weight, so it paints
   and moves no height. The cave carve takes the depth (`GpuCaveCarve`'s `MinDepthUnderLines`: every layer's minimum
   depth is at least it), and the material step writes the band's material down to its depth after the height rules
   and before the cave-wall override and the ores, in the biome pipeline and in the depth-only one.

   **The 3D relief** (`Relief3D.ush`; `WORLD_MODES.md`, "The 3D relief"). With `Relief3DEnabled` (a heightmap world with
   the relief, smooth or block, from the request's `Relief3D`; one parameter a member the shader reads, `ReliefAmplitude` to
   `ReliefSuppressUnderSea`, and the relief's and the mask's slots in `NoiseOrigins`) the heightmap branch works out the
   column's amplitude in the CPU's order: the setting times the region mask, the sea term and the keep weight (the
   table below), and the slope weight from the four neighbours' heights when it is on. The product without the slope
   weight bounds the amplitude, so a voxel outside that bound's band samples no noise. A voxel in the band samples the
   relief's noise once and takes the field; within the density's reach of the relief's surface it samples its six
   neighbours' noise in one loop (one inlined copy of the noise) for the gradient and divides the field by the
   gradient's length, beyond it takes the field alone; the material depth follows from the same field and gradient.
   The four neighbours' heights are taken once for every reader that needs them (the steep face's divisor, the slope
   weight, the field's gradient), and with the slope weight and the caves only in a voxel under the height of a column
   whose bound is over 0. The cave depth of a column whose amplitude is over 0 is shifted by Amplitude x (1 - Bias), in
   the band and under it (`ReliefCaveDepthVoxels`). Every function mirrors its `FVoxelRelief3D` twin operation for
   operation. FGenerateVoxelDensityCS compiles in 13.35 s for SM5 (FXC) with the relief. A block world runs the same code
   without the steep face's divisor (D435, D263); the shader did not change for it.
2. **Biome blend** from temperature, moisture and continentalness, before the caves (the caves read the leading
   biome's cave overrides).
3. **Caves**: `GpuCaveCarve` with the biome's overrides and the sea's minimum depth, over the generated layers (the
   first four enabled, packed by `BuildNoiseOrigins` and `BuildDensityShaderParameters` from
   `UVoxelCaveConfiguration::GetGeneratedLayers`; `CaveLayerCount` is their number). `CaveOverridesOnlyDeepen` makes an
   override only raise a layer's minimum depth (D244). On a world with a floor (D228) `CaveFloorEnabled` is set and
   `CaveFloorOffsetZ` is the floor's Z less the chunk's origin, in single precision from a difference taken in double;
   `GpuCaveFloorFade` scales the carve and the entrance tube over the 8 voxels above it
   (`VOXELGEN_CAVE_FLOOR_FADE_VOXELS`) and nothing carves under it (`CAVE_SYSTEM.md`, "The layers' rules" and "The
   floor"). No permutation: a world without a floor or the flag binds 0 for both. The GPU has no chunk skip.
4. **Material**: the blended biome material (dithered in blend zones, G39), underwater materials, height rules, the
   cave-wall override, the deep rock and ore veins. The deep rock (G407; `BIOME_SYSTEM.md`, "The deep rock") is four
   parameters, `DeepRockEnabled`, `DeepRockMaterialID`, `DeepRockMinDepth` and `DeepRockBlendDepth`, set on the biome
   path with the configuration's `bEnableDeepRock` on and 0 otherwise; `GpuDeepRockApplies` (`BiomeMaterial.ush`) takes
   the material depth and the voxel's dither key (`BlendDitherBase` plus the voxel's coordinate) and forms the CPU's
   threshold in the same two steps, `precise` so no multiply-add is fused. It is called at the material step and at the
   tube's wall, behind a branch on the flag, with no loop and no buffer read; the planet branch does not read it.
   - **The variant.** The deep rock is a permutation of its own, `FGenerateVoxelDensityCS::FDeepRock`
     (`VOXELGEN_DEEP_ROCK`), beside `FCaveEntrances`: sixteen variants. The dispatch takes the true variant where the
     chunk is on the biome path of a heightmap world with the setting on (`UsesGpuDeepRock`, which also sets the four
     parameters); the false variant declares neither the parameters nor the rule, so the shader's text is the one from
     before the deep rock. With the code compiled into every variant and skipped at run time, 207 of the 486 parity lines
     of worlds with the setting off moved by a rounding (G379's case); with the variant they are the record's.

   **The water over a column** (the hydrology plan's H2; `WATER_SYSTEM.md`, "A chunk's water columns"). Steps 3 and
   4 compare the column's terrain with the water over it: one level for the chunk (`WaterLevelEnabled`,
   `WaterLevelHeight`, on a planet `PlanetWaterAltitude`), or, where a lake or a river reach may reach the chunk, the
   chunk's water columns. The dispatch builds them with the function the CPU generator uses
   (`FVoxelChunkWaterColumns::Build`, from the bodies the request carries) and uploads them once as
   `WaterColumnData`, a `StructuredBuffer<float4>` with `WaterColumnsEnabled` set: a row a column on a heightmap world
   (X + Y x the chunk size), and on a planet, which has no columns, the chunk size's rows of the down-lines' shifts and
   then a row a down-line (`FVoxelDownLines`, the lines stage 2 walks; `PlanetWaterColumn` finds a voxel's line from the
   shift rows, `WaterLineAxisA` and `WaterLineForward`). A row is `[the level the terrain is compared with, the level
   a voxel is compared with, the minimum cave depth in voxels, 0]`: world Z on a heightmap world; on a planet the
   level as an altitude over the datum and the level less the anchor's distance from the centre, both formed in
   double; -1e30 where no body covers the column, which fails every comparison. The third value is a lake's minimum
   cave depth over its footprint and deepens the caves' as a line's does. A chunk with one level uploads nothing: the
   parameter stands on the line data's buffer and nothing reads it.
   `VoxelWorlds.Generation.GPUvsCPUWaterBodiesParity` holds the two sides to each other.

   **The relief's keep table.** On a world with the 3D relief the dispatch builds the chunk's keep weights with the
   function the CPU generator uses (`FVoxelChunkReliefColumns::Build`: the request's zones, the chunk's line segments and
   valley columns, the request's water bodies) on the render thread, beside the water columns, and uploads them once as
   `ReliefKeepData`, a `StructuredBuffer<float>` of a weight a column (X + Y x the chunk size) with `ReliefKeepEnabled`
   set. A chunk whose every column keeps 1 uploads nothing and reads 1.
5. Pack density, material, biome and flags into one `uint` per voxel.

### Stage 2: Post-passes

The water fill and the underground classification run as compute passes in the same render graph
(`AddVoxelPostPassDispatches` in `VoxelGPUNoiseGenerator.cpp`), so the readback returns finished voxel data and no
thread does per-voxel work after it. Heightmap modes scan world-Z columns (`WaterColumnSeedCS`, `WaterFloodSweepCS`,
`UndergroundColumnCS`, `UndergroundMarkCS`, `UndergroundApplyCS`); a planet scans digital lines along each chunk's local
down (`WaterLineSeedCS`, `UndergroundLinesCS`, one thread per line, on the lines `FVoxelDownLines` computes for the CPU
passes) and floods inside the sea sphere (`WaterFloodSweepRadialCS`).

A chunk with water columns (a lake or a river reach may reach it) runs four other kernels for the water fill, which
read the same buffer as `WaterColumns` in place of the one level: `WaterColumnSeedColumnsCS` (each column seeds from
its own level, when that level is not under the chunk), `WaterFloodSweepColumnsCS` (a voxel takes water at or under
its own column's level), and on a planet `WaterLineSeedColumnsCS` and `WaterFloodSweepRadialColumnsCS` (each
down-line's own level; `DownLineOf` finds a voxel's line, and every line is walked). The kernels of a chunk with one
level and their parameters are as they were, so a world with no lake and no river reach dispatches what it did.

### Stage 3: Readback

The streaming path never stalls a thread. `FVoxelGPUNoiseGenerator::BeginGenerateChunkGPU` enqueues the graph and an
`FRHIGPUBufferReadback` copy in one render command and returns a handle; the chunk manager calls
`PollGenerateChunkGPU` once a frame until it reports `Ready` (or `Failed`). A landed result is scanned for a uniform
value (all air, all rock, open sea) so the chunk can be stored collapsed (G67). `GenerateChunkAsync` with the blocking
`ReadbackToCPU` remains for tests and editor tools.

## Where the GPU path cannot run

The GPU generator needs a renderer and the global shader map its compute shaders come from.
`FVoxelGPUNoiseGenerator::CanRunInThisProcess` asks for both: `FApp::CanEverRender` (the renderer's own question, which
the voxel renderer asks before it draws: false in a dedicated server process, under `-nullrhi` and in a commandlet) and
the global shader map of the feature level. Where it says no, the chunk manager generates on the CPU by itself and says
why (`Using CPU noise generator: the world allows the GPU, but a dedicated server process has no renderer (G289)`).
PIE's dedicated server, a listen server and a client run in a process that renders: they generate on the GPU as
before. Nothing else in the plugin dispatches a compute or global shader (generation's are the only ones,
`VoxelGenerationShaders.cpp`), and the rest of the render work a server could reach skips a dedicated server already:
the renderer and its region components (`FApp::CanEverRender` and the net mode), the far field, the far ocean, the
planet's ocean shell and the lakes' and rivers' meshes (the net mode), the map (the net mode); scatter's instanced
components and the collision have no render commands of their own.

**Results (G289, 2026-11-25).** Before: `UnrealEditor.exe <project> VoxelDemo -server` (uncooked) chose the GPU and
stopped at its first generation, `Assertion failed: GGlobalShaderMap[Platform]` in `GetGlobalShaderMap`, from the render
command `BeginGenerateChunkGPU` enqueues (`UVoxelChunkManager::LaunchAsyncGeneration`), exit 3; a server process ran only
with `-VoxelForceCPU` on its command line (`first_use_trace.py --net` passed it). After: the same process generates on
the CPU by itself, and a `-game` client that joins it generates on the GPU (`Scripts/qa/server_process.py`: five
sessions on VoxelDemo, the client walking 240 to 298 m; the server running at the end, the client's pawn and the
server's copy of it walking on collision and 0.0 to 1.6 uu apart at the end). The two machines stand on the same
terrain: 520 down-traces of the collision at eight places of the walks, in the editor with the GPU generator and with
the CPU's alternated twice, hit the same height at every point (0.00 uu apart), and the parity lines are the record's
(249 identical). The client was still corrected more on the GPU than on the CPU at four places of the walk (G299,
closed 2026-11-28): a cause the traces put outside the settled terrain, which was the server lagging its window (its
scatter launched in the queue's order, [SCATTER_SYSTEM.md](SCATTER_SYSTEM.md), "The launch order", and its neighbour
re-cooks queued below every first cook, [STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md), "Neighbour re-cooks on a
server process"). `-VoxelForceCPU` and
`voxel.Stream.GPUGeneration 0` force the CPU as before (`VoxelWorlds.Streaming.GeneratorChoice.Rules` and
`.ThisProcess`); in the editor the GPU path is still the one used (the scatter digest on VoxelDemo the record's).

## Parity tests

Generation on the GPU must equal the CPU's within float rounding. The `VoxelWorlds.Generation.GPUvsCPU*Parity` tests
(`Material`, `BlendDither`, `IslandBowl`, `Caves`, `NoiseType`, `Water`, `OreVariant`, `Spherical`, `ClimateShaping`,
`Line`, `WaterBodies`, `Valley`, `SlopeDensity`, `Relief3D`, `TerrainRegions`, `Ravine`, `GPUvsCPURavineBrookParity`, `GPUvsCPUCaveEntranceParity`, `GPUvsCPUValleyPlanetParity`, and `GPUvsCPUDeepRockParity`) and
`Generation.GPUNoiseGeneratorAsync` compare whole chunks and log a CRC per case. They need a real RHI: under
`-nullrhi` they skip themselves, so run them in the editor (the project `CLAUDE.md`, "Running correctness tests").
`GPUvsCPUSlopeDensityParity` holds the steep-face density to the CPU's at LOD 0, 1 and 2: the steep plane at voxel
sizes 75 and 100 with its origin about 10 and 20 km out, the island's falloff edge, a valley's side, a levelled line
on a grade, and the steep plane at 100 with the caves and a water level through the chunk (the cave carve on the
divided density, the cave flags and the underwater test; the test asserts its CPU chunk holds a voxel a cave carved
within the reach of the surface and a water voxel), six cases, each also generated on the CPU without the flag to show
the flag changes it; the steep plane at 75 takes a material threshold of 96 % for G363 (the CPU's and the shader's
material bands without biomes differ at voxel sizes other than 100) and runs again with the flag off to show the flag
makes the agreement no worse.
`GPUvsCPURelief3DParity` holds the 3D relief to the CPU's at LOD 0, 1 and 2 on nine cases: the plain relief, the region
mask, a zone and a line, a valley, a lake, caves under a water level, the same with the slope weight, the island, and
a shaped field; each is also generated on the CPU without the relief to show it changes the chunk. On DirectX 12 and
DirectX 11 every case passes at the default thresholds (at most 85 voxels of the zone and line case's 32,768 differ in
density, none by more than 2 steps), and its 27 lines joined the record
(`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-10_t2a.txt`). Since the plan's T7a three more cases are block
worlds, "Relief blocks" (with the biome blend, for G363), "Relief blocks lines" (a line and a valley) and "Relief blocks
caves" (64 voxels a side, with cave layers, an entrance's tunnel and an underground depth), without the steep face's
density. They also count the voxels solid on one generator and air on the other, at most 8 a chunk, because on a
block world each is a whole block (G594); all three have none.
`GPUvsCPUTerrainRegionsParity` holds relief per region to the CPU's at LOD 0, 1 and 2 on 21 cases at the default
thresholds: the fine bake on the plane, the island and a planet; the erosion field's height scale and ridge weight
alone; the shape curve alone and under a banded shape weight; everything on, on the plane, the island, a valley's side,
the 3D relief's plane and 10 and 20 km out; a biome's erosion range; a ridged world (since D235, `ridged_world`: the
steep plane, its noise ridged, the erosion field on); and a planet with every setting on, which ignores them. A CPU run without each case's settings shows they change its chunks. The fine bake's plane case has 133
voxels whose material alone differs (99.59 % among voxels of equal density at voxel size 75: G363, the material bands
without biomes). Six cases, `off_demo_a` to `_f`, check the off path: VoxelDemo's terrain built in code with every
setting off, at the six chunks whose density moved with the terms' code on that path. Their GPU CRC lines are the
base's, so a change of the off path's code generation shows in the record. Its 60 lines joined the record
(`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-12_t3.txt`).
`GPUvsCPURavineParity` holds the ravines' cut to the CPU's at LOD 0, 1 and 2 (which today give one result per case, the same
crc at each: G382) on 16 cases: ten over ravines of
`GPUvsCPUValleyParity`'s plane with set B's ravines at a density of 0.5 (a floor's middle, a wall, a head in its taper,
an end, a piece across a tile's border, a ravine in a valley's side, the island, the 3D relief, relief per region, and
a chunk far from the origin), each also generated on the CPU with the same valleys and no ravines to show the ravines
change at least 50 of its voxels, and held to at most 32 voxels differing in density, ties left out
(`TESTING_STRATEGY.md`), and none by more than 2 steps. A tie is judged on the CPU's value alone, so at a site whose
floor lies on a byte's step a GPU offset of that floor under half a byte shows only as ties; the other ravine cases
still count it. And six, `off_demo_a` to `_f`, VoxelDemo's terrain with no ravines at `GPUvsCPUTerrainRegionsParity`'s six chunks
(the variant without ravines), whose lines equal that test's in the record. Its 48 lines joined the record
(`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-13_t4b.txt`, 408 lines). T4c added a seventeenth case,
`wall_layers`: a chunk across a ravine's wall with three biome layers (grass to 1 voxel, dirt to 4, stone under), chosen
among the chunks across the walls of the first eight deep pieces as the one where the CPU gives stone to the most
solid voxels within 3.5 voxels of their column's height (50 or more), its grass watched at 99 % (without the shift a
wall's top voxels read grass). The wall's material moved the GPU crc of the test's 30 ravine lines (their CPU and GPU
counts did not move).
`GPUvsCPURavineBrookParity` holds a brook down a ravine's wall to the CPU's at LOD 0, 1 and 2 (D238): on
`GPUvsCPURavineParity`'s plane with a sea and the hydrology at its defaults over 12 by 12 km (the springs' spacing
lowered until 150 or more lie in it), of the systems' lined runs with an arc onto the floor the one whose entry falls
the most (300 uu or more); two chunks, across the wall halfway down the entry's fall and on the floor below, each with
the reach's bed among the chunk's lines and its body among its water levels, each shown by a CPU run without them to
change 50 voxels or more and hold 20 water voxels or more; the thresholds are `GPUvsCPUWaterBodiesParity`'s. With the
`wall_layers` case its 6 lines and 3 more made the record
`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-14_t4c.txt` (417 lines, 48 tests).
`GPUvsCPUCaveEntranceParity` holds the cave entrances' tube to the CPU's at LOD 0, 1 and 2 (the terrain variety plan's
T5b, D241) on ten cases of a plane with entrances on and every cell in a case's reach stored: a chunk holding a mouth,
one holding two joints of a tunnel's axis, one holding an arrival, the two chunks either side of a face a segment
crosses, the wall material on, a chunk wholly under a water level whose top layer the tube carves (no tube voxel holds
water on either generator, and a CPU control with the cave flags cleared floods them), a mouth on the 3D relief, a chunk
a ravine cuts (the variant with ravines and entrances) and a chunk far from the origin. Each is non-vacuous (the tube
carves at least 50 of its voxels; the wall case gives 20 or more the wall material; the ravines change 50 or more) and
held tighter than the thresholds: no voxel's density differs by more than 2 steps, and of the voxels the tube changes on
the CPU none differs on the GPU in density by more than 2 and at most 32 in any byte. Six more, `off_demo_a` to `_f`,
are VoxelDemo's terrain without a store at `GPUvsCPURavineParity`'s six chunks (the variant without entrances), whose
lines equal that test's apart from the name. Its 48 lines and the 417 before them make the record
`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-15_t5b.txt` (465 lines, 49 tests).
The terrain variety plan's T5c added six cases to three tests, 18 lines: `GPUvsCPUCavesParity`'s "Caves five layers"
(a fifth enabled layer that opens air the first four leave solid: both generators take the first four), "Caves
overrides deepen" (a biome override shallower than the layer with the flag on) and "Caves deepen under the sea"
(`UnderwaterMinDepth` shallower than the layer with the flag on), "Caves floor" (a chunk the floor's fade crosses, the
floor 3.5 voxels over its bottom); `GPUvsCPUSphericalParity`'s "Planet overrides deepen"; and
`GPUvsCPUCaveEntranceParity`'s "Entrances floor" (an arrival whose tube reaches under a floor set near it: no tube
voxel at or under the floor on either generator). Each case's chunk is one its setting
changes. With the 465 before them unchanged they made the record
`Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-15_t5c.txt` (483 lines, 49 tests); the gate's current
record is the one `TESTING_STRATEGY.md` names. The same plan's T7a added `GPUvsCPUCavesParity`'s "Caves floor blocks", the floor
case on a block world, 3 lines: the request carries the floor there too, and its voxels are the smooth case's (one CRC).
Its second piece added `GPUvsCPUCaveEntranceParity`'s "Entrances blocks", 3 lines: a chunk along a tunnel of the plane's
block world twin, with the raised rows (66 segments, 917 voxels carved). There a density one step off across the solid
threshold is a whole block that one generator has and the other has not, so the case also asserts that no voxel is solid
on one generator and air on the other: none is, and none of the 2,095 voxels the tube changes differs.

The shader carries the current rules only. VoxelWorlds 8 kept two dead legs behind parameters pinned to 1, the classic
Simplex kernel (before G43) and the old blend pick (before G39), because removing them changes DXC's code generation;
G97 removed them (2026-11-02), and G88 the noise's amplitude parameter (`NoiseFBM3D`'s octave weights start at 1). The
GPU's output moved by rounding in 24 of the 111 parity lines, the record since then
(`Documentation/CodeReview/VW8/gpu_parity_lines_2026-11-02_generation.txt`): G97 alone moved all 24 (the InfinitePlane
case, the caves under the sea and six planet cases, each at three LODs), and G88 the InfinitePlane case's three again.
Every test still passes and no line has a voxel whose density differs from the CPU's by more than 2 steps; the moved
lines' density disagreements went from 2-50 voxels of 32,768 to 3-48, their material disagreements from 0-7 to 0-9.
The CPU did not change (the headless suite's mesh digests and the explored maps are byte-identical to before).

## Performance

A 32^3 chunk dispatches 8x8x8 groups of 64 threads (one thread per voxel); a 64^3 chunk 16x16x16. The shaders keep
their branches and loops un-inlined (`[branch]`, `[loop]`, one cellular search for Cellular and Voronoi) so FXC
compiles them for SM5 (DX11) in seconds rather than hours (F2.13, `VISUAL_POLISH_PLAN.md`).
