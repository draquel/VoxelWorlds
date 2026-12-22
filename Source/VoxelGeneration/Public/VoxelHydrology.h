// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelConditioningLine.h"
#include "VoxelConditioningLineShape.h"
#include "VoxelCubeSphere.h"
#include "VoxelHydrologyConfiguration.h"
#include "VoxelRiverCourse.h"
#include "VoxelSeaSurface.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"

class IVoxelWorldMode;
class UVoxelWorldConfiguration;
class FVoxelValleyNetwork;

/**
 * The natural ground the hydrology generator reads, and the world's values it works in. The height is a function any
 * thread may call (a world mode's natural surface; a test's made ground).
 *
 * Two kinds of world, as a conditioning line's two kinds. A place is a column: world (X, Y, 0) on a heightmap world,
 * the unit direction from the planet's centre on a planet. A height is a line's: a world Z, or on a planet an altitude
 * over the datum sphere. A body's water level is the height on a heightmap world and the height plus the datum radius
 * on a planet (GetLevelBase).
 */
struct VOXELGENERATION_API FVoxelHydrologyGround
{
	/** A heightmap world: the natural ground's height at a world (X, Y), a world Z. Thread-safe */
	TFunction<double(double X, double Y)> Height;

	/** A planet: the natural ground's altitude over the datum along a unit direction from the centre (the radial). Thread-safe */
	TFunction<double(const FVector& Direction)> Altitude;

	/** A planet: its centre and its datum radius, on which cells, widths and lengths are measured */
	bool bRadial = false;
	FVector PlanetCenter = FVector::ZeroVector;
	double PlanetRadius = 0.0;

	/**
	 * A block world (cubic meshing on a heightmap; FVoxelBlockSurface): the ground a player stands on is block tops, a
	 * column's from the natural height at its lower corner. The descents read the natural height as on a smooth world;
	 * a lake's water is worked out on the block tops, its level is a block layer's top, and a bed steps a block a column
	 * at most. BlockOrigin is the world origin the columns and layers are counted from.
	 */
	bool bBlocks = false;
	FVector BlockOrigin = FVector::ZeroVector;

	/** The world has a sea, at this height (a world Z; a planet: the sea sphere's altitude over the datum) */
	bool bSea = false;
	double SeaLevel = 0.0;

	/** The world's voxel size, its chunk's width in world units, and its seed */
	double VoxelSize = 100.0;
	double ChunkWorldSize = 3200.0;
	int32 Seed = 0;

	/**
	 * The world's valley network (Documentation/VALLEYS_PLAN.md, section 6.4), or null: its valleys are in Height
	 * already (the world mode carves them); the generator also makes a valley river on each valley's floor, a piece a
	 * link (BuildValleyRiver), and a descent that reaches one ends there (EVoxelHydrologyEnd::ValleyRiver)
	 */
	TSharedPtr<const FVoxelValleyNetwork> Valleys;

	/** @return Whether the ground can be read: the height function of its kind is set */
	bool IsValid() const { return bRadial ? static_cast<bool>(Altitude) : static_cast<bool>(Height); }

	/** @return The natural ground's height at a place */
	double HeightAt(const FVector& Place) const { return bRadial ? Altitude(Place) : Height(Place.X, Place.Y); }

	/**
	 * @return The ground a lake's water stands against at a place: the natural height, or on a block world the top of
	 *         the column's topmost block (the generator's own rule, FVoxelBlockSurface::BlockTopForHeight)
	 */
	double StandingHeightAt(const FVector& Place) const;

	/** @return The top of the block layer a height lies in or on (a block world), else the height */
	double BlockTopFor(double InHeight) const;

	/** @return What a height is raised by to give a water level: the datum radius on a planet, 0 on a heightmap world */
	double GetLevelBase() const { return bRadial ? PlanetRadius : 0.0; }

	/** @return The frame the world's water levels are measured in */
	FVoxelWaterFrame GetFrame() const;

	/** @return The world's sea as a surface (off when the world has none) */
	FVoxelSeaSurface GetSea() const;

	/**
	 * The ground of a world configuration: the world mode's natural surface (IVoxelWorldMode::GetSurfaceOnUpLine) with
	 * the configuration's noise, and its sea.
	 * @param Config The world configuration
	 * @param WorldMode The world's mode (shared: the function holds it)
	 * @return The ground
	 */
	static FVoxelHydrologyGround FromConfig(const UVoxelWorldConfiguration& Config, const TSharedRef<const IVoxelWorldMode>& WorldMode);
};

/**
 * The generator's grid of a world: its cells, each cell's place and neighbours, and the lattice squares the springs
 * are counted in. A value, made from the ground and the sanitized settings; pure and thread-safe.
 *
 * A heightmap world: a cell (X, Y) is the world place (X, Y) times the cell's width, a lattice square the cells
 * [Square x spacing, (Square + 1) x spacing).
 *
 * A planet (the hydrology plan's H8): the cells of a cube sphere (FVoxelCubeSphereGrid), a cell an atlas coordinate
 * and its place its centre's direction; as many cells along a face's edge as bring a cell nearest to the settings'
 * width at a face's middle, in whole lattice squares. A cell's neighbours are the cells it shares a side or a corner
 * with on the sphere (FVoxelCubeSphereGrid::GetAdjacentCell), the same relation from both sides of a face's edge: eight
 * of them, seven at a cube's corner. A step's length is the arc between the two centres on the datum sphere. So a
 * descent, a flood and a river are the same cells whichever face they are worked out from.
 */
struct VOXELGENERATION_API FVoxelHydrologyGrid
{
	FVoxelHydrologyGrid() = default;
	FVoxelHydrologyGrid(const FVoxelHydrologyGround& Ground, const FVoxelHydrologySettings& Settings);

	bool IsRadial() const { return bRadial; }

	/** @return A cell's width: the settings' on a heightmap world; on a planet the cells' width at a face's middle */
	double GetCellSize() const { return CellSize; }

	/** @return A planet: the cells along a face's edge, the cells' grid and the lattice squares' */
	int32 GetCellsPerEdge() const { return Cells.GetCellsPerEdge(); }
	const FVoxelCubeSphereGrid& GetCells() const { return Cells; }
	const FVoxelCubeSphereGrid& GetSquares() const { return Squares; }

	/** @return The place of a cell: world (X, Y, 0), or the unit direction through its centre */
	FVector PlaceOf(const FIntPoint& Cell) const;

	/** @return The cell a place lies in (a heightmap world: the cell whose place is nearest) */
	FIntPoint CellAt(const FVector& Place) const;

	/** @return Where distances are measured from a place: the place itself, or its point on the datum sphere */
	FVector PointOf(const FVector& Place) const { return bRadial ? Place * PlanetRadius : Place; }

	/**
	 * A cell's neighbour: the four sides first (0 to 3), then the four corners. The order decides every tie, so it is
	 * part of what a world generates.
	 * @param Cell The cell
	 * @param Index 0 to 7
	 * @param OutNeighbour The neighbour
	 * @return False where a planet's cell has none (the corner off a cube's corner)
	 */
	bool GetNeighbour(const FIntPoint& Cell, int32 Index, FIntPoint& OutNeighbour) const;

	/** @return The length of the step between two cells: between their places, along the datum sphere on a planet */
	double GetStepLength(const FIntPoint& A, const FIntPoint& B) const;

	/** @return The first cell of a lattice square: the one its cells are counted from (on a planet they lie on one face) */
	FIntPoint GetSquareOrigin(const FIntPoint& Square) const;

	/** @return The distance between two places: world XY, or the arc on the datum sphere */
	double GetDistance(const FVector& A, const FVector& B) const;

private:
	bool bRadial = false;
	double CellSize = 800.0;
	double PlanetRadius = 0.0;
	int32 Spacing = 1;
	FVoxelCubeSphereGrid Cells;
	FVoxelCubeSphereGrid Squares;
};

/**
 * What the lakes made with one set of heights cost (G318): the floods on the generator's grid, and each lake's second
 * flood on the fine grid with its ground reads. Counted outside shipping builds only (all zero in one). A build that
 * waits sums its batches' ("Hydrology: a build that waited (...): its lakes"); voxel.Water.Hydrology.LakeBench reports
 * them over a network's lakes.
 */
struct VOXELGENERATION_API FVoxelHydrologyLakeCost
{
	/** Lakes made (MakeLake), floods on the generator's grid (FloodFromPit, a closed lake's floods again included) */
	int64 Lakes = 0;
	int64 Floods = 0;

	/** Lakes whose fine flood ran (deep and wide enough on the generator's grid), and of those the ones kept as bodies */
	int64 FineFloods = 0;
	int64 KeptLakes = 0;

	/** The fine floods' cells: taken by the flood, whose height was looked at, looked at (a cell may be looked at many times) */
	int64 FineTaken = 0;
	int64 FineCells = 0;
	int64 FineLookups = 0;

	/**
	 * Heights read from the ground: the fine floods' (their descent to the pit and the flood), the footprint's edge, and
	 * the footprint's ground at its cells' corners and centres (the shore, FVoxelWaterLake::WithGround); and those found
	 * already read (the same place read before, in the same lake: G318's shared reads)
	 */
	int64 FineReads = 0;
	int64 EdgeReads = 0;
	int64 ShoreReads = 0;
	int64 ReadsShared = 0;

	/** Seconds: the floods on the generator's grid, the bodies (MakeLakeBody whole), those of lakes not kept, and inside the bodies the ground reads of each kind */
	double FloodSeconds = 0.0;
	double BodySeconds = 0.0;
	double DroppedBodySeconds = 0.0;
	double FineReadSeconds = 0.0;
	double EdgeReadSeconds = 0.0;
	double ShoreReadSeconds = 0.0;

	/** The slowest single body */
	double SlowestBodySeconds = 0.0;

	/**
	 * The fine floods' phases, reads included: the hollow's surroundings (the domain), the descent to the pit and the
	 * flood, the footprint, its edge, and the body's shape (its cells, the shore's ground, the record)
	 */
	double DomainSeconds = 0.0;
	double FineFloodSeconds = 0.0;
	double FootprintSeconds = 0.0;
	double EdgeSeconds = 0.0;
	double ShapeSeconds = 0.0;

	/** Fine cells a fine flood on the dense grid kept out of its box (G318: none expected) */
	int64 CellsOutOfBox = 0;

	/** The dense grid's boxes: their cells summed over the lakes and the largest (each cell 9 bytes while its lake is made) */
	int64 BoxCells = 0;
	int64 LargestBox = 0;

	/**
	 * Lakes that took the body of a lake made before for the same hollow (G326; voxel.Water.Hydrology.LakeByHollow): no
	 * body made for them; of those, the ones that took the whole lake, the floods from the cell it was made from skipped
	 */
	int64 HollowBodies = 0;
	int64 HollowLakes = 0;

	/** The last lake's last flood on the generator's grid: the cell it started from and its time (voxel.Water.Hydrology.LakeBench; not added) */
	FIntPoint LastFloodFrom = FIntPoint::ZeroValue;
	double LastFloodSeconds = 0.0;

	/** When set (voxel.Water.Hydrology.LakeBench), each fine cell whose height a fine flood looked at is added here */
	TArray<FIntPoint>* FineCellsOut = nullptr;

	/** Adds another's counters (not FineCellsOut) */
	void Add(const FVoxelHydrologyLakeCost& Other);

	/** @return The counters as one line */
	FString ToString() const;
};

/**
 * The natural ground on the generator's grid, kept as it is read. One per piece of work and per thread: not shared.
 */
class VOXELGENERATION_API FVoxelHydrologyHeights
{
public:
	FVoxelHydrologyHeights(const FVoxelHydrologyGround& InGround, const FVoxelHydrologySettings& InSettings);

	/** @return The ground's height at a cell */
	double At(const FIntPoint& Cell);

	/** @return A cell's width (world units) */
	double GetCellSize() const { return Grid.GetCellSize(); }

	/** @return The place of a cell: world (X, Y, 0), or on a planet the unit direction through its centre */
	FVector PlaceOf(const FIntPoint& Cell) const { return Grid.PlaceOf(Cell); }

	/**
	 * @return Whether a cell's ground is under the sea: strictly, as the sea covers it (FVoxelSeaSurface::GetDepth over 0;
	 *         G268: a valley floor falling through the sea's level put a cell's float altitude at the level itself, and a
	 *         descent ended there in a sea that does not cover it)
	 */
	bool IsSea(const FIntPoint& Cell) { return Ground.bSea && At(Cell) < Ground.SeaLevel; }

	/**
	 * Where water runs from a cell: the lowest of its neighbours that lies under it, by the steepest fall (a diagonal
	 * step is root two long; on a planet a step is as long as the arc between the cells).
	 * @param Cell The cell
	 * @param OutNext The neighbour
	 * @return False at a pit: no neighbour lies under the cell
	 */
	bool GetDownhill(const FIntPoint& Cell, FIntPoint& OutNext);

	/** @return How many cells were read from the ground (not from the kept values) */
	int64 GetNumSamples() const { return NumSamples; }

	const FVoxelHydrologyGround& GetGround() const { return Ground; }
	const FVoxelHydrologyGrid& GetGrid() const { return Grid; }

	/** @return What the lakes made with these heights cost (G318; counted outside shipping builds) */
	FVoxelHydrologyLakeCost& GetLakeCost() { return LakeCost; }
	const FVoxelHydrologyLakeCost& GetLakeCost() const { return LakeCost; }

	/**
	 * Which fine flood the lakes made with these heights run on a heightmap world (G318): 1 the dense grid with its
	 * reads shared, 0 the hash maps with every place read, -1 (the default) voxel.Water.Hydrology.LakeFineGrid's. The
	 * same body either way; the tests and voxel.Water.Hydrology.LakeBench set it to compare the two.
	 */
	void SetLakeFineGrid(int32 InValue) { LakeFineGrid = InValue; }
	int32 GetLakeFineGrid() const { return LakeFineGrid; }

private:
	const FVoxelHydrologyGround& Ground;
	FVoxelHydrologyGrid Grid;
	TMap<FIntPoint, double> Kept;
	int64 NumSamples = 0;
	FVoxelHydrologyLakeCost LakeCost;
	int32 LakeFineGrid = -1;
};

/**
 * A pit's lake (the hydrology plan's sections 3.1 and 5.8): what the hollow around a pit holds when it fills. Made by
 * one flood from the pit, lowest cell first. While the flood climbs, every cell it has taken lies under the level it
 * has reached: the hollow so far. When it takes a cell under that level it has passed a saddle, and goes on down the
 * ground beyond it: if that ground runs away (to the sea, or further down than a lake may be deep, or wider than a
 * lake may be) the saddle is the lake's rim and the first cell beyond it the outlet; if it is one more hollow and the
 * flood climbs out of it again, the two are one lake. So nested pits make one lake at their true spill level, from
 * whichever pit the flood starts, and no lake needs another's to be made first.
 *
 * A lake that would be deeper or wider than the settings allow is closed: it stands at the cap, with no outlet.
 * A closed lake is the one the flood from its own lowest cell finds, so every pit of a capped hollow whose flood comes
 * to that cell has the same lake (G233).
 * Shared and immutable.
 */
struct VOXELGENERATION_API FVoxelHydrologyLake
{
	/** The pit the lake was asked for, and the lake's lowest cell (the same lake from another of its pits has the same) */
	FIntPoint Pit = FIntPoint::ZeroValue;
	FIntPoint LowestCell = FIntPoint::ZeroValue;

	/** The lowest ground in the lake. Every height of a lake is the ground's kind: a world Z, or an altitude on a planet */
	double LowestGround = 0.0;

	/**
	 * The level the hollow fills to: the rim's lowest ground (an open lake's spill level; a lake closed for its width
	 * the rim of the largest hollow the caps allow), or the depth cap's level. A cell of the hollow lies under it.
	 */
	double RimLevel = 0.0;

	/**
	 * The water's height: under the rim by the margin, and under every ground on the footprint's edge. The body's level
	 * (FVoxelWaterBody::Level) is this height as a water level (on a planet the datum radius more). On a block world it
	 * is a block layer's top, the water's blocks fill to it, and the body's level lies a tenth of a voxel under it, in
	 * that layer.
	 */
	double WaterLevel = 0.0;

	/** No outlet: closed for its depth (1), for its width (2), or because the flood found no end within its budget (3). 0: open */
	uint8 Closed = 0;

	/** An open lake: the rim's cell the water leaves over, the cell beyond it, and the lake's cell before it */
	FIntPoint Saddle = FIntPoint::ZeroValue;
	FIntPoint Outlet = FIntPoint::ZeroValue;
	FIntPoint PreSaddle = FIntPoint::ZeroValue;

	/** The hollow's cells: those under the rim that the flood reached from the pit */
	TSet<FIntPoint> Cells;

	/** An open lake: from each cell of the hollow the next one on the way to the saddle (PreSaddle maps to itself) */
	TMap<FIntPoint, FIntPoint> ToSaddle;

	/** Whether the lake is deep and wide enough to be a body, and its record when it is */
	bool bKept = false;
	FVoxelWaterBody Body;

	/** The cells whose ground lies under the water's level, the water's area and its depth at the deepest */
	int32 NumWetCells = 0;
	double Area = 0.0;
	double Depth = 0.0;

	/** How far the level was lowered from the rim's margin for ground on the footprint's edge (0: not at all) */
	double LoweredForEdge = 0.0;

	/** Cells the flood took (the cost) */
	int32 NumFlooded = 0;

	/** @return Whether a cell's ground lies under the water of a kept lake */
	bool IsOpen() const { return Closed == 0; }
};

/**
 * A lake kept by its hollow (G326): the pits of one hollow that descents reach have one body, whichever pit it was asked
 * for. The body is made from the hollow alone (its lowest cell and ground, its cells, its rim and its closure: the floods'
 * answer, not the pit), so a lake whose floods find a hollow a lake was made for takes that lake's body. And a lake made
 * by a flood that started at its own lowest cell is the lake any flood from that cell makes: a pit whose floods come to
 * that cell takes the whole lake, the rest of its floods not run. Shared and immutable.
 */
struct VOXELGENERATION_API FVoxelHydrologyHollow
{
	/** The cell the lake's last flood started from: the pit it was asked for, or a closed lake's lowest cell of a flood before */
	FIntPoint From = FIntPoint::ZeroValue;

	/** The lake as it was made, its pit the one it was asked for */
	TSharedPtr<const FVoxelHydrologyLake> Lake;

	/**
	 * @return Whether a flood from this cell makes this lake: the lake's last flood started there and its lowest cell is
	 *         that cell (a closed lake's floods go on from its lowest cell until a flood starts there, and an open lake's stop)
	 */
	bool IsFloodFrom(const FIntPoint& Cell) const { return Lake.IsValid() && From == Cell && Lake->LowestCell == Cell; }
};

/** How a spring's descent ended. */
enum class EVoxelHydrologyEnd : uint8
{
	/** The lattice square holds no spring (its candidate stands too low, or in the sea) */
	NoSpring,
	/** In the sea */
	Sea,
	/** In a lake with no outlet */
	ClosedLake,
	/** Longer than the longest river */
	TooLong,
	/** Across more hollows than a river may cross */
	TooManyLakes,
	/** In a valley river (the valleys plan's D179): a river like one that ends in the sea */
	ValleyRiver
};

/**
 * A spring's descent: the cells from the spring down to where the water ends, by steepest descent over the natural
 * ground, through each hollow on the way from where it enters it to its saddle. A function of the spring's lattice
 * square and the ground alone, so it is the same from any region. Shared and immutable.
 */
struct VOXELGENERATION_API FVoxelHydrologyTrace
{
	/** The spring's lattice square, and its cell */
	FIntPoint Square = FIntPoint::ZeroValue;
	FIntPoint Spring = FIntPoint::ZeroValue;

	EVoxelHydrologyEnd End = EVoxelHydrologyEnd::NoSpring;

	/**
	 * The cells, spring first. Each is one of the eight neighbours of the one before, but where the descent comes onto a
	 * ravine: the first cell of the ravine's line may lie a few cells from the cell the descent came onto it at (within
	 * the ravine's outer half width of its centre line; D238)
	 */
	TArray<FIntPoint> Cells;

	/** Per cell: the lake whose hollow it lies in (an index into Lakes), or -1 */
	TArray<int32> LakeOf;

	/** The lakes the descent came to, in order */
	TArray<TSharedPtr<const FVoxelHydrologyLake>> Lakes;

	/**
	 * Per cell, parallel to Cells (D238): the index in Ravines of the ravine whose line the descent follows there, or
	 * INDEX_NONE. Empty when the descent met no ravine (always on a world without ravines, a block world or a planet)
	 */
	TArray<int32> RavineOf;

	/**
	 * Per cell, parallel to Cells: the arc on that ravine's line the cell stands for, uu from the ravine's seed as
	 * FVoxelValleyNetwork::FindRavineAt measures it (the arc of the first vertex of the line that falls in the cell); 0
	 * where RavineOf is INDEX_NONE. Empty when RavineOf is
	 */
	TArray<double> RavineArc;

	/** The seeds of the ravines the descent followed, in order: a descent comes onto a ravine once */
	TArray<FIntPoint> Ravines;

	/** The descent's length along its cells, and its fall, spring to end */
	double Length = 0.0;
	double Fall = 0.0;

	/** Whether the descent is a river: it ends in the sea or in a kept lake with no outlet, long enough and gentle enough */
	bool bKept = false;

	/** A kept descent's mouth: the first cell in the sea, or the cell it enters the closed lake at. Every river through one mouth is one system */
	FIntPoint Mouth = FIntPoint::ZeroValue;
};

/** A run of a reach's chain on a ravine's line (D238): the ravine and how its stretch was laid */
struct FVoxelHydrologyRavineRun
{
	/** The ravine's seed */
	FIntPoint Seed = FIntPoint::ZeroValue;

	/** Whether the run was laid on the ravine's centre line (else as the rounded places of its cells) */
	bool bLined = false;

	/** Whether the run is the chain's last cell alone on the ravine, where it joins another reach */
	bool bJoin = false;

	/**
	 * A lined run: the first and the last of the reach's vertices its stretch laid (from where it leaves the line before
	 * it, down the wall, onto the centre line, to the run's end on it); INDEX_NONE when unlined. The last may lie past
	 * the reach's last vertex where a join's reach is cut short
	 */
	int32 FirstVertex = INDEX_NONE;
	int32 LastVertex = INDEX_NONE;

	/**
	 * A lined run: the first of the reach's vertices on its arc or its ease (on the ravine's floor), and the first on the
	 * centre line by construction (past the ease: the vertices from it to LastVertex lie on the line, before the exit's
	 * lead); INDEX_NONE when unlined or when none was kept
	 */
	int32 ArcVertex = INDEX_NONE;
	int32 LineVertex = INDEX_NONE;
};

/** One river reach of a system: a chain of the tree between a spring, a join, a lake and the mouth, with its bed. */
struct VOXELGENERATION_API FVoxelHydrologyReach
{
	/** Its chain's runs on ravines' lines, in order down the reach (empty off the ravines) */
	TArray<FVoxelHydrologyRavineRun> RavineRuns;

	/** The chain's first cell: the reach's identity (its body id and its bed's line id come from it) */
	FIntPoint StartCell = FIntPoint::ZeroValue;

	/** How many springs drain through it (its width class) */
	int32 Flow = 1;

	/** The river reach, and its bed's line */
	FVoxelWaterBody Body;
	FVoxelConditioningLineParams BedParams;
	TSharedPtr<const FVoxelConditioningLine> Bed;

	/** The profile it was given (the rules' counters, the deepest cut, the fall) */
	FVoxelConditioningLineShape::FRiverProfile Profile;

	/** The reach's length along its vertices */
	double Length = 0.0;

	/** What ends it: a join into another reach of the system, a lake, the sea */
	bool bEndsAtJoin = false;

	/**
	 * The rules its banks on a ravine were read by (G390): Mended unless a tier failed it, WallsOnly or Version2 where its
	 * chain fell back (the bed past the cap) or its whole system was made from that tier. Unread off the ravines (Zones
	 * empty).
	 */
	FVoxelRiverCourse::ERavineBankRules BankRules = FVoxelRiverCourse::ERavineBankRules::Mended;

	/**
	 * What each of its chain's vertices lies on (the profile's vertex indices: Profile.First on), as the banks were read
	 * by; empty off the ravines
	 */
	TArray<FVoxelConditioningLineShape::ERiverProfileZone> Zones;
};

/**
 * A river system: every kept descent that ends at one mouth, as river reaches. Whole or not at all: a system one of
 * whose reaches cannot be made within the limits (the cut's cap, the bend bound) has no reach, so no river ends on
 * land. Shared and immutable.
 */
struct VOXELGENERATION_API FVoxelHydrologySystem
{
	FIntPoint Mouth = FIntPoint::ZeroValue;

	/** The springs that drain to the mouth */
	int32 NumSprings = 0;

	/** The reaches (none when the system is refused) */
	TArray<FVoxelHydrologyReach> Reaches;

	/** Why the system has no reach, when it has none: empty otherwise */
	FString Refused;

	/** The deepest cut and the longest way from a spring to the mouth */
	double DeepestCut = 0.0;
	double LongestRiver = 0.0;

	/** Cells where two descents disagreed about the way on (0 in a sound network: the way on is the cell's alone) */
	int32 NumConflicts = 0;

	/** How many times the system was made: again, with its corners spread wider, while a bed broke the bend bound */
	int32 NumAttempts = 1;

	/**
	 * The bank rules its last attempt was made from (G390): Mended, or the tier it fell back to whole when the tiers before
	 * did not make it on that attempt (Version2 is the system as the ravine network's version 2 made it). Every reach on a
	 * ravine was read by this tier or a later one.
	 */
	FVoxelRiverCourse::ERavineBankRules BankRules = FVoxelRiverCourse::ERavineBankRules::Mended;

	/**
	 * How many stretches of its reaches lie on a ravine (D238): runs of two cells or more of a chain on one ravine's line,
	 * and a chain's last cell alone on a ravine where it joins another chain (a join's last cell counts as one run),
	 * counted on the last attempt made (a refused system keeps its count)
	 */
	int32 NumRavineRuns = 0;

	/**
	 * Of NumRavineRuns, those laid as the rounded cells with each vertex's zone read from the ravines, not on the
	 * ravine's centre line: on the last attempt, a run whose stretch onto the line could not be made, and a run after
	 * which the chain's places could not be rounded holding the run's last heading (the line then laid again, once per
	 * run)
	 */
	int32 NumRavineRunsUnlined = 0;

	/** The first such cell, for a diagnostic: the cell and the two ways on */
	FString ConflictNote;

	/**
	 * A piece of a valley river (the valleys plan's D179, section 6.4): one reach along one valley link, Mouth the
	 * link's upper node's lattice cell (a valley lattice's, not the hydrology grid's), NumSprings its drainage. Never
	 * refused: a valley is never dry.
	 */
	bool bValleyRiver = false;
};

/** What the generator keeps between pieces of work (the network's cache; a test may pass none). Thread-safe. */
class IVoxelHydrologyCache
{
public:
	virtual ~IVoxelHydrologyCache() = default;

	virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) = 0;
	/** Keep a trace; the one kept is returned (the first stored for a square wins) */
	virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace) = 0;

	virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) = 0;
	virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake) = 0;

	virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) = 0;
	virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System) = 0;

	/** A valley river's piece by its link's upper node's valley cell (a cache that keeps none returns what it is given) */
	virtual TSharedPtr<const FVoxelHydrologySystem> FindValleyRiver(const FIntPoint& Link) { return nullptr; }
	virtual TSharedRef<const FVoxelHydrologySystem> StoreValleyRiver(const TSharedRef<const FVoxelHydrologySystem>& River) { return River; }

	/**
	 * A lake made before, by its hollow's lowest cell (G326; a cache that keeps none returns none).
	 * @param LowestCell The hollow's lowest cell
	 * @param bClaim True once a lake's floods are done, before its body is made: on a thread of a build that works each
	 *               out once, a hollow no lake is kept for is claimed (the caller makes the body and stores the hollow)
	 *               and one another thread claimed is waited for. False: what is kept, nothing claimed or waited for
	 * @return The lake kept for the hollow's lowest cell, or null
	 */
	virtual TSharedPtr<const FVoxelHydrologyHollow> FindHollow(const FIntPoint& LowestCell, bool bClaim) { return nullptr; }

	/** Keep a made lake by its hollow's lowest cell: the first stored is kept, a claim on it released */
	virtual void StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow) {}
};

/** The bodies of a region (FVoxelHydrology::BuildRegion), and what working them out cost. */
struct VOXELGENERATION_API FVoxelHydrologyRegion
{
	/** The kept lakes whose footprints meet the region, by body id */
	TArray<TSharedRef<const FVoxelHydrologyLake>> Lakes;

	/** The river systems with a reach that meets the region, by mouth */
	TArray<TSharedRef<const FVoxelHydrologySystem>> Systems;

	/** The systems whose mouths are near enough to reach the region and that were refused (no reach), by mouth */
	TArray<TSharedRef<const FVoxelHydrologySystem>> Refused;

	/** Lattice squares looked at, of them springs, descents worked out here (not from the cache), of them kept as rivers */
	int32 NumSquares = 0;
	int32 NumSprings = 0;
	int32 NumTraced = 0;
	int32 NumRivers = 0;

	/** Systems and lakes worked out here, and systems refused */
	int32 NumSystemsBuilt = 0;
	int32 NumLakesBuilt = 0;
	int32 NumRefused = 0;

	/** Ground samples read */
	int64 NumSamples = 0;
};

/**
 * The hydrology generator (Documentation/HYDROLOGY_PLAN.md, section 5.8; D145): ponds and brooks as a pure function
 * of the seed and the natural ground, the same from any region, on any thread and on every machine.
 *
 *  - Springs. A square of the lattice holds one candidate, placed by a hash; it is a spring when it stands high
 *    enough over the sea (GetSpring).
 *  - Descents. A spring's water runs to the lowest neighbour, cell by cell; at a pit it fills the pit's lake
 *    (MakeLake) and goes on from its outlet; it ends in the sea or in a lake with no outlet (TraceSpring). A descent
 *    long enough and gentle enough is a river.
 *  - Lakes. A pit's lake is a body when it is deep and wide enough. Its level is under its rim by a margin, and under
 *    every natural ground on its footprint's edge, read a voxel apart, so no water stands against the footprint's edge.
 *  - Systems. The rivers that end at one mouth form a tree; a river reach is a chain of it between a spring, a join,
 *    a lake and the mouth, as wide as the springs that drain through it. Each chain is shaped as a conditioning line
 *    (FVoxelConditioningLineShape::RoundCorners), reads its ground and banks as a hand-placed river does
 *    (FVoxelRiverCourse) and takes the river profile (MakeRiverProfile): the surface never rises along a chain or from
 *    one chain to the next, a tributary comes into the reach it joins a tuck under that reach's surface, and a reach
 *    that leaves a lake starts at the lake's level (BuildSystem).
 *
 * Why any region finds the same bodies: a descent depends on the ground within the longest river's length of its
 * spring; a lake on its pit; a system on the springs within that length of its mouth. BuildRegion works out the
 * springs within twice the length of its region, and from them every lake and every system that can reach it.
 *
 * Every world mode (the plan's H8): on a planet the grid is the cube sphere's (FVoxelHydrologyGrid), the ground is
 * read along the radial, a lake's footprint lies in the plane tangent at its lowest cell and a bed is a line on the
 * sphere; on a block world a lake's water is worked out on the block tops and a bed steps a block a column at most.
 */
struct VOXELGENERATION_API FVoxelHydrology
{
	/** The generator's version: part of the save fingerprint's term. Raise it when the same settings would make other bodies */
	static constexpr int32 Version = 2;

	/** @return Whether a world generates hydrology: its configuration names a hydrology configuration */
	static bool IsEnabled(const UVoxelWorldConfiguration& Config);

	/** @return The save fingerprint's term of a world that generates hydrology ("Hydrology=<version>:<settings hash>"), else empty */
	static FString GetFingerprintTerm(const UVoxelWorldConfiguration& Config);

	/** @return The settings as the generator uses them: the caps held to what the engine allows (a lake's depth under a chunk and a quarter, its span under the longest river) */
	static FVoxelHydrologySettings Sanitize(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground);

	/** @return How far a region's bodies depend on the ground around it: twice the longest river and a lattice square */
	static double GetDependencyDistance(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground);

	/**
	 * A lattice square's spring.
	 * @param Square The square
	 * @param OutCell The spring's cell
	 * @return Whether the square's candidate is a spring
	 */
	static bool GetSpring(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Square, FIntPoint& OutCell);

	/**
	 * A pit's lake.
	 * @param Pit A cell none of whose neighbours lies under it
	 * @param Cache When given, the lakes kept by their hollows (G326, FVoxelHydrologyHollow): a lake whose floods come to a
	 *              hollow a lake was made for takes that lake's body, or the whole lake where a flood would start at its
	 *              lowest cell; the lake made here is stored by its hollow. The same lake field for field either way
	 * @return The lake
	 */
	static TSharedRef<const FVoxelHydrologyLake> MakeLake(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Pit,
		IVoxelHydrologyCache* Cache = nullptr);

	/**
	 * Whether two lakes' bodies are made from the same hollow (G326): the same lowest cell and ground, cells, rim and
	 * closure, every number to its bits. The body (the water's level, depth, area, wet cells, lowering and the body
	 * record) is made from these alone, so two such lakes have the same body.
	 * @return True when every field the body is made from is the same
	 */
	static bool IsSameHollow(const FVoxelHydrologyLake& A, const FVoxelHydrologyLake& B);

	/**
	 * Two lakes compared field for field (G318: the fine flood's two forms), every number to its bits: the flood's record
	 * (pit, cells, rim, closure, saddle, ways to it), the water (level, depth, area, wet cells, lowering) and the body
	 * (id, kind, level, bounds, depth and cave limit, the footprint's grid, cells, frame and ground at every corner and centre).
	 * @return The first field that differs, empty when none does
	 */
	static FString FindLakeDifference(const FVoxelHydrologyLake& A, const FVoxelHydrologyLake& B);

	/**
	 * A lattice square's descent.
	 * @param Square The square
	 * @param Cache Where the lakes are kept (may be null)
	 * @return The descent (End NoSpring when the square has no spring)
	 */
	static TSharedRef<const FVoxelHydrologyTrace> TraceSpring(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Square,
		IVoxelHydrologyCache* Cache);

	/**
	 * The river system of a mouth.
	 * @param Mouth The mouth
	 * @param Rivers Every kept descent that ends at it
	 * @return The system
	 */
	static TSharedRef<const FVoxelHydrologySystem> BuildSystem(const FVoxelHydrologySettings& Settings, FVoxelHydrologyHeights& Heights, const FIntPoint& Mouth,
		TConstArrayView<TSharedRef<const FVoxelHydrologyTrace>> Rivers);

	/**
	 * The lakes and the river systems that reach a region.
	 * @param Region World XY on a heightmap world, a cap on a planet (FVoxelConditioningRegion::OfBox, OfCap; a region
	 *               of the other kind, or everywhere, finds nothing)
	 * @param Cache What is kept between calls (may be null: everything is worked out here)
	 * @param Out The bodies, in a fixed order
	 */
	static void BuildRegion(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FVoxelConditioningRegion& Region,
		IVoxelHydrologyCache* Cache, FVoxelHydrologyRegion& Out);

	/** BuildRegion over a heightmap world's XY box. */
	static void BuildRegion(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FBox2D& Region, IVoxelHydrologyCache* Cache,
		FVoxelHydrologyRegion& Out)
	{
		BuildRegion(Settings, Ground, FVoxelConditioningRegion::OfBox(Region), Cache, Out);
	}

	/**
	 * The lattice squares whose springs a region's bodies may depend on: those within the dependency distance of it.
	 * @param Region A box on a heightmap world, a cap on a planet
	 * @param OutSquares The squares (emptied first): row by row on a heightmap world, in a flood's order on a planet
	 */
	static void GetSquaresFor(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FVoxelConditioningRegion& Region,
		TArray<FIntPoint>& OutSquares);

	/** @return Whether a body's footprint may reach a region of its world's kind */
	static bool MeetsRegion(const FVoxelWaterBody& Body, const FVoxelConditioningRegion& Region, const FVoxelHydrologyGround& Ground);

	/** @return Whether a bed's reach may reach a region of its world's kind */
	static bool MeetsRegion(const FVoxelConditioningLine& Bed, const FVoxelConditioningRegion& Region, const FVoxelHydrologyGround& Ground);

	/** @return A river reach's body id from its chain's first cell, and a lake's from its lowest cell and its size (never the sea's 0) */
	static uint32 MakeReachId(int32 Seed, const FIntPoint& StartCell);
	static uint32 MakeLakeId(int32 Seed, const FIntPoint& LowestCell, int32 NumCells);

	/**
	 * A bed's line id from its chain's first cell: over every road's and trail's between POIs (those lie under -2^61),
	 * so a bed is applied after them, and under a hand-placed line's of order 0 or more.
	 * @param StartCell The chain's first cell
	 * @param bAtlas A planet's cell: an atlas coordinate, never negative (a heightmap world's cells lie either way of the origin)
	 */
	static int64 MakeBedLineId(const FIntPoint& StartCell, bool bAtlas = false);

	/** The steepest a bed's segment may be on a block world: a block a column along a diagonal, with the shape functions' margin */
	static double GetBlockBedGrade();

	/**
	 * How far a river reach's surface stands over what holds it at one point of its footprint's edge (G390; the river
	 * survey's edge count): the surface less the higher of the natural ground there and any other water there, never
	 * under 0. A bank that holds the reach, or other water the edge lies in at or over the surface, gives 0. All three in
	 * one frame: a line's heights (world Z; on a planet an altitude over the datum).
	 * @param SurfaceLevel The reach's surface at the vertex the edge point is beside
	 * @param GroundAtEdge The natural ground at the edge point
	 * @param OtherWaterLevelAtEdge The level of the sea or of another body whose footprint covers the edge point there, or
	 *        a very low number where none does
	 * @return The surface's height over the ground and the other water (0 or more)
	 */
	static double EdgeOverGround(double SurfaceLevel, double GroundAtEdge, double OtherWaterLevelAtEdge);

	// ---- Valley rivers (Documentation/VALLEYS_PLAN.md, section 6.4; D179) ----

	/**
	 * A valley link's river: one river reach along the link's centre curve, winding across its floor (a sine of
	 * RiverHalfWaves half-waves, nothing at the two nodes, over RiverWinding of the room between the river's banks and
	 * the floor's edge), its surface SurfaceBelowGroundVoxels under the floor or the ground there, whichever is lower,
	 * never rising, from the upper node's level to the lower node's (so the pieces meet), down to a tuck under the sea at
	 * a coast; a head starts from nothing half a link down, where the valley's floor is whole. With its bed, a
	 * lower-only line DepthVoxels under the surface. A pure function of the network and the ground.
	 * @param Link The link's upper node's valley lattice cell
	 * @return The piece (no reach when the cell carries no valley)
	 */
	static TSharedRef<const FVoxelHydrologySystem> BuildValleyRiver(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FIntPoint& Link);

	/**
	 * The valley river pieces whose reaches may reach a region, by their links' cells, from the cache when it has them.
	 * @param Region A box of world XY, or on a planet a cap (the world's kind; another gives none)
	 * @param Cache What is kept between calls (may be null)
	 * @param Out The pieces (appended), in a fixed order
	 */
	static void GatherValleyRivers(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FVoxelConditioningRegion& Region,
		IVoxelHydrologyCache* Cache, TArray<TSharedRef<const FVoxelHydrologySystem>>& Out);

	/** @return A valley river piece's body id from its link's cell (never the sea's 0; a hash of its own, apart from a brook's) */
	static uint32 MakeValleyReachId(int32 Seed, const FIntPoint& Link);

	/** @return A valley river piece's bed line id: counted up from -2^59, over every brook's bed (from -2^60) */
	static int64 MakeValleyBedLineId(const FIntPoint& Link);
};
