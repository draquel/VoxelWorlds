# Scatter System

> State as of 2026-11-02 (code review CR5); the HISM writes' budget as of 2026-11-24 (G281); the dense types' regions as
> of 2026-11-27 (D198, D199); the pools the viewer left as of 2026-11-29 (G303); the voxel trees at a cave mouth as of
> 2026-12-26 (D435). Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelScatter
**Dependencies**: VoxelCore, VoxelGeneration (the surface queries); the chunk manager (VoxelStreaming) drives it

## Overview

The scatter system places vegetation (trees, grass, rocks) on voxel terrain using CPU-based placement and Hierarchical Instanced Static Mesh (HISM) rendering, or instanced skinned meshes for a definition with a skeletal mesh (the Megaplants, [Skeletal definitions](#skeletal-definitions-the-foliage-and-bolt-plans-d68)). It extracts surface points from each chunk's voxels (never its mesh), applies placement rules, and manages HISM instances in pools whose writes are batched. Extraction and placement run on the thread pool.

## Architecture

```
VoxelChunkManager
    │
    ├── HandOffChunkVoxels(ChunkCoord, VoxelData, ChunkSize, VoxelSize)
    │       │
    │       ▼
    │   VoxelScatterManager
    │       │
    │       ├── ExtractSurfacePointsByColumn() (cubic: ExtractSurfacePointsByBlockTop, planet: ExtractSurfacePointsByRay)
    │       │       Reads the chunk's (edit-merged) voxels directly: LOD-independent, never the mesh
    │       │
    │       ├── VoxelScatterPlacement (apply rules, generate spawn points)
    │       │       Runs on thread pool (async)
    │       │
    │       └── VoxelScatterRenderer (HISM instance management)
    │               Game thread only
    │
    └── OnChunkEdited() ──► ClearScatterInRadius() (player) or RegenerateChunkScatter() (system / editor: the edited
                            chunk and the chunks whose extraction reads its edited voxels, see Edit Integration)
```

## Key Components

### VoxelScatterManager

Coordinates scatter generation and manages per-chunk data caches.

```cpp
UCLASS(BlueprintType)
class UVoxelScatterManager : public UObject
{
public:
    // Lifecycle
    void Initialize(UVoxelWorldConfiguration* Config, UWorld* World);
    void Shutdown();
    void Update(const FVector& ViewerPosition, float DeltaTime);

    // Scatter definitions
    void AddScatterDefinition(const FScatterDefinition& Definition);
    const FScatterDefinition* GetScatterDefinition(int32 ScatterID) const;

    // Chunk hand-off (called by ChunkManager when a chunk's mesh is ready; reads the voxels, not the mesh)
    void HandOffChunkVoxels(const FIntVector& ChunkCoord, const TArray<FVoxelData>& VoxelData, int32 ChunkSize, float VoxelSize);
    void OnChunkUnloaded(const FIntVector& ChunkCoord);

    // Edit integration
    void ClearScatterInRadius(const FVector& WorldPosition, float Radius);
    void RegenerateChunkScatter(const FIntVector& ChunkCoord);
    bool IsPointInClearedVolume(const FIntVector& ChunkCoord, const FVector& WorldPosition) const;

protected:
    // Deferred generation queue (sorted by distance, throttled)
    TArray<FPendingScatterGeneration> PendingGenerationQueue;
    int32 MaxScatterGenerationsPerFrame = 2;

    // Cleared volumes for player edits (prevents regeneration)
    TMap<FIntVector, TArray<FClearedScatterVolume>> ClearedVolumesPerChunk;
};
```

### VoxelScatterRenderer

Manages HISM components with instance pooling and batched writes. Instances are hidden by setting scale to zero and placed on a free list. When new instances are needed, they are recycled from the free list first via `UpdateInstanceTransform`, eliminating the visual flicker caused by `ClearInstances()`/`AddInstances()` cycling. Since world modes review G42 every write to a HISM is held and applied at most once per `voxel.Scatter.HISMBatchSeconds`, releases zero-scale each instance where it stands, a HISM whose pool outweighs its live instances is rewritten without it, and the scatter HISMs are kept in regions of 4 chunks in every world mode (`voxel.Scatter.RegionChunks`; planets since G42, heightmap worlds since world modes review WM-MP5); see [Batched HISM writes](#batched-hism-writes-world-modes-review-g42).

```cpp
UCLASS()
class UVoxelScatterRenderer : public UObject
{
public:
    void Initialize(UVoxelScatterManager* Manager, UWorld* World);
    void Tick(const FVector& ViewerPosition, float DeltaTime);

    // Instance management
    void UpdateChunkInstances(const FIntVector& ChunkCoord, const FChunkScatterData& ScatterData);
    void AddSupplementalInstances(const FIntVector& ChunkCoord, const FChunkScatterData& NewScatterData);
    void RemoveChunkInstances(const FIntVector& ChunkCoord);

    // Instance pool operations
    void ReleaseChunkScatterType(const FIntVector& ChunkCoord, int32 ScatterTypeID);

    // Replace one chunk+type's instances in place (empty = release). No global rebuild.
    void UpdateChunkTypeInstances(const FIntVector& ChunkCoord, int32 ScatterTypeID, TArray<FTransform> Transforms);

protected:
    // One HISM per scatter type and region (regions of voxel.Scatter.RegionChunks^3 chunks, 4 by default in every world
    // mode, each HISM at its region's origin so instance transforms stay small floats)
    TMap<FVoxelScatterHISMKey, TObjectPtr<UHierarchicalInstancedStaticMeshComponent>> HISMComponents;

    // Per-HISM instance pool for recycling
    TMap<FVoxelScatterHISMKey, FHISMInstancePool> InstancePools;

    // Deferred per-frame instance adds (budget-limited, flushed every Tick)
    TArray<FPendingInstanceAdd> PendingInstanceAdds;
    int32 MaxInstanceAddsPerFrame = 2000;

    // Writes held per HISM for its next batch (world modes review G42): released and recycled indices, new instances
    TMap<FVoxelScatterHISMKey, FPendingHISMWrites> PendingHISMWrites;
};
```

## Data Structures

### FScatterDefinition

Defines placement rules for a scatter type.

```cpp
USTRUCT(BlueprintType)
struct FScatterDefinition
{
    // Identification
    int32 ScatterID;
    FString Name;
    FName HarvestCategory;                   // "Tree", "Rock"...; None = not harvestable (HarvestScatterNear)
    bool bEnabled = true;

    // Mesh
    TSoftObjectPtr<UStaticMesh> Mesh;
    TSoftObjectPtr<USkeletalMesh> SkeletalMesh; // set: drawn skinned instead of Mesh (Skeletal definitions); IsSkeletal()
    TArray<TSoftObjectPtr<UMaterialInterface>> OverrideMaterials;
    bool bDynamicMaterials = false;          // the overrides drawn through published dynamic instances (Dynamic materials)

    // Cubic Scatter Settings
    EScatterMeshType MeshType = EScatterMeshType::StaticMesh;
    EScatterPlacementMode PlacementMode = EScatterPlacementMode::SurfaceInterpolated;

    // Billboard Settings (when MeshType == CrossBillboard)
    TSoftObjectPtr<UTexture2D> BillboardTexture;
    float BillboardWidth = 100.0f;     // cm
    float BillboardHeight = 100.0f;    // cm

    // Billboard Atlas Settings
    bool bUseBillboardAtlas = false;
    TSoftObjectPtr<UTexture2D> BillboardAtlasTexture;
    int32 BillboardAtlasColumn = 0;
    int32 BillboardAtlasRow = 0;
    int32 BillboardAtlasColumns = 4;
    int32 BillboardAtlasRows = 4;

    // Voxel Injection Settings (when MeshType == VoxelInjection)
    int32 TreeTemplateID = 0;          // Index into Configuration->TreeTemplates

    // Placement Rules
    float Density = 0.1f;                    // 0.0-1.0, probability per surface point
    float MinSlopeDegrees = 0.0f;
    float MaxSlopeDegrees = 45.0f;
    TArray<uint8> AllowedMaterials;          // material IDs (empty = all)
    TArray<uint8> AllowedBiomes;
    float MinElevation = -1000000.0f;        // world Z; a planet's altitude over the datum
    float MaxElevation = 1000000.0f;
    bool bTopFacesOnly = true;
    bool bAvoidShadowedAreas = false;        // with MaxAmbientOcclusion (2)
    float SpawnDistance = 0.0f;              // 0 = use global ScatterRadius
    int32 SurfaceLocationMask = Surface;     // bitmask of EScatterSurfaceLocationFlags
    // Surface (dry land) | Underwater | Underground — enable any combination.
    // See UNDERGROUND_CLASSIFICATION.md. Underwater = open-sky surface below WaterLevel
    // (air voxel above carries VOXEL_FLAG_WATER); Underground takes precedence.

    // Instance Variation
    FVector2D ScaleRange = FVector2D(0.8f, 1.2f);
    bool bRandomYawRotation = true;
    bool bAlignToSurfaceNormal = false;
    float SurfaceOffset = 0.0f;
    float PositionJitter = 0.0f;

    // LOD & Culling
    float CullDistance = 50000.0f;           // Max render distance
    float LODStartDistance = 5000.0f;        // LOD transitions + shadow cutoff
    float MinScreenSize = 0.0f;              // Screen-size culling (0-1)

    // Rendering
    bool bCastShadows = true;
    bool bEnableCollision = false;            // static: the mesh's collision; skeletal: a capsule per instance (G149)
    float SkeletalCollisionRadius = 0.0f;     // skeletal: the capsule's radius at scale 1; 0 = from the mesh's bounds
    float SkeletalCollisionHeight = 0.0f;     // skeletal: the capsule's height from the base; 0 = the bounds' top
    bool bTrunkCollision = false;             // static with collision: a pawn meets a capsule round the trunk (G336)
    float TrunkCollisionRadius = 0.0f;        // its radius at scale 1; 0 = from the mesh's bounds
    float TrunkCollisionHeight = 0.0f;        // its height from the base; 0 = the bounds' top
    bool bReceivesDecals = true;

    // Debug
    FColor DebugColor = FColor::Green;
};
```

### FScatterSpawnPoint

Individual scatter instance data.

```cpp
USTRUCT(BlueprintType)
struct FScatterSpawnPoint
{
    FVector Position;           // World position
    FVector Normal;             // Surface normal
    int32 ScatterTypeID;        // Reference to definition
    uint32 InstanceSeed;        // The point's deterministic seed
    float Scale;                // Random scale
    float RotationYaw;          // Random yaw about local up (degrees)
    FVector LocalUp;            // +Z on a heightmap world, the radial direction on a planet

    FRotator GetRotation(bool bAlignToNormal) const;
};
```

## Placement Pipeline

### 1. Surface Extraction

Every world extracts surface points on the CPU from the chunk's **edit-merged voxels** (the chunk manager hands them over
at each mesh submit, `HandOffChunkVoxels`), so scatter is LOD-independent: voxel data is generated at full resolution at
any LOD, and the same chunk gives the same points at LOD 0 or LOD 3. One entry, `ExtractChunkSurfacePoints` (code review
CR2), picks the extractor:

| World | Extractor | Points |
|-------|-----------|--------|
| Heightmap, smooth | `ExtractSurfacePointsByColumn` | Every surface crossing down each (X, Y) column at the point spacing's stride, Z interpolated as the mesher does, normal from the density gradient (a central difference over two voxels, past the chunk's faces too) |
| Heightmap, cubic | `ExtractSurfacePointsByBlockTop` | One point at the centre of each exposed top block face (below) |
| Planet | `ExtractSurfacePointsByRay` | Crossings down the planet's radial rays (below) |

Material, biome, AO and the underground and water flags come from the voxels at the crossing; the first crossing down a
column is open surface, the rest underground ([UNDERGROUND_CLASSIFICATION.md](UNDERGROUND_CLASSIFICATION.md)). On the
smooth terrain the material is the one the shader draws there: where a material's slope rock (visual polish VP2-O3) has
at least half its weight, the point counts as the slope material, read from the world's material table
(`SetMaterialTable`, the chunk manager's; `FVoxelMaterialTable::GetDrawnMaterial`), so ground cover kept off Stone does
not grow on the rock (G106; [MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md) "Slope Rock and Scatter"). The column scan judges
that slope from the height field of the columns' topmost crossings (central differences, one-sided at the chunk's faces,
the gradient normal where no neighbour has a crossing within four voxels), not from the point's normal, a central
difference of saturated densities that is too noisy for a border at 30 degrees; a planet's lines use their cell gradient.
CPU and GPU generation feed the same extraction: it reads the chunk's voxels on the CPU either way. Points
inside a cleared volume (a player edit) or an exclusion volume are skipped. The extraction is deterministic:
`voxel.Scatter.Digest` logs the cached spawn points' counts and a CRC per type, to compare builds.

#### The voxels past the chunk

An extractor reads a few voxels its chunk's data cannot show: on a heightmap world the voxel over each column's top
layer (the chunk above's bottom layer) and, on a smooth one, the voxels the density gradient reads past the chunk's faces
and under its bottom layer (G109); on a planet the voxels past the chunk's +X, +Y and +Z faces. All three
extractors take them from one source, `FScatterExtractionContext::GetVoxelOutsideChunk` (code review CR2): the voxel as
generation makes it there (`FVoxelSurfaceQuery::GenerateVoxelAt`: the generated surface with the conditioning zones,
the cave carve from the world's `CaveConfiguration`), with the neighbour's edits there applied (`OutsideEdits`, from
`GatherFaceLayerEdits` on a heightmap world, the six face neighbours' layers facing the chunk, `GatherPlanetTouchingEdits` on a planet, through the chunk manager's edit
layers, `SetEditLayerSource`). Tests can supply the neighbours' real voxels instead (`OutsideVoxelSource`).

What that rule fixed:
- **The generated surface, not the natural one** (G23). A buried chunk's test and the planet's outside voxels use the
  ground generation makes, POI pads and their falloff rings included (`Conditioning`, gathered by the chunk manager,
  `SetConditioningGatherer`). Before, a pad cut below a chunk's top left its ground points underground, and the chunk
  under a raised pad read as open surface.
- **A conditioning line's clear width** (the terrain lines plan's L3). `ExtractChunkSurfacePoints` drops the surface
  points on the ground inside a line's clear half width (`FVoxelConditioning::IsClearedAt`, `IsClearedOnSphere` on a
  planet, from the same `Conditioning`), in all three extractors, so no pass places anything on a road, a later pass
  from the cached points included. A line is there for the world's life, as the chunk's generated voxels are, so the
  points are dropped and not masked at placement as an exclusion volume's are; points under the ground (a cave's floor
  under a road) are left. A set with no line pays one count test. Test
  `VoxelWorlds.Scatter.ConditioningLine.ClearWidth`.
- **A cave mouth's cleared area** (G396; the terrain variety plan's T5e, a capsule since its T5f, D249 and G428;
  `CAVE_SYSTEM.md`, "Entrances"). On a world with cave entrances, `ExtractChunkSurfacePoints` drops the surface points
  on the ground within the entrance settings' `ClearRadius` (600 uu by default, 0 = nothing cleared) of a capsule along
  the tunnel's first 8 m: the segment, in X and Y, from the listed mouth point to the point `ScatterEntranceClearLength`
  (800 uu) along the tube's first step (`FScatterEntranceClearSegment`, since the plan's T7a an alias of the
  store's own `FVoxelCaveEntranceClearSegment`, which a block world's voxel trees keep off too; the mouth alone when the
  first step is vertical or the site has one point), after the line's clear width and for the same reason, so the mouth
  and the ground over the tunnel's start read as bare ground; points under the ground (the tunnel's own floor, a cave
  under the area) are left. On steep relief the opening can lie 6 to 8 m along the heading from the listed point, which
  the old disc about the point missed: in the test chunks it left 154 ground points by that end uncleared.
  `MakeExtractionContext` fills the segments
  (`FScatterExtractionContext::GatherEntranceMouths`, into `FScatterExtractionContext::EntranceClearSegments`) from the
  world's store of cave entrance cells, not from the chunk's tunnel rows: a chunk holds rows only where a tube comes
  within its reach, and the cleared area reaches chunks no row does. It reads the cells within `ClearRadius` and 800 uu
  of the chunk's columns and keeps a site whose segment comes within `ClearRadius` of them. The cells are stored by
  then, since the chunk's generation waited for those within `MaxLength`, R and two voxels of it, and the radius is held
  to 3000 and to `MaxLength` less 800 uu so that the capsule never reaches further (G441). The radius is read from the
  store's sanitised settings, so a live edit of it does not re-scatter chunks already scattered. It is not in the save
  fingerprint (it changes no voxel but a block world's trees, whose settings are not in it either: `CAVE_SYSTEM.md`,
  "Entrances"), and a world without entrances, or with a radius of 0, scatters as before. On a block world the voxel
  tree injector honours the radius and not the feather ("Voxel Tree Injection", below; D435). Not honoured by the PCG
  surface sampler (G422): it reads neither the ring nor its feather, so a PCG point can stand anywhere in either. On
  grass a hard edge reads as a bald patch at some mouths (G417), so the ring can thin toward its edge: the entrance
  settings' `ClearFeather` (0 by default, held to 0 .. 3000 and so that `ClearRadius` plus it is at most `MaxLength`
  less 800 uu, for the reason the radius is) is a band past the radius in which a point on the ground at a distance d
  from a clear segment keeps its spawn weight (`FVoxelSurfacePoint::SpawnWeight`, which multiplies every definition's
  probability) times the smoothstep of (d - `ClearRadius`) / `ClearFeather`, 0 at the radius and 1 at the band's edge,
  the smallest factor of the segments in reach. The gather then reads the cells within the radius, the feather and 800
  uu of the chunk's columns and keeps a site whose segment comes within the radius plus the feather
  (`FScatterExtractionContext::EntranceClearFeather` carries it). With a feather of 0 the reach, the drop and every
  weight are those of before, so a world that sets none scatters as it did; with a radius of 0 nothing is thinned
  either. It is not in the save fingerprint. Every scattered type, HISM or skinned, is placed through the weight
  (`FVoxelScatterPlacement::GenerateSpawnPointsForType`), cached points included; the voxel trees and PCG are not
  scatter's (G422). Tests `VoxelWorlds.Scatter.CaveEntrances.ClearRing` (at a radius of 1500, with its entrances-off
  twin), `.ClearCapsule` (on a smooth and on a block world: the ground by the segment's far end that the disc kept is
  removed, and the gather on two small boxes finds the site's segment), `.ClearRadiusSetting`, `.ClearFeather` (at 600
  and 600: nothing on the ground within the radius, the band's weights in (0, 1) and rising, 0.5 mid-band, 1 past it,
  the points under the ground untouched, a feather of 0 the ring of before point for point) and `.ClearFeatherSetting`.
- **The voxel over a heightmap chunk's top layer** (G26, G28). Solid, the chunk's top voxel is no surface (the chunk above
  extracts it) and the column below is covered; air, the crossing interpolates against it. Before G26 it was taken for
  air, which copied the surface onto the chunk's top face up to 1.5 voxels under the ground; before G28 it still was
  deeper than that, so a buried chunk's top face carried underground points inside the rock, where underground-only
  scatter spawned. Tests: `Scatter.TopFace.*`.
- **The density gradient at a heightmap chunk's faces** (G109). A point's normal is the density's central difference
  over two voxels on each axis. At a face column, or in the top or bottom layer, one of the two is the neighbour's: the
  voxel generation makes there, judged against the generated height of its own column, with the neighbour's edits.
  Before, the index was clamped into the chunk, so the difference was one-sided over one voxel read as two and the slope
  along that axis about halved (a 40-degree flank read 18 at an edge column; the definitions' slope limits and the
  instances' alignment read it). Doubling the one-sided difference instead is right on average but not per point: the
  densities saturate a voxel from the surface, and a one-voxel difference of them read a 40-degree plane anywhere from 1
  to 59 degrees. A context without a heightmap world mode (a test) still doubles it. Its cost is one generated voxel per
  point at a face (the side columns' heights sampled once per chunk), on the extraction worker. A voxel tree the
  neighbour's generation injected is not in the generated voxel (as over the top layer). Test
  `Scatter.Extraction.GradientAtChunkFaces`: 40-degree planes along X, Y and the diagonal read the interior's slope at the
  face columns and in the top and bottom layers (41.41 and 41.39 degrees against the interior's 41.40 along an axis; the
  saturated densities read a plane a little steep everywhere). Digests against main: VoxelDemo 22 of 188 chunks moved,
  spawn points 5,725 to 5,871; Review_Planet identical (195 of 195: a planet's lines do not use the column scan).
- **A planet chunk's faces** (G29, G72). The voxels past a planet chunk's faces are the planet generator's with the
  neighbours' edits, carved by the caves (`CalculateCaveDensity` along local up, for the biome generation gives that
  direction when the cave configuration has biome overrides). Before G72 a cave within a voxel past a chunk's max face
  read as rock: the cave floor there got no point, and where the cave met the face the rock made a floor in the air
  (1.3-1.6% of the points missed on `Review_Planet`, up to 7% added). Test: `Scatter.Planet.FaceCaves`.

#### The 3D relief

On a world with the 3D relief (`WORLD_MODES.md`, "The 3D relief") the ground lies up to a column's reach under or over
the generated height and can overhang. The column scan reads the voxels as everywhere, and the relief enters where the
scan reads the height or what lies past the chunk:

- **The buried-chunk test** compares the chunk's top with the lowest ground the relief can make in the column: the
  generated height less the column's reach below (`FScatterExtractionContext::GetReliefReachBelow`,
  `FVoxelRelief3D::AmplitudeBoundAt` times 1 + |Bias|), less 1.5 voxels. Test `Scatter.Relief3D.TopsAreSurface`: over the
  relief carving at a bias of -0.5, at least 95 % of the columns' topmost points are not underground (all of them in
  the run that added it); with the test as it was, under 80 %.
- **The voxels past the chunk** come from `GenerateVoxelAt`, which takes the relief as the chunk loop does. The
  extraction's water levels (`FScatterExtractionContext::Water`) are gathered over the chunk's box grown by two voxels
  and, on a relief world, by the relief's `WaterMargin` (`UVoxelChunkManager::GatherWaterLevelsForChunkReader`), so the
  reach and the voxels it reads beside a lake, a pond or a river reach weigh the column with the bodies the chunk was
  generated with (`Streaming.Relief3D.ReaderWaterNearLake`).
- **Nothing grows under a roof** (D230 (a)). A point that is underground within its column's reach of the height (from
  the height less the reach below to the height plus the reach above, a voxel more each way) lies under an overhang
  or in a hollow the relief made, not in a cave: it is flagged `FVoxelSurfacePoint::bIsUnderRelief`, and
  `FScatterDefinition::CanSpawnAt` refuses it whatever a definition's location mask. A cave floor under the reach is
  not flagged. A hollow open to the sky is surface, with the surface's scatter.
- **A roof past the chunk's top face.** A column with a reach, whose topmost crossing has air up to the chunk's top
  face, in a chunk that is not buried and whose top face lies under the band's top, looks up past the face a voxel at a
  time, to the column's height plus its reach above and a voxel more, with the single-voxel reader. Solid ground there
  is a roof: the point is underground and flagged. Test `Scatter.Relief3D.NothingUnderARoof`: at a bias of 0, by brute
  force over the generated voxels, every point within the reach under a roof is flagged, its roof in its own chunk or
  past its top face (114 such points, 35 of them with the roof past the face), and no point under open sky is; cave
  floors under the reach are not flagged. The scan cost a chunk that cuts a band about 0.21 ms of extraction, 0.172 to
  0.385 ms, measured while it was built (2,819 columns scanned, 24,367 voxels read, 1.2 % of the columns found a roof),
  about 1.5 % of that chunk's generation; the timing loop was removed afterwards, so no current test reproduces the
  figure; in the chord bench the game thread's time was no higher on the relief worlds,
  and the bench's reports carry no scatter timing of their own, so the scan's cost there is not measured. Past the first voxel layer over the face the scan reads
  generated voxels: only that layer has the chunk above's edits applied (`GatherFaceLayerEdits`), so a roof the player
  dug away from the second layer up still flags the floor under it (G369).
- **On a block world** (the plan's T7a, D435) the block extractor (`UVoxelScatterManager::ExtractSurfacePointsByBlockTop`)
  reads the same three things through the code it shares with the column scan (`FScatterReliefColumn`): the reach in its
  buried test, the roof scan past the chunk's top face and the under-relief flag, with the height and the reach taken at
  the block's corner, where the generator samples the column. A point is a block's top face, its normal up and its slope 0,
  so G373 cannot show there. The roof scan reads generated voxels past the first layer over the face, so a roof the player
  dug away can still flag the floor under it (G369), and digging is common on blocks. Tests, by brute force on generated
  chunks: `Scatter.Relief.BlockLoweredGround` (4,049 points on ground lowered through a chunk border, none taken for
  underground), `.BlockUnderARoof` (408 points under a roof, all refused) and `.BlockOffIsIdentical` (with the relief off
  the points are the ones from before). In a world, ground the relief lowers to 75 uu or under carries rocks and no
  grass: that is the block set's least elevations of 90 to 100 uu (`DemoCubicScatterConfig`), not a lost instance.
- **What the relief does not change here.** A point's normal is still the density's central difference, and the drawn
  material's slope the height field of the columns' topmost crossings, both from the voxels: scatter's slope and face
  tests stay on the voxels (the terrain variety plan's D233, 6). Grass on top of a floating rock is the rule as
  written: its top is the column's topmost crossing, under open sky (`t2_floating_5.png` in
  `Documentation/TerrainVariety/` at the project root). Plants on a near-vertical relief face
  (`t2_relief48_gpu_b.png`) were traced in T2b: where the density is saturated one voxel out (255 on a side, the steep
  faces of a relief at part of its amplitude) the central difference over two voxels tilts the normal toward up, so a
  few faces read gentler than they are. At the default relief (1800, the slope weight's floor 0.5) on the steep plane,
  16 of 16,470 points are Top faces under 45 degrees where the field's zero set is over 60 (up to 37 degrees
  under-read) and 2 of 8,157 grass-eligible points stand on such a face; at `T2_Relief48`'s setting none. Not fixed: a
  change to the slope moves plants on worlds without the relief and needs its own plan (G373).
  `Scatter.Relief3D.PlantsOnFaces` pins the counts, so they cannot grow unseen.

#### On a Planet: Radial Rays on the Cube-Sphere Grid (spherical Phase 4, SP-G1; world modes review G31)

World-Z columns cross a planet's surface at a slant away from the poles and run along it at the equator, so on a
planet `UVoxelScatterManager::ExtractSurfacePointsByRay` takes the column scan's columns to be the planet's **radial
lines**: one ray from the centre through the centre of each cell of the cube-sphere grid (`FVoxelCubeSphereGrid`,
VoxelCore) whose cells at the face centres are the point spacing across (`CellsPerEdgeFor(PlanetRadius, Stride *
VoxelSize)`). The grid is the same for every chunk, so neighbouring chunks sample one family of rays, and each chunk
keeps the crossings that lie in its own box, [0, ChunkSize) on each axis: every crossing has one owner, along a face as
anywhere else.

- **Down a ray** through the chunk (a 3D DDA over its voxel cells) the density is the trilinear interpolation of the
  voxels, sampled five times in each cell whose corners change sign (a cell whose corners agree has one sign
  throughout). Every rise through the surface threshold going down is a floor: the first on the ray is open, the rest
  are underground ("not the topmost", as in a column), and a ray that enters the chunk in the ground has its surface
  above it, so its floors are all underground. The air and solid corners nearest the crossing give the flags
  (underground, water) and the material, biome and AO; the normal is the trilinear gradient.
- **Past the faces.** The chunk's last cell on each axis reaches the voxels past its +X, +Y and +Z faces, which it takes
  from `GetVoxelOutsideChunk` (above), with the edits of the seven neighbours on those sides
  (`UVoxelScatterManager::GetPlanetShellNeighbours`), each computed the first time a ray needs it (at most 12,481 for a
  64³ chunk). The voxels past the faces are the CPU formula's, which the GPU generator matches to a density step or two
  at a few voxels (`Generation.GPUvsCPUSphericalParity`), so on the GPU path a crossing at a face is very rarely doubled
  (one point in about two million on `Review_Planet`). A point on a face is interpolated from the same four voxels on
  both sides (fractions within 1e-7 of a cell face snap to it), so a voxel exactly at the threshold there cannot leave
  the crossing to neither chunk.
- **Classification** by the point's own radial up (the ray) and altitude: face type and slope against local up, the
  elevation filter compares the altitude above the datum (heightmap worlds: world Z, as before), the underwater class by
  the sea sphere (`FVoxelSeaSurface`).
- **Density per area**: the grid's cells shrink away from the face centres (to 0.71 of the area at an edge's midpoint),
  so the rays meet the surface up to 1.42 times as often as the column scan's columns. Each point's spawn weight is its
  cell's area at the point's radius over the column scan's area per point (Stride² voxels): at most 1 on the datum
  (a face centre's cell) and (r / R)² over it, so the weighted density per area is the column scan's on any part of the grid: 100.2% to 101.0%
  at the poles, 45°, the equator and a cube corner (`Scatter.Planet.DensityPerArea`), and no strip with too many or too
  few points at any of ten sites (`Scatter.Planet.LineTop.Duplicates`).
- **Instances** stand on local up (`FScatterSpawnPoint::LocalUp`, `GetRotationQuat`: `FindBetweenNormals(+Z, Up)`
  then the yaw about it; exact near the south pole), or on the surface normal with `bAlignToSurfaceNormal`. The jitter
  is in the tangent plane, from the same two random draws.
- **Harvest exclusion**: a felled tree's box turns to local up, its centre along up from the base; the id is the
  base position's, as before.
- **On the CPU**, as every world since G27 (the retired GPU extractor's gates were along +Z anyway).

Until G31 each planet chunk walked digital lines along local up at its own centre, stepping along the axis nearest it and
drifting sideways by the rounded slope. Neighbouring chunks' lines did not continue into each other (across the cube's
diagonals they stepped along different axes, and elsewhere their drift rounded differently), so strips along chunk faces
got too few points; the staircase rounding also thinned the points inside a chunk on some slopes, and a line top that
left the chunk needed G29's rules to decide whether the neighbour made its point. The rays need none of that.

Heightmap worlds keep `ExtractSurfacePointsByColumn` and the old expressions (`LocalUp` +Z, weight 1, the jitter
call unchanged). Tests: `Scatter.Planet.AlongLocalUp`
(points within 8 uu of the surface, instances' up within 0.01° of the radial), `Scatter.Planet.DensityPerArea`,
`Scatter.Planet.LineTop.{Duplicates,FlatPad,Edits}` (one open point per ray at ten sites, over a flat pad at every height
across a chunk face, and over edits past the faces).

**A mesh's own billboard LOD on a planet (G354, D216 (b), built 2026-12-07).** The instances stand on local up, but the
scatter's instanced components carry no rotation (the container actor at the origin with `FRotator::ZeroRotator`, each
component only moved to its region's origin), so a material that reads the primitive's frame reads the world's. The
Megascans plants' last LOD is a card on the pack's `M_MS_Billboard_Material` (23 instances, the mesh's own slot 1), which
turns the card about `ObjectOrientation` by the camera's azimuth less the instance's yaw, both read in the world's XY
plane: on these components a cylindrical billboard about the world's +Z. On a flat world that is right (a plant aligned
to a slope keeps its lean, in a direction that follows the camera). On a planet a card left its plant's up by up to
twice the plant's colatitude from the +Z pole, and small plants' cards lay on the ground or vanished edge-on past their
switch to the card (1.5 to 40 m by the meshes' screen sizes). The planets draw these cards with a project-owned copy of
the master, `/Game/PluginTesting/Demo_Megascans/Billboard/M_SmoothTerrain_Billboard`, whose turn is in the instance's
frame (the axis its local up in the world, the angle from the camera's direction in its local X and Y, the pivot its
origin; the rest of the graph the pack's), and 23 instances of it carrying the pack instances' parameters, named on the
billboard slots of the planet's scatter configuration by `Scripts/setup_smooth_terrain.py`; the pack is not edited, the
island and the block world keep the pack's cards. Measured on `SmoothTerrain_Planet` with the real materials, forced
near, the pack's instances against the project's on the same slots: the turn's axis from the plant's up (p50 / p90) 15 /
42 deg at latitude 45 and 27 / 45 deg at the equator before, 0 / 0 after; the drawn cards' angle from facing the camera
median 24 -> 6 deg at latitude 45 and 57 -> 15 deg at the equator, with 1.7 and 4.6 times the card pixels; the spawn
(colatitude 3.4) the same within two shots' noise. The records are in `Saved/QA/g354/` of the work's worktree. A scatter
material that needs the instance's up takes the local up transformed to the world, as `M_Billboard_Master` does (G353)
and the project's billboard master now does, not `ObjectOrientation`.

#### Why not the mesh (G27)

Scatter once also took surface points from mesh vertices on the GPU. Since seam ownership a chunk's mesh is its interior
mesh, which has no vertex in the cells along the chunk's +X, +Y and +Z faces (they belong to its seams), so those chunks
had no point there: bare strips in the grass along chunk borders. That path was retired in world modes review G27
(decision D25); every chunk extracts from its voxels. `Scatter.Boundary.EveryCellLayerCovered` checks that a chunk's
points cover the cell layers along its faces.

### 2. Scatter Placement

`FVoxelScatterPlacement::GenerateSpawnPoints` runs each enabled definition over the chunk's surface points
(`GenerateSpawnPointsForType`), with deterministic randomness per point:

1. `FScatterDefinition::CanSpawnAt` filters the point: face type, surface location (`SurfaceLocationMask`), slope,
   material, biome, elevation, ambient occlusion.
2. The point's seed is a hash of its position and the chunk seed (`HashPosition`); it spawns when its first draw is
   under `Density` × the point's `SpawnWeight` (1 on heightmap worlds; a planet ray cell's area, above).
3. Scale, yaw and the position jitter come from the next draws (on a planet the jitter is in the tangent plane;
   `BlockFaceSnap` scales a jitter wider than half a block face down to it), then `SurfaceOffset` along the normal.

## HISM Management

### Instance Pool / Recycling System

The scatter renderer uses an **instance pool** per HISM to eliminate visual flicker during distance-based streaming. A released instance is not removed from the HISM — it is hidden by zero-scaling and placed on a free list for later recycling. The pool goes when the HISM is compacted or, with no live instance left, cleared ([the pools the viewer left](#batched-hism-writes-world-modes-review-g42), G303).

#### FHISMInstancePool

Each scatter type has a pool tracking its HISM instance lifecycle:

```cpp
struct FHISMInstancePool
{
    TArray<int32> FreeIndices;                          // Zero-scaled, ready for recycling
    TMap<FIntVector, TArray<int32>> ChunkInstanceIndices; // Active instances per chunk
    int32 TotalAllocated = 0;                           // Active + free (high water mark)
};
```

#### Why Pooling Instead of ClearInstances/AddInstances?

The previous approach (`ClearInstances()` + `AddInstances()`) produced visible flicker because UE5 propagates these as separate render state updates — even when done in the same frame, there is a brief gap where the HISM has zero instances. The pool eliminates this:

- **Release**: `UpdateInstanceTransform` with a zero-scale transform — instance becomes invisible but stays allocated in HISM internal arrays. Batched (the default) it keeps its location: an in-place change, which the HISM takes without rebuilding its cluster tree.
- **Recycle**: `UpdateInstanceTransform` with the new transform — instance reappears at its new position. No flicker, but not free: a move is not in place, so the HISM rebuilds its cluster tree (below).
- **Grow**: `AddInstances()` only when free list is exhausted.

The pool does not make changes cheap. In UE 5.8 a HISM keeps its instances in legacy mode: a change that is not in
place marks its cluster tree out of date, and the rebuild copies every instance on the game thread
(`BuildTreeAsync`; a change during the build throws it away and starts another), then recreates the HISM's scene proxy,
which registers every instance again with the distance-field and ray-tracing scenes on the render thread. Zero-scaled
pooled instances are among them. So a change costs all the HISM's instances, pooled ones included; see
[Batched HISM writes](#batched-hism-writes-world-modes-review-g42).

#### Release Operations

```cpp
// Release a specific scatter type's instances from one chunk back to pool
void ReleaseChunkScatterType(const FIntVector& ChunkCoord, int32 ScatterTypeID)
{
    // 1. Look up pool and chunk indices
    // 2. Zero-scale each instance where it stands, held for the HISM's next batch (written at once and parked at
    //    the HISM's origin, with the render state marked dirty, when voxel.Scatter.HISMBatchSeconds is 0)
    // 3. Move indices to FreeIndices
    // 4. Remove chunk from pool's ChunkInstanceIndices
    // 5. Update ChunkScatterTypes tracking; drop the pair's queued adds (G30)
}
```

#### Recycling in FlushPendingInstanceAdds

The per-frame budget-limited flush recycles from the free list before growing:

```
For each FPendingInstanceAdd entry:
  1. Get/create HISM and pool for ScatterTypeID
  2. Skip entries for chunks unloaded while pending
  3. Recycle min(needed, FreeIndices.Num()): each placement held for the HISM's next batch
  4. Grow for the remainder: new instances held for the batch, their indices the HISM's count plus those already held
     (updates pool.TotalAllocated)
  5. Record all indices in pool.ChunkInstanceIndices[ChunkCoord]
  (written at once, with the render state marked dirty, when voxel.Scatter.HISMBatchSeconds is 0)
```

Both recycled and newly added instances count toward the per-frame budget (`MaxInstanceAddsPerFrame`).

#### Per-Chunk-Type Updates (no global rebuilds)

All instance updates are scoped to a single (chunk, scatter type) pair — the renderer
**never** releases and re-streams a whole scatter type across the world (a whole-type rebuild
once did, and flashed the world's scatter whenever the player stopped moving).

Updates flow through two localized primitives, both flushed every `Tick()` via the per-frame
add budget (no viewer-stationary / world-stable gate):

- `AddSupplementalInstances(chunk, newData)` — append only the newly generated points for a
  chunk (used by distance streaming and by supplemental chunk-generation passes, which only
  ever add types the chunk doesn't already have).
- `UpdateChunkTypeInstances(chunk, type, transforms)` — replace just this chunk+type's
  instances (empty transforms = release). Used by edits and by re-mesh/regen of a chunk that
  already has scatter.

### New Chunk Optimization

New chunks (no existing scatter) group their spawn points by type and queue them as
`FPendingInstanceAdd` entries; `FlushPendingInstanceAdds` recycles from the free list first,
then grows the pool. A chunk that already has scatter takes the per-chunk-type path above —
each affected type is replaced in place, so only that one chunk's instances ever move:

```cpp
void UVoxelScatterRenderer::UpdateChunkInstances(const FIntVector& ChunkCoord, const FChunkScatterData& ScatterData)
{
    const bool bIsNewChunk = !ChunkScatterTypes.Contains(ChunkCoord);

    if (bIsNewChunk && ScatterData.bIsValid)
    {
        // Group transforms by type, queue as FPendingInstanceAdd entries
        // FlushPendingInstanceAdds handles pool recycling + growth
    }
    else
    {
        // Existing chunk: replace each affected type in place (local, no global rebuild)
        for (int32 ScatterTypeID : AffectedTypes)
        {
            UpdateChunkTypeInstances(ChunkCoord, ScatterTypeID, ThisChunkTransformsForType);
        }
    }
}
```

### Chunk Unload

When a chunk unloads, all its scatter types are released back to the pool:

```cpp
void UVoxelScatterRenderer::RemoveChunkInstances(const FIntVector& ChunkCoord)
{
    // For each scatter type in this chunk:
    //   ReleaseChunkScatterType(ChunkCoord, TypeID)
    // Also discard any pending adds for this chunk
}
```

No rebuild is needed — instances silently return to the free list.

On the manager's side (`UVoxelScatterManager::OnChunkUnloaded`) an unloaded chunk keeps no scatter state: its queued and
in-flight work (pending queue, in-flight extraction and distance stream, deferred supplemental pass, queued exclusion
regrow), its cleared volumes and completed types, and both caches (`RemoveChunkScatter`: the surface data and the spawn
points). When it streams back in, its extraction is a first pass, as on its first load: the surface data is cached
again (the distance spawn and the audits read it) and its spawn points replace nothing. Until world modes review G30 the
two cache removals were joined by a short-circuit `||`, so a chunk with surface data kept its spawn points cached after
unloading and its reload was taken for a supplemental pass. Tests: `Scatter.Reload.*`.

A chunk's cached spawn points are kept ordered by scatter type, each type's in the order it placed them
(`VoxelScatterManagerPrivate::OrderByType`, a stable sort after the first pass and after each supplemental one). A type
is placed on a chunk once, but whether two types arrive in one pass or one in a later pass (its spawn distance reached
later) hangs on the viewer's timing, and appended as they came the order of the same points varied from one play session
to the next (G265: the digest's CRC of a chunk took one of two values). Nothing reads a point by its index: edits and
felled trees remove points by position.
`voxel.Scatter.Digest` logs a second line, `caches:` (`ComputeCacheResidency`), that checks this: chunks with spawn
points, with surface data, with spawn points but no surface data (0), spawn points against the renderer's instances
(`UVoxelScatterRenderer::GetChunkInstanceCount`; the chunks that differ are logged per type, `file` writes them to
`ScatterCaches_<world>_<time>.csv`), and spawn points that repeat another of their chunk.

### Distance Streaming Cleanup

When scatter types go out of range, the manager calls `ReleaseChunkScatterType()` directly instead of the previous stale-type tracking approach. Instances are zero-scaled immediately (CullDistance already hides them at that range) and recycled when the player returns and new transforms are generated. The release also drops the pair's adds still queued for the per-frame budget: a chunk submitted while the viewer was still near it (in the seconds after a teleport) can take a distance-limited type in its first pass and release it at the next check, behind the arrival's backlog. Until world modes review G30 those adds were flushed after the release into the pool for a type the chunk no longer tracked, which `RemoveChunkInstances` never released, so they stayed in the world and the chunk's reload drew the type a second time over them.

**The distance pass, the applies and the hand-off within the tick (G295, 2026-11-27).** After a teleport onto fresh
ground the place left's chunks are all beyond every type's distance, and the next distance pass released them in one
tick: on `VoxelDemo` 651 to 834 releases, 2.2 to 4.7 ms of one pass in a trace, 1.6 to 10.4 ms a teleport in the probe,
15.7 to 28.3 ms on the block world (`Review_Cubic`). The pass and the applies now draw on the chunk manager's tick budget
(`FVoxelTickBudget`, `voxel.Stream.TickBudgetMs`; in `VoxelCore` since G295, so the scatter module takes it from
`UVoxelScatterManager::Update`), each part at least one piece a tick, nearest the viewer first, the rest on the next
tick: the pass finds the types beyond their cleanup distance (a scan) and queues them per chunk
(`PendingDistanceReleases`); the releases are made a chunk at a time, each checked again when it is made (still on the
chunk, still beyond the distance from every viewer: a viewer that came back keeps them), and an unload or a regeneration
drops the chunk's entry, whose instances go with it anyway. The pass's hand-offs at the horizon
(`ProcessDeferredFirstExtractions`) and its launches go one at a time beyond the first while time is left; a pass the
budget cut short resumes on the next tick, before its interval, with what is left of its quotas
(`MaxDistanceSpawnChunksPerPass` each), and a new pass at the interval starts them again. The completed extractions and
distance results are taken off the workers' queues and wait in arrival order (`ReadyScatterResults`,
`ReadyDistanceResults`, still in flight for an unload or a regeneration); the applies take them nearest first (a chunk's
results in their order), the first always and the others while time is left, within the caps they had (2 and 8 a tick).
Without a budget, or with `voxel.Scatter.TickBudget 0`, every piece goes in the tick it comes up, in the order before
G295. The mesh submit's hand-off (`UVoxelChunkManager::HandOffChunkScatter`) gives the chunk's shared snapshot
(`GetVoxelSnapshot`: a resident chunk's own array, copy-on-write, G71; the edit-merged copy built once per content
version; a far-compressed chunk's decode) and the queued extraction keeps it (`FPendingScatterGeneration::ChunkVoxelData`)
instead of a copy of the chunk's voxels: 363 copies of 1 MB a teleport on `VoxelDemo`, about 200 µs each
(`VoxelScatter_HandOffCopy`, 72 of the submits' 80 ms of hand-off). A write to the chunk while scatter holds it (the
water pull's flags) clones the array first, so scatter reads what it was handed, as with the copy; a traced teleport had
no such clone (`VoxelChunk_CopyOnWrite`). `voxel.Scatter.HandOffSnapshot 0` is the copy before G295.

Measured with `Scripts/qa/stream_probe.py` and `Scripts/qa/scatter_ticks.py`, the two paths alternated in one editor
(both cvars together), the weather locked, teleports between G282's two sites 90 km apart: on `VoxelDemo` six a side,
the scatter's own part of a tick (the section less the renderer's flush: the edits' readers, the applies, the launches,
the distance pass) took 2 ms or more once in five of the six teleports, its longest 1.7 to 10.5 ms, against no tick of 2 ms and the longest
0.8 to 1.7 ms; the distance pass 1.6 to 10.4 ms against 0.24 to 0.34; the longest apply 0.6 to 1.7 ms either way (one
apply is one piece); the hand-off 77 to 79 ms a teleport against 9; the longest chunk manager tick 10.4 to 20.8 ms against
10.4 to 13.7. On `Review_Cubic`, four a side: the distance pass 15.7 to 28.3 ms against 1.2 to 2.3, the scatter's own
longest 15.9 to 28.3 against 1.6 to 2.5 (an apply or a launch of 2.1 to 2.5 ms in two of the four), the longest tick 25.5 to 34.8 ms against 9.8 to 12.1, the hand-off 58 to 64 ms
against 7 to 8. On island M (`Review_Island_M`; teleports out to the sea 120 km away and back, eight a side): the own
part's longest 1.5 to 5.5 ms against 0.5 to 1.4, the distance pass 0.4 to 5.4 against 0.2 to 0.9, the hand-off 77 to 83
ms against 9 to 10. On the review planet (`PlanetTest` with `Review_Planet`, between 16.5 N 31 W and its antipode,
ten a side): the own part's longest 2.2 to 13.1 ms (one or two ticks of 2 ms a teleport) against 1.1 to 2.1 (one
tick of 2.08 ms in ten teleports), the distance pass 1.8 to 13.1 against 0.2 to 2.1, the longest tick 11.3 to 21.4 ms
against 10.4 to 12.9, the hand-off 78 to 87 ms against 10 to 11. The same work on every world: the same applies, launches and mesh submits a teleport
(on `VoxelDemo` 174 and 167 applies, 363 and 362 launches, 931 and 957 submits at the two sites), and the scatter
complete around the player (nothing queued, in flight, waiting or held but the renderer's writes) after the same 6.2 to
7.4 s on `VoxelDemo`, 6.1 to 7.2 on the block world, 5.3 to 7.3 on the island and 7.9 to 9.1 on the planet (the
last apply 8.40 s after the teleport on the old path and 8.51 on the new, the means of ten; half of them after 3.36 and
3.39 s). Walking (`VoxelDemo`, three minutes a
side) the own part took no tick of 2 ms against 0 to 3 a minute, its longest 1.4 to 1.9 ms against 2.0 to 3.0, the
hand-off 7 ms a minute against 24 to 41. The placement is the same (`digest_gate.py`, a fresh world each): `VoxelDemo` 176 of 176 chunks as its record, and
the old path against the new the block world 188 of 188, island M 191 of 191, the review planet 195 of 195. What is
left of a scatter tick after a teleport is the renderer's flush, its queued instance adds (`MaxInstanceAddsPerFrame`)
and its HISM writes (`voxel.Scatter.HISMWriteBudgetMs`) in the same tick: 2.3 to 3.7 ms on `VoxelDemo` on both paths, 4.0 to 5.3 ms
on the block world against 3.4 to 8.1 (G309 in `Documentation/FINDINGS.md`); on the block world the place left's releases,
spread over the ticks, take their HISMs' writes in more batches (544 to 600 a teleport against 379 to 501), the flush
159 to 183 ms a teleport against 138 to 160. Tests: `VoxelWorlds.Scatter.TickBudget.ApplyNearestFirst` (four
extractions waiting at once: under a spent budget one apply a tick, the nearest first; without it two a tick in arrival
order; the same spawn points, and a shared snapshot handed off is kept, not copied), `.DistanceReleases` (six chunks
released one a tick under the budget and all in one pass without; a chunk unloaded with its release queued, a chunk the
viewer came back to; back near the same spawn points), `.SameAsUnbudgeted` (a walk over a grid, a chunk unloaded and
loaded again on the way: the same spawn points and instances at every stop, every piece finished, the pass cut short
and resumed).

### Batched HISM writes (world modes review G42)

Each change to a HISM costs all its instances (the pool section above), and streaming changes the HISMs around the
viewer every frame: chunks loading at the window's front, unloading behind it, and distance-limited types (grass) spawned
and released at their `SpawnDistance`. On `Review_Planet_M` and `_L` that was most of the frame time over the small
planet's (G42): a HISM tree build and a proxy recreation nearly every frame, the
grass HISMs of 37,000 instances (half of them pooled), and the render thread re-registering them with the distance-field
scene (frames up to 51 ms). Writes are now batched per HISM:

- **Held writes.** `ReleaseChunkScatterType` and `FlushPendingInstanceAdds` update the pools and chunk indices at once
  (so `GetChunkInstanceCount`, the audits and the tests see no delay) and hold the HISM writes in `PendingHISMWrites`:
  an index's new transform (a release or a recycled placement; the last write wins) and the new instances, whose indices
  are the HISM's instance count plus those already held. `Tick` applies a HISM's writes at most once per
  `voxel.Scatter.HISMBatchSeconds` (0.1) and not while its cluster tree builds, unless they have waited
  `voxel.Scatter.HISMMaxHoldSeconds` (0.5): a change during a build would throw the build away.
- **In-place releases.** A release zero-scales the instance where it stands. The HISM takes an in-place change without
  rebuilding its tree, so releases (unloads, distance cleanup, edits) no longer rebuild anything.
- **No explicit render-state dirtying.** The HISM sends changed instances to its proxy itself: in-place changes at once,
  placements and new instances drawn as unbuilt until the tree build lands and recreates the proxy. The old
  `MarkRenderStateDirty` after every release and flush recreated the proxy a second time.
- **Compaction.** A HISM taking a batch whose pooled instances are at least `voxel.Scatter.HISMCompactMinPooled` (1,024)
  and outnumber its live ones is rewritten with its live instances only (`CompactHISM`: each chunk's instances, the held
  writes applied, renumbered; one `ClearInstances` + `AddInstances`).
- **The pools the viewer left (G303).** A batch compacts only as a tick's first write, and a HISM whose chunks have all
  gone takes no batch after its releases', so until G303 such a HISM kept every instance it pooled for the session. Now
  (`voxel.Scatter.HISMPoolTrim` 1; 0 = before G303, and off with `HISMCompactMinPooled` 0): a HISM with no live instance
  left (no chunk holds an index of it) is cleared by its next batch instead of written (`ClearEmptiedHISM`: its instances,
  held writes and pool dropped; an empty HISM has no scene proxy, so nothing of it stays in the GPU scene or the
  distance-field scene), however small its pool, and not counted as the tick's first write; and after the tick's batches
  a trim pass (`TrimHISMPools`, at most once a batch interval, not in a tick whose budget left batches waiting) looks at
  the HISMs whose pool grew (`TrimCandidates`, added at each release) and that hold no write, are not building and were
  not written within the interval: each with no live instance is cleared, and each whose pool is at least
  `HISMCompactMinPooled` and outnumbers its live instances is compacted once every viewer is beyond its type's
  `CullDistance` from its bounds (nothing of it drawn, so the re-added instances cannot show), the farthest first, until
  the write budget is spent, one compaction a tick (none when a batch compacted), within the budget by the write
  estimate unless it is the tick's first costly write. A cleared HISM stays, empty, for the viewer's return: making it
  again would cost a new component, its materials and its registration, and an empty one costs its object alone. Who
  holds an instance index: the pool's chunk indices (renumbered by a compaction, gone with a clear: no chunk holds one),
  its free list (emptied by both), the held writes (applied first by a compaction, dropped by a clear: all of them
  releases), the HISM's per-instance collision bodies (the engine's, by index: re-made by the add, none live in a cleared
  HISM); harvesting and chopping (`HarvestScatterNear`) read a transform through `FindNearestInstance` in the same call
  and keep no index, edits and exclusion volumes replace a chunk's instances by chunk (`UpdateChunkTypeInstances`), and
  the scatter digest reads the cached spawn points, not the HISMs. `GetChunkInstanceTransforms` returns what a chunk's
  indices address. `voxel.Scatter.Stats` counts the HISMs cleared and compacted by the pass, and `voxel.Scatter.Stats
  hism` says where the pooled instances are (HISMs with no live instance, HISMs with more pooled than live, the rest).
- **Smaller regions than the renderer's.** `voxel.Scatter.RegionChunks` sizes the regions the HISMs are kept per: -1
  (default) = 4 chunks in every world mode (planets since G42, heightmap worlds since world modes review WM-MP5), 0 = the
  render regions (`voxel.Render.RegionChunks`, 16), N > 0 = N chunks.
- **A budget a tick (G281).** The batches due in a tick are written within `voxel.Scatter.HISMWriteBudgetMs` (2 ms):
  those held `HISMMaxHoldSeconds` first, then the nearest a viewer (the HISM's instance bounds against the viewer and a
  server's further viewers, `UVoxelScatterManager::GetViewerDistance`), and once the budget is spent the rest stay held
  for the next tick (the first batch of a tick is always written, so a tick takes at most the budget and one HISM's
  write). A tick compacts one HISM at most, as its first write; a HISM due for a compaction later in the tick takes its
  batch as it is and is compacted at a later batch. Nothing new is queued: the held writes already are the queue every
  release path writes into (an unload's or an edit's zero scale lands in the same held entry), so a chunk unloaded, edited
  or cleared while its writes wait is drawn as it would be had they been written. 0 = every due batch in the tick it is
  due, compactions as they come (before G281). Since G292 the budget also counts what a batch will cost before writing
  it: a batch that starts a tree build is estimated at its HISM's instances times what the writes so far took an instance
  (`GetEstimatedWriteNsPerInstance`, a moving average over the batches on HISMs of 1,000 instances or more, 200 ns to
  start), and one whose estimate would overrun the budget waits for a later tick, where it is first; a batch of releases
  alone (zero scales in place, no build) is estimated at nothing. A tick is then the budget or one HISM's write, not the
  budget and one more write.
- **One allowance a tick (G309).** Until G309 the renderer's tick had two allowances: its queued instance adds were
  bounded by their count alone (`MaxInstanceAddsPerFrame`, 2,000; with a type's first HISM in a region, its component
  made then, up to 2 ms), then the writes and the trim pass took their own budget, so a tick after a teleport could be
  both, and a batch of releases alone was estimated at nothing and written whatever it cost (a block world's place left:
  7,000 to 10,000 zero scales in place, 3.7 ms for one HISM). With `voxel.Scatter.FlushAllowance` 1 (0 = before G309)
  the adds, the writes and the trim pass share one allowance, `HISMWriteBudgetMs` from the tick's start: the adds first
  (the nearest chunks' instances, queued nearest first by the applies, G295, into their HISMs' held writes, which the
  writes in the same tick make visible: a new HISM's first batch is due at once), then the writes in what is left, and
  the tick's first piece of work (a queued add or a batch) is always done, so a tick is the allowance and one piece. A
  piece after the first waits once the allowance is spent: an add entry and the entries behind it, a batch as G281's
  budget leaves one (a compaction only as the tick's first piece). After a tick whose adds left every due batch
  waiting, the writes go first, so neither waits two ticks running (`FTickStats::bWritesFirst`). The writes first in
  every tick was measured and not kept: the first instances near the player came a tick later (0.29 to 0.31 s after a
  teleport against 0.26 to 0.28). With it, `voxel.Scatter.HoldUnseenReleases` 1 (0 = such a batch written when due): a
  batch of releases alone (no placement, no new instance held: `FPendingHISMWrites::bPlaces`) on a HISM no viewer sees
  (every viewer beyond its type's `CullDistance` from its bounds, the trim pass's rule) is not due; it waits for the
  HISM's last chunk to go (its batch then clears it whole, G303's `ClearEmptiedHISM`, no zero scale written), a
  placement, a viewer within the cull distance, or the trim pass, which may now compact a HISM whose held writes are
  releases alone (the compaction lands them). A distance release is beyond its type's `SpawnDistance`, which
  `ValidateScatterDistances` keeps beyond its `CullDistance`, so a walk's releases are held too. Nothing drawn changes:
  the held zero scales are instances nothing draws, and a type with collision keeps those instances' bodies until the
  clear or the write, away from every viewer (a server's further viewers counted, `GetViewerDistance`) by more than
  the type's cull distance. `voxel.Scatter.Stats` counts the ticks' adds cut short and the release batches held; the stream probe has the
  flush's parts (`ScatAddsMs`, `ScatWritesMs`, `ScatTrimMs`, `ScatBatches`, `ScatReleaseBatches`, `ScatHISMsMade`, ...;
  `UVoxelScatterRenderer::GetLastTickStats`).
- **One tree build a batch (G292).** The HISM's own `UpdateInstanceTransform` starts its tree build at the batch's first
  placement, and every later change of the batch throws that build away (`bConcurrentChanges`), which copies every instance
  again when it lands, in a later frame. `WriteHISMBatch` writes the in-place changes (a release's zero scale) through the
  HISM's own call, which builds nothing, the placements through the instanced mesh's call with the HISM's bookkeeping
  (`WriteInstanceUnbuilt`: the tree out of date, the instance's bounds among the unbuilt ones) and the new instances last,
  whose `AddInstances` starts the batch's one build. `voxel.Scatter.HISMWritePath 0` is the path before G292 (each change
  through the HISM's own call, the budget checked after each write); `voxel.Scatter.Stats` counts the builds started.
- **The dense types' regions (G292; D198, regions of 2 chunks by default since 2026-11-26).** The HISMs of the dense types
  are kept in regions of the world configuration's `ScatterDenseRegionChunks` chunks (2), the others in the regions above:
  a static type is dense when its `Density` times a chunk's surface points ((chunk size / surface point spacing)^2) is at
  least the configuration's `ScatterDenseMinPerChunk` (256), decided the first time the renderer asks for the type and
  kept for the session (`GetTypeRegions`; a skeletal type keeps the render regions). The scatter manager resolves both
  when it initializes and gives them to the renderer (`SetDenseTypeRegions`); `voxel.Scatter.DenseRegionChunks` and
  `voxel.Scatter.DenseMinPerChunk` override them once set (an A/B: `DenseRegionChunks 0` = every type in the same
  regions, as before D198), and a change on a running world takes effect at the next initialize, as the regions above.
  A block world's configurations set `ScatterDenseRegionChunks` 0 (D199, 2026-11-27: `Review_Cubic`,
  `Review_Cubic_NoLOD`, `Review_Cubic_NoLOD_Simple`, `Review_Cubic_SingleLOD`, `DemoCubicWorldConfig`,
  `CubicTerrain_Plane_Config`): its write peaks are ticks the write budget fills with several small writes, which
  smaller regions do not shorten, so they bought it more HISMs and draw calls for no lower peak (below). A new block
  world's configuration starts at the default (2) and sets 0 the same way.
  A dense HISM holds a quarter (2) or a sixteenth (1) of the instances on a heightmap world, so each of its writes copies
  that many. Only which HISM holds an instance changes: the placement and the digests are the same either way. A
  dedicated server builds no HISM and is not affected.
- Queries see held writes: `FindNearestInstance` (harvest) reads each instance through them and also scans held
  placements and new instances; `GetTotalInstanceCount` counts held new instances. `FlushHISMWrites` applies every held
  write now, whatever the budget.

The instances drawn are the same as with every write made at once (`voxel.Scatter.HISMBatchSeconds 0`, the behaviour
before G42, for A/B runs): `VoxelWorlds.Scatter.HISMBatch.{SameInstances,InPlaceRelease,Regions,WriteBudget}` and, since
G292, `.OneTreeBuild` (a batch of placements and new instances starts one build and throws none away; the path before
G292 throws its first away; the same instances on both), `.Compaction` (chunks unloaded, cleared and reloaded while the
writes wait, then the compacting batch: the HISM holds its live instances alone, the same as the path before G292, a
collision body at each), `.EstimateBudget` (with the estimate far over the budget a tick writes one batch that builds and
every batch of releases), `.DenseRegions` (the test grass dense in regions of one chunk, the other types in their
shared region, the override at 0 a HISM per type: the same transforms, and the scenario's stops the instances written at
once) and, since D198, `.DenseByDefault` (a world that sets nothing: the grass made dense in regions of 2 chunks, the
rocks and trees in the shared region; the configuration's 0 and the override's 0 a HISM per type; the same transforms
in all three; the test grass of the other tests, 128 a chunk, is under the default threshold) and, since G303,
`.PoolTrimEmptied` (a chunk's region unloaded: its HISMs cleared by their batch; one unloaded with the trim off keeps
its zero-scaled instances, then the trim pass clears it; the kept chunk's instances and indices unchanged) and
`.PoolTrimCompaction` (three chunks of a region's four unloaded with the trim off: the grass HISM holds more pooled than
live; with the viewer by it the trim pass leaves it, beyond the grass's cull distance it compacts it, the drawn
transforms the same and the kept chunk's indices addressing them; back at the chunks, the HISM the same as a fresh
world's), both headless (they read the HISMs' instances, no GPU). (`WriteBudget`: with regions of one chunk and a budget of one batch a tick, the scenario pumped by ticks alone, a chunk
unloaded and a radius cleared while their writes wait included, draws at every stop the instances written at once, as
the budget 0 does; of four HISMs due in one tick the nearest the viewer is written and the others draw their trees until
later ticks). The bench logs `ScatBatchN` and `ScatCompactN` per sample, and the scatter section's steps
(`ScatApplyMs`, `ScatLaunchMs`, `ScatDistMs`, `ScatFlushMs`); `voxel.Scatter.Stats` counts the batches left for a later
tick, and `voxel.Scatter.LogSlowApplyMs` logs each slow tick's writes (`[ScatterApplySlow]`).

**What a tick's writes cost (G281, 2026-11-24).** A batch costs its HISM's instances, not its changes: its first
placement or new instance starts the HISM's tree build, whose set-up copies every instance on the game thread (0.1 to
0.25 µs an instance, 1.4 to 2.3 ms for the demo's grass HISMs of 5,000 to 16,000), and a compaction clears and adds them
all again, about twice that (4.8 ms for 8,600). On a ten-minute walk of `VoxelDemo` (a fresh world, the weather locked)
46 ticks took 2 ms or more, two of them over 5 ms (7.3 and 9.6 ms): each with compactions, the 9.6 ms tick two grass
HISMs compacted together; without one the longest was 4.1 ms (two HISMs of 13,000 to 16,000 instances). With the budget
and 0 by turns in one editor (two five-minute walks a side): the longest tick 6.31 and 4.68 ms against 3.39 and 3.37, ticks
of 4 ms or more 3 against 0; 39 and 19 batches left for a later tick of 3,581 and 5,276, about one every ten seconds;
compactions 78 and 63 against 28 and 40.

**One HISM's write (G292, 2026-11-26).** Measured with `Scripts/qa/scatter_writes.py` on `VoxelDemo` (a fresh world each
run, the weather locked, a five-minute walk along (1, 0.1), the pawn moved 50 m on when it stalls; `[ScatterApplySlow]`
from 0.5 ms and the engine's own lines for each tree build's copy and each build thrown away). On `dev` the longest tick
of writes was 3.5 ms, two grass HISMs of about 16,000 instances written in one tick, the longest single write 2.1 ms
(Grass02, 17,406 instances), compactions 1.8 ms at most (8,143 live); G281's 4.8 ms compaction did not come back. A
traced walk (`play_trace.py --scopes`): the engine's tree build set-up (`BuildTreeAsync`) is 36 % of the writes' time,
56 % in the writes of 1 ms or more, the rest the instances' own add; a compaction is mostly its clear and add (set-up 1.9
of 9.9 ms); the builds a batch's later changes threw away were 66 of 1,483 (3 ms in the walk). Alternated in one editor,
two walks a side: the path before G292 (`voxel.Scatter.HISMWritePath 0`) had the longest tick 5.21 and 3.04 ms, ticks of
3 ms or more 5 and 1, 89 and 96 builds thrown away; G292's path 2.61 and 2.63 ms, none of 3 ms, none thrown away, its
longest write 2.29 and 2.38 ms (a grass batch of 14,500 to 15,900 instances), the tree builds within the runs' spread
(2,171 to 2,381 against 2,246 to 2,297). A rewrite in place (the live instances moved into
the free indices, the rest removed from the end) was built and measured: 4.7 ms for 8,143 live against 1.6 ms for the
clear and add, each removal dearer than an add in the editor, so a compaction stays a clear and add. With the dense
types' regions of 2 chunks (Grass01, Grass02, Plant01 and Bush01 on `VoxelDemo`) the longest tick was 2.00 and 2.05 ms,
the longest write 1.89 and 1.14 ms (HISMs of 5,400 instances at most), the instances the builds copied halved (0.92
million against 1.8 to 2.0); with regions of 1 chunk 2.03 and 2.03 ms, the longest write 0.92 and 1.13 ms (1,700
instances at most), a third copied. What they cost (`Scripts/qa/scatter_view.py`, the spawn's view at four headings,
three runs a side, alternated): 94, 110 and 142 HISMs there, draw calls 2,212 to 2,219, 2,229 to 2,232 and 2,234 (+0.6
and +0.8 %), the GPU 5.82 to 5.86, 5.77 to 5.89 and 5.84 to 5.88 ms (within the spread), the frame held at 16.7 ms; after
a five-minute walk 422 to 445, 568 to 571 and 982 to 1,011 HISMs, 165,000 to 183,000, 221,000 and 261,000 to 277,000
instances pooled (G303). The user decided D198 with regions of 2 chunks (below).

**The dense types in regions of 2 chunks by default (D198, 2026-11-26).** Built as the world configuration's
`ScatterDenseRegionChunks` (2) and `ScatterDenseMinPerChunk` (256), measured with `voxel.Scatter.DenseRegionChunks` 0
and the default alternated in one editor. On `VoxelDemo` (two five-minute walks a side, `scatter_writes.py`): the
longest tick of writes 2.82 and 2.26 ms against 1.55 and 1.99, the longest write 2.04 and 2.24 (grass HISMs of 15,800
to 17,400 instances) against 0.88 and 0.91 (5,400 at most), ticks of 2 ms or more 6 and 9 against none, 1.8 million
instances copied by the tree builds against 0.9; after the walk 416 to 425 HISMs against 560, 161,000 to 172,000
instances pooled against 212,000 to 219,000 (G303). At the spawn's view (`scatter_view.py`, six runs a side, every
frame of the CSV profile read since G305): 94 against 110 HISMs, draw calls 2,438 to 2,442 against 2,455 to 2,460
(+0.7 %), the GPU 6.86 to 6.91 against 6.89 to 6.91 ms, the game thread 13.03 to 13.53 against 13.10 to 13.42 ms. The
review planet (`PlanetTest` with `Review_Planet`, the same four dense types), a walk a side: the longest tick 2.45
against 1.72 ms, the longest write 1.71 against 1.00, 1.83 against 0.73 million copied, 346 against 460 HISMs after the
walk; its spawn, at the grid's origin, splits the same in regions of 4 and of 2 (128 HISMs either way). A block world
(`Review_Cubic`; dense: Grass03, Grass04, Mushroom01, Rock01 and Rock02), two walks a side: its peaks are ticks the
write budget fills with several smaller writes, so the longest tick does not come down (2.51 and 2.67 ms against 2.69
and 2.73) while the longest write does (1.34 and 1.60 against 1.00 and 0.93) and the copies halve (1.63 and 1.69
million against 0.78); 151 against 361 HISMs after the walk; at the spawn 60 against 142 HISMs, draw calls 2,154
against 2,201 to 2,205 (+2.3 %), the GPU 5.56 to 5.58 ms either way. The user decided D199 (`Documentation/FINDINGS.md`)
with (b): a block world's configurations set `ScatterDenseRegionChunks` 0 (above). Confirmed on 2026-11-27 in one
editor (PIE window 2874 by 1358), the block world with no console override against `voxel.Scatter.DenseRegionChunks 2`
run after it: at the spawn (two runs a side) 60 against 142 HISMs, the draw calls by heading 2,162 to 2,191, 2,425,
2,309 to 2,310 and 1,721 against 2,239, 2,416, 2,302 and 1,864 (the median 2,250 against 2,270.5; the draw calls depend
on the PIE window: 1,710.5 at 1280 by 720), the GPU 5.3 to 5.6 ms either way; a walk (300 s) the longest tick 2.68 ms,
the longest write 1.26, 24 ticks of 2 ms or more, 1.71 million instances copied, 151 HISMs after it, the shared regions'
numbers above. `VoxelDemo`'s own world keeps regions of 2: 110 HISMs at the spawn (two runs). The placement is
unchanged: the block world's digests 188 of 188 chunks the same at 2 and at 0, `VoxelDemo`'s 176 of 176 as its record.
For D198 itself: the scatter digests are the same either way (`VoxelDemo` against its record, the review
planet, the block world and island M with the override at 0 and the default), the chord bench's counters the same
(three runs a side), and a dedicated server, which builds no HISM, stands its players as before (`server_ground.py`).

**The pools the viewer left (G303, 2026-11-29).** Measured with `Scripts/qa/scatter_pool.py` on `VoxelDemo` (a fresh
world each run, the weather locked, a walk along (1, 0.1) and back the way it came; at each stop `voxel.Scatter.Stats
hism`, the HISMs' memory by `obj list`, the distance-field objects by `r.LumenScene.DumpStats` and the GPU scene's and
the distance-field scene's buffers by `rhi.DumpResourceMemory`; the engine's own line for each tree build's copy). On
`dev`, two fifteen-minute walks (3.9 and 4.0 km), the pool grew with the walk and did not level off: 83 % of the
instances pooled at five minutes (213,000 and 227,000 in 554 and 579 HISMs), 88 and 92 % at ten, 89 and 92 % at the turn
(620,000 and 638,000 of 675,000 and 715,000 in 1,326 and 1,352 HISMs), the HISMs' memory 35 to 37, 66 and 91 to 97 MB,
the GPU scene's instance buffers 16, 32 and 32 to 48 MB (the distance-field scene holds no zero-scaled instance); five
minutes back the way it came the tree builds copied 215,000 and 251,000 instances a minute. With
`voxel.Scatter.HISMPoolTrim` 1 and 0 alternated in one editor (four five-minute walks a side, 1.2 to 1.4 km out and
back): at the turn 4 to 10 % pooled (2,100 to 5,000 of 28,000 to 55,000 instances) against 82 to 90 % (214,000 to
227,000 of 239,000 to 277,000), the HISMs' memory 3.9 to 7.3 MB against 32.5 to 37.6; after the walk back 2,900 to 8,900
pooled against 225,000 to 266,000 (the HISMs about the viewer keep their pools until it leaves them) and the GPU scene's
buffers 16.1 MB against 16.1 to 32.1; as many HISMs (553 to 572 at the turn against 534 to 579: a cleared HISM stays).
The way back, the cost of the return: the tree builds copied 134,000 to 152,000 instances a minute against 188,000 to
199,000, as many builds (319 to 366 a minute against 337 to 347), the writes 0.017 to 0.019 ms a frame against 0.023 to
0.024. The way out the same either way: 443 to 497 builds a minute against 422 to 495, 171,000 to 198,000 copied against
163,000 to 194,000, the writes 0.024 to 0.027 ms a frame. The frame: P50 16.71 to 16.74 ms on both sides, out and back;
P95 out 18.65, 18.66, 18.76 and 19.65 against 18.46, 18.55, 18.70 and 18.77, back 18.50, 18.68, 18.68 and 18.72
against 18.67, 18.77, 18.97 and 19.50. A fifteen-minute walk with the trim (one run, 4.0 km): 11 % pooled at five
minutes, 19 % at ten, 12 % at the turn (10,000 of 86,000 in 1,363 HISMs), the HISMs' memory 7.4, 8.1 and 11.6 MB, the
GPU scene's buffers 16.1 MB throughout. The review planet (`PlanetTest` with `Review_Planet`, a walk a side): at the
turn 6 % pooled (3,300 of 59,000) against 73 % (145,000 of 200,000), the HISMs' memory 8.0 against 27.3 MB; the way
back 141,000 instances copied a minute against 162,000 (401 builds a minute against 318, over 1,172 m against 1,040);
the frame P95 18.68 and 18.91 ms against 18.89 and 18.96. The review block world (`Review_Cubic` on `VoxelDemo`, a walk
a side): at the turn 3 % (4,400 of 130,000) against 63 % (212,000 of 339,000), the HISMs' memory 17.0 against 44.4 MB,
the GPU scene's buffers 16.1 against 32.1 MB; the way back 407,000 copied a minute against 430,000; the frame P95 17.30
and 17.28 against 17.28 and 17.34 ms. Writes that start a tree build cost what they did (`scatter_writes.py`, two walks
a side: the longest tick 2.61 and 2.95 ms against 2.61 and 2.02, the longest write 1.15 and 1.51 against 1.73 and 1.07,
no tick of 3 ms on either side; the builds copied 696 and 699 instances a metre walked against 669 and 672, the trim
pass's compactions of HISMs still partly live). The spawn's view (`scatter_view.py`, two runs a side) is the same: 110
HISMs, draw calls 2,230.5 against 2,228.5, the GPU 5.8 against 5.9 ms. The scatter digests are the same with the trim and
without it (`VoxelDemo` 176 of 176 as its record, the review planet 195 of 195, the block world 188 of 188), and the
chord bench's counters the same (two benches a side twice, alternated), its scatter memory peak 185 against 190 MB.

**The tick's adds and writes together (G309, 2026-11-29).** Measured with `Scripts/qa/stream_probe.py` and
`scatter_ticks.py` (the probe's flush columns split each tick into the adds, the writes, the trim pass and the rest), a
fresh world each run, the weather locked, teleports onto fresh ground 25 s apart along a line of sites 89 km apart. On
`dev` (G303 merged) the flush's longest after a teleport was 2.1 to 2.8 ms on `VoxelDemo` (1 to 3 ticks of 2 ms or more)
and 2.9 to 7.2 on the block world (`Review_Cubic`, 10 to 24 ticks): mostly the writes alone, a tick's budget and one
more batch, the longest of them on the block world batches of releases alone (the place left's: 7,000 to 10,000 zero
scales of a HISM, 3.7 ms, estimated at nothing); the adds 1.3 to 1.9 ms where a teleport made a type's first HISMs in a
region (90 to 97 components a teleport), 0.1 to 0.3 where the HISMs were there; the trim pass 0.01 ms; both in one tick
in 0 to 8 of a teleport's long ticks. `voxel.Scatter.FlushAllowance` 1 and 0 alternated in one editor (0, 1, 1, 0, ...;
three or four teleports a side on each world): the longest flush 2.01 to 2.12 ms against 2.38 to 3.96 on `VoxelDemo`, 1.97 to
2.11 against 3.02 to 3.92 on the block world, 2.01 to 2.12 against 2.44 to 3.90 on the review planet (`PlanetTest` with
`Review_Planet`, `vox.TPLatLon`); its ticks of 2 ms or more 1 to 4 against 1 to 7, 0 to 2 against 10 to 23, 1 to 4
against 1 to 6; batches of releases alone 0 against 59 to 126, 0 against 73 to 128, 0 against 64 to 137; the flush's
total a teleport 43 to 51 ms against 47 to 75, 69 to 109 against 90 to 225, 48 to 64 against 45 to 65. The scatter
complete (nothing extracted, queued or held to place) after 5.9 to 7.0 s against 5.5 to 7.2, 5.6 to 6.2 against 5.8
to 5.9, 6.7 to 9.4 against 6.1 to 7.3: on every teleport the last of it was the scatter manager's own work (its
extractions), the renderer's adds and placements done seconds before it on `VoxelDemo` and the planet and within 0.15 s
of it on the block world on both sides; the planet's slow sites were slow for the terrain too (its last collision cook 10.3 and 8.8 s after the teleport
against 6.5 to 7.8). The first instances placed within 20 m of the player 0.26 to 0.27 s after the teleport against
0.26 to 0.28 on `VoxelDemo` (with the writes first in every tick 0.29 to 0.31: not kept), 0.20 to 0.34 against 0.21 to
0.27 on the block world, 0.23 to 0.34 against 0.25 to 0.35 on the planet, about when the pawn's landing hold is released
(0.22 to 0.37 s). The frame over a teleport's first ten seconds the same (P95 23.5 to 24.1 ms against 23.3 to 24.5 on
`VoxelDemo`, 20.6 to 21.3 against 20.8 to 21.3 on the block world, 23.2 to 27.4 against 23.1 to 24.8 on the planet,
the planet's spread its sites'); of the 26 to 30 frames at or over that P95 a teleport, 0 to 1 came after a flush of 2
ms or more against 0 to 8 (the block world's 2 to 8): the flush was a few of a teleport's slow frames, never most. The
instances drawn are the same: on a fresh world, 45 s after a teleport and frozen, every HISM instance within 150 m of
the player (`Scripts/qa/scatter_same.py`, the cvar 0, 1, 1, 0) 10,595 of 10,595 on `VoxelDemo` and 44,137 of 44,137 on
the block world, the same transforms in all four runs; at the spawn after 60 s every instance of the world, 30,720 of
30,720 (`scatter_view.py`'s count from the pools, 30,747 with the cvar 0, takes in 27 slots the cvar 0 left holding a
zero scale). A walk (`scatter_writes.py`, two a side) the same a metre walked: 692 to 711 instances copied and 1.75 to
1.79 tree builds, its longest tick 2.00 and 2.47 ms against 2.10 and 1.79, none of 3 ms; the pools after three minutes
out (`scatter_pool.py`) 18 to 20 % pooled at the turn against 15 to 18 on `VoxelDemo` (HISM memory 8.2 to 8.4 MB
against 7.4 to 8.2), 23 against 22 % on the block world (9.8 against 9.7 MB), the instances copied a minute the same;
the standing view (`scatter_view.py`) the same frame, GPU and draw calls (2,230.0 against 2,230.5); the chord bench the
same counters (two a side, alternated), its frame P95 19.7 and 20.0 ms against 20.3 and 21.2, its scatter memory peak
188 MB on both sides. Tests `VoxelWorlds.Scatter.HISMBatch.FlushAllowance` (an
allowance so small a tick does one piece, twelve HISMs and twelve queued adds by ticks alone: no tick takes a batch and
an add, nor two of either, neither waits two ticks running, both drain, the instances written at once; with the cvar 0
two ticks take both) and `.UnseenReleases` (the viewer beyond the grass's and the rocks' cull distances, within the
trees': a chunk of the region unloaded, its grass and rocks releases held and the HISM unchanged, the trees' written;
the region emptied, the grass HISM cleared with no batch of releases written; with the hold off two batches of
releases; back near, a fresh world's instances), both headless.

### Dynamic materials (the foliage and bolt plan's D67)

A definition with `bDynamicMaterials` is drawn through one `UMaterialInstanceDynamic` per override slot: the renderer
makes it from the slot's `OverrideMaterials` entry when the definition's first HISM is made
(`UVoxelScatterRenderer::GetOrCreateDynamicMaterial`, outer the renderer, transient), and every HISM of the definition,
in every region, gets that same instance, so one parameter write reaches every instance of the definition everywhere. A
slot with no override keeps the mesh's own material; a definition without the flag sets its overrides as they are. The
manager publishes the instances under the definition's `Name`: `GetDynamicMaterials(Name)`, `GetAllDynamicMaterials`
(name, ScatterID, slot, instance) for a reader that comes late, `OnDynamicMaterialCreated(Name, Instance)` once per slot
as it is made, and `OnDynamicMaterialReleased(Name, Instance)` for each at `Shutdown`, before the components go (the
registry is empty when it fires). The scatter knows nothing of who writes them: in this project VoxelWorldPOI's
`UPOIWeatherBridge` registers them with the weather's mirror table, which writes the Megascans foliage master's
`Wind Intensity` from the front's wind every tick (the parent's `Scripts/setup_smooth_terrain.py` writes the wind
material instances the overrides name). A definition replaced by `AddScatterDefinition` keeps the instance its first
HISM made. Test `VoxelWorlds.Scatter.DynamicMaterials`.

### Skeletal definitions (the foliage and bolt plan's D68)

A definition whose `SkeletalMesh` is set (with `MeshType` StaticMesh; `FScatterDefinition::IsSkeletal`) is drawn through
one `UInstancedSkinnedMeshComponent` per type and region instead of a HISM: a Megaplant's growth stage, a skeletal mesh
whose needles and fronds are assembly parts on its bones, exported for the engine's Dynamic Wind. One stage per
definition, as a static plant's variants are one mesh per definition. Everything before the renderer is a static
definition's (extraction, placement, regions, claims, exclusion volumes, edits, the distance cleanup, harvesting); the
renderer differs in four things:

- **The component.** `CreateSkinnedComponent` makes it at the region's origin with the definition's
  `LODStartDistance` and `CullDistance` as its per-instance start and end cull distances (the HISM's fade band and cull),
  its shadows and decals, `ApplyOverrideMaterials` (the dynamic instances of [Dynamic materials](#dynamic-materials-the-foliage-and-bolt-plans-d67)
  if the definition asks), no collision of its own (with `bEnableCollision`, [Collision](#collision-g149) below) and, when
  the engine's Dynamic Wind plugin is loaded, a `UDynamicWindData` transform provider: the GPU animates each instance
  from the plugin's wind simulation, which `UDynamicWindSubsystem::UpdateWindParameters` drives (in this project
  VoxelWorldPOI's `UPOIWeatherBridge`, from the weather). VoxelWorlds finds the provider class by name
  (`GetSkinnedTransformProviderClass`) and takes no dependency on the experimental plugin; without it the plants stand
  at rest.
- **No tick.** The component is made with no tick (`bCanEverTick` false): an instanced skinned mesh's tick
  (`RefreshBoneTransforms`) recomputes its bounds over every instance and sends its render transform again every frame,
  which a GPU-only provider needs neither of (F2 measured it as the whole game-thread premium of the skinned path). The
  bounds are recomputed when the instances change, by the instance data manager's flush
  (`SendRenderInstanceData_Concurrent`).
- **Instances by id.** An instanced skinned mesh keeps its instances in the GPU scene's instance data by id, updated per
  instance with no cluster tree to rebuild, so the renderer adds and removes them as they come (`FSkinnedInstanceSet`:
  per region the ids per chunk): no pool, no held writes, no compaction. They go through the same add queue and
  per-frame budget as the HISMs' (`FlushPendingInstanceAdds`); a release (`ReleaseChunkScatterType`, so an unload, the
  distance cleanup, an edit, an exclusion volume) removes the chunk's ids at once. `GetChunkInstanceCount`,
  `GetTotalInstanceCount`, `FindNearestInstance` (harvest: the ids of the chunks near the point) and the stats count them.
- **Loaded ahead.** A stage pulls its assembly parts (25 skeletal meshes for the heather's four stages) and their
  derived data; loaded synchronously at a region's first instance, as a static mesh is, that was a hitch of 1.3 s warm
  and minutes cold (F2). The manager asks the renderer to load every skeletal definition's mesh and override materials
  asynchronously as the definitions load (`PreloadDefinition`, from `Initialize` and `AddScatterDefinition`), and a
  skeletal definition's queued instances wait in the queue, the entries behind them going on, until its load has
  finished (`IsDefinitionLoaded`); the component then takes the loaded mesh (`Get`, never a load). Since G287 a static
  definition's assets load ahead the same way ([Assets loaded ahead](#assets-loaded-ahead-g287)).

#### Collision (G149)

An instanced skinned mesh has no bodies per instance, and the Megaplants come with no physics asset, so the renderer
gives a skeletal definition with `bEnableCollision` a second component per type and region: a collision-only
`UInstancedStaticMeshComponent` (`GetOrCreateCollisionComponent`) beside the skinned one, at the same region origin,
holding one capsule per skinned instance. `AddSkinnedInstances` adds a chunk's capsules with its instances and
`RemoveSkinnedInstances` removes them with the instances (`FSkinnedInstanceSet`: the capsules' ids per chunk beside the
instances'), so every path that adds or releases a skinned instance (the add queue, an unload, the distance cleanup, an
edit, an exclusion volume, a harvest) moves its capsule too; `ClearAllInstances` and `Shutdown` clear and destroy the
components.

- **The shape.** Every component instances one transient mesh, a capsule of radius 50 and height 100 standing on its
  origin (`GetCollisionCapsuleMesh`: a box for the render data the component needs, never drawn, and an `FKSphylElem`
  used as simple and complex collision, nothing to cook). A capsule's radius scales with the larger of X and Y and its
  height with Z, so a per-axis scale under the instance's transform gives each instance the definition's capsule
  (`MakeSkinnedCollisionTransform`), tilting and scaling with the plant. The capsule is the trunk's:
  `SkeletalCollisionRadius` and `SkeletalCollisionHeight`, or from the stage's imported bounds when zero
  (`GetSkeletalCollisionCapsule`: a fifth of the smaller horizontal half extent, up to the bounds' top, the radius at
  most half the height). The Utah Junipers' stages A, B, C come out at 59 x 464, 42 x 276 and 17 x 211 cm (a stage A's
  trunk is about a metre across at its base); the canopy stays passable, as the old static bakes' was (they had no
  simple collision at all, only their triangles for traces).
- **What the engine builds, and a ray along the axis (G339).** Chaos makes each instance's body from the sphyl scaled
  by the instance's transform (`FKSphylElem::GetFinalScaled`): a capsule with a cylinder, its radius 50 times the larger
  of X and Y, its cylinder the height less two radii (1,860 uu for a spruce's trunk of 21.1 x 1,902), so the unit
  capsule's zero length never reaches a query. A ray down a capsule's axis meets a fault of the engine's ray against a
  capsule (Chaos' `RayCapsule`, 5.8.4), every capsule's, a character's `UCapsuleComponent` too: it starts the ray where
  the ray enters the capsule's bounding box, on the axis the cap's apex, and when its overlap test misses that point by
  a rounding the cap sphere's test takes it as inside and returns a time with no point and no normal. The hit's
  `Distance` and `Location` are right; its `ImpactPoint` and `ImpactNormal` are what an earlier query left (the base
  when none had run). Within 0.05 uu of the axis (the instance's own float rounding widens the line) a ray or a sphere
  sweep down reports such a point at 28% of 400 trunk-sized capsules and 18 of `VoxelDemo`'s 65 trunks near its lone
  spruce, at 0.1 uu at none; a horizontal ray exactly through the axis along the capsule's own X or Y passes through it
  (about 40%), at 0.001 uu aside or at any other heading none does. No reader traces so (a pawn's movement sweeps a
  capsule and its floor trace starts at its centre, which a trunk keeps 52 to 61 uu from its axis; the surface NPCs'
  floor projection skips scatter components), nothing in the project can change the engine's test, and another shape
  would cost a cook or only move the line, so the capsule stays as it is; a reader that needs the point of a hit on a
  capsule from straight above takes its `Location`. An engine upgrade measures it again (G339's row in
  `Documentation/FINDINGS.md`).
- **Out of the render scene.** The component is hidden, casts nothing and is never added to the scene
  (`UPrimitiveComponent::ShouldComponentAddToScene`), so it costs only its physics bodies; it blocks every channel as a
  static definition's HISM does, does not tick and does not affect navigation.
- **Why not a physics asset.** The alternative was a physics asset per stage for the skinned component's own bodies:
  every stage of every species authored by hand, and bodies an instanced skinned mesh does not make per instance. One
  capsule per instance is a shape the scatter can make for any skeletal definition from its numbers or bounds.
- **What it costs** (measured 2026-11-09 in PIE on `SmoothTerrain_Island`): nothing per frame (static bodies; the game
  thread 23.2, 24.8 and 24.0 ms with the capsules against 22.7 and 26.4 ms without, within the run-to-run noise); a
  chunk's add 30 to 80 µs for one capsule, 55 to 106 µs for three, 140 to 330 µs for ten, about 10 to 15 µs each in
  batches of a hundred, and a removal about a third of that, timed in the editor through Python (so an upper bound).

A walk into a juniper is deflected around its trunk (the pawn's path keeps the capsule's and the pawn's radii, 88 uu,
from the trunk's axis; with the collision components turned off the same walk passes through the trunk), a chop finds it
through the aim trace as before and its harvest removes the capsule with the instance, and a trip away and back leaves
no capsule behind and none twice (24 capsules for 24 junipers before, 0 and 0 away, 24 unique after). Test
`VoxelWorlds.Scatter.SkeletalCollision`.

A static definition never touches any of it (its own trunk capsules are [Trunk collision](#trunk-collision-g336) below). The diagnostics are `voxel.Scatter.Skinned` (the components, their
instances, provider and ticking count, and the collision capsules with their radius and height), `voxel.Scatter.Skinned.TimeRefresh` (what the tick would cost) and
`voxel.Scatter.Skinned.Sample` (stat unit's times over a few seconds); `voxel.Scatter.Stats hism` lists the skinned
components per type. The costs and the decision (the skinned instances everywhere, no near range, the static bakes
retired) are the foliage and bolt plan's F2 and F3 results (`Plugins/WorldWeatherPlugin/Documentation/WEATHER_SYSTEM.md`
section 10). Test `VoxelWorlds.Scatter.Skeletal`.

### Trunk collision (G336)

A static definition with `bEnableCollision` collides by its mesh's own collision, and a mesh whose body setup uses its
triangles as its simple collision (`CTF_UseComplexAsSimple`) gives a pawn the whole tree: the Stylized Spruce Forest
pack's `SM_Spruce_01` to `03` are made so, and a character climbs their trunks (floor normals 0.27 to 0.34 against the
walkable limit 0.71, which `UVCMovementComponent::FindFloor`'s line trace makes walkable), is held between two trunks,
stands on a canopy after `vox.TP` (1,258 uu over the ground) and the server and the client disagree where it steps up
(the corrections at a trunk, `server_corrections.py`). With `bTrunkCollision` such a definition meets a pawn as a capsule
round its trunk instead, as a skeletal one does (G149):

- **Its HISMs ignore the Pawn channel** (`ConfigureHISMComponent`): every other channel meets the mesh as before (the
  camera's pull-in, the Visibility channel of the weather's shelter and the dig and place aims, `vox.TP`'s settle and the
  spawn's floor search on WorldStatic, an arrow's `BlockAllDynamic`).
- **A trunk component per type and region** (`GetOrCreateTrunkComponent`, named `ISMTrunk_<Name>_<ID>`, at the type's
  region's origin as its HISM, a dense type's own regions included): a hidden collision-only
  `UInstancedStaticMeshComponent` of G149's unit capsule (`CreateCapsuleComponent`, shared with the skeletal
  definitions' collision components), out of the render scene, no tick, no navigation; a static object (`WorldStatic`)
  that ignores every channel but the Pawn channel, its walkable slope `WalkableSlope_Unwalkable` (the floor search and the
  landing test read it, so a pawn never stands on a capsule, the top included) and no step up onto it.
- **A capsule per instance** (`AddTrunkCapsules`, `FTrunkCapsuleSet`: the capsules' ids per chunk), the definition's
  capsule on the instance's transform (`MakeSkinnedCollisionTransform`: its scale, its tilt when aligned to the surface).
  The add queue adds a chunk's capsules as it takes its instances (a held batch draws the instances at its write, up to
  `voxel.Scatter.HISMMaxHoldSeconds` later; the pawn meets the capsules at once), and `ReleaseChunkScatterType` removes
  them by id first, whatever the pool and the held writes then do with the render instances: so an unload, the distance
  cleanup, an edit's re-add, an exclusion volume and a harvest (`UpdateChunkTypeInstances`) move them, a compaction or a
  cleared HISM never touches them (it renumbers render instances, not a chunk's capsules), and `ClearAllInstances` and
  `Shutdown` clear and destroy the components.
- **The size**: `TrunkCollisionRadius` and `TrunkCollisionHeight` at scale 1, or from the mesh's bounds when zero
  (`GetTrunkCollisionCapsule`: G149's rule, a fifth of the smaller horizontal half extent, up to the bounds' top, the
  radius at most half the height). A conifer's canopy makes that radius two to three times its trunk's: the spruces'
  bounds give 35 (`SM_Spruce_02`) to 58 (`SM_Spruce_01`). Their trunk, shared by the four meshes, is 15 to 18 uu from the
  axis between 50 and 100 uu up and 12.5 to 14 between 100 and 150 (their vertices; the flare below 50 reaches 23 to 40),
  and a pawn-height trace across standing trees meets it at 17.3 at scale 1 (18.4, 16.0 and 14.8 at 80, 120 and 160 uu up
  on one at 1.17); so the demo's definitions set 18 (`Scripts/configure_trunk_collision.py`: `Spruce01`, `02`, `03` and
  `05` of `DemoSmoothScatterConfig`), 18 to 27 over their scale range 1 to 1.5, and the height 0 (the bounds' top, 1,625
  at scale 1: the capsule runs up through the canopy). Another pack's tree takes the setting and its own measured radius;
  `Scripts/setup_smooth_terrain.py`'s clones clear it, so the Megascans worlds collide as before.
- **The trade** (D209): a pawn passes through the canopy, the lowest branches (from 150 to 200 uu up at scale 1) among
  them, where the mesh stopped it; the camera still meets them.

`voxel.Scatter.TrunkCollision 0` ignores the setting (the HISMs block a pawn with the mesh, as before G336), read when a
renderer starts, for an A/B in one editor; `voxel.Scatter.Stats hism` and the renderer's shutdown line count the trunk
components, capsules and the time their adds and removals took. Scatter has no net-mode branch: a dedicated server, a
listen server and a client each build the same capsules from the seed.

Every component the renderer creates that a trace could meet (the HISMs, the collision and trunk capsules) carries the component tag `UVoxelScatterRenderer::GetScatterComponentTag()` (`VoxelScatter`), so a query for the ground alone can skip what stands on it: the spawn's ground trace does (`FVCTerrainQueryHelper::IsSpawnGround`, G480). The skinned instances' own component carries it too, though it is made with no collision (its capsules are the collision component's). A structure's instanced floor does not carry it.

Measured on `VoxelDemo` in the editor, the two sides alternated (`Scripts/qa/tree_collision.py`, two rounds, each run a
fresh world, the wind calmed; the base on `dev` 55dee9d the same as the 0 side):

- **Walks.** Unsteered along the bisector of G328's pair (`HISM_Spruce02_1` at scale 1.28 and `HISM_Spruce01_0` at 1.49,
  106 uu apart): stopped every time on both sides, with the mesh standing on the ground or a trunk, with the capsules
  always on the ground: their gap, 106 less 23 and 27, is 56 uu, under the pawn's 68 (the trunks themselves, 22 and 26
  at the pawn's waist, leave 58), so the stop is the trees' and the steered walks of G328 go round it. A lone spruce
  (scale 1.17) met 40 and 20 uu left of its centre, at it, and 20 and 40 right: with the mesh stopped at -40 standing on
  the trunk 58 uu up and dead at -20, and on the trunk 13 to 44 uu up at 0 and 20 (both runs alike); with the capsules it
  passes at every offset but the centre, never on the tree, and met dead centre (a capsule against a capsule, head-on) it
  stops on the ground, 2 runs of 2.
- **Teleport and fall.** `vox.TP` under the canopy (80 uu from the axis, settled): with the mesh the pawn walks on the
  canopy 1,258 uu over the ground; with the capsules the settle still lands it on the canopy (its trace is WorldStatic),
  it falls through and stands on the ground 6 uu over it beside the trunk. A drop from 1,200 uu 40 uu from the axis: on
  the canopy 1,522 uu up against on the ground.
- **The readers.** At the lone spruce and the pair's larger one, horizontal traces at 10 to 340 uu and down traces: the
  Visibility channel, the Camera channel, `BlockAll` and an arrow's `BlockAllDynamic` meet the mesh exactly as before
  (18.4 to 14.8 uu from the axis at 80 to 160 uu up; the canopy's top 1,895 uu up from above); the pawn's sweep and the
  Pawn channel's sphere (the hostile sweeps, the surface NPCs' floor projection) meet the capsule (21.1 uu at scale 1.17,
  26.9 at 1.49, at every height to its top) and pass through the canopy down to the ground. The weather's shelter
  exposure under the canopy is the same on both sides (0.778 and 0.889 at 60 and 120 uu from the lone spruce's axis,
  0.889 at the pair). A chop fells a spruce and a dig 150 uu from the pair clears its trees on both sides, the capsules
  with them.
- **Life.** A capsule for every spruce drawn at each stage, none twice, none left behind (in one run 176, 202 and 219
  for the three types at the start, 218 Spruce03 after the chop, 160, 193 and 198 after the dig, 101, 95, 101 away and
  155, 175, 197 back); the 0 side has none.
- **Server and client.** `server_process.py`, three sessions a side alternated, plain and with `--late-client=20`, all
  passing: plain, the mesh 0, 0 and 0 corrections, the capsules 1, 1 (1.8 uu where the pawn slides round the lone
  spruce) and 7 (all after client frames of 710 and 720 ms, G337); with a late player the walker had 7, 6 and 4 with the
  mesh (11 named at a tree, up to 30.5 uu) and 1, 2 and 4 with the capsules (1.7 to 3.3 uu, none on a tree), the late
  player 2 or 3 at its spawn on both (G338). `server_ground.py --walk=60` with the capsules, listen and dedicated, steered and
  not: all four walked 29,128 to 29,552 uu on the server; the steered listen walk met the lone spruce head-on once and
  stepped round it. Unsteered from G328's pair's side along its bisector the second player stops at the pair (494 uu), as
  on `dev` with the mesh: the gap, not the collision.
- **Cost.** A capsule's add or removal about 11 to 12 µs (1,167 to 1,787 capsules added and removed in 25 to 44 ms of a
  3.5 minute session); a trunk component's bodies are static and nothing runs per frame. Four `stream_probe.py`
  sessions alternated, four teleports each: the renderer's flush took 45 to 57 ms a 25 s phase with the capsules and 35
  to 50 without (their adds, under the tick's allowance: its longest tick 1.3 to 2.2 ms on both), and the frame's P50,
  P95 and P99 were the same (17.0 to 17.8, 21.2 to 24.3, 23.6 to 28.6 ms). VoxelDemo holds 600 to 900 trunk capsules
  near a player.

Test `VoxelWorlds.Scatter.TrunkCollision`.

### Assets loaded ahead (G287)

Every definition's assets load in the background as the definitions load, a static one's as a skeletal one's
(above): `UVoxelScatterRenderer::PreloadDefinition`, called by the manager's `Initialize` for every configured
definition and by `AddScatterDefinition` for one it adds or replaces, asks the renderer's streamable manager for
`GatherDefinitionAssets`: the mesh (its materials and their textures are its references and come with it; for a
skeletal definition the skeletal mesh and its assembly parts; for a billboard its texture, or its atlas, and
`M_Billboard_Master` instead, the cross mesh being made at runtime; the cook's record of it if there is one, G349) and the override materials. A type's queued
instances wait in the add queue until its load is in (`IsDefinitionLoaded` in `FlushPendingInstanceAdds`), the entries
behind them going on; meanwhile they count as the chunk's instances (`GetChunkInstanceCount`, which the digest's
`caches:` line and the residency audit read), so nothing that reads the scatter sees a type missing: the spawn points,
the exclusion volumes, the saves' felled trees and the edits never depended on a HISM, and a harvest query finds an
instance once it is drawn, as it did for an instance waiting in the add budget. The handles carry no delegate (the
queue asks them), so a world torn down or a PIE stopped with a load pending calls nothing back: `Shutdown` cancels the
handles and empties the queue. A load that fails counts as done: the HISM's make then finds no mesh and drops the
type's instances with a warning, as before. `CreateHISMComponent` and `ApplyOverrideMaterials` still go through
`LoadSynchronous`, which finds the loaded asset; a caller of `GetOrCreateHISM` outside the add queue (tests) still loads
on the spot. Every machine loads them, a dedicated server included (its HISMs are the trees' collision). The renderer's
log line for a type's first HISM or skinned component gives the world's time and when its assets were asked for and in,
and how many ticks its instances were held (at Log; the line for each other region's component is at Verbose since G327,
`log LogVoxelScatter Verbose`); `voxel.Scatter.Stats` gives the loads pending and the queue's waits.
A test that pumps the manager inside one engine tick (a simple automation test) never lets the async loader run, so a type whose assets were not already resident stays queued there; a test that reads the drawn instances calls `WaitForDefinitionLoads` (in the suite only `VoxelWorlds.Scatter.Cleanup.AsyncPipelineGeneratesScatter`, the first cubic test, now draws none of its billboards, `M_Billboard_Master` not yet loaded; it reads the spawn points). `voxel.Scatter.PreloadAssets 0` is the path before G287 (a static definition's assets loaded synchronously with its
first HISM); a skeletal definition's always load ahead.

**Measured (2026-11-25, `Scripts/qa/first_use_trace.py`, a fresh editor per run, `VoxelDemo`).** Before, the first
instances of the stylized spruce pack's types loaded their meshes, materials and textures inside the scatter's flush
(`VoxelScatter_FlushInstanceAdds`): on the base build (three runs) one frame of 77 to 133 ms 1.4 to 1.6 s after the
pawn appeared, 58 to 107 ms of it the load (`MI_Meshes` 26 ms, `M_Foliage` 7, the textures 2 to 10 ms each) with 37 to
44 ms of the editor's shader map work nested in it (`FMaterialResource::BuildShaderMapIdOverride`, `FinishCacheShaders`),
then two frames of 24 to 67 ms for the plants and the mushrooms (6 to 25 ms of load each). With the cvar 1 and 0 by
turns, a fresh editor each (three runs a side): the load under the flush 0 ms against 75 to 88 ms a session, the
frames that load inside the flush none against three (75 to 91 ms, 25 to 33, 25 to 31); what is left of the scatter's assets in the frames is the editor's own
(its async loader runs on the game thread there): the pack's master material and material instance posted in one or two
frames 0.9 to 1.0 s after the pawn, 42 to 74 ms, most of it the same shader map work, which a cooked game does not do
(its async loader serializes on its own thread, and the shader maps are cooked). When the types show: every load was
in before its type's first instances were queued (two more runs with the held ticks logged: every load in at 0.19 to 0.28 s of
the world's time, the first instances queued from 0.67 s, held 0 ticks), and each type's first HISM came at the same time as before,
the grass, plants and mushrooms 0.92 to 1.01 s of the world's time against 0.89 to 1.02, the spruces 0.67 to 0.74 s
against 0.63 to 0.68 (a few frames, within one second's hitches of the editor's start); no trade, so the new path is the
default and no decision was opened.

### Debug Stats

`GetDebugStats()` reports pool health:
```
ScatterRenderer: 5 HISM, 12400 instances (Active: 8200, Pooled: 4200, Util: 66%), 2 skinned (480 instances, 60 capsules), 42 chunks, Pending: 0 adds
```

- **Active**: Instances with real transforms (visible within CullDistance)
- **Pooled**: Zero-scaled instances on free list (not drawn, but part of every tree build, proxy recreation and
  distance-field update of their HISM until compacted)
- **Util**: Active / TotalAllocated

`voxel.Scatter.Stats hism` adds the HISMs by size: per type its HISMs, instances, pooled instances and largest HISM, and
the twelve largest HISMs by region (`UVoxelScatterRenderer::GetHISMBreakdown`).

## Edit Integration

### Edit Source System

Scatter responds differently based on edit source:

```cpp
enum class EEditSource : uint8
{
    Player,  // Surgical removal, no regeneration
    System,  // Full regeneration allowed (POIs, game events)
    Editor   // Full regeneration allowed
};
```

### Targeted Removal

Player edits remove only instances within the brush radius:

```cpp
void UVoxelScatterManager::ClearScatterInRadius(const FVector& WorldPosition, float Radius)
{
    // Find affected chunks
    for (each affected chunk)
    {
        // Track cleared volume (prevents regeneration) and scrub cached surface points in
        // the radius (so distance streaming can't resurrect scatter from pre-edit data)
        ClearedVolumesPerChunk.FindOrAdd(ChunkCoord).Add(FClearedScatterVolume(WorldPosition, Radius));

        // Remove spawn points within radius, collecting the affected types
        FChunkScatterData* ScatterData = SpawnCache.Find(ChunkCoord);
        for (int32 i = ScatterData->SpawnPoints.Num() - 1; i >= 0; --i)
        {
            if (FVector::DistSquared(ScatterData->SpawnPoints[i].Position, WorldPosition) <= Radius * Radius)
            {
                AffectedTypes.Add(ScatterData->SpawnPoints[i].ScatterTypeID);
                ScatterData->SpawnPoints.RemoveAt(i);
            }
        }

        // Replace just this chunk's affected types with the surviving transforms —
        // immediate, local, flushed every Tick. No whole-type rebuild, so no refresh flash.
        for (int32 TypeID : AffectedTypes)
        {
            ScatterRenderer->UpdateChunkTypeInstances(ChunkCoord, TypeID, SurvivingTransformsForType);
        }
    }
}
```

### Cleared Volume Tracking

Prevents scatter from regenerating in player-edited areas:

```cpp
struct FClearedScatterVolume
{
    FVector Center;
    float Radius;

    bool ContainsPoint(const FVector& Point) const
    {
        return FVector::DistSquared(Center, Point) <= (Radius * Radius);
    }
};

// During scatter generation, skip cleared volumes
if (IsPointInClearedVolume(ChunkCoord, WorldPos))
{
    continue;  // Don't place scatter here
}

// Cleared volumes are removed when chunk fully unloads
// This allows scatter to regenerate when player returns later
void UVoxelScatterManager::OnChunkUnloaded(const FIntVector& ChunkCoord)
{
    ClearedVolumesPerChunk.Remove(ChunkCoord);
    // ...
}
```

### System and Editor Edits: the Chunks That Read Them

A system or editor edit (a POI's terraform, a dungeon stamp, an undo, a clear, a load) re-extracts scatter. Two kinds of
chunk need it (world modes review G33):

- **The edited chunk.** The chunk manager's edit handler calls `RegenerateChunkScatter` (the caches are dropped, the
  instances stay until the re-extraction replaces them per type) and marks the chunk dirty; its re-mesh hands its
  edit-merged voxels to scatter.
- **The chunks whose extraction reads its edited voxels**, from past their own faces (`FScatterExtractionContext`):
  - on a smooth heightmap world, the face neighbours whose facing layer the edit reached: the chunk below reads the
    edited chunk's bottom layer as the voxel over its top layer (G26), and each face neighbour its facing layer in its
    density gradient (G109; `OutsideEdits`, keyed in the reader's frame one voxel outside it). An edit that reached local
    0 on an axis is read by the neighbour at -1 on it, one that reached ChunkSize - 1 by the one at +1;
  - on a cubic heightmap world, the chunk below alone (its block tops read the voxel over the top layer);
  - on a planet, the seven chunks at -X, -Y and -Z: a planet chunk's last cell on each axis reads the voxels past its +X,
    +Y and +Z faces (`OutsideEdits`, G29, G31). A face neighbour reads the layer facing it, an edge neighbour the column
    along the shared edge, the corner neighbour the corner voxel.

  `UVoxelScatterManager::GetEditReaders` gives them for the layers the edit reached: `UVoxelEditManager::GetBroadcastEditBounds`
  reports, during each `OnChunkEdited` broadcast, the bounds of the voxels the edit changed in that chunk. The handler
  collects them, and `UVoxelChunkManager::ProcessEditScatterReaders` re-extracts each once per tick from its voxels
  (`RegenerateChunkScatter`, then the same hand-off as a mesh completion), with no re-mesh: their own voxels did not
  change. A reader edited in the same tick is skipped (its own re-mesh re-extracts it, after the edits), and so is one
  without voxel data (its extraction reads the edit when it loads). Before G33 the edited chunk's six face neighbours
  re-extracted, which missed a planet's edge and corner readers; `EVoxelScatterOutsideReads` (`GetOutsideReads`) says
  which rule a world reads by.

Player edits are unchanged: they only clear scatter in a radius (above) and never re-extract.

`voxel.Scatter.EditAudit [maxLines]` checks the result: it re-runs every cached chunk's extraction now
(`UVoxelScatterManager::CompareWithFreshExtraction`: the chunk's edit-merged voxels and a context made now) and lists
the chunks whose cache differs, whether each reads an edited chunk, and what system edits did to scatter
(`UVoxelChunkManager::GetEditScatterStats`). `voxel.Edit.System` and `voxel.Edit.SystemLayers` make system edits for it
(a sphere, optionally on the nearest chunk edge or corner; a chunk's min-face layers). Tests: `Scatter.EditReaders.*`.

### Exclusion Volumes and Harvesting

A cleared volume lasts until its chunk unloads; an **exclusion volume** (`FScatterExclusionVolume`: an oriented box with
an `Id`) lasts until it is unregistered. Registering one clears the spawn points inside it at once through the
per-(chunk, type) replace path, filters in-flight results, and keeps chunks that stream in later bare inside it;
unregistering it re-runs placement for the chunks it overlapped, so the foliage regrows. Game code registers volumes
through the world subsystem `UVoxelScatterExclusionSubsystem`, which keeps the set and replays it to every scatter
manager that initializes later (a claim footprint kept bare, for instance); VoxelWorlds attaches no meaning to them.

`HarvestScatterNear` finds the nearest instance of a harvestable definition (`HarvestCategory`) within a radius and,
with `bRemove`, removes it for good by registering a small exclusion volume around its base
(`MakeHarvestExclusionVolume`; on a planet the box stands on local up). Scatter is local to each machine, so the server
decides and every machine that renders scatter removes it.

## Configuration

### VoxelScatterConfiguration Asset

Editor-configurable scatter definitions:

```cpp
UCLASS(BlueprintType)
class UVoxelScatterConfiguration : public UDataAsset
{
public:
    UPROPERTY(EditAnywhere, Category = "Scatter")
    TArray<FScatterDefinition> ScatterDefinitions;

    UPROPERTY(EditAnywhere, Category = "Scatter")
    float SurfacePointSpacing = 100.0f;
};
```

A world without a configuration, or one whose array is empty, places no scatter (the manager's built-in grass, rock
and tree definitions, and the cubic trio, went in code review CR1, D-CR18; `VoxelScatterTesting::SmoothDefinitions`
keeps the smooth three for the tests that ran on them).

## Performance Considerations

### Throttling

- `MaxScatterGenerationsPerFrame = 2`: Limits surface extraction per frame
- `MaxInstanceAddsPerFrame = 2000`: Budget for instance additions/recycling per frame — the single knob for streaming smoothness now that whole-type rebuilds are gone

### Memory

- Surface data cached per chunk (`SurfaceCache`)
- Scatter spawn points cached per chunk (`SpawnCache`)
- HISM components shared across chunks (one per scatter type and region)
- Instance pool per HISM (`InstancePools`) — tracks free list and per-chunk indices
- A pool grows to its peak; a HISM taking a batch whose pool outweighs its live instances is compacted (above). Pooled instances are not drawn, but each change to their HISM still processes them

### Distance-Based Loading

- Per-definition `SpawnDistance` allows different ranges per scatter type; a definition with `SpawnDistance` 0 spawns at
  the world configuration's `ScatterRadius`
- Every one of these distances is a chunk's distance from the nearest viewer (`GetViewerDistance`): the streaming
  viewer, and on a server each further viewer, the pawn of a player other than the first (`SetFurtherViewers`, set by
  the chunk manager every tick; G217). So a server holds the scatter (its collision, the instance a player chops)
  around each of its players, in the chunks of that player's ground window
  ([STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md)); a client and a standalone game have the one viewer
- Trees can have larger spawn distance to prevent pop-in
- Grass can have smaller distance for performance
- Out-of-range cleanup releases instances to pool via `ReleaseChunkScatterType()` (in place: no tree rebuild)
- Returning to an area recycles from pool — faster than initial load since instances already exist in HISM

### The First Extraction and the Scatter Horizon (world modes review G79)

A chunk is handed to the scatter manager when it submits a mesh (`UVoxelChunkManager::HandOffChunkScatter`: its first
mesh and every LOD re-mesh), and the hand-off generates only the types whose spawn distance covers the chunk. The
**scatter horizon** (`GetScatterHorizon`) is the largest of those distances. While walking, every chunk arrives at the
window's front, which on most worlds lies beyond the horizon (`VoxelDemo`: a 40,000 uu view distance against trees at
25,000), so its first hand-off finds nothing in range. Until G79 that hand-off extracted nothing and cached nothing,
the distance pass (which reads only chunks with a surface cache) never saw the chunk, and its scatter waited for its
next mesh: the LOD refine near the viewer (8,200 uu on `VoxelDemo`), where every type landed at once, the trees inside
their fade band. Scatter looked as if it existed only on the finest LOD and popped in front of the player.

Now such a chunk is remembered (`ChunksAwaitingFirstExtraction`; an unload or a regeneration drops it) and the
distance pass hands it off again once it comes within the horizon, nearest first, `MaxDistanceSpawnChunksPerPass` a
pass, through the chunk manager's requester (`SetChunkHandOffRequester`: `HandOffChunkScatter` from the chunk's
edit-merged voxels, the far-compressed snapshot path included). A far-compressed chunk's snapshot is decoded on a worker
first: the requester starts the decode and answers `EVoxelScatterHandOff::Pending`, the chunk keeps waiting and is asked
for again on the next pass, when its snapshot is ready (G130; before, up to `MaxDistanceSpawnChunksPerPass` decodes ran
on the game thread in one pass, 5-10 ms frames on `SmoothTerrain_Island`). Its first extraction then runs at the horizon with the
types in range there, and the distance pass streams the rest in at their own distances; types with `SpawnDistance` 0
stream at `ScatterRadius` like the others (and are released past it like the others, where before they stayed once
spawned). A hand-off that finds a type in range takes the chunk out of the set, so a chunk whose next mesh comes first
is handled as before. `voxel.Scatter.Stats` reports the chunks awaiting, the deferred hand-offs and the horizon. Tests:
`Scatter.FirstExtraction.Horizon`, `Scatter.FirstExtraction.Pending`, `Streaming.Plane.ScatterFirstExtractionAtHorizon`.

With the horizon in place the distances a definition needs are only the ones `ValidateScatterDistances` already
checks: `LODStartDistance < CullDistance` (a fade band) and `CullDistance` below the effective spawn distance (a
generated margin behind the visible edge, so streaming latency never shows at it).

## Debug Visualization

Enable via `bScatterDebugVisualization` in VoxelWorldConfiguration:

- Spawn points: Colored spheres per scatter type
- Surface normals: Blue lines
- Scatter radius: Yellow sphere around viewer

## Async Generation

Surface extraction and scatter placement run on the thread pool, keeping the game thread free.

### Data Flow
```
Game Thread:  Pop queue -> Launch Async
Thread Pool:               Extract -> Place -> Enqueue Result
Game Thread:               Drain Result -> Cache -> HISM Update
```

### Configuration
- `MaxAsyncScatterTasks` (1-4, default 2): Max concurrent async tasks
- `MaxScatterGenerationsPerFrame` (default 2): Max tasks launched per frame

### The launch order (G299)

The pending queue (`PendingGenerationQueue`) is sorted by each chunk's distance from a viewer when it was queued, and
until G299 its launches took the queue's back, the chunk nearest the viewer at that time. Where extractions keep up
(a client or a standalone game: the queue is empty within a frame or two) the order never mattered. A dedicated server
process runs on four task workers and generates its window on the CPU (G289), so its extractions lag the chunks
arriving: on `VoxelDemo`, walking at 500 uu/s, its queue grew from 67 to 221 chunks over a minute and held the chunks
queued around where its player had been, while the chunks under the walking player waited behind them. The client
had those chunks' trees and its pawn walked up their trunks (the scatter's collision, G149). The server had no tree
there (`voxel.Scatter.Digest` reported the chunk not cached), so it corrected the client by 20 to 80 uu at each tree
(`Scripts/qa/server_process.py`).

Now each launch takes the queued chunk nearest a viewer now (`FindNearestPendingIndex`, `GetViewerDistance`, which
covers a server's further viewers), the back's on a tie, so the queue's own order still decides when nobody moved.
`voxel.Scatter.LaunchNearest` (1, on; 0 is the queue's order before G299, an A/B switch) chooses between the two. A
scan of the queue per launch, at most `MaxScatterGenerationsPerFrame` launches a frame, costs nothing measurable at
the 250 chunks a server queues. `voxel.Scatter.Stats` reports the queue, the nearest queued chunk's distance from a
viewer and how many launches left the queue's order.

Measured with `Scripts/qa/server_process_ab.py` (a dedicated server process on the CPU and a `-game` client on the
GPU, a 60 s walk along `vox.AutoRun 1 0.1 0`), five runs a side, the sides alternated, 2026-11-28. With the queue's
order, 13 to 46 corrections a walk (32.6 on average), 98 of them over 10 uu, the largest 71.5 uu. Launching the
nearest gave 13 to 18 (16.6), 4 over 10 uu, the largest 24.4. Those 4 are one correction a run, at the walk's end:
`vox.AutoRun 0 0 0` zeroes the client's velocity, which the server does not do. What is left (2 to 8 uu, at the chunk
faces the walk crosses) is the server's collision, not scatter ([STREAMING_AND_SEAMS.md](STREAMING_AND_SEAMS.md),
"Neighbour re-cooks on a server process", D201). Both machines stood on the same trees. The nearest queued chunk at the
walk's end was 13 to 14 km from the player, against 2 to 6 km with the queue's order. The spawn points are the same
either way: only when a chunk's scatter arrives changes. Test: `VoxelWorlds.Scatter.LaunchNearest`, a row of eight
chunks queued from one end and launched with the viewer at the other.

### Edge Cases
- **Chunk unloaded during async**: Result arrives, chunk not in tracking -> discarded
- **Chunk unloaded and reloaded**: both caches were dropped on unload, so the reload's result is a first pass (cached,
  rendered through `UpdateChunkInstances`), never appended to the chunk's earlier spawn points (G30)
- **Edit during async**: Cleared volumes updated on game thread; stale result discarded
- **GetPendingGenerationCount()**: Returns queued + in-flight count for "world stable" check
- **Shutdown safety**: `TWeakObjectPtr<UVoxelScatterManager>` in lambda prevents use-after-free; the extraction
  context shares the world mode with the chunk manager (`WorldModeOwner`; the manager's `SetWorldMode` takes a shared
  pointer), so an extraction still on a worker at a PIE stop reads a live mode after the chunk manager's Shutdown reset
  its own (G104: a crash in `ExtractSurfacePointsByRay`; test `VoxelWorlds.Scatter.Extraction.WorldModeOutlivesShutdown`)
- **Supplemental passes**: `CompletedScatterTypes` records which types a chunk has, so a later pass (the distance
  stream, the horizon hand-off) adds only the types it lacks

### Key Files
- `VoxelScatterManager.h`: `FAsyncScatterResult`, `CompletedScatterQueue`, `AsyncScatterInProgress`
- `VoxelScatterManager.cpp`: `LaunchAsyncScatterGeneration()`, `ProcessCompletedAsyncScatter()`

## Cubic Terrain Scatter

Cubic meshing mode uses specialized scatter behavior: block-face snapping, cross-billboard meshes for grass/flowers, and voxel tree injection for editable terrain trees.

### Block-Face Snap Placement

When `MeshingMode == Cubic`, scatter uses `ExtractSurfacePointsByBlockTop()` instead of the smooth-terrain voxel column scan:

- One surface point per exposed top block face
- Position at face center: `(X + 0.5) * VoxelSize, (Y + 0.5) * VoxelSize, (Z + 1) * VoxelSize`
- Normal always `FVector::UpVector`, SlopeAngle always 0
- No density interpolation — exact block-face positions
- `BlockFaceSnap` placement keeps an instance on the block face it was placed on: a definition's `PositionJitter` wider
  than half a face is scaled down to half a face (scaled, not clamped, so instances do not pile up on the face edges);
  a smaller jitter is unchanged. `bAutoCubicScatterDefaults` sets every definition to `BlockFaceSnap` in cubic worlds.

Routed automatically when `Configuration->MeshingMode == EMeshingMode::Cubic`. The extractor reads voxels, not the
mesh, so it is unaffected by cubic chunk meshes being interior-only (the faces on chunk planes are seam meshes).
Tests: `VoxelWorlds.Scatter.Cubic.CPUExtractionOnly`, `.BlockFaceSnapStaysOnFace`.

### Scatter Mesh Types

`EScatterMeshType` (VoxelCoreTypes.h):

| Type | Description | Use Case |
|------|-------------|----------|
| `StaticMesh` | Standard assigned static mesh via HISM | Rocks, decorations |
| `CrossBillboard` | Runtime 2-quad cross mesh with alpha-tested material | Grass, flowers |
| `VoxelInjection` | Trees stamped directly into VoxelData | Editable/destructible trees |

### Billboard Scatter

Cross-billboard meshes are generated at runtime by `FVoxelBillboardMeshGenerator`:

- **Geometry**: 2 quads intersecting at 90 degrees (XZ + YZ planes), pivot at bottom center
- **Vertices**: 8 vertices, 4 triangles per instance
- **UVs**: Baked into mesh vertices — atlas mode uses tile region UVs, standalone uses [0,1]
- **Mesh cache**: Keyed by hash of (width, height, UVMin, UVMax) to avoid re-creation
- **Tangents**: along each quad's width, the bitangent down the quad (the way V increases); the build copies the
  description's tangents, and zero ones shaded one quad of the cross black (G352)
- **Material slot**: one, `FVoxelBillboardMeshGenerator::BillboardMaterialSlotName` (`Billboard`), holding no material;
  the renderer's material instance overrides it on the instanced component (below, "The mesh's material slot"); its
  UV channel data (the texture streamer's density for the sprite sheet: world units per UV unit, the square root of the
  card's area over its tile's UV area) is set by the generator, since only an editor build computes it
- **Material**: Two-sided masked with `TextureSampleParameter2D("BaseTexture")` → BaseColor (RGB) + OpacityMask (Alpha)

**The mesh's material slot (G352).** Until 2026-12-05 the cross mesh had no material slot: the renderer set its
material instance on slot 0 of the HISM, which draws, but the engine counts a static mesh component's materials by its
mesh's slots (`UStaticMeshComponent::GetNumMaterials`), so the component had none of its own. With
`M_Billboard_Master`'s wind (a world position offset, which puts a masked material in the velocity pass), the card got
no velocity-pass draw; the project's depth prepass (`DDM_AllOpaqueNoVelocity`, velocity in the depth pass) leaves a
mesh with velocity to the velocity pass to write its depth, so nothing wrote it, and the base pass, which tests depth
equal after a full prepass, dropped every pixel. In the editor and an uncooked game the block worlds' billboards were
not drawn at all; a packaged game (the Development package of G349) drew them as dark opaque cards (why a cooked game
shows the dropped card as a dark quad rather than nothing was not pinned; the one change cures both). The same instance
and texture on the engine's Cube drew, and one slot added to the live runtime mesh brought back the card and its
velocity draw (`ProfileGPU` with `r.ShowMaterialDrawEvents 1`). The mesh now has one slot, which its polygon group
names. Tests `VoxelWorlds.Scatter.BillboardMesh.MaterialSlot` (the slot, the section's index naming it, a HISM with the
override counting one material) and `.Tangents` (headless too); both failed before the change. A mesh built at runtime
for a component that overrides its materials needs a slot for each section the override covers. A slot made at runtime
also needs its UV channel data: the texture streamer reads it (`UStaticMesh::GetUVChannelData`), and only an editor
build computes it (`UStaticMesh::UpdateUVChannelData` is editor-only, and from section densities the fast build does
not make), so the first fixed package raised an ensure in every Development run (two-thirds of a second, two seconds
in) and the streamer had no density for the sheet (with none it skips the texture for that component, as it did before
the slot, when the component had no material). The generator sets it: initialized, overridden (an editor rebuild keeps
it), the card's density on UV 0. Test `.UVChannelData` (red before, in the editor build too: density 0). The packaged
block world from a fresh world, before and after: the same start, the dark cards before, the sprites after, no ensure,
no warning or error kind the base run lacks.

#### Billboard Atlas Support

Multiple billboard types can share a single atlas texture with per-tile UV offsetting:

```cpp
// FScatterDefinition billboard atlas fields:
bool bUseBillboardAtlas = false;
TSoftObjectPtr<UTexture2D> BillboardAtlasTexture;
int32 BillboardAtlasColumn = 0;  // Tile column in atlas grid
int32 BillboardAtlasRow = 0;     // Tile row in atlas grid
int32 BillboardAtlasColumns = 4; // Atlas grid columns
int32 BillboardAtlasRows = 4;    // Atlas grid rows
```

- Atlas tile UVs computed in `CreateHISMComponent()`: `UVMin = (col/cols, row/rows)`, `UVMax = ((col+1)/cols, (row+1)/rows)`
- UVs baked into billboard mesh vertices (different mesh per tile, shared material)
- **Half-texel inset** applied to prevent bilinear filtering bleed at atlas tile boundaries
- Definitions sharing same atlas texture share one material instance but have different meshes

#### Billboard Material

`CreateBillboardMaterial()` creates a `UMaterialInstanceDynamic`:
0. Loads the definition's `CookedBillboardMaterial` when a cook recorded one (below); one that does not load warns once
   and goes on to the path.
1. Tries to load `/VoxelWorlds/Materials/M_Billboard_Master`, which exists since the weather plan's P3 (2026-11-07; the
   parent's `Scripts/setup_weather_materials.py` builds it): two-sided masked, `BaseTexture` to Base Color and Opacity
   Mask, and a world position offset, **BillboardWind**, that leans the quad along `MPC_VoxelMaterial`'s `WindDirection`
   (its part across the card's up) by `WindIntensity` and `GustFactor`, swaying by time with a per-instance phase
   (`PerInstanceRandom`). The lean is the card's own: the vertex's height on the card is its local position in the
   instance (Local Position, Instance, no offsets) over the card's height, the instance's local bounds (the Bounds
   node, Instance Local: Min.z + Max.z, the mesh's, the pivot at the base); the instance's up and scale are the local up
   transformed to the world. A vertex moves by 0.25 x intensity x gust x sway x the square of that fraction x the
   card's height in the world: nothing at the base, about a quarter of the card's height at the top in a storm, the
   same angle for every type, size and instance scale (D214), and on a planet in each card's own frame. The weather
   plugin fills the collection; without it the quads stand still. (Until G353 the lean divided by `ObjectRadius` and
   took `ObjectOrientation` as the up: on the scatter's instanced components both are the whole component's, its
   bounds 62 to 136 m across on the demo's block world, so no card moved.)
   The script empties the master's graph node by node before it rebuilds it, so the asset holds only the 12 nodes it
   builds (`VoxelWorlds.Scatter.BillboardMaster.HoldsOnlyItsGraph`); the engine's `delete_all_material_expressions`
   skips nodes, and until G353's cleanup each rebuild had left part of the previous graph in the asset, unconnected.
2. Falls back to runtime-generated `UMaterial` with proper settings:
   - `TwoSided = true`, `BlendMode = BLEND_Masked`, `bUsedWithInstancedStaticMeshes = true`
   - `TextureSampleParameter2D("BaseTexture")` connected to BaseColor + OpacityMask
   - Material expressions created via `#if WITH_EDITORONLY_DATA`
   - Cached in static `CachedRuntimeBillboardBaseMaterial`
   - Warns once that the cross billboards draw with it (a cooked game has no expressions and no shader compiler, so
     there it draws as the engine's default material)

**In a cooked game (G349).** The master is found by a path in code (`UVoxelScatterConfiguration::DefaultBillboardMaterialPath`),
no reference the cooker follows, so a cooked world with cross billboards had no `M_Billboard_Master`. A cook now records
it, the way G342 records the crossfade's material: a save of a scatter configuration with a target platform
(`UVoxelScatterConfiguration::PreSave`) writes the master into the `CookedBillboardMaterial` of each `CrossBillboard`
definition, a soft reference the cooker takes; the other types record nothing, and an editor save clears every record,
so the asset on disk does not change. The renderer passes the record to `CreateBillboardMaterial` and preloads it in
the master's place (`FVoxelBillboardMeshGenerator::GetBillboardMaterialPath`). The block worlds' scatter configurations
(`DemoCubicScatterConfig`, 8 cross billboard types; `CubicTerrain_Plane_Scatter`, 29) record it, and every cook of the
project takes them through the POI roads' list of world configurations (G351), `VoxelDemo`'s package among them. A
packaged block world loads the master for them and, with the mesh's slot (G352, above), draws them as the editor
does. Tests `Streaming.CookedBillboardMaterial.Record` and `.Runtime` (headless too); the cooks are under G349 in
`Documentation/FINDINGS.md`.

### Scatter Edit Integration for Block Edits

When a block is broken (discrete edit), scatter on the block's top face must also be removed. The scatter clear radius is padded by `VoxelSize * 0.6` to account for the half-block offset between the edit center (block center) and the scatter position (top face center):

```cpp
// VoxelChunkManager OnChunkEdited handler:
const float ScatterClearRadius = EditRadius + Configuration->VoxelSize * 0.6f;
ScatterManager->ClearScatterInRadius(EditCenter, ScatterClearRadius);
```

## Voxel Tree System

### Tree Configuration

Tree settings in `UVoxelWorldConfiguration`:

```cpp
EVoxelTreeMode TreeMode = EVoxelTreeMode::VoxelData;
float VoxelTreeMaxDistance = 10000.0f;  // "Both" mode threshold
TArray<FVoxelTreeTemplate> TreeTemplates;
float TreeDensity = 1.5f;  // Trees per chunk (fractional = probability)
```

### Tree Templates (FVoxelTreeTemplate)

Each template defines trunk, canopy, and placement rules:

```cpp
struct FVoxelTreeTemplate
{
    // Identity
    int32 TemplateID;
    FString Name;

    // Trunk
    int32 TrunkHeight = 6;           // voxels
    int32 TrunkHeightVariance = 2;   // +/- random
    int32 TrunkRadius = 0;           // 0=1x1, 1=3x3 cross
    uint8 TrunkMaterialID = 20;      // Wood

    // Canopy
    ETreeCanopyShape CanopyShape;     // Sphere, Cone, FlatDisc, RoundedCube
    int32 CanopyRadius = 3;
    int32 CanopyRadiusVariance = 1;
    uint8 LeafMaterialID = 21;       // Leaves
    int32 CanopyVerticalOffset = 0;

    // Placement Rules
    TArray<uint8> AllowedMaterials;   // Surface material filter (empty = all)
    TArray<uint8> AllowedBiomes;      // Biome ID filter (empty = all)
    float MinElevation = -1000000.0f;
    float MaxElevation = 1000000.0f;
    float MaxSlopeDegrees = 30.0f;
};
```

Default templates:

| Template | Height | Canopy | Materials | Max Slope |
|----------|--------|--------|-----------|-----------|
| Oak | 5-8 | Sphere R=3 | Grass | 30 deg |
| Birch | 7-11 | Sphere R=2 | Grass | 25 deg |
| Bush | 2-3 | Sphere R=2 | Grass, Dirt | 40 deg |

### Voxel Tree Injection (FVoxelTreeInjector)

Stateless, thread-safe static class that stamps tree blocks into VoxelData during async generation.

**Cross-chunk algorithm**:
1. Compute max tree extent from templates → neighbor search radius (usually 1 chunk each direction)
2. For current chunk AND up to 26 neighbors, call `ComputeTreePositionsForChunk()`:
   - Deterministic seed from `HashCombine(WorldSeed, SourceChunkCoord)`
   - `floor(TreeDensity)` trees, plus one with the fractional part's probability
   - Random X,Y within source chunk → the world mode's natural surface there (`GetSurfaceOnUpLine`) for Z
   - The conditioning over the source chunk: a tree inside a line's clear half width is not planted (the terrain
     lines plan's L3), and a tree stands on the ground generation makes at its column, the natural height with the
     lines' blend and then the zones' (`FVoxelConditioning::IsClearedAt`, `ApplyToHeight`): beside a road on the
     ground the road leaves, on a POI's pad on the pad (G206: with the natural height a tree on a pad cut into a
     slope began in the air over it, and one on a raised pad under its ground). The height rule, the water check and
     the surface material are judged at that height. The chunk manager gathers the lines and the zones over the
     chunk and the chunks its trees may be planted in (`GatherTreeConditioning`, `GetSourceChunkRadius`) for the
     injection and for the tree queries (`FindVoxelTreeAt`, `FindVoxelTreesNear`), so both compute the same trees. A
     world with no conditioning there plants the trees of the natural ground. Nor is a tree planted inside a zone's
     `ClearRadius` (`FVoxelConditioning::IsZoneClearedAt`): VoxelWorldPOI's conditioner gives a pad its inner radius
     when the POI's claim keeps the pad bare of decoration (`Claim.Decoration.Suppress`, the type's
     `bSuppressDecoration`), so the voxel trees keep off a village as the scatter and PCG do (G222: trees came up
     through its houses on a block world). A tree is skipped after its draws, so the others are the ones planted
     before. Test `VoxelWorlds.Cubic.VoxelTrees.OnAPad`
   - The cave entrances about the source chunk (`FVoxelTreeClearings`; the terrain variety plan's T7a, D435): a tree
     whose trunk's base voxel (its lower corner) lies within the entrance settings' `ClearRadius` of a mouth's clear
     segment, the capsule scatter clears, is not planted. It too is skipped after its draws. The chunk manager gathers
     the segments from the world's stored entrance cells (`UVoxelChunkManager::GatherTreeClearings`) for both
     generators' injection and for the tree queries, and a chunk's generation waits for every cell whose mouth could
     clear one of its trees (`STREAMING_AND_SEAMS.md`, "Generation"), so every chunk a tree reaches decides it alike,
     whatever the order they come in. The crown is not tested: a tree rooted outside the radius can hang over an opening
     (G586: at a radius of 300 uu, 5 of 456 mouths; the default is 600), and `ClearFeather` thins no tree. A tree query
     over ground whose cells are not stored (no chunk loaded near it) knows no mouth there. A world with no entrances,
     or with a radius of 0, plants the trees it did. Tests `VoxelWorlds.Generation.Trees.MouthClearing`,
     `VoxelWorlds.Streaming.CaveEntrances.TreesOffMouths`
   - **On a world with the 3D relief** (T7a, D435) the root is the made top (`FVoxelSurfaceQuery::GetReliefBlockTop`), so
     no generated ground lies over a tree, and the water, elevation, slope, material and biome rules are asked at that top.
     `ComputeTreePositionsForChunk` alone decides, from the generator's inputs, so every chunk a tree reaches decides it
     alike at every Z level; `InjectTrees`' look at the home chunk's voxels does not run there. A tree is also refused
     where the made top is one block with air under it: the trunk takes the place of that block and would stand on nothing.
     The water is gathered as far as the relief's `WaterMargin`. A tree does not read the caves. The unchanged slope and
     elevation rules cost trees on made ground: over 2 km square of the candidate at 1800 uu 1,443 without the relief and
     1,307 with it, every one on the ground, where the plan's spike, rooting at the height, had 179 hanging. Of those 179,
     97 stand lower at the same place and 82 are refused. Tests `VoxelWorlds.Generation.Trees.Relief.*`,
     `VoxelWorlds.Streaming.Relief3D.Readers.TreesAndRelief`; `voxel.World.Trees.Census` counts them in a play. A
     world without the relief plants the trees it did
   - Filter by placement rules: material, biome, slope, elevation, water level. The material rule reads the biome field
     with the world's seed where generation uses the noise parameters' seed, so on a world whose two seeds differ it can
     judge another material than the block's (G589)
3. For each tree position, if bounding box overlaps current chunk: call `StampTree()`

**StampTree() algorithm**:
```
actualHeight = TrunkHeight + RandomVariance(seed)
actualCanopyR = CanopyRadius + RandomVariance(seed)

// Trunk: column of solid Wood voxels
for z in [0, actualHeight):
    if within chunk bounds: set MaterialID=Wood, Density=255

// Canopy: shape around top of trunk
canopyCenter = base + (0, 0, actualHeight + CanopyVerticalOffset)
for each voxel in canopy bounding box:
    if within shape AND within chunk AND current voxel is air:
        set MaterialID=Leaves, Density=255
```

**Integration**: `FVoxelTreeInjector::InjectTrees` runs on the generation worker after CPU generation
(`UVoxelChunkManager::LaunchAsyncGeneration`) or after a GPU readback (`LaunchPostReadbackProcessing`), in a cubic
heightmap world (`MeshingMode == Cubic`, not a planet) with `TreeMode != HISM` and tree templates.

**Placement filtering**: `FVoxelSurfaceQuery::QuerySurfaceConditions()` and `ComputeSlopeDegrees()` give the surface
material, biome and slope by the generators' own pipeline, so trees respect biome boundaries without the full noise
generator.

**Edit integration**: Trees are part of VoxelData, so player edits work naturally — dig through trunks, remove leaves, etc. The edit layer preserves changes across chunk reload. A standing tree can be found and felled as a whole
(`UVoxelChunkManager::FindVoxelTreeAt` / `FellVoxelTree`: the stamp recomputed from its seed; the game module's
`vox.Chop` and `vox.Trees`).

### Tree Mode Filtering

`EVoxelTreeMode` controls how trees are rendered:

| Mode | VoxelData Injection | HISM Scatter | Use Case |
|------|--------------------:|-------------:|----------|
| VoxelData | Yes (all distances) | No | Editable trees, performance cost |
| HISM | No | Yes (all distances) | Visual-only, best performance |
| Both | Yes (near) | Yes (far) | Hybrid: edit nearby, visual far |

In `HandOffChunkVoxels()`, VoxelInjection scatter definitions are filtered based on TreeMode:
- **VoxelData**: Skip all VoxelInjection defs (trees already in terrain mesh)
- **HISM**: Include VoxelInjection defs (rendered as HISM instances)
- **Both**: Skip within `VoxelTreeMaxDistance`, include beyond

### Key Files

| File | Purpose |
|------|---------|
| `VoxelCore/Public/VoxelTreeTypes.h` | FVoxelTreeTemplate, EVoxelTreeMode, ETreeCanopyShape |
| `VoxelGeneration/Public/VoxelTreeInjector.h` | Tree injection API |
| `VoxelGeneration/Private/VoxelTreeInjector.cpp` | Cross-chunk deterministic injection + placement rules |
| `VoxelScatter/Public/VoxelBillboardMeshGenerator.h` | Billboard mesh generation API |
| `VoxelScatter/Private/VoxelBillboardMeshGenerator.cpp` | Runtime cross-billboard mesh + material |

## Not Built

- **Foliage LOD**: leverage HISM's built-in LOD system
- **Procedural variation**: per-instance custom data for shader variation
- **GPU scatter placement**: rule evaluation in a compute shader, transforms written straight to the HISMs
- **Tree physics**: unsupported leaf blocks fall when the trunk is destroyed

## See Also

- [UNDERGROUND_CLASSIFICATION.md](UNDERGROUND_CLASSIFICATION.md) - Underground flag propagation and scatter surface/underground filtering
- [BIOME_SYSTEM.md](BIOME_SYSTEM.md) - Biome-scatter integration
- [CAVE_SYSTEM.md](CAVE_SYSTEM.md) - Cave generation (density subtraction, cave types)
- [EDIT_LAYER.md](EDIT_LAYER.md) - Edit system integration
- [IMPLEMENTATION_PHASES.md](../Research/Archive/IMPLEMENTATION_PHASES.md) - Phase 7 history (archived)
