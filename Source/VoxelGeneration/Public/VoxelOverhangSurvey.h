// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "VoxelCaveRoute.h"

/** What the cliff and overhang survey looks for; lengths in uu */
struct VOXELGENERATION_API FVoxelOverhangParams
{
	/** The cliff pass's lattice: the distance between two columns whose tops are read */
	double ColumnStep = 300.0;
	/** A column is a cliff's when its top lies this far or more over another column's top within CliffRun */
	double CliffHeight = 3000.0;
	/** The horizontal distance within which the lower column is looked for */
	double CliffRun = 2000.0;
	/** The walk's lattice: the side of a cell of the walk on foot */
	double Grid = 25.0;
	/** A column is under a roof when it holds rock within this far over the capsule's top */
	double RoofMax = 1500.0;
	/** Every column within this horizontal distance of the walk's goal is under a roof */
	double UnderMin = 200.0;
	/** The pawn's capsule: its radius */
	double CapsuleRadius = 34.0;
	/** The pawn's capsule: its half height, the caps included */
	double CapsuleHalfHeight = 88.0;
	/** The side of the tiles a cliff's walk starts are picked on (one start a tile), on multiples of it from the world's origin */
	double StartTile = 6000.0;
	/** World X and Y of the cliff pass's lattice cell (0,0): where the start tiles fall on the lattice */
	FVector2D LatticeOrigin = FVector2D::ZeroVector;
	/**
	 * Whether the walk searches with the hold rule set, which models the pawn (D254): support 1.25 m, stand 0.5 m, gap
	 * 0.5 m, the edge columns within the capsule's radius plus HoldMargin, the edge depth the stand's cells plus the
	 * fall's, the stencil every cell the capsule touches but those the touch adds at or under HoldStepHeight
	 * (FVoxelCaveRoute::CapsuleCellsTouched, G456). False: the
	 * reference line's rules, the cells whose centres the capsule holds (MakeWalkParams)
	 */
	bool bHold = false;
	/** With bHold, how far past the capsule's radius the edge rule keeps a cell stood on clear of a drop, uu */
	double HoldMargin = 34.0;
	/**
	 * With bHold, the pawn's step height, uu: the touched stencil leaves out the cells the touch adds at or under it (a lip
	 * the pawn steps over). The same value as the route consoles' HoldStepM (VoxelCaveRouteRules.h in the streaming module,
	 * which this module cannot include); voxel.World.Relief.Overhangs sets it from that constant
	 */
	double HoldStepHeight = 50.0;
};

/** One start of a cliff's walks: the cliff's column pair of greatest drop within one start tile */
struct VOXELGENERATION_API FVoxelCliffStart
{
	/** The top column, lattice cells */
	FIntPoint High = FIntPoint::ZeroValue;
	/** The foot column, lattice cells */
	FIntPoint Low = FIntPoint::ZeroValue;
	/** The top column's top, world Z */
	float HighZ = 0.0f;
	/** The foot column's top, world Z */
	float LowZ = 0.0f;

	/** @return The drop, the top's Z less the foot's */
	float Drop() const { return HighZ - LowZ; }
};

/** A cliff: the joined lattice columns (8 neighbours) each with a top CliffHeight or more over a column within CliffRun */
struct VOXELGENERATION_API FVoxelCliff
{
	/** The lowest corner of the columns' box, lattice cells, inclusive */
	FIntPoint Min = FIntPoint::ZeroValue;
	/** The highest corner of the columns' box, lattice cells, inclusive */
	FIntPoint Max = FIntPoint::ZeroValue;
	/** How many columns the cliff joins */
	int32 Columns = 0;
	/** The pair of the greatest drop: the top column */
	FIntPoint High = FIntPoint::ZeroValue;
	/** The pair of the greatest drop: the foot column */
	FIntPoint Low = FIntPoint::ZeroValue;
	/** The top column's top, world Z */
	float HighZ = 0.0f;
	/** The foot column's top, world Z */
	float LowZ = 0.0f;
	/**
	 * The walks' starts: in each start tile (StartTile, on multiples of it from the world's origin) holding columns of the
	 * cliff, the pair of greatest drop among those columns (the lowest lattice index on a tie), ordered by drop descending,
	 * then Low.X, then Low.Y; of starts sharing a foot only the first in that order is kept
	 */
	TArray<FVoxelCliffStart> Starts;

	/** @return The greatest drop, the top's Z less the foot's */
	float Drop() const { return HighZ - LowZ; }
};

/**
 * The cliff and overhang survey's core (voxel.World.Relief.Overhangs): cliffs found on a lattice of column tops, and a
 * walk on foot from a cliff's foot to a place under its rock. Pure: it reads the world only through the functions it is
 * handed, so it runs on a field written by hand in a headless test.
 */
class VOXELGENERATION_API FVoxelOverhangSurvey
{
public:
	/**
	 * The cliffs of a lattice of Size cells, greatest drop first (ties by Low.X, then Low.Y). A column is a cliff's when
	 * its top lies CliffHeight or more over the top of a foot column (IsFoot true) within CliffRun of it; such columns
	 * joined by their 8 neighbours make one cliff, whose High and Low are the pair of its greatest drop (the lowest lattice
	 * index on a tie). A column's foot is the one of its greatest drop, the nearest on a tie (then the lesser Y offset,
	 * then the lesser X offset). Each cliff also lists its walk starts, one a start tile (FVoxelCliff::Starts).
	 *
	 * @param Params The lattice's step, the height, the run, the start tile and the lattice's origin
	 * @param Size The lattice's cells along X and Y; a cell is (0,0) to (Size.X - 1, Size.Y - 1)
	 * @param TopAt A column's top, world Z
	 * @param IsFoot Whether a column may be a cliff's foot; false keeps it from being one (water stands over it)
	 * @return The cliffs
	 */
	static TArray<FVoxelCliff> FindCliffs(const FVoxelOverhangParams& Params, FIntPoint Size,
		TFunctionRef<float(const FIntPoint&)> TopAt, TFunctionRef<bool(const FIntPoint&)> IsFoot);

	/**
	 * Whether the capsule standing on Cell is wholly under rock: every walk-lattice column within UnderMin of the cell
	 * has a closed cell between the capsule's top and RoofMax over it.
	 *
	 * @param Params The walk's grid, the roof's reach, the distance and the capsule
	 * @param Cell The capsule's feet cell (the capsule stands on its bottom face)
	 * @param IsOpen Whether a cell is open space
	 * @return True when every such column holds a closed cell there
	 */
	static bool IsUnderRoof(const FVoxelOverhangParams& Params, const FIntVector& Cell, TFunctionRef<bool(const FIntVector&)> IsOpen);

	/**
	 * Whether a cell's column is open from the capsule's top to SkyCells over it.
	 *
	 * @param Params The walk's grid and the capsule
	 * @param Cell The capsule's feet cell
	 * @param SkyCells How many cells over the capsule's top must be open
	 * @param IsOpen Whether a cell is open space
	 * @return True when every one of those cells is open
	 */
	static bool IsUnderSky(const FVoxelOverhangParams& Params, const FIntVector& Cell, int32 SkyCells, TFunctionRef<bool(const FIntVector&)> IsOpen);

	/**
	 * A walk on foot from a start under the sky to the first grounded cell under a roof: FVoxelCaveRoute::Search with the
	 * capsule's stencil, the support rule, falls of 1 m at most since the last grounded cell, gaps of 1.5 m, and
	 * IsUnderRoof on a grounded cell as the goal (MakeWalkParams; with Params.bHold the hold rule set, the goal then a cell
	 * stood on). Cells are relative to the start, (0,0,0), as the route search's are. With bHold a cell whose edge columns
	 * reach past the box's sides (within the capsule's radius and HoldMargin of them) is not stood on: the search reads no
	 * floor outside its box. bGoalReached false: none in the box, or the search was capped (bCapped). bStartFound false also
	 * when no passable start under the sky (IsUnderSky with SkyCells) lies within the snap.
	 *
	 * The start is the passable cell under the sky within the route's snap (4 cells each way) nearest the start cell, the
	 * first in Z, Y, X order on a tie. IsOpen is asked at most once a cell; the roof and the sky are read through it
	 * whether or not their cells lie in the box, the search's steps only inside it.
	 *
	 * @param Params The walk's grid, the roof, the distance and the capsule
	 * @param BoxMin The search box's lowest corner, cells relative to the start, inclusive
	 * @param BoxMax The search box's highest corner, inclusive
	 * @param SkyCells How many cells over the start's capsule must be open
	 * @param MaxNodes States popped before the search gives up
	 * @param IsOpen Whether a cell (relative to the start cell) is open space
	 * @return The search's result: the start taken, the goal (Deepest) and the path, in the start cell's frame
	 */
	static FVoxelCaveRouteResult FindWalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
		int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen);

	/**
	 * FindWalkUnder with water: a wet cell is neither open nor a floor nor a roof. The walk does not enter it (the search's
	 * open rule is IsOpen and not IsWet), does not stand on it (the support rule's floor is a cell neither open nor wet:
	 * FVoxelCaveRoute::Search's IsNoFloor), and the roof and the sky read IsOpen alone (the rock's field), so water over a
	 * place is no roof. A found walk therefore has no path cell in water (the console's walk file counts them as wet_cells,
	 * 0 for every found walk). It can stand over water: a cell is grounded when any of the support reach's cells under it
	 * (6 cells, 1.5 m) is a floor, so water shallower than the reach can lie directly under a path cell, and the gap rule
	 * lets a few cells in a row stand on no floor at all; the walk file counts the path cells whose cell below is wet as
	 * on_water_cells, which is then over 0.
	 *
	 * @param Params The walk's grid, the roof, the distance and the capsule
	 * @param BoxMin The search box's lowest corner, cells relative to the start, inclusive
	 * @param BoxMax The search box's highest corner, inclusive
	 * @param SkyCells How many cells over the start's capsule must be open
	 * @param MaxNodes States popped before the search gives up
	 * @param IsOpen Whether a cell (relative to the start cell) is open space by the rock's field, the water not read
	 * @param IsWet Whether a cell (relative to the start cell) lies under a water surface
	 * @param OutWetRefused When not null: the cells the walk asked that IsOpen left open and IsWet refused, each once
	 * @return The search's result: the start taken, the goal (Deepest) and the path, in the start cell's frame
	 */
	static FVoxelCaveRouteResult FindWalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
		int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen, TFunctionRef<bool(const FIntVector&)> IsWet,
		int32* OutWetRefused);

	/**
	 * The route parameters FindWalkUnder searches with, in cells of Params.Grid: the capsule's stencil (CapsuleCells),
	 * the support 1.5 m, the fall since the last grounded cell 1 m, the gap 1.5 m and the snap of 4 cells, the reference
	 * line's values (voxel.World.Caves.Route's defaults with fall=1). With Params.bHold the hold rule set (the route's
	 * hold=1 at fall=1, D254): the support 1.25 m, the stand 0.5 m, the gap 0.5 m, the edge columns within the capsule's
	 * radius plus HoldMargin (MakeEdgeColumns) and the edge depth the stand's cells plus the fall's.
	 *
	 * @param Params The walk's grid, the capsule and bHold
	 * @return The parameters; the box and the node cap are the caller's
	 */
	static FVoxelCaveRouteParams MakeWalkParams(const FVoxelOverhangParams& Params);
};
