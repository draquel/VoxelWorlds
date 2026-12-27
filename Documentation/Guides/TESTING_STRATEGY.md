# Testing Strategy

> State as of 2026-11-02 (code review CR5), with the tests of later plans where they are described (the last, the
> terrain variety plan's T7a, the cave entrances on block worlds, 2026-12-26).

How the project's automation tests are organised and run: the headless suite, the GPU and render-proxy tests it
cannot run, the in-editor gate that runs them, the mesh digest, the shared fixtures, and the traps the code review
met. Which gate a change needs is decided in `Scripts/qa/README.md`; this guide does not repeat it.

## The suite

Every test is an Unreal automation test (`IMPLEMENT_SIMPLE_AUTOMATION_TEST` and friends), compiled only in
development builds (`WITH_DEV_AUTOMATION_TESTS`; ItemInventoryPlugin, EquipmentPlugin and some of VoxelCharacterPlugin's
use `WITH_AUTOMATION_TESTS`). A test file carries the guard itself, after its includes, even when the fixture header it
includes is guarded: a file that uses a guarded fixture without it fails to compile in Shipping, where the fixture is gone
(G234; the check is the parent's `Scripts/qa/build.ps1 -Shipping`). The project's test roots:

| Root | Plugin |
|---|---|
| `VoxelWorlds.*` | VoxelWorlds (every module), and VoxelWorldPOI under `VoxelWorlds.POI.*` |
| `VoxelCharacter.*` | VoxelCharacterPlugin |
| `Dungeon.*` | ProceduralDungeonPlugin |
| `ItemInventory.*` | ItemInventoryPlugin (crafting and storage included) |
| `Equipment.*` | EquipmentPlugin |
| `Interaction.Channeled.*`, `.Flow.*`, `.Points.*`, `.Prompt.*`, `.Targeting.*`, `.WorldItem.*` | InteractionPlugin |
| `VehicleDynamics.*`, `VehicleFramework.*` | the vehicle plugins |
| `VoxelWorldSave.*` | VoxelWorldSave |
| `WorldClock.*`, `WorldWeather.*` | WorldClockPlugin, WorldWeatherPlugin |
| `VoxelEngine.Debug.*`, `.Input.*`, `.SmoothTerrain.*`, `.Valleys.*`, `.Vehicle.*`, `.Video.*`, `.Water.*` | the game module (`Source/VoxelEngine/Private/Testing/`) |
| `VoxelEngine.Replication.*` | the game module's replication tests, in the editor only (below): no headless root |

The list the runs use is `roots` in `Scripts/qa/suite_levels.json`; a new root is added there. The `Interaction` roots are
named one by one because the bare root also catches an engine Metasound test.

The headless run is `Scripts/qa/run_suite.ps1`: with the editor closed it runs

```
UnrealEditor-Cmd.exe VoxelEngine.uproject -ExecCmds="vf.SpotCars 0, Automation RunTests <filter>; Quit" -nullrhi -unattended -nopause -NoSound -abslog=Saved/Logs/qa_<tag>.log
```

(with Claudius' and the MCP server's HTTP off) and prints the wall time, the result counts and every failure. With no
`-Level` and no `-Filter` the filter is every root, and the script exits 0 even when a test failed. Use the D: engine
(`D:\Program Files\Epic Games\UE_5.9`, or `UE_ENGINE_ROOT`) and never run the suite during a build.
`logwarnings.py <before> <after>` compares two runs' warning kinds.

### The levels

About 2,230 tests run headless, and a few of them take most of the time, so `-Level` runs part of the suite:

| `-Level` | Runs | Time |
|---|---|---|
| `task` | every test but the slow ones and the measures, plus the slow tests `-Slow <groups>` names | 6 min (16 with the slow `VoxelWorlds.Generation`) |
| `pr` | every test but the measures | 32 min |
| `full` | every test | 46 to 52 min |

A level's run checks its log (each test of the level ran and passed, no test the source scan does not know) and exits 1
when it does not hold. When each level is due, the `-Slow` groups and the editor gate's parts are in
`Scripts/qa/README.md`.

**How a test becomes slow.** A test that takes over 2.0 s and is on neither list still runs at every level; the run prints
it as `SLOW, NOT LISTED`. `python Scripts/qa/suite_levels.py refresh <full log>...` rewrites the slow list in
`suite_levels.json` from whole runs, by each test's slower time; then `suite_levels.py write-config` writes the engine's
test groups into `Config/DefaultEngine.ini`, and both files are committed. Times move with the machine's load, so a test
near 2.0 s can come and go. A new test is in the fast set until it is listed, and the lists only take a test out of a
level by its exact name, so a renamed test runs again at every level. The three measures
(`VoxelWorlds.Generation.CaveEntrances.Timing`, `.Caves.SkipTiming`, `.Relief3D.Timing`) are listed by hand under
`measures`; other `.Timing` tests are ordinary tests, slow ones among them.

A single root or test runs the same way with `-Filter` (for example `-Filter VoxelWorlds.Streaming.SeamRegistry`), or
in a running editor from the console (`Automation RunTests <filter>`), the Session Frontend, or the `unreal-mcp`
server's automation test toolset.

## Where tests live

Each module keeps its tests in a `Tests/` folder, in one of two places:

- at the module root (`Source/<Module>/Tests/`): every VoxelWorlds module (`VoxelCore`, `VoxelGeneration`,
  `VoxelLOD`, `VoxelMap`, `VoxelMeshing`, `VoxelNavigation`, `VoxelPCG`, `VoxelRendering`, `VoxelScatter`,
  `VoxelStreaming`, `VoxelWorldsEditor`), InteractionPlugin, VoxelWorldPOI, VoxelWorldSave and WorldClockPlugin;
- under `Private/Tests/`: EquipmentPlugin, ItemInventoryPlugin, ProceduralDungeonPlugin and VoxelCharacterPlugin.

The code review recorded the split (FW-08 in `Documentation/CODE_REVIEW_PLAN.md` §9.3.10, one placement at the module
root proposed); new tests follow the module's existing folder. A test file is named for what it covers
(`VoxelSeamRegistryTests.cpp`, `VoxelEditRemeshTests.cpp`), and a test's name says the rule it pins, with the review ID
in the file's comment (`VoxelWorlds.Streaming.EditRemesh.Plane`, G56/G57).

A test's name must not be another test's name plus a dotted suffix: with tests `A` and `A.B`, the automation tree
makes `A` a group, and the shorter test then runs neither in the whole suite nor under a filter, with nothing failing to
show it (G452: `CaveEntrances.Floor` and `CaveRoute.WetRule` stopped running that way, and `Relief3D.ColumnAmplitudes`
had not run since 2026-12-10). Name the longer one without the dot (`CaveEntrances.FloorMiddleArrival`).
`python Scripts/qa/check_test_names.py` checks every test and spec name under `Source` and `Plugins` for such a
prefix or a duplicate and exits 1 on one; it is part of the headless gate (`Scripts/qa/README.md`).

The game module's `Source/VoxelEngine/Private/Testing/` holds the world collector (below) and the one test that spans
the framework plugins, `VoxelEngine.Replication.Framework` (below): the plugins may not depend on each other that way,
and CommonGameFramework, under all three, cannot depend on them.

## Tests that need a GPU or a render scene

Under `-nullrhi` there is no GPU to dispatch to and components create no scene proxy. These tests check
`GUsingNullRHI`, log `Skipped: ...` with `AddInfo` and **return success**, so a headless run reports them green
without running them:

| Test | Needs | In the editor gate |
|---|---|---|
| `VoxelWorlds.Generation.GPUNoiseGeneratorAsync` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUMaterialParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUBlendDitherParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUIslandBowlParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUCavesParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUNoiseTypeParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUWaterParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUOreVariantParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUSphericalParity` | GPU generation | yes |
| `VoxelWorlds.Generation.GPUvsCPUSlopeDensityParity` | GPU generation (the steep-face density: the density shader's neighbour heights and slope divisor against the CPU's) | yes |
| `VoxelWorlds.Generation.GPUvsCPURelief3DParity` | GPU generation (the 3D relief: the density shader's relief field, its gradient, the keep table and the two depths against the CPU's, on twelve cases: the plain relief, the region mask, a zone and a line, a valley, a lake, caves under water, the same with the slope weight, the island, the shaped field, and three block worlds, `Relief blocks`, `Relief blocks lines` and `Relief blocks caves`, which also count the voxels solid on one generator alone, at most 8 a chunk) | yes |
| `VoxelWorlds.Generation.GPUvsCPUTerrainRegionsParity` | GPU generation (relief per region: the fine bake, the erosion field's terms, the shape curve and its weight, a biome's erosion range in the density shader against the CPU's, on 21 cases, a ridged world (`ridged_world`, D235) and a planet's that ignores them among them, and six of VoxelDemo's terrain with every setting off, whose lines are the base's) | yes |
| `VoxelWorlds.Generation.GPUvsCPURavineParity` | GPU generation (the ravines' cut in the density shader's variant with ravines against the CPU's, on ten ravine cases: a floor, a wall, a head in its taper, an end, a tile's border, a valley's side, the island, the 3D relief, relief per region, far from the origin; since T4c a wall's material with three biome layers, `wall_layers`; and six of VoxelDemo's terrain without ravines, whose lines are `GPUvsCPUTerrainRegionsParity`'s). A voxel whose densities differ by exactly one step at a tie is left out of the 32 the hold allows (D235): a tie is a voxel whose CPU density before rounding, rebuilt from `FVoxelColumnHeights::Build` and trusted only where the rebuild gives the CPU's bytes at every voxel of the case, lies within 0.001 of the byte's step, with material, biome and metadata equal; the info line says how many. On the turned gradient table the `regions` case's floor lies one float step (1.4e-5 uu) under a byte's step, flat to the bit (of the case's 88 ravines' floors the only one within 0.001), and 52 of its 53 differing voxels lie within 0.00044 of the step: 53 differing, 52 ties, 1 counted | yes |
| `VoxelWorlds.Generation.GPUvsCPURavineBrookParity` | GPU generation (a brook the hydrology lays down a ravine's wall and onto its floor, its bed among the chunk's lines and its body among its water levels, in the density shader's variant with ravines against the CPU's: a chunk across the wall and one on the floor, at LOD 0/1/2) | yes |
| `VoxelWorlds.Generation.GPUvsCPUCaveEntranceParity` | GPU generation (the cave entrances' tube in the density shader's variant with entrances against the CPU's: a mouth, a joint, an arrival, the two sides of a chunk's face, the wall material, a chunk under a water level, the 3D relief, a ravine, far from the origin, a world floor, and a block world with its raised rows, where no voxel may be solid on one generator and air on the other; and six of VoxelDemo's terrain without a store, whose lines are `GPUvsCPURavineParity`'s) | yes |
| `VoxelWorlds.Rendering.Crossfade.SwapReachesProxy` | a scene proxy | yes |
| `VoxelWorlds.Rendering.RayTracing.ChunkGeometry` | a scene proxy and ray tracing (it also skips where ray tracing is not allowed) | yes |
| `VoxelWorlds.Rendering.RayTracing.FarFieldGeometry` | a scene proxy and ray tracing (it also skips where ray tracing is not enabled) | yes |
| `VoxelWorlds.Rendering.ChunkPrimitives.Lifecycle` | a render scene (the chunk primitives, G116) | yes |
| `VoxelWorlds.Rendering.ChunkPrimitives.Crossfade` | a render scene | yes |
| `VoxelWorlds.Rendering.ChunkPrimitives.RayTracing` | a render scene and ray tracing | yes |
| `VoxelWorlds.Rendering.MaterialAtlas.TwoAtlasesInTurn` | a GPU texture to read back (its CPU half, two atlases' LUTs as separate textures, runs headless too; G211) | yes |
| `VoxelWorlds.Streaming.EditReachesProxy.Smooth` | a scene proxy | yes |
| `VoxelWorlds.Streaming.EditReachesProxy.Cubic` | a scene proxy | yes |
| `VoxelWorlds.WorldModes.InfinitePlane.GPUConsistency` | GPU generation | no |
| `VoxelWorlds.Generation.Performance` | GPU generation | no (a timing report, not a check) |

The skip sites are in `Source/VoxelGeneration/Tests/VoxelNoiseGeneratorTests.cpp`,
`Source/VoxelGeneration/Tests/InfinitePlaneWorldModeTests.cpp`, `Source/VoxelRendering/Tests/VoxelCrossfadeProxyTests.cpp`,
`Source/VoxelRendering/Tests/VoxelRayTracingProxyTests.cpp`, `Source/VoxelRendering/Tests/VoxelChunkPrimitiveTests.cpp`, `Source/VoxelRendering/Tests/VoxelMaterialAtlasTwoAtlasesTests.cpp`, `Source/VoxelStreaming/Tests/VoxelFarFieldRayTracingProxyTests.cpp` and `Source/VoxelStreaming/Tests/VoxelEditReachesProxyTests.cpp`. A new test that needs either belongs in the same
pattern and in the editor gate's filter. **A green headless suite says nothing about GPU generation or the renderer.**
The chunk-manager tests stream on the CPU into a recording renderer (below), so they run headless.

## The replication test (PIE, in the editor only)

`VoxelEngine.Replication.Framework` (`Source/VoxelEngine/Private/Testing/FrameworkReplicationTest.cpp`, D-CR23) runs
the framework plugins' flows over the real net driver: it starts Play In Editor with a dedicated server and one client
in the editor process (net mode Play As Client, one process, port 17793, a copy of the user's play settings), on
`/Engine/Maps/Entry` with its own game mode, and drives both worlds from one latent command, a step per editor frame:

1. both worlds up and the client's pawn possessed (120 s), the test's item definitions registered in both machines'
   item databases, the server spawning a chest with three ore in it and a held interactable;
2. the chest's ore on the client at its first replication;
3. an add on the server reaching the client's bag through the fast array, its callback firing there;
4. an equip the client asks for: the RPC, the server's checks, the sword out of both bags and in the main hand on both,
   `OnRep_EquipmentSlots` on the client;
5. a move the client asks for (Pending on the client, the slot changed on both), then one into the chest nobody opened:
   `NotAuthorized` back through `ClientRPC_OperationFailed`, and after a 0.5 s hold nothing changed on either machine;
6. a held interaction: the server runs the handler once, after the option's 0.5 s hold, with its copy of the player, and
   `ClientRPC_InteractionResult` ends the client's channel;
7. PIE stopped and its end awaited.

Every step but the first has a 20 s deadline (a step takes a few frames on an idle machine) and a failure is an error
naming its step (`Step '5 client equip request': timed out after 20 s waiting for ...`); a failure stops PIE. The actors
are test-only classes in the game module (`FrameworkReplicationTestActors.h`), configured in their constructors so both
machines agree on what does not replicate. The test needs the editor and a renderer: `CanRunInEnvironment` skips it
under `-nullrhi`, in a commandlet and outside the editor, and its root is outside the headless suite's filter. Stop any
PIE session before running it. The in-editor gate runs it.

## The in-editor gate

`Scripts/qa/editor_gate.py <tag> [--part=gpu|replication|swim|all] [--port=8081] [--record=<file>]` runs those tests in a
running editor and checks the GPU against the CPU. `--part` runs a part of the gate (`all` is the default): `gpu`, the GPU
and proxy tests with the parity lines and the Nanite layouts (44 results); `replication`, the replication tests but
`SwimSpeed` (13); `swim`, `VoxelEngine.Replication.SwimSpeed` (2); `all`, 59. It exits 0 green, 1 red and 2 when nothing
could be run (`Scripts/qa/README.md`, "The editor gate's parts"). The whole gate:

1. It waits for an editor on a Claudius port (`Scripts/qa/launch_gate_editor.ps1 -Port 8081` starts one beside the
   main checkout's editor on 8080) and turns off its background throttle (`disable_bg_throttle.py`: an unfocused
   editor pins itself to 3 FPS and a run stalls).
2. It runs the GPU and render-proxy tests and the replication tests (a dedicated server and clients in PIE): 59
   results for the whole gate, each expected to be a single `Success`. The filter and the count of each part are `PARTS`
   in `editor_gate.py`; what the tests cover is in `Scripts/qa/README.md` (its row for `editor_gate.py`).
3. It extracts the **parity lines** (the parity tests' `[N voxels]: density~` lines, one per case and LOD: density,
   material, biome and metadata agreement and the GPU's CRC) and compares them with the record, since the terrain
   variety plan's T7a, its third piece,
   `Documentation/CodeReview/Baselines/gpu_parity_lines_2026-12-27_t7a_relief.txt` in the parent repository (507
   lines: the 498 of the second piece's record unchanged and `GPUvsCPURelief3DParity`'s "Relief blocks", "Relief
   blocks lines" and "Relief blocks caves" at three LODs added). The second piece's, `gpu_parity_lines_2026-12-26_t7a_entrances.txt`, had 498
   lines (the 495 of the first piece's unchanged and `GPUvsCPUCaveEntranceParity`'s "Entrances blocks" at three
   LODs added). The first piece's, `gpu_parity_lines_2026-12-25_t7a.txt`, had 495 lines (the 492 of
   `gpu_parity_lines_2026-12-24_ue59.txt`, taken when UE 5.9's shader compiler moved the GPU's rounding, unchanged, and
   `GPUvsCPUCavesParity`'s "Caves floor blocks" at three LODs added). On UE 5.8 it was T6c's
   `gpu_parity_lines_2026-12-22_before_save.txt` (492 lines: T6b's with the 3 lines of `Ravine brook down the wall` at
   three LODs moved in the GPU's CRC, G390's banks on a wall; T6b's record, `gpu_parity_lines_2026-12-21_t6b.txt`, 492
   lines: T5f part 2's 486 with the 3 lines of `Entrances wall` at three LODs moved in the GPU's CRC, the ores being
   drawn over the entrance tube's wall rule, and `GPUvsCPUDeepRockParity`'s `DeepRock entrances` and `DeepRock relief`
   at three LODs added; T5f part 2's record, `gpu_parity_lines_2026-12-19_t5f2.txt`, had 486 lines: D235's with the 9
   lines of the cave entrance cases `Entrances border_a`, `Entrances border_b` and `Entrances floor` at three LODs
   moved, the fixture's sites having moved with the entrance rule's version 3; D235's record,
   `gpu_parity_lines_2026-12-18_d235.txt`, had 486 lines: T5e's 483 with the 27 lines of the nine cases that reach the
   ridged sum's turned gradient table moved, and `GPUvsCPUTerrainRegionsParity`'s `ridged_world` case at three LODs
   added; T5e's record, `gpu_parity_lines_2026-12-17_t5e.txt`, moved the cave entrance cases' 33 lines). T5c's record,
   `gpu_parity_lines_2026-12-15_t5c.txt`, had 483 lines: T5b's 465 unchanged and T5c's 18, six cases at three LODs:
   `GPUvsCPUCavesParity`'s "Caves five layers", "Caves overrides deepen", "Caves deepen under the sea" and "Caves
   floor", `GPUvsCPUSphericalParity`'s "Planet overrides deepen" and `GPUvsCPUCaveEntranceParity`'s "Entrances floor".
   T5b's record, `gpu_parity_lines_2026-12-15_t5b.txt`, had 465 lines: T4c's 417 unchanged and
   `GPUvsCPUCaveEntranceParity`'s 48, 16 cases at three LODs. T4c's record, `gpu_parity_lines_2026-12-14_t4c.txt`, had
   417 lines: T3's 360, `GPUvsCPURavineParity`'s 51, 17 cases at three LODs, which today give one result per case, the
   same crc at each: G382, and `GPUvsCPURavineBrookParity`'s 6; T4b's record, `gpu_parity_lines_2026-12-13_t4b.txt`, had
   408, and T4c's wall material moved the GPU crc of its 30 ravine lines alone. The lines cover their own cases only. In
   T3 the code of the region terms moved VoxelDemo's GPU density by one step in a few voxels with every setting off. The
   parity lines passed, and VoxelDemo's scatter digest (`digest_gate.py`) caught it. That test's `off_demo` cases now
   hold the chunks that moved. At the hydrology plan's H2 it compared **210** with
   `Documentation/CodeReview/Baselines/gpu_parity_lines_2026-11-15_h2.txt` (`parity_lines.py`; the 132 of
   `gpu_parity_lines_2026-11-06_g132.txt` unchanged, the conditioning lines' 39, `GPUvsCPULineParity`'s 13 chunks at
   three LODs, the 15 of the surface under a line, that test's five more chunks, and the water bodies' 24,
   `GPUvsCPUWaterBodiesParity`'s 8 chunks; before that: CR2's 114 less the three `BlendDither off` cases,
   gone with `voxel.Biome.BlendDither` in VoxelWorlds 8, 24 lines moved by the shader cleanup of G97 and G88,
   `Features/GPU_PIPELINE.md`, the climate shaping's 15 since VoxelWorlds#263, and G129's three: the water parity's
   chunk under the level, with the three `Caves under the sea` CRCs moved because that chunk, wholly under its sea, now
   holds its own water; every agreement figure unchanged), and G132's three: the planet parity's `Open sea`, a chunk
   wholly under the sea holding its seabed and water). A changed line is a finding to explain, not a tolerance to widen:
   a change that should not touch generation leaves every line identical.
4. It copies the editor's log to `Saved/QA/editor/`.

This is the gate for anything touching meshing, generation or rendering, and for the framework plugins' RPCs and
replicated state. The same tests can be run through
`unreal-mcp`'s automation test toolset; the parity comparison then needs `parity_lines.py` on the editor's log.

## The mesh digest

`VoxelWorlds.Meshing.Digest` (`Source/VoxelMeshing/Tests/MeshingDigestTests.cpp`, pure CPU, runs headless) meshes
fixed scenes through every CPU meshing path: both smooth meshers' chunk meshes at LOD 0, 1 and 2 in the Interior and
WholeChunk domains (with every neighbour plane, and with most missing), Marching Cubes' transition ribbon and geomorph
along +Z and a tilted up, both meshers' face, edge and corner seams at uniform and mixed LODs, each under the default
cvars and with each meshing cvar off. It logs one line per case,

```
[MeshDigest] <cvar state>.<mesher>.<terrain>.<path>.<lod> crc=<hex> v=<vertices> i=<indices>
```

and a total. `Scripts/qa/mesh_digest.py <a.log> <b.log>` compares two suite logs' lines (1,457 since CR3): a change
that should leave the meshers' output alone leaves every line identical. The first record is
`Documentation/CodeReview/CR2/mesh_digest_2026-10-31.txt`.

`VoxelWorlds.Meshing.DualContour.Bench` (`Source/VoxelMeshing/Tests/DualContourBenchTests.cpp`, headless, about a
second) meshes a 64-voxel chunk of noise terrain at LOD 0 in both domains, ten times alone and ten times in each of
four lanes at once, and logs a `[DCBench]` line per domain: the mesh's CRC and triangles, the mean per mesh alone with
its passes, and the mean and the meshes a second with four at once. It fails only on a mesh that differs between
runs. The four-at-once figure is the one to read after a change to a mesher's working memory: a job bound by memory
slows beside its own kind (G275).

`VoxelWorlds.Generation.SlopeDensity.Timing` (`Source/VoxelGeneration/Tests/VoxelSlopeDensityTests.cpp`) and
`VoxelWorlds.Generation.Relief3D.Timing` (`Source/VoxelGeneration/Tests/VoxelRelief3DTests.cpp`) run headless and log a
`[GenTiming] <case> ms=<mean ms a chunk>` line per case; they assert nothing about the times. The relief's cases come in
pairs over the same chunks, the 3D relief and the steep-face density alone, the relief side first; with the
environment variable `VOXEL_RELIEF_TIMING_FLAG_FIRST=1` the other side of each pair runs first, to see whether the
order moves a ratio. The header of each test file lists its cases. The relief's timing also logs `[ReliefTopTiming]`
lines: the mean microseconds of the relief's top and of the height a column over 10,000 columns of the default world.
`VoxelWorlds.Streaming.Relief3D.FarField.Timing` (`Source/VoxelStreaming/Tests/VoxelReliefReadersTests.cpp`) logs a far
field patch's build with the relief's rock share at 0 and over it (`[FarFieldPatchTiming]` lines), and asserts nothing about the time.
`VoxelWorlds.Generation.TerrainRegions.Timing` (`Source/VoxelGeneration/Tests/VoxelTerrainRegionsTests.cpp`) generates
the same 64 chunks of the steep plane with relief per region off, the erosion field alone, the shape curve alone and
everything, five passes each, and logs `[RegionTiming] <setting> median_ms=<ms a chunk>` lines; it asserts that every
chunk generated and that each setting changes the chunks, and nothing about a time.
`VoxelWorlds.Generation.Ravines.Timing` (`Source/VoxelGeneration/Tests/VoxelRavineTests.cpp`) generates 64 chunks along
the ravines of the valleys' parity plane with ravines off and on, each chunk off and on in turn (even chunks off first,
odd ones on first), five passes, and logs `[RavineTiming]` lines with the median ms a chunk of each; it asserts only
that the ravines change the chunks' voxels.
`VoxelWorlds.Generation.CaveEntrances.Timing` (`Source/VoxelGeneration/Tests/VoxelCaveEntranceTests.cpp`) logs
`[EntranceTiming]` lines: the CPU generator's ms a chunk without and with the cave entrances' store on 64 chunks tunnels
cross and on 64 surface chunks no tunnel reaches (five passes, the median pass), `ComputeCell`'s ms over 100 cells,
and the single-voxel reader's µs a call without and with the store near tunnels and far from them; it asserts no time,
only that the crossed chunks differ with the store and the unreached ones neither differ nor hold a row. Never compare a crossed chunk's time with an unreached one's: they are
different chunks.

Cave entrances (the terrain variety plan's T5b) are tested headless by `VoxelWorlds.Generation.CaveEntrances.*` and
`VoxelWorlds.Streaming.CaveEntrances.*` (`VoxelCaveEntranceStreamingTests.cpp`). Since the plan's T5f (G429) the
generation tests are in three files: `VoxelCaveEntranceTests.cpp` (the settings, the carve, the reader, the row boxes,
the timing, a block world's raised rows), `VoxelCaveEntranceRuleTests.cpp` (the rule's tests, the pockets and the kept
rank) and `VoxelCaveEntranceFloorTests.cpp` (the floor in chunks and across its full width), sharing
`VoxelCaveEntranceTestHelpers.h`. The fixture's main window (its 400 cells) is computed once for the tests that read
it (`MainWindow`), from a context the helper builds itself, and each of them checks the window's `Describe` and seed
against its own context before it reads the cells; the group's time is still held by two tests, `.Timing` (about
177 s) and `.ReachesCave` (about 135 s), not by the window (G429 stays open). Each file's header lists its tests: the
settings' ranges, a planet's warning and the fingerprint, a block world's with its raise (`.Settings`, `.Fingerprint`);
the rule's invariants over every site of a window, with a lake, a line, a zone and a raised sea each dropping a
candidate for their reason and a dense lattice (`.Rules`); every shallow step probed on a 100 uu grid independent of the
rule's own reach (`.ShallowSteps`, through `FVoxelCaveEntrances::ProbeShallowSteps`); a cell the same alone, after its
neighbours, twice, on a worker and from a wider gather (`.Regions`); the steepest candidate and candidate 0
(`.Steepest`, `.Candidate0`); the carve, a tunnel ending in cave air, the dry tube, the wall material, a chunk's border,
the single-voxel reader and a store with no site (`.Carve`, `.ReachesCave`, `.Dry`, `.WallMaterial`, `.Border`,
`.Reader`, `.Off`); since the plan's T5f part 2 (the rule's version 3) the pocket refusal (`.Pockets.Refused`: the main
and relief windows with the refusal off and on, no site a pocket with it and every other site the same; `.Timing`
alternates the two over 100 cells and logs their ratio), a middle arrival's drop from the end cap's bottom
(`.FloorMiddleArrival`, which rests on the one middle arrival left in the window, cell (3, 9)) and the walk's tube test
against the chunk in a world floor's fade (`.FloorFadeAgreesWithChunk`), with `.Fingerprint` asserting the term
`CaveEntrances=3:` and an entrances-off world's fingerprint unchanged; and in the chunk manager the context (`.Context`,
`.ContextRelief`), the hold (`.Wait`: with the cell jobs held, `SetCaveEntranceJobsHeldForTest`, no request is built),
two orders of chunks (`.Order`), the synchronous request (`.SyncRequest`), the readers (`.Readers`), the listing
(`.List`), a world without entrances (`.Off`), a teardown with a job in flight (`.Teardown`) and a source registered
after cells were gathered, warned of with no request built (`.LateSource`). On block worlds (the plan's T7a, D435): the
sites are the smooth twin's (`.BlockSites`), the raised rows (`.HeadroomRows`), a standing player's room along every
tunnel of the window at voxels of 75 and 100 uu (`.BlockHeadroom`: at 75 no sample blocked and 200 uu everywhere; at 100
a side block's corner may cut at most 10 uu into the capsule's circle, at no more than 0.1 % of the samples, and no more
than 0.1 % of the partly open samples may have less room, G585), and the voxel trees off the mouths
(`VoxelWorlds.Generation.Trees.MouthClearing`; `VoxelWorlds.Streaming.CaveEntrances.TreesOffMouths`: no tree within the
radius, none lost outside it, the same chunks in two orders, and the hold itself, every cell within the trees' source
reach, `ClearRadius` and 800 uu of a chunk stored by its request); `.Dry`, `.Reader`, `.Wait`, `.Order` and `.Readers`
run on both meshings, and `.Timing`'s `crossed_blocks` line gives a block chunk's time without a store, with the tube
alone and with the raise. A test that walks sites fails as vacuous when its window holds fewer than 20. The extra
digest's case `entrances` (`VoxelWorlds.Generation.DigestExtra`) holds a chunk a tunnel crosses. The arrow over uncooked
ground at a mouth is the character plugin's `VoxelCharacter.Combat.Arrow.UncookedCaveEntrance`.

The floor and the cave layers' rules (the terrain variety plan's T5c) are tested headless by
`VoxelWorlds.Generation.Caves.*` (`Source/VoxelGeneration/Tests/VoxelCaveRulesTests.cpp`, whose header lists each): the
layer limit (`.LayerLimit`: five layers generate the first four's bytes on the CPU and in the single-voxel reader, the
sentence, the warning and the asset's validation), an override that only deepens and the fingerprint's terms
(`.OverridesDeepen`, `.Fingerprint`), the chunk skip (`.ChunkSkip`: 1950 chunks in named classes, each class asserted
non-empty and holding cave air, compared byte for byte with the skip off; `.SkipTiming` logs `[CaveSkipTiming]` lines
and asserts no time), and the floor (`.Floor`: no air at or under it with entrances on too, the fade band, the bytes
more than 8 voxels up, on dry ground and under a sea, the depth-0 chunks holding cave air; `.FloorReader`: the
single-voxel reader against the chunk in the fade, solid and air and the density, with a logged `[FloorReaderTiming]`
line and no time asserted). The bounds and the floor the mode keeps are
`VoxelWorlds.WorldModes.Floor.Bounds` (`VoxelWorldFloorTests.cpp`), the window `VoxelWorlds.LOD.VerticalWindow.Floor`,
`.ColumnAbove` and `.ColumnAboveWithoutFloor`, the map `VoxelWorlds.Map.Floor.Shading`, the streaming
`VoxelWorlds.Streaming.Floor.Wall`, `.EditManager` and `.ViewerLayers` (`VoxelWorldFloorStreamingTests.cpp`), the edits
`VoxelWorlds.Edit.Floor.*` (`VoxelEditValidatorTests.cpp`), and the client's check and the server's refusal the
character plugin's `VoxelCharacter.Edit.Floor`. The extra digest's case `floor` (`VoxelWorlds.Generation.DigestExtra`,
its eighth) holds the chunk of the parity case "Caves floor".

The cave route and the generation times (the terrain variety plan's T5d) are tested headless:
`VoxelWorlds.Generation.Caves.Route.*` (`Source/VoxelGeneration/Tests/VoxelCaveRouteTests.cpp`, 22 tests whose header
lists each) runs `FVoxelCaveRoute` over fields of open cells written in the test (a corridor, a squeeze, a start in
rock, a climb limit, the node cap, a goal, the box, the sky) and the support rule (`.Support.*`: the grounded test, a
bridge over a cavern, a pit, stairs, a fall, the rule off, the deepest grounded cell, the gap, the path's steps
against the rule); `VoxelWorlds.Streaming.CaveRoute.OpenRule` (`VoxelCaveRouteOpenRuleTests.cpp`) the console's open
rule on the entrance tests' plane at a depth of 200 m, and since the plan's T5f part 2 its wet rules on a cell the
flood cannot settle (`.WetRuleUnresolvedOpen`) and the unresolved list with the `dry=` parse (`.UnresolvedList`);
`VoxelWorlds.Streaming.VoxelAt.Line` (`VoxelAtLineTests.cpp`) the line `voxel.World.VoxelAt` prints. Not covered
headless: the survey's `pockets=0` and the moment the route snapshots `unresolved_asked` (both need a play world; read
live in the plan's T5f part 2); `VoxelWorlds.Streaming.GenTimes` (`VoxelGenTimesTests.cpp`) the
census on a streamed plane with the variable at 1 and at 0. The game module's `VoxelEngine.Debug.RouteWalk.Waypoints`
and `.File` (`Source/VoxelEngine/Private/Testing/RouteWalkTest.cpp`) test the walker's waypoints, its pass rule and
its reading of a route file; the suite's default filter leaves `VoxelEngine.Debug` out, so they run with
`-Filter VoxelEngine.Debug.RouteWalk`. No in-editor test and no parity case: nothing generated changed.

Ravines (the terrain variety plan's T4b) are tested headless by `VoxelWorlds.Generation.Ravines.*` and
`VoxelWorlds.Generation.HeightParity.Ravines` (`VoxelRavineTests.cpp`, whose header lists each): the fingerprint and
the settings' ranges, a planet's warning, a world with ravines off unchanged (`Ravines.Off`), the rule's invariants over
every kept ravine of a made world (`Ravines.Rules`: the floor never rises, the end's ground at or under its floor, no
piece starting on a valley's floor; also at a density of 1 and with no valley), the same ravines from two tile sizes and four
threads (`Ravines.Regions`), the seeds, the line's shape and its least chord, the point query against a chunk's lists
(`Ravines.Carve`) and the analytic height against the generated surface (`HeightParity.Ravines`), the slab
(`Ravines.Slab`), no new standing water (`Ravines.NoNewPit`, with the flood measure's own test), the relief's weight,
and the floor along the line (`Ravines.FloorFollowsLine`, `Ravines.StraightChain`, `Ravines.RowsNotValleys`). A test
that walks ravines fails as vacuous when its window holds fewer than 20 kept ravines. The extra digest's case
`ravines` (`VoxelWorlds.Generation.DigestExtra`) holds a ravine world's chunks (T4c's wall material changed its
digest, the only case that moved).

The readers at a ravine (the terrain variety plan's T4c) are tested headless by the network's reads
(`Generation.Ravines.FindAt`, `.Line`, `.Meets`, over a made world's kept ravines and two tilings), the wall's material
(`Generation.Ravines.WallShift`: the share and the shift; `.WallMaterial`: a deep ravine's wall voxels read stone and its
floor and a filled zone grass on the CPU, a chunk no piece reaches unchanged; `.WallMaterialQuery`: the surface
query's material is the chunk's top voxel's over the ravine; `VoxelStreaming`'s `.WallMaterialReaders`: the far field's
and the tree injector's too; `Generation.Ravines.ReaderCheck`: a network with the readers' check and one without give
the same bits of the shift, and the shift is 0 wherever the check's predicate is false; `VoxelStreaming`'s
`.ReaderCheckReaders`: the map's, the surface query's and the far field's readers give the same answers with the check
on and off), the brooks (`Generation.Hydrology.Ravines.*`, `Generation.RiverProfile.Zones` and
`.ZonedBanks`, `Core.WaterLevels.ReachSteep`, `Streaming.Hydrology.RavineSurvey`; `WATER_SYSTEM.md`, "Brooks at a
ravine"), the POIs (`POI.Placement.Ravines`, in `VoxelWorldPOI`) and the swimmer at a steep stretch
(`VoxelCharacter.Water.Steep.Rule`, `.Plane`). `Generation.Hydrology.Ravines.Reaches` takes about 22 s of the suite
(three seeds over 12 by 12 km).

Relief per region (the terrain variety plan's T3) is tested headless by `VoxelWorlds.Generation.TerrainRegions.*` (the
height's terms, the bounds, the copies of the height agreeing, a planet ignoring the settings, the fingerprint),
`VoxelWorlds.Biome.CurveBake.*` (the 32- and 256-sample bakes and their lookup) and `VoxelWorlds.Biome.ErosionRange.*`
(the blend's erosion gate, off with the field off, and the climate query agreeing with generation); the extra digest's
case `regions` (`VoxelWorlds.Generation.DigestExtra`) holds its chunks.

The ridged sum's turned gradient table (the terrain variety plan's D235, G378; `NOISE_LIBRARY.md`, "Creases") is tested
headless by `VoxelWorlds.Noise.RidgedCreases.Table` (the turned rows' length and angle to the simplex's edges),
`VoxelWorlds.Noise.RidgedCreases.Octave` (one octave's zero contour traced and its straight runs measured in every
direction, on both tables), `VoxelWorlds.Noise.RidgedCreases.Profile` (the T3 candidate's two crease lines crossed with
its noise, kinked on the classic table and smooth on the turned), `VoxelWorlds.Generation.RidgedNoise.Heightmap` (which
table each heightmap sum reads, bit for bit) and `VoxelWorlds.Generation.RidgedNoise.Fingerprint` (the `RidgedNoise=2`
term against `FVoxelWorldModeFactory::ReachesRidgedNoise`, the old string refused); on the GPU by
`GPUvsCPUClimateShapingParity`'s plane and `GPUvsCPUTerrainRegionsParity`'s `ridged_world` and ridged cases.

The readers of the 3D relief (the terrain variety plan's T2b) are tested headless: `VoxelWorlds.Generation.Relief3D.Top.*`
(the relief's top against generated chunks; `VoxelWorlds.Generation.Relief3D.Top.InsideItsCell`: the top never lies
under the cell its chunk crosses in), `VoxelWorlds.Streaming.Relief3D.Readers.*` (each reader through the chunk
manager, `VoxelWorlds.Streaming.Relief3D.Readers.UnderGroundAtZone` for the conditioning `IsUnderGeneratedGround`
gathers, the switch `voxel.Relief.ReadersOnHeight` as the control, and `OffIsFree`: a world without the relief answers
bit for bit as before), `VoxelWorlds.Streaming.Relief3D.FarField.*`, `VoxelWorlds.Scatter.Relief3D.PlantsOnFaces`,
`VoxelWorlds.POI.Conditioning.NoPadSuppressesRelief`, `VoxelWorlds.POI.Search.PadOnHeight` and the arrow's
`VoxelCharacter.Combat.Arrow.UncookedRelief` and `VoxelCharacter.Combat.Arrow.ThinRoof`. A test that changes the switch sets it with `VoxelTesting::FScopedCVar`
and restores it when it ends.

The relief on block worlds (the plan's T7a, D435): `VoxelWorlds.Generation.Relief3D.BlockGenerates` and `.BlockColumns`
(a block world generates it, without the steep face's density), `.BlockTop.*` (the made top against every generated
column, and where nothing moves the ground the height's block top), `.Resolves` (the spacing limit of the far reads),
`VoxelWorlds.Generation.Trees.Relief.*` (the trees on the made top, one decision a tree whatever chunk asks, a world
without the relief unchanged), `VoxelWorlds.Scatter.Relief.*` (the block extractor, by brute force),
`VoxelWorlds.Streaming.Relief3D.Readers.Block*` and `.TreesAndRelief`, `VoxelWorlds.Streaming.Relief3D.FarField.Block*`,
`VoxelWorlds.Map.Relief3D.*`, `VoxelWorlds.Streaming.Hydrology.MadeGround` (the survey's counts against the made ground)
and `VoxelWorlds.Core.WorldConfiguration.TerrainShapeWarnings`. The tree tests' world hands one seed in as the world's
and the noise's, so they cannot see G589. The settings warnings add a kind to the suite's log: the planet's terrain
shape warning, from the reader tests that build a planet with the relief turned on.

## Test worlds and the garbage collector

Tests that build worlds (`UWorld::CreateWorld`, then `DestroyWorld`) leave them to the garbage collector, and nothing
collects garbage during an automation run. In the editor every test world keeps its render scene alive, and at about
128 of them the D3D12 device is removed (G38). The game module collects garbage when a test ends with at least
`vox.Tests.GCEveryWorlds` (32) worlds cleaned up since the last collection
(`Source/VoxelEngine/Private/Testing/AutomationWorldCollector.cpp`; 0 = never). Keep it on for in-editor runs. A test
that builds a world destroys it (or lets its fixture's destructor do so) and holds no pointer into it afterwards.

## Shared fixtures

Code review CR2 (row 17) folded each plugin's private copies into one fixture header per plugin:

| Fixture | Header | Gives |
|---|---|---|
| `VoxelTesting::FTestChunkWorld` | `Source/VoxelStreaming/Public/Testing/VoxelTestChunkWorld.h` | a transient game world with a real chunk manager on an actor: `Create`, `ConfigureSmallPlane` / `ConfigureSmallPlanet` / `ConfigureThreeLODBands`, `StartManager`, `SetViewer`, `Settle`, `Stop` (the destructor stops too); CPU generation, no collision, scatter or caves by default |
| `VoxelTesting::FRecordingMeshRenderer` | same | the tests' only mesh renderer: the latest mesh per chunk and its LOD, the seam bucket per owner, the water tiles, submit counts; `SimulateProxyRecreated` drops everything as a recreated scene proxy does |
| `VoxelTesting::FScopedCVar` | `Source/VoxelCore/Public/Testing/VoxelTestScopedCVar.h` | a console variable set for a scope (see the traps below) |
| `VoxelMeshingTestFixtures` | `Source/VoxelMeshing/Tests/VoxelMeshingTestFixtures.h` | the test chunk, both meshers' configurations, voxels from a solid predicate, the closed-surface checks' keys |
| `VoxelScatterTesting` | `Source/VoxelScatter/Tests/VoxelScatterTestFixtures.h`, `Source/VoxelScatter/Public/Testing/VoxelScatterTestDefinitions.h` | a world with a scatter manager, heightmap chunk voxels per column, the scatter definitions the tests use |
| `VoxelFarFieldTestRig` | `Source/VoxelStreaming/Tests/VoxelFarFieldTestRig.h` | a far field with synchronous builds for the sphere and the plane |
| `VCTesting::FPlayWorld` | `Plugins/VoxelCharacterPlugin/Source/VoxelCharacterPlugin/Public/Testing/VCTestWorld.h` | a world that has begun play, for characters, controllers and interactables (VoxelWorldPOI uses it too) |
| `DungeonCoreTesting`, `DungeonVoxelTesting` | `DungeonCoreTestFixtures.h`, `DungeonVoxelTestFixtures.h` under ProceduralDungeonPlugin's `Private/Tests/` | dungeon configurations, results and tile sets; a voxel world for stamps |

A suite with its own configuration derives from the shared fixture and keeps only what differs. A few suites keep a
hand-built world for a reason recorded in `Documentation/CODE_REVIEW_PLAN.md` §16.2.

## Traps the code review met

- **`AddExpectedMessage` patterns are regular expressions** (`IsRegex` defaults to true). A message with `[`, `(`,
  `.` or `+` in it does not match itself: CR4's `Bench.ParseArgs` first expected `[:Alt]`, a character class. Escape
  the pattern or use `AddExpectedMessagePlain`.
- **Set cvars with `VoxelTesting::FScopedCVar`, never `Set(..., ECVF_SetByCode)` by hand.** A set below the priority a
  variable already holds is ignored with only a console-manager log line ("ignored as it is lower priority"): once any
  earlier test in the run (or a person at the console) set it from the console, a later set by code silently does
  nothing and the test runs on the wrong rule. In CR2 that made the mesh digest's rule-before cases run on the current
  rule inside the full suite (546 lines differed from the digest-only record). `FScopedCVar` sets and restores at the
  priority the variable holds.
- **A world a test builds is left to the garbage collector** (above): in the editor, keep `vox.Tests.GCEveryWorlds`
  on, and do not keep pointers into a destroyed world.
- **GPU and proxy tests pass headless by skipping** (above): run the editor gate.
- **An unfocused editor runs at 3 FPS**: in-editor runs and PIE numbers are meaningless until `disable_bg_throttle.py`
  has run.
- **Benchmarks are not tests.** Streaming performance is compared with `bench_gate.py` (three runs per route at the
  same PIE viewport) and `bench_table.py`, never inferred from the suite's wall time.

## Which gate

`Scripts/qa/README.md` maps each kind of change to its gate: documentation only, any code (build warnings, the suite,
a non-unity build for code moves), meshing, generation and rendering (add the editor gate and the mesh digest),
scatter, the map, rendering captures, streaming benches, headers. Both sides of a comparison are built and run in the
same checkout, and never in the user's main checkout while they work in it.
