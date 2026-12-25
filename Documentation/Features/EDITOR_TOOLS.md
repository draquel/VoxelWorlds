# Editor Tools — Procedural Field Visualization

> State as of 2026-11-02 (code review CR5).

Editor-only authoring tools for **iterating on world configuration by seeing the anticipated
procedural result** — terrain shape, biome placement, cave presence, and climate — over regions
**larger than the runtime view distance**, without streaming or entering PIE.

The field and registry core is a foundation: new visualizations and tools are additive (see the end
of this document for the ones not built).

---

## Where it lives (and why it never ships)

Everything is in the **`VoxelWorldsEditor`** module — `Source/VoxelWorldsEditor/`, registered in
`VoxelWorlds.uplugin` with `"Type": "Editor"`. Editor-type modules are compiled **only** for editor
targets and are stripped from cooked/shipping builds by construction, so no per-symbol `WITH_EDITOR`
gating is needed. The module depends only on the runtime voxel modules (downward) — never the reverse.

The one runtime-side addition is `FVoxelCaveQuery` (in `VoxelGeneration`, see below), a pure sampling
facade that is useful at runtime too and carries no editor dependency.

---

## Architecture: the shared field core

All user-facing surfaces are thin shells over one core, so adding a visualization is cheap.

| Type | File | Role |
|---|---|---|
| `FVoxelFieldSampleContext` | `Public/VoxelFieldTypes.h` | Immutable snapshot built from a `UVoxelWorldConfiguration` — creates the world mode with `FVoxelWorldModeFactory::Create` (as generation and the chunk manager do), a `FVoxelBiomeSnapshot` and the sea, and resolves the biome-climate noise params. Its surface samples come from `FVoxelSurfaceQuery::SampleSurfacePoint` (`SurfaceAbove`). Chunk-independent + thread-safe for read. |
| `FVoxelEditorField` | `Public/VoxelFieldTypes.h` | A registered field: id, display name, `EVoxelFieldKind` (Scalar2D / Categorical / Scalar3D), color mapping, and a `Sample` delegate. |
| `FVoxelFieldRegistry` | `Public/VoxelFieldTypes.h` | Static registry of fields. Built-ins registered on module startup. |
| `FVoxelFieldImageBaker` | `Public/VoxelFieldImageBaker.h` | Samples a field over a region into an `FColor` array / transient `UTexture2D`. Row = world Y ascending, col = world X ascending — matches `UVoxelMapSubsystem` tiles, so a Height/Biome bake matches the minimap. |
| `FVoxelCaveQuery` | `VoxelGeneration/Public/VoxelCaveQuery.h` | Runtime cave-presence facade (sibling of `FVoxelSurfaceQuery`); delegates to `FVoxelCPUNoiseGenerator::CalculateCaveDensity`. |

### Built-in fields

`Height`, `Slope`, `SurfaceMaterial`, `Biome`, `Temperature`, `Moisture`, `Continentalness`, `Erosion`,
`CavePresence`. `Erosion` is the value generation reads (`FInfinitePlaneWorldMode::SampleErosion`, in [-1, 1]; `WORLD_MODES.md`,
"Relief per region"): flat 0 when the biome configuration has no erosion field, and on a planet, which has none
(`VoxelWorlds.Editor.FieldSampler.Parity` checks it against `SampleErosion`). Scalars use a heatmap ramp (Height auto-ranges for contrast); `SurfaceMaterial` uses
the voxel material palette; `Biome` uses a distinct hashed hue; `CavePresence` is a 3D field sampled
at `SampleZ`.

On a planet (`EWorldMode::SphericalPlanet`) the 2D fields show the surface on the upper hemisphere above (X, Y): `Height`
is its altitude, `Slope` is measured against local up, and the climate fields are sampled at the direction's point on the
datum sphere, as generation samples them. `CavePresence` shows nothing on a planet (the cave query takes a Z height).

### Adding a new field (the extension point)

Register one `FVoxelEditorField` (e.g. from `EnsureBuiltinsRegistered` in `VoxelFieldTypes.cpp`, or
from any editor module at startup):

```cpp
FVoxelEditorField F;
F.Id = TEXT("MyField");
F.DisplayName = NSLOCTEXT("VoxelEditorFields", "MyField", "My Field");
F.Kind = EVoxelFieldKind::Scalar2D;      // or Categorical / Scalar3D
F.bAutoRange = true;                     // scalar auto-contrast (optional)
F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double Z) -> float
{
    return /* sample something from C at (X,Y[,Z]) */;
};
FVoxelFieldRegistry::RegisterField(F);
```

Both surfaces below pick it up automatically.

---

## Surface 1 — Dockable panel

**Tools ▸ Voxel Worlds ▸ Voxel Field Preview** (also under the Window/Tools tab list).

Location-agnostic iteration: pick a `UVoxelWorldConfiguration` asset, a field, a center / region size /
resolution / sample-Z, and **Bake**. The heatmap displays in an `SImage` that scales to fill the panel
(larger when the tab is maximized). Baking is synchronous on the game thread — cheap at typical
resolutions; it can move to async background baking later if needed.

Implementation: `Private/SVoxelFieldPreviewPanel.{h,cpp}`; tab + menu registration in
`Private/VoxelWorldsEditor.cpp`.

## Surface 2 — In-world preview actor

`AVoxelFieldPreviewActor` (`Public/VoxelFieldPreviewActor.h`) — drop it into a level to frame a region
spatially. Its Details panel drives Configuration / Field / RegionSize / Resolution / SampleZ, with a
**Regenerate** button; it re-bakes automatically on property change and when moved. The field is shown
on a flat plane sized to the region and centered on the actor. Its unlit texture material is built in
C++ (no content-asset dependency). Because it lives in the editor module, it never cooks — **don't leave
one saved in a level you intend to ship.**

---

## The region builder and the chunk showcase

`FVoxelRegionBuilder::Build` (`Public/VoxelRegionBuilder.h`) makes a block of chunks of a configuration outside the streaming: the
CPU generator, the Dual Contouring mesher and the seam meshes, with the biomes, materials and plants the streamed world has there
(`VoxelWorlds.Editor.Region` compares the two). It takes smooth flat worlds only and says why it refuses.

`AVoxelChunkShowcase` (`Public/VoxelChunkShowcase.h`) draws such a block in stages, for the demo videos
(`Documentation/DemoVideos/PIPELINE.md` in the parent repository). One number, `Stage`, says what is seen: 0 the noise as a flat map,
1 the ground, 2 the biome colours, 3 the terrain's materials, 4 the plants, 5 the `Rings` of tiles around it; between two whole numbers
a front sweeps across the tile. `Window` 0 leaves one chunk lit and outlined, `Grid` draws the chunk borders. The picture follows from
the three values alone, so a sequence may play them in any order.

- It builds when play begins, not in the editor's own view, and logs `[Showcase] built ...` or `[Showcase] FAILED: <why>`.
- Its materials are the parent project's (`Scripts/setup_chunk_video.py`, `/Game/PluginTesting/Video/`). The terrain's is a copy of the
  master material: run the script again after a change to the master.
- With 24 tiles of 8 x 8 chunks around it, it has 4.3 million triangles and 226,000 plants, and is built in about 20 to 45 s.

---

## Verification

- **Correctness (headless):** automation test `VoxelWorlds.Editor.FieldSampler.Parity`
  (`Tests/VoxelFieldSamplerTests.cpp`) asserts the `Height` field is bit-identical to
  `FVoxelSurfaceQuery::GetSurfaceHeight`, cave presence stays in [0,1], and the baker output is sized
  correctly — so the tools cannot silently drift from real generation. `VoxelWorlds.Editor.FieldSampler.Planet`
  checks the planet fields above. Run headless:

  ```
  UnrealEditor-Cmd <project> -ExecCmds="Automation RunTests VoxelWorlds.Editor.FieldSampler" -unattended -nullrhi -nosplash -TestExit="Automation Test Queue Empty"
  ```
- **Visual:** open the panel, bake `Height`/`Biome` for a config, and cross-check against the
  `UVoxelMapSubsystem` minimap for the same config (shared math ⇒ they should agree).

## Build note

Adding the module or the actor `UCLASS` cannot Live-Code hot-reload — close the editor, run
`Build.bat VoxelEngineEditor Win64 Development`, relaunch. Editing only Slate/impl bodies can Live-Code.

---

## Not built yet (the core is ready for these)

- **Edit authoring + authored claims** — editor brushes → `UVoxelEditManager`, persisted with a config.
- **Claim / edit / scatter / POI visualization** — new registry fields + gizmos (claims read from placed
  `AWorldClaimVolume` actors, present in the editor world).
- **Editor Mode (EdMode) + toolkit** — viewport brush interaction, layered on the same core.
