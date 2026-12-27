# World Modes

> State as of 2026-11-02 (code review CR5), with the underground depth of the terrain variety plan's T5c (2026-12-16)
> and T7a (2026-12-25, block worlds; the cave entrances there 2026-12-26) and the sections dated where they are
> described. Terms: `Documentation/GLOSSARY.md`.

**Module**: VoxelGeneration
**Dependencies**: VoxelCore

## Overview

Three world modes (`EWorldMode`) shape the terrain: **InfinitePlane** (a heightmap without bounds), **IslandBowl** (a
bounded heightmap with a seabed and a far ocean past its edge) and **SphericalPlanet** (radial terrain around a
centre, up to about 1,000 km in radius). Any heightmap mode can be meshed with cubic blocks ("Block worlds"); a planet
is smooth only. Every mode shares the generation pipeline (CPU and GPU), the meshers, streaming, the far field, the
cut-over to altitude, precision far from the origin and one noise ("Mode parity"); each mode supplies its own density,
bounds and local frame through `IVoxelWorldMode`.

The review behind most of this page ran from 2026-10-12 to 10-26; its log is `WORLD_MODES_REVIEW_PLAN.md` (frozen
history). IDs in parentheses (WM-*, G*, D*, SP-*) name the work item, finding or decision there.

## IVoxelWorldMode Interface

`Source/VoxelGeneration/Public/IVoxelWorldMode.h` (abridged):

```cpp
class IVoxelWorldMode {
public:
    // Generation and the natural surface
    virtual float GetDensityAt(const FVector& WorldPos, int32 LODLevel, float NoiseValue) const = 0;
    virtual FVoxelTerrainSurfacePoint GetSurfaceOnUpLine(const FVector& WorldPos,
                                                         const FVoxelNoiseParams& NoiseParams) const = 0;
    virtual FVoxelTerrainSurfacePoint GetSurfacePoint(const FVector& WorldPos,
                                                      const FVoxelNoiseParams& NoiseParams) const; // with the normal
    virtual void  GetAltitudeBounds(float& OutMin, float& OutMax) const;   // every altitude generation can make
    virtual FFloatInterval GetSurfaceRange(const FVector2D& MinXY, const FVector2D& MaxXY,
                                           const FVoxelNoiseParams& NoiseParams) const; // a column's slab
    virtual void  SetBiomeContext(const UVoxelBiomeConfiguration* BiomeConfig); // continentalness, by value

    // Where the world ends
    virtual bool              IsInsideWorld(double X, double Y) const;  // island: R + F footprint; plane: always
    virtual FVoxelWorldBounds GetWorldBounds() const;                   // Unbounded / Circle / Rectangle / Shell, Z range
    virtual double            GetUndergroundDepth() const;              // uu under the lowest ground (D228); 0: no floor
    virtual double            GetSurfaceMinZ() const;                   // the lowest ground: MinZ without the depth
    virtual double            GetFloorZ() const;                        // GetWorldBounds().MinZ, kept by the plane and island

    // Local frame
    virtual FVector            GetUpVector(const FVector& WorldPos) const;    // +Z; radial on a planet
    virtual float              GetAltitude(const FVector& WorldPos) const;    // above SeaLevel; above the radius
    virtual FVoxelSurfaceCoord WorldToSurface(const FVector& WorldPos) const; // (0, X, Y); cube face + UV
    virtual FVector            SurfaceToWorld(const FVoxelSurfaceCoord& Coord, float Altitude) const;

    // Coordinates, vertical limits, type, materials: WorldToChunkCoord, ChunkCoordToWorld, GetMinZ/GetMaxZ,
    // GetWorldModeType, IsHeightmapBased, GetMaterialAtDepth
};
```

`GetSurfaceOnUpLine` is the natural surface (no conditioning zones, caves or edits) on the local up-line through a
point, one sample; it is the one surface primitive every mode implements (code review CR2). The bounds and frame
functions have defaults for an unbounded heightmap world with its datum at Z 0, so a world mode outside VoxelWorlds (a
test mock) keeps working; the three built-in modes override them.

**One builder per mode.** `FVoxelWorldModeFactory` (`VoxelGeneration/Public/VoxelWorldModeFactory.h`) is the only place
world-mode params are built from a `UVoxelWorldConfiguration`: `MakeIslandParams`, `MakePlanetParams`,
`MakeTerrainParams`, `Create` (a world mode with its biome context) and `FillGenerationRequest`. Generation (CPU and
GPU), the chunk manager, the LOD strategy, the map, the editor field viewer and POI placement all use it (WM-A1).
`MakeFingerprint` and `GenerationVersion` describe the world for saves (`DATA_STRUCTURES.md`, "Version fingerprints").

**The surface ladder.** Game code asks the chunk manager: `GetGeneratedSurfacePoint` (the generated surface, the
conditioning lines and zones applied, block tops on a block world), `QueryEditMergedSurfacePoint` (the loaded voxels with edits) and
`QuerySurfacePoint` with an `EVoxelSurfaceLayer` (`Natural`, `Generated`, `EditMerged`) for any rung; all work along
local up in every mode. `FVoxelSurfaceQuery` answers the same without a chunk manager (`SampleSurfacePoint`, the
conditions at the surface).

**The conditioning at a place.** What turns the natural surface into the generated one travels as one value,
`FVoxelConditioning` (`VoxelGeneration/Public/VoxelTerrainConditioning.h`): the conditioning lines there (`Lines`,
shared references, in id order) and the conditioning zones there (`Zones`, in the order they are applied). A generation
request carries it (`FVoxelNoiseGenerationRequest::Conditioning`), and every reader of the generated surface takes it
and asks it for the height on a heightmap world (`ApplyToHeight`) or the altitude on a planet (`ApplyToAltitude`); none
takes a list of zones, so a new shape adds no parameter anywhere. Both apply the lines first, then the zones, so a POI's
pad wins where a road arrives at it. The chunk manager fills it: `GatherConditioning` for an XY region or a world box,
`GatherConditioningOnSphere` for a cap, from its sources (`FVoxelConditioningSources`: the zones added with
`AddConditioningZone`, the lines added with `AddConditioningLine` and the game's `IVoxelTerrainConditioner`); a gather
ends with the lines in id order, each once (`SortLines`). Each gather states what it is for
(`EVoxelConditioningGather`): `Complete` for a chunk's generation request, a point query, a chunk's scatter and the PCG
sampler, which must agree with the generated voxels and so take every line (a conditioner may compute one then and
there); `Ready` for the far field and the map, whose regions are too wide to wait for a line, and which draw again
when the conditioning changes (`OnTerrainConditioningChanged`). Zones are always complete. A conditioner supplies zones
through `GatherConditioning` and `GatherConditioningOnSphere` and lines through `GatherConditioningLines` and
`GatherConditioningLinesOnSphere`, which default to none. A conditioner that works a line out after a `Ready` gather
calls `NotifyTerrainConditioningChanged` with the line's region (`NotifyTerrainConditioningChangedOnSphere` with a cap):
the far field rebuilds the patches there that take conditioning (`FVoxelFarField::InvalidateRegion`) and
`OnTerrainConditioningChanged` fires, with `OnTerrainConditioningChangedIn` beside it, which says where
(`FVoxelConditioningRegion`: a box on a heightmap world, a cap on a planet, or everywhere when a conditioner is set or
cleared). The map binds the second and makes stale only the tiles the region reaches (`MAP_SYSTEM.md`): a
conditioner's lines arrive one by one (the game's roads, worked out by a worker after the far field asked for them),
and each made every tile stale while the map heard only that something had changed (found by the terrain lines plan's
R1: 107 whole-map redraws in the first seconds of `VoxelDemo`). Adding a zone or a line does the same for its own
region. Chunks generated before keep their terrain: lines and zones are added before streaming starts. Test
`VoxelWorlds.Streaming.Conditioning.ChangedRegion`.

The set also answers for the surface under its lines ("The surface under a line" below): `GetBandAt` and
`GetBandOnSphere` (the band's material and depth there), `GetMinCaveDepthAt` and `GetMinCaveDepthOnSphere`,
`IsClearedAt` and `IsClearedOnSphere`, each a count test on a set with no line. And it carries one value of the reader
that gathered it, `LeastHalfWidth`: a reader that samples the surface every S units (a far-field patch, a map tile above
level 0) sets it to 0.71 S (`FVoxelConditioningLine::CoarseHalfWidthPerSpacing`) and gathers over its region grown by as
much, and `ApplyToHeight`, `ApplyToAltitude` and the band then take every line as at least that wide. A generation
request, and every reader that must agree with the voxels, leaves it 0.

**Conditioning lines.** A conditioning line (`FVoxelConditioningLine`, `VoxelGeneration/Public/VoxelConditioningLine.h`;
`Documentation/TERRAIN_LINES_PLAN.md` at the project root, section 4.1 and phase L2) is a polyline that levels, lowers
or raises the generated terrain along it: the second conditioning shape beside the zone's disc, in every world mode. A
vertex has a position (world X and Y on a heightmap world, a direction from the centre on a planet), a target height (a
world Z, or an altitude over the datum) and a half width; the line has a falloff width, a strength, a blend, an id and
its bounds. It is made once from those values (`FVoxelConditioningLine::Make` from `FVoxelConditioningLineParams`) and
is immutable and shared from then on.

- **At a point** the nearest segment alone answers: the target and the half width are interpolated between its two
  vertices at the nearest place on it, and the weight is the zone's profile over the distance (the strength inside the
  half width, a smoothstep to zero across the falloff). One blend per line, never one per segment:
  `Level` (toward the target), `LowerOnly` (toward the lower of the target and the ground: a cutting, a river bed) or
  `RaiseOnly` (toward the higher: an embankment). Lines blend in id order (`FVoxelConditioningLineParams::Id`), then
  the zones. A strength of 0 leaves the height alone.
- **On a planet** a segment is the chord between its two vertices' points on the datum sphere, and the distance is
  the arc under the chord from the point to the segment (2 R asin(chord / 2R), as a planet zone's). A segment a few
  voxels long sags a hundredth of a unit under the sphere; `GetWarnings` names one that sags a tenth of a voxel.
- **Bounds.** A line's reach is its largest half width plus its falloff (or its clear half width where that is
  wider; `GetHeightReach` is the first alone), and every bounds test grows by it. The
  segments are grouped in blocks of 16 with their own bounds (a box on a heightmap world, a ball of chords on a
  planet), so a point far from a long line costs a test per block, and a gather (`MeetsRegion`, `MeetsCap`) takes a
  line only where a block of it comes within reach.
- **A chunk's segment list.** Generation does not read the line: one function, `FVoxelChunkLineSegments::Build`
  (`VoxelChunkLineSegments.h`), turns the lines on a chunk's request into the chunk's segment list: the segments
  whose box, grown by the line's reach, meets the chunk, in the chunk's frame (relative to the chunk's origin corner
  on a heightmap world, to the point of the chunk anchor on the datum sphere on a planet), in floats, the lines in
  order and each line's segments in order along it. The CPU generators evaluate that list and the GPU uploads the
  same floats (`GPU_PIPELINE.md`), so both read the same numbers. The heightmap generator evaluates it once per XY
  column before its voxel loop (`EvaluateColumns`); the planet generator has no columns and tests the list's bounds
  per voxel first. A chunk no line reaches pays one count test. A world with no line generates byte for byte what it
  did, so `GenerationVersion` and `PlanetGenerationVersion` did not move.
- **The readers** (the surface query, the planet world mode's conditioned functions, the far field's samples, the
  map's altitude, scatter's generated height, the PCG sampler, the chunk manager's own surface functions) evaluate
  the line itself, in double, through `ApplyToHeight` and `ApplyToAltitude`. The two evaluations agree: the nearest
  segment of a point the line reaches is always in the chunk's list, since the list takes every segment within the
  line's reach of the chunk.
- **The limits** a line must respect are checked where it is made and logged as warnings, not enforced
  (`FVoxelConditioningLine::GetWarnings`; `AddConditioningLine` logs them): the target within the cut and fill cap
  of the natural surface (half a chunk, a third of the 1.5 chunks the LOD strategy's surface slab allows
  conditioning; the slab does not look at lines); a levelled core and a falloff of two voxels or more each; the bend
  bound; no part of the line within twice its reach of another part of it, neighbouring segments aside; on a block
  world a target no steeper than one block a column. The bend bound: the nearest segment changes across the bisector
  on the inside of a bend, and with it the target, by 2 x grade x d x tan(turn / 2) at a distance d from the line, so
  at each vertex that step times the weight, at its peak, stays under a tenth of a voxel, and the turn stays small
  enough for the bisectors of neighbouring vertices to meet outside the reach. For a line 6 voxels wide with a
  falloff of 4 and a vertex every 2 voxels that is 16 degrees a vertex up to a grade of 10 % and 6.7 at 25 %.
- **Block worlds** generate from the same height, so a line needs nothing of its own there: the block tops along a
  levelled line are the target's block tops.
- **From a polyline to a line** (`FVoxelConditioningLineShape`, `VoxelGeneration/Public/VoxelConditioningLineShape.h`;
  the plan's R1 and D134). Static functions on plain positions and heights, with nothing of who makes the line, for
  a caller that has a drawn or routed polyline and wants a line within the bend bound. `RoundCorners` samples the
  polyline evenly and, while a vertex turns by more than a bound (`GetMaxTurnForReach`: the bisectors meet outside
  the reach; `GetMaxTurnForGrade`: the step at a grade), spreads the corners along the line (`SpreadCorners`: each
  point the mean of the points within a distance each way, twice over), wider each try. It averages the whole line,
  keeps the two ends, moves no point further than twice the distance it spread over, and reports the worst turn
  left, whether that is within the bound, and the farthest move; a line that comes back on itself is reported as
  outside the bound. `FitCornerArcs` (G225) rounds only the corners, each with an arc of a radius (`GetCornerRadius`:
  the one whose vertices turn by the margin times a bound), which turns evenly where an average turns most at a
  corner's middle: a corner (a run of vertices that turn the same way by more than the arc does) is widened a vertex
  at a time until the arc tangent to the line before it and the line after it fits between them, its tangent points
  at the radius times tan(turn / 2) from where the two lines meet; a corner too near an end keeps the end and lets its
  direction go (the arc through the end, tangent to the other side's line, or through both ends of a short line). It
  hands back each vertex's place along the polyline given, the corners rounded and left (over 160 degrees, two that
  come within an arc of each other, a short line whose ends are over two radii apart) and the farthest move, both
  ways. `MakeProfile` makes a levelled line's targets: the ground averaged along the line (the window
  narrowing toward the ends), held from the start to a grade and, at each vertex that turns, to the grade the bend
  bound leaves there (`GetMaxGradeForTurn`, with a margin of a tenth), the start at a given height or the ground's, the end at a given height or where the grades bring it.
  A line made from those targets steps by less than a tenth of a voxel across every bisector whatever its turns: a
  tight bend on a slope is levelled, with more cut and fill, which the caller judges against its cap. The roads
  between POIs are made with it (VoxelWorldPOI's `FPOIRoads`: `RoundCorners`, whose corners are 45 and 90 degrees),
  and so is a hand-placed line whose spline breaks the bend bound (`FitCornerArcs`; "The hand-placed line", below;
  the plan's L5). `MakeRiverProfile` is its lower-only twin for a river
  (the hydrology plan's H4; `WATER_SYSTEM.md`, "The river and the lake placed by hand"): a surface that is only ever
  lowered (never rising downstream, a margin under both banks, a tuck under the water it meets), a bed a depth under
  it that starts from nothing at a head, and the bed deepened, by up to the depth again, where its grade at a vertex
  that turns is over what the bend bound leaves there.
- **Roads between POIs** are VoxelWorldPOI's, in every world mode (the plan's R1 and R2; `POI_SYSTEM.md` section
  5.1): heightmap lines on the plane, the island and block worlds, radial lines on a planet, gathered through
  `IVoxelTerrainConditioner::GatherConditioningLines` and `GatherConditioningLinesOnSphere`.

**The hand-placed line** (the plan's section 4.5 and phases L4 and L5; the how-to is `Guides/TERRAIN_LINES.md`). A
hand-placed river's bed is such a line, sampled from its spline by the same function
(`UVoxelTerrainLineComponent::BuildLineParamsFromSpline`, which takes any spline and a line's values:
`FVoxelTerrainLineSettings`), with the river's own profile for its targets (`UVoxelRiverComponent`).
`UVoxelTerrainLineComponent` (`VoxelStreaming/Public/VoxelTerrainLineComponent.h`) turns a `USplineComponent` on its
actor into a conditioning line of the level's voxel world; `AVoxelTerrainLineActor` ("Voxel Terrain Line" in the Place
Actors panel) is a spline with the component, to drop into a level. When the world starts the component samples the
spline to a polyline and adds it to the chunk manager (`AddConditioningLine`):

- **The vertices:** one every `VertexSpacingVoxels` voxels (2) along the spline's length, the last on its end. On a
  heightmap world a vertex is the sampled point's world X and Y; on a planet it is the point's direction from the
  planet centre, so the spline may hang at any height over the ground.
- **The targets,** by `HeightMode`. `FollowTerrain` (the default: nothing draws the voxel terrain in the editor) takes
  the natural terrain along the line (`IVoxelWorldMode::GetSurfaceOnUpLine`, a planet's `GetTerrainAltitude`),
  averages it over `SmoothingDistance` each way along the line, holds it to `MaxGrade` from both ends, and adds
  `TerrainOffset`; the average reaches as far back as forward, so it narrows toward each end and the line meets the
  ground there (an average of what lies ahead alone starts a road on a rise with a mound). `SplineHeight` takes the
  spline's own height: its world Z, or its altitude over the datum on a planet.
- **The half width** is `HalfWidth` times the spline's scale Y at the vertex (1 by default), so a line widens where a
  spline point is scaled up. The falloff, the strength, the blend and the surface (`FVoxelConditioningLineSurface`:
  the band, the cave depth, the clear width) are the line's own, as `FVoxelConditioningLineParams` has them. A line
  that only paints is a strength of 0 with a band.
- **The id** is `Order` in its high half and a hash of the actor's and the component's names in its low half
  (`GetLineId`): stable for the same level, the same on every machine (a PIE world's package is renamed, its actors
  are not; a client's copy of a level actor carries the server's name), and where lines meet the higher order is
  applied later and wins on its core. Lines of order 0 have ids from 0 to 2^32 - 1.
- **The bends** (D134, the plan's L5; the corners' arcs G225). A hand-drawn spline breaks the bend bound easily: a tight curve on a grade, or
  a corner. The line above is judged first as sampled, by the bound's two checks as one number
  (`FVoxelTerrainLineBends::DrawnBendRatio`: the worst vertex's turn over the turn the bound allows there; the
  arithmetic of `FVoxelConditioningLine::GetWarnings` on the same vertices). At 1 or under, the sampled line is the
  line, vertex for vertex, and nothing below runs. Over 1 the component makes the line again with
  `FVoxelConditioningLineShape`:
  - **The corners.** The sampled points (world X and Y; on a planet the points on the datum sphere, before they become
    directions again) are rounded with `FitCornerArcs` to the radius the reach asks for (`GetCornerRadius` of the
    reach's bound: the reach over 0.9, a little more) and sampled evenly; the two ends stay. A corner moves by the
    radius times (1 / cos(turn / 2) - 1), and the rest of the line stays on the spline (a 6-voxel road, reach 525 uu,
    radius 587: a 60 degree corner moves 91 uu, a right angle 243, 120 degrees 587, about a reach, 150 degrees
    1,682). A line that follows the terrain is then within the bound. At the spline's height a try still outside the
    bound (its grade asks for a wider radius) takes one wider by as much as it was outside, up to three times the
    reach's radius. A line the arcs cannot bring within the bound (a hairpin of over 160 degrees, two corners closer
    than an arc each needs, a corner at the spline's height on a steep grade) takes the try that came nearest it (the
    sampled points, when no arc helped) and keeps the warning. A try is judged as a line: following the terrain by
    its turns alone (its profile comes after), at the spline's height with the spline's heights on it. Before G225
    the corners were spread with `SpreadCorners` (the mean of the points around each, twice over), whose window a
    corner needs grows fast with its turn: within twice the reach it rounded a corner of up to about 100 degrees, and
    a corner near an end got a kink.
  - **Along the spline.** `FitCornerArcs` hands back each vertex's place along the sampled points (an arc's vertices
    spread evenly between its two tangent points' places), which is its place along the spline: there it reads its
    half width (the scale Y) and, at the spline's height, its target. The rounded line is shorter through a corner
    than the spline, so it climbs the same rise there on a steeper grade (a 60 degree corner on 15 %: 17.3 % at its
    middle), which is why a corner at the spline's height takes a wider radius than one that follows the terrain.
  - **The profile,** following the terrain: `MakeProfile` on the rounded vertices with the natural ground under them,
    the component's `SmoothingDistance` and `MaxGrade` and the widest half width. It is the profile above with the
    grade held, at each vertex that turns, to what the bend bound leaves there, so the target steps by less than a
    tenth of a voxel across every bisector whatever turn is left. A line whose turns are within the bound as sampled
    and that only stepped on its grade keeps its vertices and gets this profile alone.
  - **What is said.** `GetLineBends` has the numbers (`FVoxelTerrainLineBends`: the ratio as sampled and as made, the
    corners' radius, the farthest the line runs from the spline or the spline from it, measured against the spline
    read every eighth of a step around each vertex's place: a rounded corner's move, whether the profile was made
    again), and the first sentence of `GetLineWarnings` says them: "the spline breaks the bend bound (its sharpest
    bend turns 14.3 times what the bound allows there): the line's corners are rounded to arcs of 587 uu radius, so the
    line runs up to 592 uu from its spline, and its profile is flatter through the bends".
- **The limits** are checked on the line as made when it is registered (`UVoxelChunkManager::GetConditioningLineWarnings`)
  and logged as warnings with the actor's name; the component keeps them after the sentence about its bends
  (`GetLineWarnings`) and adds the line whatever they say. A bend the rounding could not bring within the bound is
  named there.
- **Multiplayer.** The actor is in the level on every machine and is not replicated: the server and each client sample
  the same spline in the same world, round the same corners and generate the same terrain. A line spawned at runtime is not supported: it is
  added, with the chunk manager's warning, and the chunks generated before it keep their terrain.
- There is no editor preview: the terrain shows the line in PIE.

**Registering conditioning: before the first generation request.** A chunk whose generation request is built before a
conditioning source is registered generates without it, and nothing generates it again (it keeps the natural terrain
until it unloads and loads; the surface queries, the map and the far field meanwhile read the conditioned surface). So
every source registers before the chunk manager's first tick. The chunk manager announces the moment:
`UVoxelChunkManager::OnInitialized`, a static delegate fired at the end of every manager's `Initialize` with the
manager, before it has built a request. A source binds to it and checks the manager's world against its own:
`UVoxelTerrainLineComponent` does (or registers at its own `BeginPlay` when the voxel world started first: every level
actor begins play before the world's first tick), and the game's POI conditioner does (`POI_SYSTEM.md`). Until
2026-11-13 the POI conditioner registered on its subsystem's first tick, after the chunk manager's: 8 requests were
built first in every start (G187). The chunk manager counts the requests it builds (`GetNumGenerationRequestsBuilt`)
and a source registered after the first (`AddTerrainConditioner`, `AddConditioningLine`, `AddConditioningZone`) is
warned about in the log and counted (`GetNumLateConditioningSources`); `voxel.World.Stats`' conditioning line ends
"every source registered before the first generation request" or names the late ones. `Scripts/qa/startup_order.py`
at the project root starts a map in PIE, or with a dedicated server and a client, and reports those lines.

**The surface under a line** (the plan's section 4.3 and phase L3). A line carries what the ground is along it,
`FVoxelConditioningLineSurface` (`FVoxelConditioningLineParams::Surface`): a band of material, a minimum depth for
caves and a width kept clear. Each part is off at its default, and a line of strength 0 has a surface and no height
(a trail: it paints and clears).

- **The band:** a material id (`BandMaterialID`, -1 for none), a half width (`BandHalfWidth`: the band reaches to the
  lesser of it and the core's half width at the place; 0 is the core's width) and a depth in voxels (`BandDepth`, 4).
  Generation writes the band's material on every voxel of a band column down to that depth under the generated
  surface, and in the air over it, after the height rules and before the cave-wall override and the ores, in the
  biome pipeline and in the two pipelines without one. Where the bands of two lines overlap the later line's (the
  higher id's) is written. The depth is four voxels because Dual Contouring at stride 4 reads a quad's material from
  the solid voxel on its lattice, up to three voxels under the surface; `GetWarnings` names a band under four voxels
  deep or under two voxels wide.
- **Caves:** `MinCaveDepth` (voxels). No cave opens above that depth on the line's core, and across the falloff the
  depth eases back by the weight's profile to the caves' own. It is applied where the cave configuration's
  `UnderwaterMinDepth` is (`FVoxelCPUNoiseGenerator::CalculateCaveDensity`'s `MinDepthUnderLines`, the shader's
  `GpuCaveCarve`): each layer's minimum depth is at least it, so it never makes a cave shallower
  (`CAVE_SYSTEM.md`).
- **Cleared ground:** `ClearHalfWidth` (world units; it may exceed the core, a verge, and the reach then holds it).
  Inside it no scatter is placed (a chunk's extraction drops its surface points on the ground there,
  `SCATTER_SYSTEM.md`), the PCG surface sampler emits no point, and no voxel tree is planted
  (`FVoxelTreeInjector::ComputeTreePositionsForChunk`, which also stands a tree beside a line on the ground the line
  leaves). The test is against the line (`IsClearedAt`), not an exclusion volume or a claim.
- **In generation** the surface travels in the chunk's segment list: two more float4s a segment (five in all:
  `[line index, blend, band material or -1, band depth] [band half width, minimum cave depth, 0, 0]`), and the walk
  that finds a line's nearest segment hands on, with the blend, whether the point is on the band and the cave depth
  times the profile (`FVoxelChunkLineSample`, `FVoxelChunkLineSurface`; the heightmap generator keeps a column's
  surface with its blends, `FVoxelChunkLineColumns::Surfaces`). The GPU walks the same floats
  (`GpuApplyConditioningLines`, `ConditioningLineSurface`).
- **The analytic readers** name the band where generation writes it: `FVoxelSurfaceQuery::QuerySurfaceConditions`,
  `QuerySurfaceMaterialMix`, their planet twins and `QueryMapSurfaceMaterial` take the conditioning and return the
  band's material after the height rules (a mix on a band is the band's material alone), with or without a valid biome
  snapshot; `GenerateVoxelAt` keeps caves under the lines' depth. So the voxels, the map (`MAP_SYSTEM.md`), the far
  field (`LOD_SYSTEM.md`), the PCG points and `QuerySurfacePoint`'s generated rung agree on where the band is.
- **Readers that sample coarsely** take a line as at least 0.71 of their spacing wide (`LeastHalfWidth`, above), for
  the height and for the band: a band narrower than the spacing would fall between the samples and draw as dashes. The
  voxels cannot do this, which is why the band's width matters: a band W voxels wide is sampled by a lattice of
  spacing s, whatever its direction, when W is at least 1.42 s. On both smooth meshers a band 6 voxels wide is
  unbroken at strides 1, 2 and 4 (one to two cells wide at stride 4), and a band 3 voxels wide is whole at stride 1,
  unbroken at stride 2 and breaks at stride 4 into dashes, or is not drawn where it runs along the lattice between
  its rows (the shots: `Documentation/TerrainLines/L3/` at the project root, `bands_*`).
- **Readers that cover a large area take no lines:** a far-field patch wider than `ZoneGatherMax`, a map tile above
  the level whose tile is `FVoxelConditioningLine::GatherLimitChunks` (64) chunks wide (level 6), and the PCG sampler
  over bounds wider than that asks only for the lines at hand (`Ready`).

In the heightmap modes `QueryEditMergedSurfacePoint` reads the edit-merged voxels on the voxel grid: voxel g holds the
density at `WorldOrigin + g * VoxelSize`, where the generator samples it and the meshers place it. The query takes the
four grid columns around (X, Y), one chunk under the generated estimate to one above, finds each column's top crossing
(`FVoxelSurfaceQuery::ExtractSurfaceFromColumn`) and blends them bilinearly; the nearest column names the material and
the biome, and the normal is the blend's slope (the density gradient where a column has no surface in its window). The
height is then on the mesh and the collision: on a hilly plane of 75 uu voxels 3.4 uu off on average and 26 at worst,
the slope 3 to 5 degrees off the collision triangle's (G165, 2026-11-09: one column read from an off-grid Z and (X, Y) had
put it 42 uu above on average and up to 266 on a steep slope; `VoxelWorlds.Streaming.SurfaceQuery.MatchesCollision`). The
nearest column is read over the whole window and the other three over a few voxels about its crossing (the whole window
when their top crossing is not there): about 3.2 us a query, a cold path search on `VoxelDemo` 3.2 ms against 2.7 before. A block world's query is the block tops instead
(`QueryEditMergedBlockSurface`), a planet's a digital line along local up.

**Reaching it from game code and Blueprint.** The chunk manager (a component of the world actor) exposes the configured
mode's bounds and frame as `BlueprintPure` functions in the `Voxel|World` category: `IsInsideWorld`, `GetWorldBounds`,
`GetUpVectorAt`, `GetAltitudeAt`, `WorldToSurface`, `SurfaceToWorld`, `GetSurfacePointAt`, `IsBlockSurface`,
`SnapToBlockTop`, `GetSpawnPosition` and `GetWorldFingerprint`. VoxelWorlds does not depend on the game plugins; they
call these through `AVoxelWorldActor::GetChunkManager()`.

---

## Mode 1: Infinite Plane (Default)

A heightmap extending without bounds in X and Y.

### Configuration (UVoxelWorldConfiguration)
```cpp
EWorldMode WorldMode = EWorldMode::InfinitePlane;
float SeaLevel = 0.0f;           // datum of the height
float HeightScale = 5000.0f;     // noise amplitude
float BaseHeight = 0.0f;         // additional offset
```

### Implementation (FInfinitePlaneWorldMode)

The terrain noise at (X, Y, 0) gives the height, `SeaLevel + BaseHeight + Noise * HeightScale`
(`NoiseToTerrainHeight`, unclamped, as the GPU's `WorldModeSDF.ush`), with continentalness's offset and scale
multiplier when the biome configuration enables it (`ComputeEffectiveTerrainParams`, `BIOME_SYSTEM.md`) and the erosion
field's terms and the shape curve where it turns them on ("Relief per region" below; the one function is
`SampleTerrainColumn`), then the conditioning lines and zones. The density is the signed distance to that height:

```cpp
float FInfinitePlaneWorldMode::GetDensityAt(const FVector& WorldPos, int32 LODLevel, float NoiseValue) const
{
    const float TerrainHeight = NoiseToTerrainHeight(NoiseValue, TerrainParams);
    return CalculateSignedDistance(WorldPos.Z, TerrainHeight);   // positive below the surface
}
```

The generators make a voxel's density from that distance over one voxel (`SignedDistanceToDensity`). On a world whose
terrain shape has the steep-face density on ("Terrain shape" below) they divide it first, within 8.07 voxels of the
surface, by the column's slope divisor, so the ramp runs across a steep face rather than straight up; in each column
the surface does not move.

### Streaming window and LOD

- **Vertical window from the terrain** (D8): every chunk column streams its own surface slab (the world mode's
  `GetSurfaceRange` over the footprint ± 1.5 chunks, up to the water plane) at every distance, plus the viewer's layer
  ± 2 in the columns near the viewer; all clipped to the world's bounds (the terrain's height bounds, lowered by the
  underground depth, below) plus one chunk. In the viewer's column and the eight about it, where a column has a gap
  between the viewer's near layers and the bottom of its slab (the viewer under it), the Load window also takes the
  layers of that gap; a viewer whose nine columns have no gap has the window it had before. The viewer's altitude never removes the ground, and a
  climbing viewer loads no air above the bounds.
- **Horizon** (load at the view distance, unload at 1.2x) is measured horizontally; **LOD distance** in 3D.
- **The far field**: past the window the generated surface is drawn to `voxel.World.FarFieldDistance` (2,000,000 uu),
  a quadtree of patches per root tile of `voxel.World.FarFieldRootChunks` chunks on the chunk grid (0 = automatic), the
  sea at `WaterLevel` in it; band patches (one chunk column) are hidden where the window's chunks are drawn, so there is
  no gap and no overlap at the window's edge (WM-MP1, D36).
- **The voxel cut-over**: above `VoxelCutoverAltitude` (0 = three view distances) over the ground or the sea under the
  streaming viewer the window unloads and the far field alone draws; it streams back under 0.85 of it, ahead of a
  descending camera (the descent prefetch). Only while a far field is on: with `voxel.World.FarField 0` the window
  keeps its ground disk at any altitude (D38, kept by D41).

Details: `LOD_SYSTEM.md`, "The Vertical Window", "The Far Field" and "Orbit and Back".

---

## Mode 2: Island/Bowl

A bounded heightmap: an island in the sea, with a falloff at the edge, a seabed past it and a far ocean to the horizon.
Every game system stays inside it, a hard boundary stops the player at its edge, and it streams like the plane.

### Configuration (UVoxelWorldConfiguration)
```cpp
EWorldMode WorldMode = EWorldMode::IslandBowl;

int32 IslandShape = 0;               // 0 = Circular, 1 = Rectangle
float IslandRadius = 50000.0f;       // radius (circular) or SizeX (rectangle)
float IslandSizeY = 50000.0f;        // SizeY (rectangle only)
float IslandFalloffWidth = 10000.0f; // width of the falloff (F)
int32 IslandFalloffType = 1;         // 0 = Linear, 1 = Smooth, 2 = Squared, 3 = Exponential
float IslandCenterX = 0.0f;          // offset from WorldOrigin (below)
float IslandCenterY = 0.0f;
float IslandEdgeHeight = -1000.0f;   // terrain height the falloff reaches at R + F
float IslandSeabedDepth = 6000.0f;   // past the edge the seabed slopes this far below EdgeHeight...
float IslandSeabedSlopeWidth = 20000.0f; // ...over this distance (0 = a step), then stays flat
bool  bIslandFarOcean = true;        // draw the sea and the seabed past what is streamed
float IslandFarOceanDistance = 2000000.0f; // how far past the edge the far ocean reaches
bool  bWorldBoundary = true;         // invisible walls at R + F
```

**Island centre.** `IslandCenterX/Y` is an offset from `WorldOrigin`. `FVoxelWorldModeFactory::MakeIslandParams`
resolves it once to the absolute centre `WorldOrigin + offset`, and every consumer (generation on the CPU and the GPU,
the analytic height, the LOD cull, the map, the field viewer, the bounds query) uses that (WM-A1).

**Bounds.** `GetWorldBounds()` is a circle of radius `R + F` (or a rectangle of half sizes `R + F` by `SizeY + F`)
around the centre, and `IsInsideWorld(X, Y)` is the same footprint test generation uses (`IsWithinIslandBounds`).
`FVoxelWorldBounds` answers the footprint geometry its consumers need: `GetDistanceToEdgeXY`, `ContainsCircleXY` (a POI
site with its falloff ring), `IntersectsBox2D` (a map tile, a chunk column), `ClampXY` (a spawn search start, the world
map's pan) and `GetOutwardNormalXY` (the push-back). POI placement and markers, map exploration and the world map, the
PCG surface sampler, surface navigation, the spawn search and the boundary all use them, so nothing is placed, explored,
marked or navigated past the coast (WM-I1 to WM-I5).

### Shapes and falloff

```cpp
enum class EIslandShape : uint8 { Circular = 0, Rectangle = 1 };
enum class EIslandFalloffType : uint8 { Linear = 0, Smooth = 1, Squared = 2, Exponential = 3 };
```

The falloff parameter t runs from 0 at `IslandRadius` to 1 at the edge (`R + F`): for a circle the radial distance,
for a rectangle the larger of the two axis excesses (`CalculateFalloffFactorForPoint`). Every curve runs from 1 to
exactly 0, so the terrain meets `EdgeHeight` at the edge: Linear `1 - t`, Smooth `(1-t)^2 (3 - 2(1-t))`, Squared
`(1-t)^2`, Exponential `(e^-3t - e^-3) / (1 - e^-3)` (`ApplyFalloffCurve`). The island's height is the
continentalness-modulated heightmap height faded toward `EdgeHeight` by that factor (`ComposeTerrainHeight`,
`ApplyFalloffToHeight`), on the CPU, in the analytic query and on the GPU (`ApplyIslandFalloffToHeight`,
`IslandFalloff.ush`), pinned by `Generation.GPUvsCPUIslandBowlParity`.

### Beyond the edge

**The seabed.** Past `R + F` generation writes the seabed: from `EdgeHeight` at the edge it slopes down by
`IslandSeabedDepth` over `IslandSeabedSlopeWidth` (a smoothstep, `FIslandBowlWorldMode::GetSeabedHeight`), then stays
flat; distance past the edge is measured as the falloff measures it (`GetDistancePastEdge`). The CPU, the GPU
(`IslandSeabedHeight`) and the analytic height share it, and the height bounds reach its floor (WM-E1). The seabed is
left out of the save fingerprint: it shapes only terrain past `R + F`, where a save holds nothing.

**What streams.** Only chunk columns that touch the footprint (`FVoxelWorldBounds::IntersectsBox2D`), with the same
window as the plane: each column's surface slab at every distance, the viewer's layer ± 2 near it, the horizon
measured horizontally and LOD distance in 3D (WM-S1, WM-S2).

**What draws past the window.** The far field draws the island's land and inland water out to its bounds box, whose
corners past the circle hold the far field's sea (D37). Past the box the chunk manager draws the far ocean
(`FVoxelFarOcean`, `UVoxelChunkManager::RebuildFarOcean`) on its own procedural mesh component: the open sea in widening
rings out to `IslandFarOceanDistance` past the edge (`WaterMeshMaterial`; its underside shown only while the viewer is
under the water plane) and a static seabed half a voxel under the seabed profile, with the material generation gives
just past the edge. `voxel.World.FarOcean 0` hides it; `voxel.World.FarOceanStats` logs it. The water needs
`bEnableWaterLevel` and `WaterMeshMaterial`; `GetSettingsWarnings` flags an `IslandEdgeHeight` at or above the water.
`voxel.World.FarField 0` is a development switch: with it an island draws nothing inside its box past the window.

**The boundary.**

- **Hard boundary at R + F.** The chunk manager builds invisible collision walls on the bounds (`FVoxelWorldBoundary`,
  `UVoxelChunkManager::RebuildWorldBoundary`): an inscribed polygon for a circle, its chords within 50 uu of the circle,
  four walls for a rectangle; 5 m thick, from a chunk under the lowest terrain to 50,000 uu over the highest. The
  walls read the surface's bound (`UVoxelChunkManager::GetBoundaryWallBounds`, `GetSurfaceMinZ`), so an underground
  depth does not lower them, and a cave under them can run out of the island (G399). They block
  pawns, NPCs and physics bodies, and let sight, interaction and camera traces through. `bWorldBoundary` builds them;
  `voxel.World.Boundary 0` turns their collision off at runtime. Unbounded worlds and planets have none.
- **Soft push-back before it** (VoxelCharacterPlugin). Within `UVCMovementComponent::WorldEdgePushBackDistance`
  (4,000 uu) of the edge a current caps the pawn's outward speed, down to drifting back at `WorldEdgePushBackSpeed`
  (250 uu/s) at the edge; the HUD says why. Debug flight is exempt.
- **Recovery (every world mode).** A player that falls out of the world (KillZ, or `AVCCharacterBase::OutOfWorldDepth`,
  20,000 uu, under the world's bound, `GetWorldBounds().MinZ`: under its floor where it has an underground depth) goes back to the last ground it stood on and dies there through the
  combat pipeline, so the usual respawn follows. A terrain wait that times out with nothing under the pawn moves it to
  the respawn point.

`vox.Edge` reports and tests the edge. Streaming on island M stays within a plane control's frame, manager and memory
figures on chord, perimeter and coast routes; a fully explored 10 km island keeps its map images under the map's 80 MB
budget (`MAP_SYSTEM.md`). History: `WORLD_MODES_REVIEW_PLAN.md` §13-§14.

---

## Mode 3: Spherical Planet

Radial terrain on a sphere, on the same Cartesian chunk grid as the other modes, centred on `WorldOrigin`. A planet is
generated on the GPU or the CPU (the same voxels), walkable with gravity toward its centre, carries every game system
(scatter, PCG, map, navigation, NPCs, POIs, dungeons, campsites, saves, the clock) in its local frame, is precise up to
a radius of about 1,000 km, and can be left for orbit and landed on again. Test content in the parent project:
`/Game/PluginTesting/Demo` (`PlanetTest`) and `/Game/PluginTesting/Tests/Review/` (`Review_Planet`, `Review_Planet_M` 50 km,
`Review_Planet_L` 1,000 km).

### Configuration (UVoxelWorldConfiguration)
```cpp
EWorldMode WorldMode = EWorldMode::SphericalPlanet;
float WorldRadius = 100000.0f;           // the datum radius R
float PlanetMaxTerrainHeight = 5000.0f;  // shell above R: must cover the highest surface
float PlanetMaxTerrainDepth = 2000.0f;   // shell below R: must cover the deepest surface
float PlanetHeightScale = 5000.0f;       // peak-to-trough amplitude (before continentalness)
float BaseHeight = 0.0f;                 // radial offset of the whole surface
int32 PlanetSpawnLocation = 2;           // 0 = +X, 1 = +Y, 2 = +Z (north pole), 3 = -Z
float PlanetSpawnAltitude = 500.0f;      // spawn height above the surface
float PlanetOrbitCeiling = 0.0f;         // the out-of-world bound above R (0 = 3 R)
float VoxelCutoverAltitude = 0.0f;       // the voxel cut-over (0 = three view distances)
```

### Implementation (FSphericalPlanetWorldMode)

One surface function, `FSphericalPlanetWorldMode::SampleRadialDisplacement`, serves generation
(`FVoxelCPUNoiseGenerator::GenerateChunkSphericalPlanet`), the natural surface (`GetSurfaceOnUpLine`) and the
configuration's shell check:

```cpp
// The fields sample the point on the datum sphere, relative to the centre (GetNoiseSamplePoint): a feature is
// ~1 / Frequency uu across at any radius, and a 3D field has no seam and no mirror.
FVector P = Direction * PlanetRadius;
float Noise = FVoxelNoise::FBM3D(P, NoiseParams);
// Continentalness: the same field and curves as the heightmap modes.
Effective = ComputeEffectiveTerrainParams(Direction, PlanetRadius, ...);  // BaseHeight + offset, scale x multiplier
float Displacement = Effective.BaseHeight + Noise * Effective.HeightScale * 0.5;   // NoiseToRadialDisplacement

// The signed distance generation writes, in double: the terrain's altitude minus the voxel's
// (ShellSignedDistanceAtAltitude), positive inside, with quick rejects above and below the shell.
```

Per voxel, generation also samples temperature and moisture at the same datum-sphere point (`SampleClimate`); applies
height-material rules to the voxel's altitude; flattens caves along local up (`ScaleAltitude`: the altitude times the
layer's `VerticalScale`) and applies `UnderwaterMinDepth` under the sea; and runs the post-passes along local down:
underground classification on digital lines along the chunk centre's down (`FVoxelDownLines`), the water fill by the
sea sphere (`ApplyRadialWaterFillPass`, `FVoxelSeaSurface`). The GPU does all of it (`SphericalPlanet.ush`,
`GPU_PIPELINE.md`), pinned by `Generation.GPUvsCPUSphericalParity` at LOD 0, 1 and 2 on both poles, the equator, 45°,
a cube-face edge and corner, a coast, a cave and caves under the seabed.

`GetAltitudeBounds` is the shell, -`PlanetMaxTerrainDepth` to +`PlanetMaxTerrainHeight`, and `GetWorldBounds` its
world-Z extent. Terrain outside the shell is cut off; `UVoxelWorldConfiguration::GetSettingsWarnings` reports a shell
that does not cover `BaseHeight ± PlanetHeightScale / 2` with continentalness's extremes (`GetDisplacementBounds`).

The surface coordinate (`WorldToSurface` / `SurfaceToWorld`) is a cube sphere with the tangent warp,
`u = (4/π)·atan(g)` per axis on each face: equal UV cells cover areas within 1.38x of each other.

### Systems on a planet

Every system that reads the surface asks it along local up:

| System | On a planet | Where |
|--------|-------------|-------|
| Surface queries | `UVoxelChunkManager::QueryEditMergedSurfacePoint`: a digital line of edit-merged voxels along local up, the crossing refined in the trilinear density, the normal and slope against local up; `GetGeneratedSurfacePoint` (the generated surface, zones applied); `FVoxelSurfaceQuery::QueryPlanetSurfaceConditions` / `SampleSurfacePoint` (generation's material and biome at a point) | `VoxelChunkManager`, `VoxelSurfaceQuery` |
| Surface coordinate | `FVoxelCubeSphere` (face frames, the tangent warp, the tangent frame with north toward +Z) and `FVoxelCubeSphereGrid` (cells on the six faces, atlas keys `(Face * N + U, V)`, neighbours across face edges, a flood fill within an angle): the key of the map, navigation and the NPC spawner | `VoxelCore/VoxelCubeSphere.h` |
| Meshing | Requests carry the chunk centre's `LocalUp`: the Marching Cubes LOD material scan walks along it, the geomorph runs along the axis nearest it; the vertex factory's face type (top, side, bottom) is measured against the radial up | [MARCHING_CUBES_MESHING.md](MARCHING_CUBES_MESHING.md), [MATERIAL_SYSTEM.md](MATERIAL_SYSTEM.md) |
| Ores | The `Rarity` test hashes the planet-relative voxel position, the same on the CPU and the GPU; the vein noise samples the shared noise with one streak direction per ore | [ORE_VEINS.md](ORE_VEINS.md) |
| Noise | Every field samples `FVoxelNoise` / `VoxelNoise.ush` (a hashed lattice, split-origin sampling, the continuous Simplex kernel); the GPU splits one origin per chunk and field (`NoiseOrigins`) | [NOISE_LIBRARY.md](NOISE_LIBRARY.md) |
| Scatter | Surface points along radial rays on the cube-sphere grid, one family for every chunk (G31); face type, slope and elevation by local up and altitude; instances stand on local up | [SCATTER_SYSTEM.md](SCATTER_SYSTEM.md) |
| PCG | The surface sampler's points on the cube faces' UV grid, rotated to local up | `VoxelPCG` |
| Map | Tiles are cube-sphere cells; the minimap is the tangent plane under the player, the world map a globe (a coarse albedo when zoomed out on a big planet) | [MAP_SYSTEM.md](MAP_SYSTEM.md) |
| Navigation | Each search in the tangent-plane frame of the region it starts in, altitude as height, the sea as an altitude plane | [SURFACE_NAVIGATION.md](SURFACE_NAVIGATION.md) |
| Edit brush | The cylinder's axis is local up at the brush centre (`FVoxelBrushParams::Axis`, zero = local up) | [EDIT_LAYER.md](EDIT_LAYER.md) |
| Bench | `voxel.Bench.Run gc=Lat:Lon:Heading[:Alt]` (a great circle), `climb=Lat:Lon[:Alt]`, `descend=Lat:Lon:Alt` | `VoxelStreamingBenchmark` |
| Game side | Gravity toward the centre (the movement component sets the engine's custom gravity direction on every move), movement, swimming, traces, camera and control rotation in the gravity frame (`FVCGravityFrame`), NPC AI and the NPC spawner, world items and placing along gravity, local solar time with a world-fixed sun and a sky centred on the planet | `VoxelCharacterPlugin`, `InteractionPlugin`, `WorldClockPlugin`, parent project |

Voxel tree injection never runs on a planet (cubic only).

### Places on a planet

| System | On a planet | Where |
|--------|-------------|-------|
| Conditioning lines | A planet line's vertices are directions and its targets altitudes; a segment is the chord between two vertices' datum points, the distance the arc under the chord (`EvaluateOnSphere`; "Conditioning lines" above). A chunk's segments are stored relative to its anchor's datum point and walked by `GpuApplyConditioningLines` before the zones. The surface under a line is measured the same way: the band, the caves' minimum depth and the clear width along the surface (`GetBandOnSphere`, `GetMinCaveDepthOnSphere`, `IsClearedOnSphere`), the band's depth and the cave depth radial | `VoxelGeneration/VoxelConditioningLine.h`, `VoxelChunkLineSegments.h`, `ConditioningLines.ush` |
| Conditioning zones | A planet zone is a cap on the datum sphere: `FVoxelConditioningZone::Direction` (zero = a heightmap zone), `InnerRadius` and `FalloffWidth` as great-circle distances, `TargetHeight` an altitude, weighted with the heightmap's smoothstep (`GetWeightAtDirection`) and blended into the terrain's altitude along each direction (`FVoxelConditioning::ApplyToAltitude`) on the CPU and the GPU (`PlanetApplyConditioning`). The chunk manager gathers a chunk's conditioning by the cap its box subtends (`GatherConditioning` with a box, `GetPlanetCapOfBox`); conditioners answer `IVoxelTerrainConditioner::GatherConditioningOnSphere`. A zone of the other kind does nothing (with a warning) | `VoxelGeneration/VoxelTerrainConditioning.h`, `SphericalPlanet.ush` |
| The generated surface | The natural surface plus the zones: `UVoxelChunkManager::GetGeneratedSurfacePoint`, the start of `QueryEditMergedSurfacePoint`'s walk, the spawn, the map's planet tiles, scatter's ray tops, PCG's far points; `GetSurfacePointAt` stays the natural surface | `VoxelChunkManager` |
| POIs | Placed on the cube-sphere grid's cells (`FPOIPlacement::GeneratePlanetPOIs`: the site survey on the tangent plane in altitudes, the sea's altitude as the water line); each POI has a pad space, the tangent frame at its centre (x east, y north, z local up), in which its claims, structures and dungeon are composed with the plane's arithmetic; structures are draped onto the pad's cap; streaming, `poi.Find` and the map markers by 3D distance | `VoxelWorldPOI` |
| Campsites | Generated campsites stand on the draped pad and respawn the player along their own up | `VoxelWorldPOI` |
| Dungeons | Stamped and stitched in a frame (`UDungeonVoxelStamper::StampDungeonInFrame`, `UDungeonEntranceStitcher::StitchEntranceInFrame`), tiles laid out in the tile actor's own frame (`ADungeonActor::bMapInActorFrame`); the POI's dungeon record and gameplay stay in pad space and convert at the boundary. Voxel-carved dungeons hold pawns as on the plane (G24); their walls step by up to √3/2 voxel (the stamp writes air and solid, not graded densities) | `ProceduralDungeonPlugin`, `VoxelWorldPOI` |

### The radius ceiling

Planets are precise up to a radius of about 1,000 km (10^8 uu, `Review_Planet_L`; D17). A float of size R is 8 uu
coarse there, so nothing of size R is kept in float:

| Where | How |
|-------|-----|
| CPU generation and queries | Double from the centre to the altitude: the SDF is the terrain's altitude minus the voxel's (`ShellSignedDistanceAtAltitude`), surface points are centre + direction x (R + altitude) in double, the sea is an altitude |
| Noise | `FVoxelNoise`: a hashed integer lattice (no period) sampled at an origin split in double into a lattice cell and a float fraction, plus a small float offset (D22) |
| GPU generation | In the chunk's frame (`PlanetFrame.ush`): the CPU uploads the chunk centre's direction, distance and altitude and the split noise origins; the shader forms only small values (a voxel's altitude over the anchor's, its change of direction, conditioning chords, the ore key from an integer chunk base) |
| Rendering | Render regions (`FVoxelRenderRegions`, `voxel.Render.RegionChunks`, 16^3 chunks by default): one voxel world component per region and one scatter HISM per type and region, each at its region's origin in double (UE's large-world coordinates); vertices and instances are floats relative to it (D23). The voxel materials' triplanar position is tiled by a whole number of texture periods in LWC math. Every world mode (D40) |
| Collision | Chunk-local trimeshes placed by a double transform |
| The far field | Patches sit at their own origins with float offsets of the patch's size; at scale its sea patches replace the sea sphere, whose vertices were floats of size R (G40) |

Past about 1,000 km the relief clamps (10 km, D24) and the streaming window set the limits, not precision. `WorldOrigin`
plays two roles, the planet's centre (generation, gravity, the surface coordinate) and the chunk grid's origin (chunk
keys, saves, the edit layer); a centre far from the world origin is as precise as one at it.

### Spawn

`UVoxelChunkManager::GetSpawnPosition()` puts `PlanetSpawnAltitude` over the terrain along the configured direction
(`GetSurfacePointAt`). The character spawns by direction (`FVCTerrainQueryHelper::FindSpawnablePosition`): the terrain
along the direction from the centre to the requested position, or, when that is under the sea, the nearest land on
rings of directions one chunk of arc apart; with no land near, a search over the whole planet
(`FindPlanetSpawnPointAtScale`: a 1,000 km planet's pole is open sea for 4.7 km of arc), and with no land at all the
sea's surface, swimming. The configuration's own `UVoxelWorldConfiguration::GetPlanetSpawnPosition` has no world mode,
so it gives the datum's point. `vox.TPLatLon`, `vox.Planet` and `vox.Orbit` are the QA commands.

### Streaming window and culling

A planet streams by chunk (`FDistanceBandLODStrategy::IsInPlanetWindow`; details in `LOD_SYSTEM.md`, "The Window and
Culling (Spherical Planet)"):
- **The horizon along the ground**: chunks load within the view distance of the viewer's ground point, measured along
  the ground (`GetPlanetGroundDistance`), so a climbing viewer keeps its ground disk; LOD bands stay 3D from the viewer.
- **The surface slab**: a chunk loads when its radial extent meets the analytic surface's altitude range over the
  cube-sphere cells its corners span, ± 1.5 chunks; near the viewer also the viewer's altitude ± 2 chunks, up to the
  top of the slab there or the sea's surface, and none for a viewer above them (G52: above them that band is air).
- **The shell**: the terrain's real bounds (`GetDisplacementBounds` within `[R - MaxTerrainDepth, R + MaxTerrainHeight]`)
  widened by half a chunk; nothing outside it loads. With `bSurfaceSlabCulling` off the window is the whole shell
  (`GetPlanetShellWindow`).
- **Horizon culling**: chunks farther than `√(2Rh + h²) + √(2RH + H²)` (h the viewer's altitude, H the terrain's top),
  so peaks past the viewer's own horizon still load; none for a viewer inside the planet.

On `Review_Planet_L` the window holds about 1,100-1,260 chunks at the surface.

### Orbit and back

The far field (`FVoxelFarField` with a planet surface: six cube-face quadtrees, `voxel.World.FarFieldError` 2 px, built
on the thread pool) draws the planet beyond the voxel window, to the horizon and from altitude. Above the voxel cut-over
the window unloads and the far field alone draws the planet; on the way down the window streams back ahead of the
descending camera and fades in, and it resumes only with the camera under the cut-over too (G49). A teleport onto a face
never seen is drawn at once (all six roots are built up front), and the frame of a camera cut draws the far field for
the new position. The far field shows neither caves, overhangs nor edits beyond the window, so they disappear above the
cut-over and return with the window. Its materials blend across its quads as the voxels' dithered biome picks do (G45).
`LOD_SYSTEM.md`, "The Far Field" and "Orbit and Back", has the rules and cvars.

### Limits

- **Radius**: about 1,000 km ("The radius ceiling").
- **Water**: one sea for every consumer (`FVoxelSeaSurface`, `WaterRadius`). On a small planet the sea is a sphere mesh
  (`FVoxelPlanetOcean`), so it also shows inside dry caves below sea level; at scale (from about R 3.3 x 10^5, where the
  sphere would sag past 8 uu) the far field draws the sea over the cells whose analytic terrain lies near or under it.
- **The sun** has no axial tilt: the poles sit in a low sun all day (D12).
- **Cubic planets** are out of scope (D35).

---

## Block worlds: cubic meshing on a heightmap

A cubic world draws and collides with whole blocks: the block at voxel (i, j, k) is the cell [k V, (k + 1) V) above
`WorldOrigin`, solid when the generator gives it a density of at least 127 from the column height H sampled at the
cell's lower corner. The top face of a column's topmost solid block therefore lies between H and H + V, up to a block
above the density isosurface that smooth meshing draws. The game systems use the block tops in a cubic heightmap world
(`FVoxelBlockSurface::UsesBlockSurface`, `UVoxelChunkManager::IsBlockSurface`; D29, D30):

| System | In a block world | Where |
|--------|------------------|-------|
| Surface queries | The generated surface samples the column at its corner and returns the top of the topmost block the generator makes (`FVoxelBlockSurface::BlockTopForHeight`, exact by the generator's own density rule); the edit-merged surface is the top face of the topmost ground voxel with no ground above it (`QueryEditMergedBlockSurface`; the configured voxel trees' leaves are not ground: a canopy is walked under); normal and slope stay the density gradient's. Spawn, surface NPC spawns, navigation, the dungeon entrance stitcher, PCG near points, `vox.TPPOI` and the bench's follow take block tops with no change of their own. With the 3D relief the generated surface is the made top ("The 3D relief on a block world", below) | `VoxelChunkManager`, `VoxelBlockSurface` |
| Pads | Generation unchanged (a pad zone's target is still the pad height); the pad's walking surface is `SnapToBlockTop(PadAltitude)` (`FPOIPlacement::GetPadSurfaceAltitude`): the claim, the structures and a dungeon's mouth stand there | `VoxelWorldPOI` |
| Steps | Players and NPCs step one block (`UVCMovementComponent::MaxStepHeight` = V + 5, `bStepUpOneBlock`); two blocks are a wall; the camera eases a block step | `VoxelCharacterPlugin` |
| Navigation | One cell per block column on the voxel grid, a step of at most one block (no √2 on diagonals, no corner cut past a pillar), the node budget scaled by the cell area (`FVoxelSurfaceNavParams::bBlockSteps`) | `SURFACE_NAVIGATION.md` |
| Voxel trees | Recomputed from the injector's seeded positions (`FVoxelTreeInjector::FindTreesWithTrunkAt`, `CollectTreeVoxels`; `UVoxelChunkManager::FindVoxelTreeAt`, `GetVoxelTreeBlocks`, `FellVoxelTree`); chopped like a scatter tree, felled to a stump at the third hit; none is planted at a cave mouth (`SCATTER_SYSTEM.md`, "Voxel Tree Injection") | VoxelWorlds, `VoxelCharacterPlugin` |
| Breaking blocks | Timed by the material's `Hardness` and the tool's mining speed, with an outline, a placement ghost and cracks (`UVCBlockInteractionComponent`) | `VoxelCharacterPlugin` |
| The far field | Its patches sample the block tops (`FVoxelFarFieldSurface::SampleAltitude` at a heightmap sample: the column's corner height through `BlockTopForHeight`), so past the window the terrain continues at the blocks' level, a voxel under them, with no step at the window's edge; with the 3D relief its finest patches sample the made top | `VoxelFarField` |

A block world takes an underground depth as a smooth one does ("The underground depth"): the lowered bound, the caves'
fade over the floor and the refused edits. It generates the cave entrances its cave configuration turns on, by the
smooth world's rule (the same sites in the headless fixture; 456 of the smooth twin's 457 in 8 km of a candidate world,
the one difference not traced), each tunnel's ceiling raised for a standing player by the whole voxels that cover 150 uu
(none where a voxel is over 500 uu; `CAVE_SYSTEM.md`, "On a block world"). It generates the 3D relief its terrain shape
turns on, without the steep face's density ("The 3D relief on a block world").

Cubic forces LOD off (`IsLODEnabled()`, D7) and meshes interiors plus face seams only.

The cubic chunk pass (`FVoxelCPUCubicMesher`: a mesh job's Interior domain and a collision cook's WholeChunk) builds a
face mask for each slice of each of the six face directions and merges it greedily (or, with `bUseGreedyMeshing` off,
emits a quad per face). Since G311 the masks come from two bit rows per row of the chunk along X, made once from the
voxel array in its own order: which voxels are solid, and which are solid and occlude (not a non-occluding material such
as leaves). A face shows where a solid voxel's neighbour across it is not an occluding solid while the voxel itself
occludes (`ShouldRenderFace`), so a row of 64 is tested at once: across an X face by shifting the row, across a Y or Z
face against the next row. The WholeChunk domain reads its six neighbour planes once into rows of their own for the
boundary slices (a missing plane, or one of another size, is air). A slice with no face is skipped, and the merge skips
the mask's rows with no face. The mesh is the same, array for array, as reading every voxel and its neighbour for each
of the 6 x 64 slices, which `voxel.Mesh.CubicRowMasks 0` still does (tests `VoxelWorlds.Meshing.Cubic.RowMasksSame`,
`VoxelWorlds.Streaming.Cubic.RowMasks`; `voxel.Mesh.CubicRowMasksCheck 1` compares every pass in play). On
`Review_Cubic` a 64-voxel mesh job's pass is 1.2 to 1.5 ms against 24 to 28 (`voxel.Mesh.CubicStats` with
`voxel.Mesh.CubicStageTimes 1`: the rows 0.34 ms, the masks 0.26, the merge 0.73 of which the quads' attributes 0.39;
the voxel reads were 20.8 ms of masks, the ±X faces' the dearest, and 6.4 of a merge that scanned all 378 slices), a
cook's 1.8 to 2.7 against 28 to 36. About a third of a teleport's mesh jobs are of chunks with no solid voxel and a tenth
of chunks all solid; such a pass costs 0.4 ms against 11 (all air) and 29 (all stone) on the voxel path (the bench `VoxelWorlds.Meshing.Cubic.RowMasksBench`, which also meshes a 64-voxel terrain chunk of 24,000 quads in 5.8 ms against 25). The face seams read their two planes voxel by voxel
(0.4 ms a seam job).

---

## Valleys

A world configuration that names a `UVoxelValleyConfiguration` (`UVoxelWorldConfiguration::ValleyConfiguration`;
`Documentation/VALLEYS_PLAN.md` at the project root, D176) has a valley network made from its seed over its natural
ground: on a plane, an island or a planet, meshed smooth or in blocks (`FVoxelValleyNetwork::IsEnabled`; block worlds
and planets since the plan's V5). Since V2 the network is carved into the natural height (below); since V3 a world that
also generates hydrology has a river on every valley's floor (`WATER_SYSTEM.md`, "Valley rivers").

- **The network** (`FVoxelValleyNetwork`, `VoxelGeneration/Public/VoxelValleyNetwork.h`) is a pure function of the
  seed, the settings (`FVoxelValleySettings`) and the natural height without the valleys (`FVoxelValleyGround`, a
  closed form built from the configuration). A lattice cell (`CellSize`, 350 m by default) holds a node placed by a
  hash; a node links to its steepest fall among its eight neighbours; a node lower than all of them (a sink)
  links on through the lowest saddle out of its hollow to the first lower node within `BreachCells` (D180), the
  breach's steps at the sink's floor, and keeps no link if there is none. A node's drainage counts the nodes linking
  into it within `DrainageReach` links; a link from a node of `ValleyDrainage` or more is a valley. A node's floor is
  `FloorFraction` of its ground over the sea (the sea's level at a coast) and never rises along a link.
- **The curves.** A valley's links are joined into a curve, each node's corner spread between its main link in and its
  link out; a side valley ends on the trunk's curve. Each link's curve is a list of segments
  (`FVoxelValleySegment`) with the floor, the floor's, the valley's and the river's half widths, and a taper that
  starts a valley from nothing at its head.
- **Tiles.** The network is worked out by tiles of `TileCells` cells, each built from the ground out to a fixed margin
  (`GetMarginCells`), so two tiles never disagree; any thread builds a tile and the network keeps it (`GetTile`,
  `GatherSegments`). On `VoxelDemo` a tile of 8 cells costs about 1.1 ms on one thread.
- **In the height** (V2). `VoxelValleyCarve` (`VoxelChunkValleySegments.h`) is the one evaluation: each segment that
  reaches a point gives a weight (1 on the floor, a smoothstep to 0 across the side to the valley's half width, times
  the head's taper) and the floor there; its change is the weight times (floor - natural), and the segments combine as
  the deepest cut plus the highest fill, each continuous where valleys overlap, so a junction has no step. Ground under
  the sea is left as it is, and a land node's floor stands at least `MinFloorHeight` (3 m) over it, so a floor near the
  coast does not read as flooded where the far field draws its sea; a coast's floor lies as far under it, so a valley
  comes down to a drowned mouth and not to a flat at the sea's very level, which the sea does not cover (V3). The plane's and the island's `GetTerrainHeightAt` apply it after continentalness and the
  island's falloff (`FVoxelValleyNetwork::ApplyToHeight`, from the segments that reach the point's tile, bucketed and
  kept; a thread keeps the tile it read last and reads it again with no lock and no reference count, `FindReach`,
  `voxel.World.Valleys.ReachPerThread`: with every worker reading the ground at once the reaches' lock and the shared
  reach's count made the carve 2.3 µs a read against 0.05 µs alone, G318), so every reader of the natural surface (`GetSurfaceOnUpLine`, the far field, the map, the surface queries, the
  hydrology's ground, the navigation) gets the valleys; the CPU generator per column (`FVoxelChunkValleyColumns`) and
  the GPU from the same chunk list (`GPU_PIPELINE.md`), both before the conditioning lines and zones, so a road or a pad
  conditions the valley's ground as any other. A column's surface range (`GetSurfaceRange`, the LOD window's slab)
  widens by the floors of every valley that reaches its footprint (`AddValleyFloorsToRange`). The world mode holds the
  network (`SetValleyNetwork`, set by `FVoxelWorldModeFactory::Create`) and the chunk manager hands it to each
  generation request (`FVoxelNoiseGenerationRequest::Valleys`). The spike combined overlapping valleys by the greatest
  weight; that steps where two floors overlap, so V2 takes the cut and the fill.
- **Saves.** The fingerprint gains `Valleys=<version>:<hash of the settings>` (`GetFingerprintTerm`), so a save made
  without the valleys or with other settings is refused; a world with none keeps its fingerprint, and
  `GenerationVersion` does not move.
- **On a planet** (V5). The lattice is a cube sphere's (`FVoxelValleyLattice` over `FVoxelCubeSphereGrid`, the grid
  the hydrology's cells use): as many cells along a face's edge as bring a cell nearest to `CellSize` at a face's middle,
  a cell an atlas coordinate, its neighbours the cells it shares a side or a corner with on the sphere
  (`GetAdjacentCell`), the same relation from both sides of a face's edge (eight, seven round the cube's eight
  corners), and a tile a face's square of `TileCells` cells (a face's last tiles smaller). A tile's margin is the cells
  a breadth-first walk reaches in `GetMarginCells` steps, which on a square grid is the plane's square, so a node, its
  link and its valley are the same from any tile and whichever face they are worked out from. The ground is the
  planet's radial displacement (an altitude), the sea an altitude; a node is placed by the hash in its cell's face
  coordinates; its point, every point of a curve (each brought back onto the datum sphere) and every segment's ends lie
  on the datum sphere, relative to the planet's centre; a step's length is the chord. The carve is the same
  evaluation in 3D: a segment's rows carry its ends' three coordinates (every z 0 on a heightmap world, so its floats
  are the plane's), the distance is the chord, the planet's `GetTerrainAltitude` applies it after the radial
  displacement (`FVoxelValleyNetwork::ApplyToAltitude`, from the segments that reach the direction's lattice cell, a
  tile's cells its buckets), and so do the readers that take the displacement themselves (the surface queries, the far
  field: `FSphericalPlanetWorldMode::ApplyValleys`); the generators read a chunk's list in the conditioning lines'
  frame, datum points less the chunk anchor's (`FVoxelChunkValleySegments::BuildOnSphere`), at each voxel's datum
  point, before the lines; the planet slab's cells widen by the floors that reach them, as a heightmap column does.
- **The review worlds.** The review planet (`Review_Planet`, 2.5 km across) and the review block world
  (`Review_Cubic`) name `ReviewValleyConfig` since the fix of G268 (`Scripts/setup_review_valleys.py`): D181's values
  with the lattice and the widths at 0.3 (a 105 m lattice), since at 350 m the planet's land holds one valley link and
  the block world's small islands a few, none near its start.
- **On a block world** (V5) the valleys are the smooth world's: generation does not know the meshing mode, and the
  block tops follow the carved height, so a floor is a level of blocks and a side steps a block a column as any ground
  does. A valley river's bed steps a block a column at most (`WATER_SYSTEM.md`, "Valley rivers").
- **The survey.** `voxel.World.Valleys.Survey` builds a window's tiles (a planet's every tile) and logs the nodes,
  sinks, breaches, valley links and length and the longest valley (`Documentation/EDITOR_CONSOLE_GUIDE.md`); on a world
  with ravines a second line (below).

## Ravines

A valley configuration whose `bEnableRavines` is on cuts ravines into the ground the valleys leave: narrow cuts with
steep walls and a flat floor a player walks into and out of, down the network's links (`Documentation/TERRAIN_VARIETY_PLAN.md`
at the project root, section 6.5, its T4b; D226, D237). They are off by default; a world with no valley configuration,
or with ravines off, generates the voxels it did, and a planet ignores them (below). The readers of the height act at a
ravine since the plan's T4c (section 6.5.1; D238 to D240): a brook follows its floor, no generated POI stands on one and
its walls show the ground's layers (below).

- **The settings** (`FVoxelValleySettings`, category Ravines; D237's set B as the defaults): `RavineDensity` (0.15, the
  share of eligible nodes that seed a ravine), `RavineDepthMin` and `RavineDepthMax` (20 to 40 m), `RavineFloorHalfWidthMin`
  and `RavineFloorHalfWidthMax` (4 to 8 m), `RavineWallWidth` (5 m, the floor's edge to the rim), `RavineMaxLinks` (4),
  `RavineRunMin` and `RavineRunMax` (0.5 to 1.5 cells), `RavineMinCut` (3 m), `RavineWander` (20 m) and
  `RavineWanderLength` (150 m). `FVoxelValleyNetwork::Sanitize` holds each in its range: the wall width to 50 uu up to a
  quarter cell less 100 uu, the floor half width and the wall together to a quarter cell, the wander to a quarter cell,
  the wander's period to at least a sixth of a cell, the run's two ends to 0.25 up to `RavineMaxLinks` (the longest no
  shorter than the shortest), a range given upside down to one value. A ravine takes its depth, floor half width and run
  between each pair by a hash of its seed's cell.
- **The layer.** Ravines are a second layer of the network, in tiles of their own on the valleys' tiling (`FVoxelRavineTile`,
  `GetRavineTile`): a ravine tile holds the ravines seeded in its cells (`FVoxelRavine`) and their pieces, built on first
  use by any thread and kept. A ravine reads the valley layer only through its nodes (`GetNode`) and its carve
  (`GatherSegments`), never through a point query's reach or another ravine tile, so it is a pure function of the seed,
  the settings and the natural ground, the same from any tile size and any order of asking. The valley tiles do not know
  the ravines: `BuildTile`, the margin, the valley rivers and `FindFloorAt` see valleys only. `GatherRavineSegments`
  collects the pieces that reach a box from the ravine tiles within `GetRavineReachCells` (`RavineMaxLinks` + 1 cells).
  On a world without ravines `GetRavineTile` answers one empty tile, made once and shared by every coordinate (until
  T4c it made a new one at every call).
  On `VoxelDemo`'s world with set B a ravine tile of 8 cells costs about 0.1 ms on one thread, its valley tiles built.
- **The rule** (`BuildRavinePath`, `VoxelRavines.cpp`), with `L` the lattice's cell:
  - *Seeds.* A node that is land, has a link, is not a valley and whose link is not a breach step is eligible; it seeds
    a ravine where a hash of its cell and the seed is under `RavineDensity`.
  - *The path.* From the seed down the links, at most `RavineMaxLinks`, to the first sea node or valley node, else the
    node the links run out at. A path that reaches a node with no link or with a breach link is dropped: the ground there
    is a hollow whose way out climbs.
  - *The line.* Straight from the seed to the first link's middle, a quadratic Bezier about each node between (from the
    middle of the link in to the middle of the link out), straight to the last node; sampled every `L / 24` of arc, the
    last regular sample left out within a quarter step of the last node. Each sample moves sideways by `RavineWander`
    times a 1D value noise of period `RavineWanderLength`, faded in from the seed and out to the last node over a period,
    so the line starts at the seed and ends at the last node. A sample within `L / 192` of the last one kept is left
    out, the seed's and the last node's always kept.
  - *The ground* at each sample is the natural height with the valleys' carve; the samples stop at the first one on a
    valley's floor (a valley weight of 0.5 or more), so a ravine never crosses a valley's floor.
  - *The floor* is the ground less the depth, eased in over half a cell, up to the run (`Run x L`) and not lowered past
    it, the least so far; held at no less than the path's lowest ground and, on a world with a sea, the sea's level plus
    `MinFloorHeight`. It never rises.
  - *The end* is the first sample after the seed from which no sample, down to the path's lowest ground, stands over its
    floor: a ravine cuts through every rise over its floor on the way to that lowest ground and ends where the ground
    stays under it, so it holds no water. Its kind (`EVoxelRavineEnd`): shore where the sea's hold set the floor there,
    valley where the samples stopped on a valley's floor or at a valley node and the end is the last sample, daylight
    otherwise. A ravine whose end lies within `L / 2` of its seed (short), or whose greatest cut is under `RavineMinCut`
    (shallow), is dropped.
  - *The pieces.* One `FVoxelValleySegment` per pair of samples up to the end: the floor at each end, the ravine's one
    floor half width, an outer half width of the floor's plus `RavineWallWidth`, no river, a taper from 0 at the seed over
    twice the outer half width, and the direction of the piece before it in its ravine (`RavinePreviousX`, `RavinePreviousY`,
    in 32767ths, in the tail the struct's alignment leaves; `SetRavinePrevious`). A `static_assert` beside the struct
    holds its size at 104 bytes, so a valley's segment costs no more for it.
- **In the height.** One formula, in float, at the four places the valleys' carve is evaluated (the point query
  `ApplyToHeight`, a chunk's segment list `FVoxelChunkValleySegments::Apply`, a chunk's columns
  `FVoxelChunkValleyColumns::Apply`, the density shader's `GpuApplyRavines` in `Ravines.ush`):
  1. where the valleys' sea rule leaves the natural height as it is (a sea, and ground under its level), nothing more;
  2. `Carved`, the valleys' height (`VoxelValleyCarve::Finish` over the valley rows), as before;
  3. for each ravine row its weight and floor (`VoxelValleyCarve::RavineSegmentAt`), and `RavineCut = min(RavineCut,
     Weight x min(Floor - Carved, 0))` from 0 (`FoldRavine`);
  4. the height is `Carved + RavineCut`; with no ravine row it is `Carved`.
  Then the conditioning lines and the zones, as before. A ravine only ever lowers the ground, and where two overlap the
  deepest cut wins. `RavineSegmentAt` is the valleys' step in XY (a capsule about the piece, the floor and the taper
  interpolated along it, a smoothstep across the wall) with one rule of its own: before its start a piece counts only
  where the point also lies past the previous piece's end along that piece's direction, the wedge a bend's outer side
  leaves; elsewhere the piece before holds the point. A ravine's first piece keeps its whole cap. Without the rule each
  piece's start cap carried its start floor back over the previous piece's sloping floor and cut a crescent ledge at
  every joint of a steep floor (up to 132.6 uu on the T4b candidate; 10.3 uu per 25 uu of arc, the floor's own slope,
  after). What the rule leaves: on a bend's inner side, off the centre line, the floor steps along the ray from a joint
  by about the slope times the offset times the bend's angle (16.2 uu at half the floor half width in the test; up to
  22.7 uu per 25 uu at the floor's edge against 10 on the centre line on the candidate). The ravine rows carry the
  predecessor's direction in the two z slots a heightmap world's rows leave at 0 (`AppendRavineRows`), so a ravine row
  never goes to `SegmentAt`. `ApplyValleysToHeight` is the point query without the ravines: what the ravines are cut
  into.
- **The point query** keeps each bucket's ravine rows in the bucket's own frame (its corner), not the tile's: across a
  steep wall the tile's frame in float would move the cut by about a tenth of a uu from the chunk's. A chunk's list on a
  heightmap world computes no bounds for its pieces (`FVoxelChunkValleySegments::Bounds` is set on a planet alone, whose
  voxels test it; until T4c a list holding ravine pieces computed them for no reader).
- **The slab.** A column's surface range (`AddValleyFloorsToRange`, `GetFloorRange`) widens by the ravine pieces'
  floors as by the valleys', or the chunks that hold a ravine's slot under the valleys' floors would be left out as solid.
- **The relief's weight.** The carve weight that keeps the 3D relief off a floor (`GetCarveWeightAt`,
  `FVoxelChunkValleyColumns::GetGreatestWeight`) is the greatest of the valleys' and the ravines' weights: a ravine's floor
  is kept plain, its walls take the relief.
- **On the GPU** the cut is a variant of the density shader of its own, chosen per world (`GPU_PIPELINE.md`), so a world
  without ravines compiles none of its code and, since T4c, makes and uploads no ravine buffer for a chunk.
- **Saves.** A world with ravines on gains the term `Ravines=<version>:<hash of DescribeRavines>`
  (`GetRavineFingerprintTerm`) after the valleys' term; the valleys' term, its format and
  `FVoxelValleyNetwork::Version` do not move, so a world with ravines off keeps its fingerprint, and `GenerationVersion`
  does not move. `RavineVersion` is 2 since the terrain variety plan's T4c (1 at T4b): the same ravine settings make
  other brooks, POIs and wall materials (below), so a ravine world's saves made before it no longer match its fingerprint; the hydrology's
  own term does not move. It is 3 since the plan's T6c (G390): a brook that comes down a wall reads its banks there over
  its water's width, and the vertex at the rim reads the ravine (`WATER_SYSTEM.md`, "Brooks at a ravine"), so its
  surface and bed on the wall lie lower; a chain or a system those rules do not make falls back to the walls
  mended alone, then to version 2's rules.
- **On a planet** `HasRavines` is false: no ravine tile, row or fingerprint term, and the settings check warns that
  the planet ignores them (`UVoxelWorldConfiguration::CollectSettingsWarnings`). **On a block world** the ravines are the
  smooth world's, as the valleys are (generation does not know the meshing mode), and so is the wall's material (below):
  in the T4c candidate's block copy a wall seen near shows grass, soil and stone blocks. A block world's brooks do not follow a ravine (`WATER_SYSTEM.md`, "Brooks at a ravine").
- **The survey.** On a world with ravines `voxel.World.Valleys.Survey` logs a second line and writes a `ravines` object:
  the seeds and the drops by kind, the kept ravines (over the window's tiles, and those seeded in the window) by end,
  length and greatest cut, the share cutting 20 m or more and reaching 90 % of their depth, and the rule's checks (a
  floor that rises, an end whose ground stands over its floor, a ravine that another tile size builds otherwise, the
  water a ravine adds where there was none by `MeasureRavineNewFlood`'s two depression fills), a ravine tile's time and
  the most ravine rows an LOD 0 chunk holds along the lines; with `lines` each kept ravine's vertices.
- **The reads** (the terrain variety plan's T4c, section 6.5.1). Three reads of the ravine layer, from any thread, each
  answering nothing on a world without ravines (a planet among them):
  - `FindRavineAt`: the ravine a point lies on, among those of the ravine tiles within `GetRavineReachCells` whose
    centre line passes within their outer half width of it (`FVoxelRavineAt`: the seed, the arc along the line from
    the seed, the offset from the line, the floor's height there, the ravine's length, its two half widths and its
    end's kind, and `EVoxelRavinePlace`: on the floor within the floor's half width, else on the wall). Two ravines can
    lie over one place, each built from its own seed: the read answers the one whose floor is lowest at the point, the
    one that sets the ground there, and of two equal the one whose seed's cell comes first (Y, then X).
  - `GetRavineLine`: a ravine's centre line from an arc to its end, a vertex every given spacing along the pieces' XY
    length and one at the end, each with the floor there, interpolated along its piece as the height's formula does.
  - `MeetsRavine`: whether a disc meets a ravine, that is whether any ravine's centre line passes within the radius
    plus that ravine's outer half width of the disc's centre.
  Hydrology reads the first two (`WATER_SYSTEM.md`, "Brooks at a ravine"), the POI layer the third
  (`Plugins/VoxelWorldPOI/Documentation/POI_SYSTEM.md`, "Placement").
- **The wall's material** (D240). On a column a ravine cuts, the depth the biome's layers (and without biomes the
  world mode's material) are chosen by is the material depth plus, in uu over the voxel size,
  share x clamp(Carved - Final, 0, -RavineCut): `Carved` the height with the valleys before the ravines,
  `RavineCut` the ravines' cut (0 or less), `Final` the column's height after the ravines, the lines and the zones, and
  the share (`VoxelValleyCarve::RavineWallShare`) one taken from the weight of the piece whose cut is the
  deepest: 1 up to a weight of 0.75 (the wall), 0 at a weight of 1 (the floor), a smoothstep between (the wall's foot)
  (`VoxelValleyCarve::RavineMaterialShift`). So a wall's voxels read the depth under the ground it was cut from: the
  surface and subsurface materials in the first voxels under the rim, the deep material under them, in level bands
  along the wall whatever its flare; the floor reads its material depth as before. Only the part of the cut still open
  counts: a column a zone fills back to the ground reads the surface material on top, and a bed or a road that cuts
  further adds nothing past the ravine's own cut. The cave depth, the ores' depth and the height material rules read
  the material depth, as before. It is evaluated
  - in the CPU generator, per column (`FVoxelColumnHeights::RavineMaterialShift`, from
    `FVoxelChunkValleyColumns::ApplyKeepingRavine`, whose fold keeps the deepest piece's weight beside the cut:
    `VoxelValleyCarve::FoldRavine`'s five-argument form, the same cut to the bit);
  - in the density shader's variant with ravines (`GPU_PIPELINE.md`, "Ravines"), the variants without untouched;
  - at a point (`FVoxelValleyNetwork::GetRavineMaterialShiftAt`) for the readers of a surface's material:
    `FVoxelSurfaceQuery`'s `QuerySurfaceConditionsAt`, `QuerySurfaceMaterialMixAt`, `QueryMapSurfaceMaterial` and
    `SampleSurface`, and the readers that take their own depth, the far field (`FVoxelFarFieldSurface::Ravines`) and the
    tree injector, through `FVoxelSurfaceQuery::GetRavineNetwork` and `GetRavineLayerShiftVoxels`.
  Before these point readers evaluate the natural height and the valleys' carve, they ask whether a ravine piece
  reaches the point (`FVoxelValleyNetwork::RavineReachesAt`: a piece of the point's bucket with a weight over 0 there,
  as the fold reads it; false without ravines and on a planet), and take 0 where none does (under the sea the check takes the tile's reach, built on first use, where the readers took
  none before, with the same values): the same bits as the full
  evaluation (`Generation.Ravines.ReaderCheck`, `Generation.Ravines.ReaderCheckReaders`). The console variable
  `voxel.World.Valleys.RavineReaderCheck` (1; read when a world's valley network is made) at 0 evaluates both at every
  point, for an A/B (G380).
  No ravine has a material or a setting of its own, and the drawn slope rock still applies to whatever material a face
  has. On the plan's T4 candidate, at the bend where T4b drew both walls soil-brown like the floor, the walls read grey
  rock from a little over their foot up, the same on the GPU and the CPU; the map draws the ravine greyer; far, in a
  blurred frame, the wall is dark grey as near (the plan's section 9). Its cost in the readers, with the check, on the
  plan's `T4_B` against the same world without ravines: a map tile +8.9 % on a worker (5.865 ms against 5.385; 7.815
  without the check) and a far field patch build +8.3 % (1.630 ms against 1.505; 1.745 without), within the plan's
  nearest line of 15 %; the CPU and GPU density generators take their own column's shift, not the point readers'. The rest is in
  the findings register (G380).
- **Roads and trees.** Nothing of theirs changed: the road router reads the carved ground and goes round a ravine, or
  dips through a part shallow enough for a trail's step, and is kept off a ravine brook's footprint as off any river
  reach; trees stand on a floor's surface material, and a brook's clear width takes them off its banks there as
  anywhere.

## Terrain shape

A world configuration that names a `UVoxelTerrainShapeConfiguration` (`UVoxelWorldConfiguration::TerrainShapeConfiguration`;
`Documentation/TERRAIN_VARIETY_PLAN.md` at the project root, D220-D222) opts in to its settings
(`FVoxelTerrainShapeSettings`); a world that names none, or names one with every setting off, generates what it did.
It holds two settings: the steep face's density (the plan's T1) and the 3D relief (T2a, below).

- **The setting.** `bSlopeCorrectedDensity`. It is read on the plane and the island when the meshing is not cubic
  (`FVoxelTerrainShape::UsesSlopeCorrectedDensity`, D220): `FVoxelWorldModeFactory::Create` sets it on the mode
  (`IVoxelWorldMode::UsesSlopeCorrectedDensity`) and `FillGenerationRequest` on each generation request
  (`FVoxelNoiseGenerationRequest::bSlopeCorrectedDensity`). It is read when a world starts: the chunk manager's world
  mode takes it when the mode is created, and each generation request reads the asset; changing the asset while a
  world is live is not supported. `Scripts/setup_demo_world.py` makes a world's asset from its control file's
  `terrain_shape`.
- **The density.** Without it the density is the vertical distance to the height over one voxel, so across a face
  steeper than about 63 degrees a horizontal edge of the grid crosses the surface between two saturated voxels and the
  smooth meshers put its vertex mid-edge: a washboard of steps a voxel high (G361). With it, a voxel within 8.07 voxels
  of its column's height (`VOXELGEN_DENSITY_REACH_VOXELS`) takes the distance over the column's slope divisor,
  `sqrt(1 + min(Gx^2 + Gy^2, 64))` (`FVoxelTerrainShape::SlopeDivisor`; `VOXELGEN_MAX_DENSITY_SLOPE` 8, about 83
  degrees), Gx and Gy the central differences of the heights of the column's four neighbours over two voxel sizes:
  the distance to the surface rather than straight up. In each column the surface does not move (the zero is where it
  was), and a face steeper than the clamp degrades toward the old ramp. Between two columns of different slope a
  mesher's crossing on the edge joining them moves by a fraction of a voxel, since its two densities are divided
  differently: for divisors 2 and 4 at equal distances either side it moves from the edge's middle to two thirds along
  it, 0.17 of a voxel. Past 8.07 voxels the density is saturated whatever the
  slope, so nothing further changes. The CPU generator reads each column's divisor from its heights worked out once
  per column, the chunk's and one voxel outside it (`FVoxelColumnHeights::SlopeDivisors`, `MarginHeights`; the
  valleys' and lines' segment lists and the chunk manager's conditioning gather one voxel wider); the density shader
  works out the four neighbours' heights in the voxel's thread (`GpuHeightmapHeightAt`, `SlopeDensityDivisor`;
  `GPU_PIPELINE.md`); the single-voxel reader (`FVoxelSurfaceQuery::GenerateVoxelAt`) samples the four neighbours'
  surfaces. The three run the same arithmetic in the same order (`Generation.GPUvsCPUSlopeDensityParity`,
  `Generation.SlopeDensity.VoxelAtMatchesChunk`).
- **What does not read it.** Caves, the materials, the ores, the water and the depth under the surface keep the
  vertical distance (a cave carve still subtracts from the divided density near the surface). The height itself, and
  so every reader of the height (the far field, the map, the surface queries' heights, POI placement and the roads),
  is unchanged. A planet or a block world that turns the density on generates without it, with a settings warning, and
  `FInfinitePlaneWorldMode::GetDensityAt` above stays the vertical distance.
- **Saves.** The fingerprint gains `TerrainShape=<version>:<hash of the settings>` (`FVoxelTerrainShape::GetFingerprintTerm`)
  where the flag or the 3D relief is read, so a save made without it is refused; a world with none, both off, a planet,
  or a block world with the flag alone keeps its fingerprint, and `GenerationVersion` does not move.
- **The meshers** are unchanged: across the face a horizontal edge now crosses the surface on the ramp, so its vertex
  lands on the surface (`Meshing.SteepFace.MarchingCubes`, `.DualContouring`; `MARCHING_CUBES_MESHING.md`,
  `DUAL_CONTOURING.md`).

### The 3D relief

`FVoxelTerrainShapeSettings::Relief3D` (`FVoxelRelief3DSettings`; the plan's T2a, section 6.2, D230-D232) adds a bounded
3D noise term to the terrain's signed distance in a band around the height, so the ground overhangs, bulges and
hollows. It is on when `bEnabled` and `Amplitude` is over 0, on the plane and the island in any meshing mode, blocks
included since the plan's T7a (`FVoxelRelief3D::UsesRelief3D`, D220, D435); a planet that turns it on generates without
it, with a settings warning. A smooth world with the
relief has the steep face's density too (`FVoxelTerrainShape::UsesSlopeCorrectedDensity` is true for it; a block world
never has it, D263), and every
voxel outside the relief's band, and every voxel of a column whose amplitude is 0, is what that density alone gives
(the one exception is the caves, below). `FVoxelRelief3D::MakeParams` resolves the settings for one world
(`FVoxelRelief3DParams`); `FVoxelWorldModeFactory::Create` sets them on the mode (`IVoxelWorldMode::GetRelief3D`) and
`FillGenerationRequest` on each request (`FVoxelNoiseGenerationRequest::Relief3D`). `Scripts/setup_demo_world.py`
writes them from a control file's `terrain_shape.relief3d`.

- **The settings**, with their defaults. `Amplitude` 1800 uu, the most the relief moves the ground (a setting per world
  with no cap for a block world, D435; what 900, 1800 and 3600 uu do there is the table of "The 3D relief on a block
  world"); `Wavelength` 3300
  uu, the noise's first octave, with `Octaves` 3 (a lacunarity of 2 and a persistence of 0.5); `VerticalScale` 1, the
  factor on Z before the noise reads it; `Bias` 0 (over 0 adds rock above the height, under 0 carves; clamped to -1..1);
  `AboveHeightPull` 1.5 (clamped to 1..4); `SeedOffset` 7919, added to the world's noise seed (the mask's seed is one
  more). The region mask, on: `bRegionMask`, `MaskWavelength` 60000 uu, `MaskThreshold` 0.55, `MaskFade` 0.1. The slope
  weight, on: `bSlopeWeight`, `SlopeWeightStart` 0.5, `SlopeWeightFull` 1.5, `MinSlopeWeight` 0.5. `WaterMargin` 800
  uu. `bSuppressUnderSea`, off. `FarFieldRockShare` 0, the far field's rock (D224; "What reads the relief", below).
  The reach, Amplitude x (1 + |Bias|), is at most 64 voxels (`VOXELGEN_RELIEF_MAX_REACH_VOXELS`): a larger amplitude is cut to it, and `FVoxelWorldModeFactory::Create` logs a
  warning once. The default is the region mask with the slope weight, its floor at 0.5 (D231, 2026-12-10): with the
  mask alone gentle ground in an outcrop region takes the whole amplitude and leaves about 25 pieces of rock a square
  kilometre hanging in the air. The floor, `MinSlopeWeight`, is the share of the amplitude gentle ground keeps, and it
  trades the relief on meadows against floating rock (the survey's counts, below). An asset saved before the change
  that left the slope weight at the old defaults (off, 0.25) holds no value for them and loads with the new ones.
- **The field.** With H the column's height and Z the voxel's: Vertical = H - Z, multiplied by `AboveHeightPull` where
  it is under 0 (over the height); Field = Vertical + Amplitude x (Noise + Bias) (`FVoxelRelief3D::Field`). The noise
  (`FVoxelRelief3D::Noise`) is a simplex fBm on (x, y, z x `VerticalScale`), clamped to [-1, 1]. The field is
  positive inside the ground, and its zero is the relief's surface. The pull makes a voxel over the height need
  stronger noise to be solid than a voxel under it needs to be air, which holds floating rock down (with a pull of 1
  the survey counted 2.7 to 6.3 times the floating pieces). A voxel takes the field only in its column's band
  (`FVoxelRelief3D::InBand`): the amplitude over 0, H - Z at most the reach and (Z - H) x `AboveHeightPull` at most the
  reach, the reach being Amplitude x (1 + |Bias|) of that column (`FVoxelRelief3D::Reach`). A chunk whose Z range no
  column's band reaches samples no noise.
- **The amplitude per column** (`FVoxelColumnHeights::ReliefAmplitudes`) is the product of the setting's amplitude, the
  region mask, the slope weight, the sea term and the keep weight:
  - the region mask (`FVoxelRelief3D::RegionMask`): M = 0.5 + 0.5 x a two-octave 2D fBm at the column, through
    smoothstep(threshold - fade, threshold + fade, M), so a world has outcrop regions and plain ground; 1 with the mask
    off. At the defaults the relief dies away over a few hundred metres at a region's edge; at the one edge looked at in
    a world (`T2_Relief18Masked`) it showed no line or step;
  - the slope weight (`FVoxelRelief3D::SlopeWeight`): from `MinSlopeWeight` on gentle ground to 1, a smoothstep of the
    height's slope (its gradient's length) from `SlopeWeightStart` to `SlopeWeightFull`: crags on cliffs, less on
    meadows (half the amplitude at the defaults); 1 with it off;
  - the sea term (`FVoxelRelief3D::SeaKeep`): with `bSuppressUnderSea` and a water level, (H - the level) over
    `WaterMargin`, clamped to 0..1; else 1;
  - the keep weight: what stands on the height keeps the relief away from it, so a road, a pad, a river or a lake is
    not buried, blocked or left hanging. It is the product of 1 - the profile of each conditioning zone (a POI's pad),
    1 - the conditioning lines' largest profile (a road, a trail, a hand-placed line), 1 - smoothstep(0.5, 1, the
    valleys' largest carve weight) (a valley's floor and its river), and smoothstep(0, `WaterMargin`, the distance to
    the nearest water body's footprint) (a lake, a pond, a river reach; `FVoxelWaterLevels::GetDistanceToBodies`,
    `WATER_SYSTEM.md`) (`FVoxelRelief3D::KeepFromTerms`). Each kind fades over what it already has: a zone and a line
    over their own falloff, a valley over its carve weight, water over `WaterMargin`. A chunk's table is built once
    (`FVoxelChunkReliefColumns`, from the request's zones, the chunk's line segments and valley columns and the
    request's water bodies); `FVoxelRelief3D::KeepAt` gives the same weight at a point. On a relief world a chunk's
    request gathers the water bodies over its box grown by `WaterMargin`, so a chunk near a body carries it though its
    own water is one level. A reader of the chunk's voxels must weigh a column with the same bodies: the water it hands
    `KeepAt`, `AmplitudeBoundAt` and `FVoxelSurfaceQuery::GenerateVoxelAt` is gathered over its points' box grown by
    `WaterMargin` (`FVoxelRelief3D::GrowWaterGatherBox`, which the request's gather uses too). Scatter's is
    `UVoxelChunkManager::GatherWaterLevelsForChunkReader`: the chunk's box grown by two voxels (the points on and past
    its faces) and, on a relief world, by the margin (`Streaming.Relief3D.ReaderWaterNearLake`: a lake 300 uu past a
    chunk's face, the reader's amplitude bound and voxels the chunk's and its neighbour's).

  `FVoxelRelief3D::AmplitudeBoundAt` is the product without the slope weight and the sea term, the most a column's
  amplitude can be, for the readers that need a column's reach at a point (scatter).
- **The density.** In the band, within the density's reach of the relief's surface (|Field| under
  `VOXELGEN_DENSITY_REACH_VOXELS`, 8.07 voxels), the density is the field over the length of its gradient
  (`FVoxelRelief3D::GradientDivisor`, clamped to 0.25 .. sqrt(65)), so it ramps across the relief's surface whatever its
  slope, as the steep face's density does across a steep face. The gradient (`FVoxelRelief3D::FieldGradient`), with P
  the pull over the height and 1 under it, is (P x Hx + A x Nx, P x Hy + A x Ny, -P + A x Nz): the height's gradient from
  the column (`FVoxelColumnHeights::HeightGradients`), the noise's by central differences of the voxel's six
  neighbours, the amplitude's own gradient left out; over the height the pull scales the height's horizontal terms as
  it scales the vertical one. Beyond the density's reach the density is the field alone, saturated either way. The CPU
  generator samples each noise position of a chunk once (the chunk and a voxel beyond each face); the shader samples a
  voxel's noise once, and its six neighbours' only within the reach.
- **Materials.** In the band the depth a material reads is the depth under the relief's surface, not under the height
  (`FVoxelRelief3D::MaterialDepthVoxels`): within the density's reach, the field over its gradient's length and the
  voxel size where the surface faces up, and at least 64 voxels (`VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS`) where it faces
  down; beyond the reach, the field over the voxel size. So a knoll's top takes the surface material, ground the relief
  carved exposes no deep one, and an overhang's underside takes the deep material. The biomes' materials, the height
  rules, the legacy path and the ores read it: ore can show on an overhang's underside, as on a cave wall. The
  underwater material test and the caves' seal under a sea keep the height's test against the level.
- **Caves.** In a column whose amplitude is over 0, every voxel's cave depth, in the band and under it, is the depth
  under the height less Amplitude x (1 - Bias), in voxels (`FVoxelRelief3D::CaveDepthVoxels`): the depth under the
  lowest ground the relief can make there. Under the height the field is never less than the vertical distance less
  Amplitude x (1 - Bias), so a cave stays its layer's minimum depth under the relief's surface and none opens into the
  relief's hollows; it takes no noise sample and is continuous across columns as the amplitude fades. Where the
  amplitude is 0 nothing changes. This departs from the design's wording, the lesser of the depth under the height and
  the field, which let a cave lie one or two voxels under a hollow at the band's edge (579 carved voxels in the test
  that found it); under D232 (a) it stands as built, put to the user with the default on 2026-12-10 and not
  objected to, the user's word asked again before the terrain variety line lands. Its size: a cave starts Amplitude x
  (1 - Bias) deeper under a relief column, the column's amplitude at a bias of 0 (at most 18 m at the defaults, about
  6 m on average over the columns with relief, 607 uu, against 11.4 m with the region mask alone) and up to two
  amplitudes at a bias of -1; a layer with a
  `MaxDepth` keeps its thickness, its whole range moved down by the same distance. In the timing
  test's near-surface chunks with the region mask off the caves' work fell from about 6.1 ms a chunk to 0.7 ms, so
  relief ground has far fewer caves near the surface.
- **The single-voxel reader and the window.** `FVoxelSurfaceQuery::GenerateVoxelAt` gives a chunk's voxel on a relief
  world (the field, its gradient and the two depths; `Generation.Relief3D.VoxelAtMatchesChunk`), and scatter reads it
  past a chunk's faces. `IVoxelWorldMode::GetReliefReach` gives the reach under the height and over it (the reach over
  `AboveHeightPull`); `GetSurfaceRange` and the plane's and the island's `GetWorldBounds` widen by it, and so does the
  edit-merged rung's window about the height, so the LOD slab and the map's and the far field's altitude ranges hold
  the relief's ground.
- **The CPU and the GPU** run the same arithmetic in the same order (`Relief3D.ush`, `GPU_PIPELINE.md`;
  `Generation.GPUvsCPURelief3DParity`).
- **Saves.** Every member of the settings but `FarFieldRockShare` (the far field's look, no voxel) is part of the
  terrain shape's line (`FVoxelRelief3DSettings::DescribeGeneration`), so the fingerprint's `TerrainShape` term changes with any of them and a save made with other settings is refused; an
  asset with the relief ticked and an amplitude of 0 is the plain world. `GenerationVersion` does not move.
- **Scatter** reads the voxels, smooth and block; nothing grows under a roof the relief made (`SCATTER_SYSTEM.md`, "The
  3D relief").
- **What reads the relief** (the plan's T2b, D223 (a) and D233, 2026-12-11). The natural surface stays the height; the
  generated rung answers with the relief, reader by reader, as it answers with the block top on a block world. Two
  primitives sit beside the height:
  - **The relief's top**, `FVoxelSurfaceQuery::GetReliefTop` (a `FVoxelReliefTop`: the top's Z, the height, the
    column's amplitude and a normal): a walk down the voxel grid's own Zs (the world origin's Z plus a whole number of
    voxels) from the column's reach above the height, then a bisection inside the cell where the voxels cross from air
    to solid, so the top lies where a chunk's mesh has its ground; ground thinner than a voxel that the grid misses is
    not ground. It is the highest crossing on the column, a floating rock's top included (as scatter's column scan takes
    the topmost crossing), and under an overhang it is the roof's top, not the floor; a caller that needs the floor
    reads the voxels. Where the column's amplitude is 0 (a pad, a road, a water body, a valley's floor, outside the
    mask) it is the height bit for bit. Its normal is the field's gradient at the top where the amplitude is over 0, the
    height's gradient elsewhere. A column's amplitude is computed one way everywhere,
    `FVoxelSurfaceQuery::GetReliefColumnAmplitude` (the bound times the sea term times the slope weight from four
    columns a voxel away, as `GenerateVoxelAt` computes it), and the water a reader passes holds every body within
    `WaterMargin` of the point (`FVoxelRelief3D::GrowWaterGatherBox`). It costs about 3.3 us a column against 0.26 us
    for the height (`[ReliefTopTiming]` in `Generation.Relief3D.Timing`, 10,000 columns of the default world, 59 % of
    them with the relief). Tests `Generation.Relief3D.Top.*`: the topmost crossing of generated chunks within half a
    voxel on 99.5 % of the columns and within one on all, roofed columns among them, far from the origin and at voxel
    sizes 75 and 100.
  - **The field at a point**, `UVoxelChunkManager::IsUnderGeneratedGround`: whether the voxel generation makes at a
    point is solid (`GenerateVoxelAt`, the caves included, no edits, no voxel trees, no biome hint: G372).

  On the chunk manager (game thread): `GetGeneratedSurfacePoint` is the relief's top where `HasGeneratedRelief` is
  true (a plane or an island whose world mode has the relief; on a block world it is the made top) and the height
  elsewhere, bit for
  bit as before; `GetGeneratedHeightPoint` is always the height, for the readers that stay on it;
  `GetGeneratedReliefTop` gives the top with its amplitude and normal, gathering the conditioning over the column and
  its neighbours a voxel away and the water within the margin. `QuerySurfacePoint`'s generated rung samples at the top
  (`SampleSurfacePoint` with the grid's origin Z), its normal, slope and material read there; the natural rung stays
  at the height. The development switch `voxel.Relief.ReadersOnHeight 1` (not in Shipping) makes `HasGeneratedRelief`
  false, so every reader answers with the height: the before of an alternated measurement in one editor. Every reader
  asks `HasGeneratedRelief`, never the switch.

  | Reader | Gets | Why |
  |---|---|---|
  | The spawn search (`FVCTerrainQueryHelper::FindSpawnablePosition`), the bench's and the `vox.*` commands' ground, a dungeon entrance's shaft | The relief's top, through `GetGeneratedSurfacePoint` | They stand something on the ground; a dungeon's entrance is on its pad, where the two agree |
  | The navigation grid beyond the loaded chunks (`UVoxelSurfaceNavigationSubsystem::HeightForCell`, `ProjectToSurface`) | The relief's top | A path over unloaded ground meets the ground the voxels will have; measured within 1 % (`SURFACE_NAVIGATION.md`) |
  | The PCG surface sampler beyond the loaded chunks | The height | Its bulk cost: a sample at the top is 4.39 us against 1.76 us, 2.49 times, on the game thread (`PCG_BIOME_DECORATION_SETUP.md`); its points there stand at the height on a relief world, G375 |
  | `GetSurfaceOrSeaLevel` | The relief's top against the water's level (D233, 5) | Its callers use the answer as a level: a pool the relief carved under the sea answers with the sea |
  | The arrow in a chunk with no cooked collision | The field at a point | An overhang has air under its roof and a cliff's face stands over the height (`CHARACTER_SYSTEM.md` in VoxelCharacterPlugin) |
  | The normal and the slope of a surface sample (`SampleSurface`) | The field's gradient at the top (D233, 4) | The ground's own slope |
  | Scatter's slope and face tests | The voxels (D233, 6) | They read the density; a few relief faces read gentler than they are (G373) |
  | The descent prefetch's ground under the camera (`GetDescentPrefetchGround`) | The height raised by the relief's reach above (D233, 1), on a block world a voxel more, since a top face stands up to a voxel over its layer | No walk per frame; the window stops over the highest ground the relief can make |
  | The viewer's altitude over the ground that sets the far field's hand-over | The height (D233, 2) | The user's decision with the five others; the hand-over itself reads as a change of detail (D224's evidence) |
  | `GetSurfacePointAt` | The natural rung, the height (D233, 3) | It is the natural surface; a caller that stands something on the ground calls `GetGeneratedSurfacePoint` |
  | The tree injector (block worlds only) | The made top | A tree stands on the ground its chunk has ("The 3D relief on a block world"; `Streaming.Relief3D.Readers.TreesAndRelief`) |
  | POI siting and the POI search, roads, the hand-placed line and water body, hydrology, the valley network, the climate and the biome blend, a smooth world's map tiles, the water tiles' audit | The height | Their conditioning or footprint suppresses the relief where they stand; a POI with no pad emits a zone of strength 0 that does (`POI_SYSTEM.md` in VoxelWorldPOI) |
  | The editor's cave view (`FVoxelCaveQuery::SampleCaveDensityAt`) | The column's amplitude | It reads the cave depth the generator reads (G368, fixed; it takes no conditioning and no lakes, so beside a pad or a lake it can show deeper caves than the generator) |
  | The far field's terrain patches | The height shifted to the relief's mean surface, and a share of rock where a world sets one | D224, below |
  | A block world's far field patches and map tiles whose samples lie at most a quarter of `Wavelength` apart (`FVoxelRelief3D::Resolves`) | The made top | D435: the picture has the blocks' hollows and knolls; with samples farther apart the tops would be points picked out of the noise |
  | The cave entrances' rule (`FVoxelCaveEntrances`) | The relief's top, on a block world too | The rule is the smooth world's; on blocks its ground can lie up to a block from the made top (G595) |

  The far field (D224 (a), decided by the user on 2026-12-11). A terrain patch's altitude is the relief's mean
  surface, the field's zero with the noise at its mean (`FVoxelRelief3D::MeanSurfaceZ`: the height plus the column's
  amplitude times the bias, divided by the pull for a positive bias; the height itself at a bias of 0), and where the
  column's amplitude is over 0 its material mix takes a share of rock, `FarFieldRockShare` x min(amplitude /
  `Amplitude`, 1), the rock being the material generation writes on the relief's underside there; the rock takes the
  mix's second place only when that place is empty or holds less (`LOD_SYSTEM.md`, "The Far Field"). The share's
  default is 0 (a world that wants the rock sets it): at 0.5 the rock moved about a fifth of the land by about 4 levels
  of 255 for a patch build 43 % slower. With the share and the bias both 0, the defaults, the far field computes no
  column amplitude and builds bit for bit as before (`Streaming.Relief3D.FarField.OffIsFree`).

  `vox.World` prints the relief's top, the height and the column's amplitude on a relief world. The costs on the
  default world against the readers on the height, alternated in one editor: the chord bench 0.95, 0.92 and 0.92 of
  the base (P50, P95, P99); the worst spawn search: the first measure, on the spawn search's first T2b build, 2.22
  times at the sea start, over the budget of twice, accepted; the final code 1.76 times (37 us more); the respawn
  search 0.99 to 1.03 (G376 for a world with roads); the start
  to the pawn standing +28 ms (1 %, inside one arm's 44 ms spread); the navigation grid's cold routes within 1 % at the
  medians; CPU generation a chunk +0.5 %. A world without the relief, smooth or block, and a planet answer every reader
  as before (`Streaming.Relief3D.Readers.OffIsFree`), and its voxels, meshes, map and scatter are unchanged; a relief
  world's voxels change only under a POI with no pad. Every call site of the ladder and what it got:
  `Documentation/TerrainVariety/T2_LADDER_READERS.md` at the project root.
- **The survey.** `voxel.World.Relief.Survey` counts the rock that floats: on a lattice of sites over a window it
  generates each site's chunks on the CPU with the world's own requests and counts the solid pieces joined to nothing,
  in the open by size and in caves (`Documentation/EDITOR_CONSOLE_GUIDE.md`). On the candidate worlds of the plan's T2a,
  per square kilometre in the open (under 8 voxels, 8 to 64, over 64): the relief everywhere at 18 m 42.6, 37.7, 8.1;
  with the region mask 13.0, 11.4, 1.1; with the mask and the slope weight at a floor of 0.25 0, 0.3, 0; at 0.5 (the
  default) 0.8, 0.5, 0; at 0.75 3.8, 3.8, 0.3; the plain world 0, 0, 0.
- **The cost.** CPU generation a chunk against the same world with the steep face's density alone, over the default
  world's sample (`Generation.Relief3D.Timing`, `plane_world_*`), with the caves and without them: the region mask
  with the slope weight at 0.5 (the default) +0.5 % and +12.1 %; at 0.25 +1.4 % and +7.0 %; the mask alone +0.0 % and
  +18.7 %. With the caves the relief's noise is paid back by the caves it pushes deeper; without them the default is
  within the plan's 15 % budget. The relief everywhere (no mask) costs +75.6 % without caves (G367). A block world's
  cost is in "The 3D relief on a block world".
- **The overhang survey** (the plan's T6a, for D229's target of a cliff of 30 m or more with an overhang a player can
  walk under). `voxel.World.Relief.Overhangs` finds the cliffs of a window and a walk on foot from each one's foot to a
  place under its rock (`Documentation/EDITOR_CONSOLE_GUIDE.md`); the core is `FVoxelOverhangSurvey` in VoxelGeneration,
  the console feeds it the world's own readers. Its definitions, working ones of D229's words, the user judging the
  place on its shot and its walk:
  - A **cliff**: on a lattice of the columns' relief tops (`FVoxelSurfaceQuery::GetReliefTop`, 300 uu apart), the
    columns joined by their 8 neighbours each with a top 30 m or more over a foot within 20 m horizontally; a column
    whose water stands over its top is no foot, so a drop into the sea is no cliff. Each cliff keeps a start in each
    tile of 60 m it covers: the pair of top and foot of greatest drop there.
  - **Under its rock**: a cell where every column within 2 m has rock within 15 m over the capsule's top.
  - **Walked under**: a route of the pawn's capsule (radius 34 uu, half height 88 uu) on a lattice of 25 uu by
    `FVoxelCaveRoute::Search` with the route's support, fall and gap rules, from the start's foot under the open sky to
    such a cell, in a box about the cliff. The open rule reads the terrain's field alone, with no caves and no cave
    entrances, so the overhang is the relief's and a closed hollow or a tunnel is none
    (`VoxelWorlds.Generation.Overhangs.WalkUnder`, `.Heightfield`); a 29 m drop and a 31 m drop over 25 m are no
    cliff (`.Cliffs`); a start in each tile, the tiles on multiples of 60 m from the world's origin, is `.Starts`.
  - **The rules of the walk** (`hold=`, `FVoxelOverhangParams::bHold`). Since the plan's T6a route search the default
    is `hold=1`, the route's hold rule set (`CAVE_SYSTEM.md`, "The route"): a support of 1.25 m, a cell stood on with a
    floor within 0.5 m and every column within the capsule's radius and 0.34 m floored within 1.5 m, gaps of 0.5 m, the
    goal a cell stood on, and the stencil every cell the capsule touches above the step height. `hold=0` gives the
    reference rules (the support 1.5 m, falls of 1 m, gaps of 1.5 m). A ledge 3 cells wide beside a chasm is walked by
    the reference rules and not by the hold set, one 7 cells wide by both (`.Ledge`).
  - A cell under a water surface is neither open, nor a floor, nor a roof. A walk can still stand over water shallower
    than the support (1.5 m) and over the few cells the gap rule lets stand on no floor; its file counts those cells
    (`on_water_cells`). The walk file is in the route's shape, so `vox.WalkRoute` walks the pawn along it and back.
  - The survey reads the terrain's field, not the played world: a cave or a tunnel can cut a walk it finds, and under
    `hold=0` the walk's support rule can accept a line the pawn does not keep (G455; under the hold set every walk the
    pawn walked was held). A walk found is proven only by the pawn's walk in the play. Two runs on one window write the
    same cliffs and walks.
  - **What it writes.** A cliff's walk reads `found`, else `capped` when a start capped, else `untried` when a start was
    not tried, else `none` (a start's own label is `not_tried`). `max=` (200) caps the walks tried: the starts past it
    are left untried, and the targets' judge then reads the cliff as undecided. The survey file and each walk file
    carry `hold`, `stand_cells`, `margin_m` and `edge_depth_cells`, each walk file `exposed_path_cells` and, under the
    hold set, `stencil_cells` and `stencil_step_m`. A walk file carries `hold` inside `params` only, so `vox.WalkRoute`
    walks it closely only when given `close=1` (G465). A cliff whose foot lies under the sea is listed and its starts
    tried with no wet cell refused, though a column under water should be no foot (G463).

  On VoxelDemo's two candidates (the plan's section 9, T6a): the relief candidate has 4 cliffs of 30 m within 2 km and
  no walk at the default definition, one at `under=1`; the candidate with relief per region has a walk under cliff 5,
  443 m from the spawn; VoxelDemo before the plan's T6c had no cliff of 30 m. Under the hold set (the plan's T6a route search) the
  regions candidate's 22 starts within 2 km at 30 m give no walk (12 of them with their feet under the sea); at
  `cliff=20` one, under cliff 70 (a drop of 20.97 m, 409 m from the spawn, walked there and back with no fall, the rock
  3 m over the pawn's head), which the plan's D256 takes as the cliff target there; within 4 km 27 walks at 30 m, all
  3.7 to 4.0 km from the spawn. Since the plan's T6c (D262) the regions candidate is VoxelDemo's own world
  (`VoxelDemoTerrainShapeConfig`), and `Scripts/qa/demo_targets.py` reads the same walk under cliff 70 there.

### The 3D relief on a block world

Since the terrain variety plan's T7a (D435, D446) a plane or an island meshed as blocks generates the relief its terrain
shape turns on. The field, the noise, the mask, the keep weights, the band's bound and the shader are the smooth
world's. The steep face's density stays off (D263): blocks have no steep-face mesh for it to mend, and a block world that
turns it on gets a settings warning. The relief is off by default.

- **The made top.** What stands on a block world's ground, or draws it, reads the top face of the highest block that
  generation makes solid on the column, `FVoxelSurfaceQuery::GetReliefBlockTop`: the walk of `GetReliefTop` down the
  grid's own layers, read at the column's corner, with no bisection. A roof over a hollow and a floating piece are tops
  too. Where the column's amplitude is 0 it is the block top of the height. It equals the generated chunks' highest solid
  block on every column tested, 4,096 in each of 13 cases (`Generation.Relief3D.BlockTop.MatchesChunk`). It reads no cave,
  no entrance and no tree. `GetReliefBlockTopNoNormal` is the same walk for the readers that shade from their own
  samples.
- **The readers.** On the chunk manager `HasGeneratedRelief` is true, and `GetGeneratedSurfacePoint`, `GetGeneratedReliefTop`
  and the generated rung of `QuerySurfacePoint` answer with the made top: the normal up, the slope 0, the material and
  biome of the surface layer at the top block, so two points of one block answer alike. That material differs from the
  block's own where generation gives the top block the layer under the surface's (36 of 2,048 columns in the test). The
  edit-merged query's window grows by the relief's reach, with `voxel.Relief.ReadersOnHeight 1` too: at a reach of 64
  voxels and chunks of 32 a column that walks the whole window reads up to three times the voxels, a cost that was not
  measured. While a column's upper chunk is not loaded yet, that query can take the loaded chunk's top boundary for
  ground (G593). The table above says what each reader gets.
- **Trees, grass and rocks** stand on the made ground (`SCATTER_SYSTEM.md`, "Voxel Tree Injection" and "The 3D relief").
- **The far field and the map** draw the made top where their samples lie at most a quarter of `Wavelength` apart
  (`LOD_SYSTEM.md`, "The Far Field"; `MAP_SYSTEM.md`, "Color Generation"). A smooth world keeps D224 and D233.
- **The brooks** are laid on the height. `voxel.Water.Hydrology.Survey` counts their edges against the made ground too
  (`WATER_SYSTEM.md`, "A footprint's edges").
- **Saves.** A block world with the relief has the fingerprint's `TerrainShape` term, so a save made before the relief was
  turned on, or with other settings, is refused.
- **The CPU and the GPU** agree to a density step. At the solid threshold one step is a whole block that one machine has
  and the other has not (G594), so the parity test's block cases allow at most 8 such voxels a chunk and count them:
  0 in all three cases. A dedicated server on the CPU and a client on the GPU had none in 129,024 blocks at each of four places.
- **The settings warnings** (`UVoxelWorldConfiguration`): a planet whose terrain shape turns on either setting, and a
  block world whose terrain shape turns on the steep face's density, each generate without it and say so.

What the amplitude does on a block world, on one seed with blocks of 75 uu, the region mask and the slope weight on. The
first five rows are the plan's spike's counts over 2 km square (`Documentation/TerrainVariety/T7A_BLOCK_SPIKE.md`, section
4.2; the floating pieces were counted again and are the same). The rest compares each world with one without the relief:

| | 900 uu | 1800 uu | 3600 uu |
|---|---|---|---|
| Columns whose top moved | 30.3 % | 39.2 % | 45.7 % |
| How far, in blocks | -8 to +4 | -14 to +10 | -23 to +21 |
| Columns with an overhang in the open | 4 | 2,817 (0.04 %) | 85,014 (1.2 %) |
| Open roofs of 1 or 2 blocks | 2 of 4 | 1,125 of 2,818 | 14,253 of 86,539 |
| Floating pieces per km2 | 0 | 0 | 30.4 |
| Chunks in the window at the start (981 without) | 1,045 | 1,099 | 1,210 |
| Triangles at the start (3.716 million without) | +2.7 % | +7.0 % | +15.8 % |
| CPU generation, every chunk, caves on | +6.8 % (+0.3 %) | +1.7 % | +8.2 % (+0.6 %) |
| CPU generation, the changed chunks, caves off | +14.8 % (+8.7 %) | +16.3 % | +28.6 % (+22.8 %) |

In brackets, the difference less the one of the chunks the relief does not change, the control for the machine. A single
cheap chunk can cost up to 2.28 times as much at 1800 uu and 2.73 times at 3600. The voxel systems' memory rises by 37
MB at 1800 uu. The frame's cost on a 400 m flight is not settled: sixteen pairs on a shared machine kept no sign. One
read of the made top on ground that is not loaded costs about 3.3 times the height's (`SURFACE_NAVIGATION.md`). The whole
record is the plan's section 9, "T7a: the 3D relief on block worlds".

---

## Relief per region

A heightmap world can have gentle ground, rugged ground and terraced ground side by side (the terrain variety plan's
T3, `Documentation/TERRAIN_VARIETY_PLAN.md` at the project root, section 6.4, D225, D234). The settings sit on the
world's biome configuration beside continentalness (`BIOME_SYSTEM.md`), each off by default; a configuration with all
three off generates the bits it did.

- **The erosion field** (`bEnableErosion`). A second field beside continentalness: a 2-octave Simplex field
  (`FVoxelNoise::MakeFieldParams`, seed the world's plus `ErosionSeedOffset`, 3456; `ErosionNoiseFrequency`, 0.00001)
  at (X, Y, 0), equalised through the climate fields' CDF when `bEqualizeErosion` (on by default), so a band of its
  [-1, 1] is that share of the world (`FInfinitePlaneWorldMode::SampleErosion`, `FVoxelBiomeSnapshot::ShapeErosion`).
  It reads neither the height nor the climate nor the biomes, so nothing is circular (D225). Three curves over it: the
  height scale multiplier (`ErosionHeightScaleCurve`; default keys (-1, 0.35), (0, 1), (1, 1.6): gentle under 1, rugged
  over it), the ridge weight (`ErosionRidgeCurve`; (-1, 0), (0.2, 0), (0.7, 1), (1, 1): 0 the terrain noise as the
  world sets it, 1 its ridged form, between them a blend) and the shape weight (`ErosionShapeWeightCurve`; (-1, 1),
  (1, 1): how far the shape curve acts, D234).
- **The shape curve** (`bEnableNoiseShape`, `NoiseShapeCurve`). The hill noise's value, in [-1, 1], through a curve
  before it is scaled into a height: steps in the curve give terraces and mesas. The default keys (-1, -1), (1, 1) are
  the identity, so terraces come from a world's own curve. The output is not clamped: a curve may reach past [-1, 1].
- **The tables.** The four curves are always baked to 256 samples over [-1, 1] (`VOXELGEN_FINE_CURVE_SAMPLES`, sample i
  at -1 + 2 i / 255; `FVoxelCurveBake::Bake`): a height scale sample is clamped to at least 0, a ridge or shape weight
  sample to [0, 1], the shape's samples are left as they are, and a curve with no keys bakes to its identity (1, 0, 1,
  the input). The lookup (`FVoxelCurveBake::Eval`) clamps its input to [-1, 1] and lerps between neighbouring samples,
  so a key falling between two samples is spread over one sample's spacing (2/255).
- **The height.** One function makes a heightmap column's natural height,
  `FInfinitePlaneWorldMode::SampleTerrainColumn`, called by every CPU reader (the plane's `SampleTerrainHeight`, the
  island's height before its falloff, a chunk's column pass `FVoxelColumnHeights`, the valley network's ground), and
  the density shader's `GpuHeightmapHeightAt` makes the same operations in the same order (`GPU_PIPELINE.md`; a world
  with neither the field nor the shape gets the shader's variant without them, its height step the one from before
  them, "The variant"):
  1. C, the shaped continentalness, and its height offset and scale (`ComputeEffectiveTerrainParams`).
  2. E, the shaped erosion (0 with the field off), and the three tables at E: EroScale, Ridge and Weight (1, 0 and 1
     with the field off).
  3. N0, the terrain noise as the world configures it, and N1, the same noise with the ridged flag forced on: N is N0
     where Ridge is 0 or less, N1 where it is 1 or more, else N0 + Ridge (N1 - N0); only the forms needed are
     evaluated. On Simplex N1 reads the turned gradient table (`NOISE_LIBRARY.md`, "Creases"; D235), as N0 does when
     the world itself is ridged; a plain N0 reads the classic table.
  4. With the shape curve on, N + Weight (Shape(N) - N) (`ApplyNoiseShape`; skipped where Weight is 0 or less).
  5. SeaLevel + (BaseHeight + Offset) + N ((HeightScale x ContScale) x EroScale); with the field off the last
     multiplication is not made.

  Then, as before, the island's falloff, the valleys, the conditioning lines and zones. With the field and the shape
  off the function runs the operations it ran before either existed (`Generation.TerrainRegions.OffIsFree`).
- **The bounds.** `GetTerrainHeightBounds` multiplies the noise's amplitude by the snapshot's gain
  (`FVoxelBiomeSnapshot::GetTerrainNoiseGain`: the height scale table's largest sample with the field on, times the
  shape table's largest magnitude when that is over 1 with the shape on; exactly 1 with both off, when the
  multiplication is skipped), so the bounds still hold every height the generator can make
  (`Generation.TerrainRegions.Bounds`).
- **A biome's range of the field** (`FBiomeDefinition::ErosionRange`, default the whole field): it gates the biome's
  weight as its continentalness range does, and only on a world with the field (`BIOME_SYSTEM.md`, "Selection and
  blend"), so a rugged region can be a rock biome.
- **What reads it.** The height's readers (the far field, the map, the surface queries, POI placement and the pads,
  the roads, the valleys, the hydrology) read the height above, so they read the new terms with no change of their own.
  The erosion value travels with the height where a biome is chosen: `FVoxelColumnHeights::Erosion` for a chunk's
  blend, `FVoxelClimateSample::Erosion` from `FVoxelSurfaceQuery::QueryClimateAt`, and the surface conditions and the
  surface material mix sample it as generation does (`Biome.ErosionRange.ClimateMatchesGeneration`). The editor's
  field viewer has an `Erosion` field (`EDITOR_TOOLS.md`) and `voxel.World.HeightProfile` logs `cont=` and, on a world
  with the field, `ero=` at each point.
- **The world kinds.** Erosion and the shape curve act where the height is this function: the plane and the island,
  smooth or cubic (a block world shares the function). A planet ignores them: `FSphericalPlanetWorldMode` and the
  shader's planet branch read neither, the biome blend on a planet reads no erosion range
  (`FVoxelBiomeSnapshot::GetBiomeBlendWithoutErosion`), and the world configuration's settings check
  (`CollectSettingsWarnings`) adds one warning naming what is on and ignored. The fine bake of the continentalness curves (`BIOME_SYSTEM.md`) is a table's size and applies to
  every world kind.
- **Saves.** The fingerprint gains `TerrainRegions=1:<hash>` (`UVoxelBiomeConfiguration::DescribeTerrainRegions`: the
  fine bake on every world; the field's settings and its three tables' hash, and the shape table's hash, on a heightmap
  world only, so turning them on for a planet refuses no save). `GenerationVersion` does not move. A heightmap world
  that reaches the ridged form on Simplex (its terrain noise ridged, or its erosion field on with a ridge curve over
  0 somewhere: `FVoxelWorldModeFactory::ReachesRidgedNoise`, `UVoxelBiomeConfiguration::ErosionReachesRidgedForm`) also
  gains `RidgedNoise=2`, right after the regions term, since the turned gradient table gives it other voxels (D235); a
  planet, a plain world, a ridged world on another noise type and a ridge curve of 0 have no term, and their saves load
  as before.
- **Tuning.** A shape curve's step is in the hill noise's units, so its height in metres follows the local height scale
  (continentalness's and the erosion's multipliers): on the plan's candidate world one curve gave 26 m cliffs where
  continentalness was high and 5 m benches where it was low. The candidate's final curve, twenty levels 0.1 of the noise
  apart with risers 0.03 wide, gave steps of 7 to 13 m; its values are in the plan's section 9 (T3) and the shots in
  `Documentation/TerrainVariety/` (`t3_*`).
- **Known.** Since D235 the two forms are two different fields on a Simplex world (the plain form on the classic
  gradient table, the ridged on the turned), so where the ridge weight is between 0 and 1 the blend lays one over the
  other rather than reshaping one field. On the plan's candidate at its blend band's site the height's standard
  deviation over a 50 m square fell from 651.2 to 543.7 uu (0.835 of before), and over a 2 km grid rose from 3433.6 to
  3812.8 uu (1.110); the shots show no seam and no second relief over the gentle ground, and the user accepted the
  look (the plan's section 9, D235's result). The ridged form's long straight creases (G378) are gone; short straight
  crests of tens of metres that end in bends stay (`NOISE_LIBRARY.md`, "Creases"; G446). The cost against the plan's
  budget is G377: about 0.2 ms more a chunk on the CPU with the field on, +20 % of the cheapest chunk (the heightmap
  alone) and, by arithmetic, 1 to 4 % of a full one.

---

## The underground depth

A heightmap world can go deeper than its lowest ground (the terrain variety plan's T5c, D228;
`Documentation/TERRAIN_VARIETY_PLAN.md`, section 6.7). Today's bound already lies under the deepest sea bed the height
can make (with the 3D relief, under its reach too); an underground depth lowers it further, and the lowered bound is
the world's **floor**.

- **The setting.** `UVoxelWorldConfiguration::UndergroundDepth`, in metres, 0 by default.
  `FVoxelWorldModeFactory::GetUndergroundDepth` turns it into uu, clamped to 0 to 1000 m, on the plane and the island,
  smooth or block (the plan's T7a, D435); on a planet it is 0, and a depth set there is ignored with one settings
  warning. `Create` hands it to the world mode (`SetUndergroundDepth`).
- **A depth of 0.** The world has no floor: a cave layer that reaches under the bound opens the bottom, and a player who
  walks into the hole falls out of the world, dies and respawns on the surface. Two warnings at the world's start name
  the layers likely to do it: those with no greatest depth, and those whose greatest depth passes the bound, judged from
  one reference height for the whole world's ground (`CAVE_SYSTEM.md`, "The floor").
- **Two bounds.** `GetWorldBounds().MinZ` is lowered by the depth: the streaming window's clip follows it with no
  change to the LOD strategy (`LOD_SYSTEM.md`, "The Vertical Window"), and so do the out-of-world line, the cave
  entrances' walk and the world report's "terrain Z". `GetSurfaceMinZ` is the lowest ground, the bound a world at a
  depth of 0 has, exactly (the plane and the island keep it from before the depth is taken off,
  `GetSurfaceWorldBounds`): `GetAltitudeBounds`, the map's depth shading (`UVoxelMapSubsystem::GetHeightmapShadingMinZ`),
  the island's boundary wall and the far field's logged minimum read it. The far ocean reads no Z. `GetFloorZ` is
  `GetWorldBounds().MinZ` too: the plane and the island keep it, worked out again by each setter whose state the bounds
  read, so the readers that ask per voxel or per chunk (the single-voxel reader, `FillGenerationRequest`) do not work the
  bounds out on every call (on VoxelDemo's terrain with biomes that was about 0.1 microseconds a call, 15 % of the
  single-voxel reader's time under the ground).
- **At the floor.** The caves fade out over the 8 voxels above it and nothing carves under it (`CAVE_SYSTEM.md`, "The
  floor"); a player's edit under it is refused (`EDIT_LAYER.md`, "A player's edit under the floor").
- **Saves.** Over 0 the fingerprint gains `UndergroundDepth=<metres>` (the clamped value), after the cave terms.
  `GenerationVersion` does not move. `Scripts/setup_demo_world.py` takes `underground_depth`. A block world whose asset
  already named a depth, ignored until the plan's T7a and taken since, has a save from before refused as from a different
  world, as a smooth world's changed depth has: the file is kept, a toast says so and auto-save is held until the next
  explicit save. No tracked world is affected: no tracked block world names a depth.
- **What a deep viewer costs.** On the plan's candidate world (VoxelDemo's terrain with the deep draft, the GPU
  generator) a viewer on the surface holds 1014 chunks and 615 MB at every depth; a viewer at the spike's point 350 m down holds 1108 chunks
  at a depth of 0 and 1278 chunks, 457 MB, at 200 m, with their own layer loaded from 200 m (the plan's section 9,
  T5c). The point measured, Z -36112, is 1.1 m under the 200 m world's floor of -36000; its chunk still holds the floor. The chord bench on the surface at 200 m is within 1 % of the same world at 0 in frame P95.
  On a block world (a copy of `Review_Cubic` with VoxelDemo's caves; the plan's T7a spike, one seed, a loaded machine) a
  viewer on the surface holds the same 981 chunks at 0, 100 and 200 m; at the deepest cave under the start the world at
  200 m holds 134 to 189 chunks more than the world at 0 (13 to 19 %), by the way the viewer came down, and 206 more
  after a minute's walk there, the weakest of these numbers: the walks took different paths in each world.
- **How deep.** 200 m is the deepest measured on blocks; the setting allows 1000 m. A way back up from a deep cave is not
  promised: on the one deep route checked on blocks there is none by single steps, so a player would dig.

Tests: `VoxelWorlds.WorldModes.Floor.Bounds` (the plane and the island, smooth and block, and a relief plane at depths 0
to 5000 m, the kept floor equal to the bounds' minimum at each and after a setter, a planet ignoring it),
`VoxelWorlds.Generation.Caves.BlockDepthKeepsGround` (with the caves off a block world's voxels over the old bound are
the same at 0 and 200 m), `VoxelWorlds.Streaming.Floor.Wall`, `VoxelWorlds.Map.Floor.Shading`,
`VoxelWorlds.LOD.VerticalWindow.Floor` and `VoxelWorlds.Generation.Caves.Fingerprint`.

---

## Mode parity

The heightmap modes have every planet feature that is not tied to the sphere (world modes review §23, milestones
MP1-MP4, closed 2026-10-26). One code path serves every mode in each row; "heightmap" is InfinitePlane and IslandBowl,
smooth or cubic.

| Feature | Heightmap worlds | Planets | Since |
|---------|------------------|---------|-------|
| Terrain past the view distance | The far field to the horizon: a quadtree per root tile on the XY grid (`FVoxelFarFieldPatchKey`), the island's over its bounds with the far ocean beyond (D37), the sea at `WaterLevel`, a cubic world's patches at the block tops; `voxel.World.FarField`, `voxel.World.FarFieldDistance` (2,000,000 uu), `voxel.World.FarFieldHeightmapError` (4 px) | Six cube-face quadtrees (`voxel.World.FarFieldError` 2 px) | MP3 (WM-MP1, D36) |
| The voxel window at altitude | Suspended above three view distances over the ground or the sea under the streaming viewer, only while a far field is on (D38, D41); resumed under 0.85 of it with the camera under it (G49) | The same (`VoxelCutoverAltitude`, `voxel.Stream.VoxelCutover`), the far-field gate included (G78) | MP3 (WM-MP2) |
| Streaming ahead of a fall | The descent prefetch leads the streaming viewer under a descending camera (`voxel.Stream.DescentLead`) | The same | MP1 (WM-MP3) |
| The frame of a teleport | A second streaming pass for the frame's camera after a cut of more than a chunk (`UpdateStreamingForCamera`) | The same, and the far field's second update (F4.3) | MP1 (WM-MP4) |
| Precision far from the origin | Render regions and scatter regions (`voxel.Render.RegionChunks` 16, `voxel.Scatter.RegionChunks`): no float of the world's size | The same | MP2 (WM-MP5, D40) |
| Noise | `FVoxelNoise` / `VoxelNoise.ush` for every field: a hashed split-origin lattice (no period) and the continuous Simplex kernel (G43); `GenerationVersion` 3 | The same (`PlanetGenerationVersion` 6) | MP4 (WM-MP6, WM-MP7, D39) |
| The near layers | Clipped to the terrain's height bounds (D8): a climbing viewer loads no air above them | Capped at the surface slab's top (G52) | MP1 (WM-MP8, no change needed) |
| The world map at scale | The marker cap, the tile-redraw throttle and `voxel.Map.ExploreAllMaxTiles` | The same | MP1 (WM-MP9) |
| The first spawn over the sea | The ring search, then a coarse spiral over the generated surface (`FindPlaneSpawnPointAtScale`) | `FindPlanetSpawnPointAtScale` | MP1 (WM-MP10) |
| Altitude QA tooling | `vox.FlyTo`, `vox.Orbit` (a look-down camera over a point), `vox.World`, the bench's `climb=X:Y[:Alt]` and `descend=X:Y:Alt` | `vox.Planet`, `climb=Lat:Lon`, `descend=Lat:Lon:Alt` | MP3 (WM-MP11) |

The exit check passed on `VoxelDemo`, island M and `Review_Cubic`: each suspends the window once on a
`vox.FlyTo 150000` and resumes it once on the way down, lands walking with no fall-through, and draws the terrain to the
horizon with no stand-in while still; on island M's and the cubic world's chord the far field costs 1.0-1.6 ms of
frame P95.

What stays planet-only is the sphere itself: gravity toward the centre and the gravity frame, the cube-sphere address of
chunks, map tiles and PCG, pad space for POIs and dungeons, orbit cameras around the centre, the sea as a radius, and the
local solar clock.

---

## GPU Implementation

`Shaders/Private/GenerateVoxelDensity.usf` mirrors the CPU generator for every mode (`GPU_PIPELINE.md`):

- **InfinitePlane:** the terrain noise at the chunk's noise origin plus the voxel's offset, continentalness, the
  erosion field's terms and the shape curve ("Relief per region", `TerrainRegions.ush`),
  `NoiseToTerrainHeight` (`WorldModeSDF.ush`), the conditioning lines and zones, then the signed distance to that height. Then, in
  the CPU's order, the biome blend, the caves (`GpuCaveCarve`), materials, height rules, the cave-wall override and
  ores.
- **IslandBowl:** the same height, then `ApplyIslandFalloffToHeight` (`IslandFalloff.ush`, the port of
  `FIslandBowlWorldMode::ComposeTerrainHeight`): the falloff toward `EdgeHeight` inside the island's extent, the seabed
  beyond it.
- **SphericalPlanet** (`SphericalPlanet.ush`, in the chunk's frame): `GenerateChunkSphericalPlanet` per voxel, in the
  same order; the post-passes run along local down and flood inside the sea sphere.

The `VoxelWorlds.Generation.GPUvsCPU*Parity` tests pin each mode and feature (materials, the blend dither, the island
with its seabed, caves with biome overrides and the sea's minimum depth, the four noise types, water, ore variants, the
planet). They need a real RHI: run them in the editor.

---

## Switching World Modes

The world mode is read once, when the world actor initialises its chunk manager (`AVoxelWorldActor::InitializeVoxelWorld`);
changing it means reinitialising the world. A runtime configuration override, `-VoxelConfig=<path>` on the command line
or `voxel.World.ConfigOverride`, replaces the placed configuration at initialisation, so a review or benchmark can
switch world mode or meshing mode without editing the map; its saves are kept apart (the save key carries the
override configuration's name).

---

## Performance

On the demo's geometry (voxel 75 uu, 64-voxel chunks, view distance 40,000 uu) a plane holds about 1,000 chunks
settled at the spawn and 1,100-1,200 at peak while streaming; an island streams the same window over its footprint
(a small island, 0.8 km across, is wholly resident with about 1,000); a cubic world holds about 1,100-1,250 at full
detail (LOD off); a planet's window holds 1,100-1,260 chunks at any radius. Peak voxel-systems memory stays under the
1.5 GB budget (D3) in every mode. Benchmarks: `voxel.Bench.Run` (`STREAMING_AND_SEAMS.md`).
