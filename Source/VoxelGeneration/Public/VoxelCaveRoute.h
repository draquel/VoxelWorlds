// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

/**
 * What a cave route search is asked: cells relative to the start cell, which is (0,0,0). A cell is a point of a regular
 * lattice; the caller decides what a cell is in the world (voxel.World.Caves.Route: one voxel of the world, its open
 * rule the generated air under the ground) and answers IsOpen for it.
 */
struct VOXELGENERATION_API FVoxelCaveRouteParams
{
	/** Cells each way that must be open about a passable cell: a passable cell has every cell of the cube of 2k+1 cells about it open */
	int32 Clearance = 1;
	/** The search box's lowest corner, inclusive; a cell outside the box is never asked and counts as closed */
	FIntVector BoxMin = FIntVector(-400, -400, -334);
	/** The search box's highest corner, inclusive */
	FIntVector BoxMax = FIntVector(400, 400, 67);
	/** States popped before the search gives up (a state is a cell with its rise, fall and gap runs: a cell may be popped more than once) */
	int32 MaxNodes = 4000000;
	/** The longest unbroken run of upward steps a path may hold (a level step ends a run, a step down takes one off it); 0 = no limit */
	int32 MaxRiseCells = 0;
	/** How far (cells each way, a cube) a blocked start looks for a passable cell */
	int32 StartSnapCells = 4;
	/**
	 * How far under a cell's clearance cube a floor must lie for the cell to count as grounded (IsGrounded); 0 = no
	 * support rule. With it a step down is always allowed, a step up only onto a grounded cell, a level step onto a
	 * grounded cell or within MaxGapCells level steps of the last grounded cell, and the search ends on a grounded cell.
	 * It also bounds a climb: a step up stays in its column, whose cell under the source's cube is open, so an unbroken
	 * climb is at most SupportCells - 1 cells, and SupportCells 1 allows no step up at all
	 */
	int32 SupportCells = 0;
	/**
	 * With the support rule, the most level steps over cells that are not grounded a path may take since its last grounded
	 * cell (steps down between them do not end the count): a gap a walker strides over. 1: only stepping off an edge; 0 is taken as 1
	 */
	int32 MaxGapCells = 1;
	/** The longest unbroken run of steps down (a level or upward step ends it) a path may hold; 0 = no limit */
	int32 MaxFallCells = 0;
};

/** What a cave route search found: the start it took, how far it flooded, its deepest (or goal) cell and the path there. */
struct VOXELGENERATION_API FVoxelCaveRouteResult
{
	/** A passable start was found: the start cell itself or a cell within StartSnapCells of it */
	bool bStartFound = false;
	/** MaxNodes states were popped with states still waiting and no goal reached */
	bool bCapped = false;
	/** The goal accepted a reached cell: Deepest is that cell */
	bool bGoalReached = false;
	/** States popped from the search's queue (a cell may be popped more than once, with different runs) */
	int32 NodesPopped = 0;
	/** Passable cells reached, the start included */
	int32 Reached = 0;
	/** The start taken, relative to the asked start cell */
	FIntVector Start = FIntVector::ZeroValue;
	/**
	 * The reached cell of least Z (the first found on a tie), or the cell the goal accepted. With SupportCells over 0 the
	 * least Z among the grounded reached cells, and the start when no grounded cell was reached
	 */
	FIntVector Deepest = FIntVector::ZeroValue;
	/** From Start to Deepest, each a face neighbour of the one before; empty when no start was found or the path was too large to find */
	TArray<FIntVector> Path;
	/**
	 * The longest unbroken run of downward steps on the path (a level or upward step ends it) that ends on or passes
	 * through cells that are not grounded: the tallest drop the path asks of a walker. Without the support rule every run counts
	 */
	int32 LongestFallCells = 0;
	/** How many of the reached cells are grounded (0 without the support rule) */
	int32 Grounded = 0;
	/** The shortest-path pass would need more than 400 million states (reached cells times rise, fall and gap runs): no path was taken */
	bool bPathTooLarge = false;
};

/**
 * A search over cells of open space for the deepest place reachable from a start, and a shortest path to it: the
 * cave route diagnostic's core (voxel.World.Caves.Route). Pure: it reads the world only through the IsOpen it is
 * handed, so it runs on any thread and in a headless test on a field written by hand.
 *
 * The flood takes the lowest waiting cell first and steps to the six face neighbours inside the box. A cell is reached
 * when it is passable (every cell of the cube of 2 x Clearance + 1 cells about it open). With MaxRiseCells over 0 a step
 * up adds one to the current run of upward steps, a level step ends the run and a step down takes one off it (never
 * under 0: the run is the cells climbed above the last level step, so stepping down and up again in a shaft does not
 * reset it); a step that would make the run longer than MaxRiseCells is not taken, and a cell reached again by a
 * shorter run is taken again. With MaxFallCells over 0 a run of steps down longer than it is not taken. With
 * SupportCells over 0 the steps are directed: a step down is always allowed, a step up only onto a grounded cell, a
 * level step onto a grounded cell or, over cells that are not, while the level steps since the last grounded cell number
 * at most MaxGapCells (1: stepping off an edge; more: a gap strided over), and the search ends on a grounded cell. The path is a shortest one (fewest steps) through the reached
 * cells that obeys the same rules.
 */
class VOXELGENERATION_API FVoxelCaveRoute
{
public:
	/**
	 * The deepest passable cell reachable from the start, or the first reached cell the goal accepts, and a shortest path
	 * to it that obeys the step rules (rise, fall, support and gap). IsOpen is asked at most once a cell (the search caches) and never outside the box.
	 *
	 * @param Params The clearance, the box, the node cap, the rise, fall, support and gap rules and the start's snap
	 * @param IsOpen Whether a cell (relative to the start cell) is open space
	 * @param IsGoal Optional: whether a reached passable cell ends the search; null: the search runs to the deepest cell
	 * @return The start taken, the counts, the deepest or goal cell and the path; bStartFound false with an empty path when
	 *         neither the start cell nor a cell within StartSnapCells of it is passable
	 */
	static FVoxelCaveRouteResult Search(const FVoxelCaveRouteParams& Params, TFunctionRef<bool(const FIntVector&)> IsOpen,
		TFunction<bool(const FIntVector&)> IsGoal = nullptr);

	/**
	 * Whether a cell stands on a floor: in its own column, one of the SupportCells cells directly under its clearance cube
	 * (Z - Clearance - 1 down to Z - Clearance - SupportCells) is not open.
	 *
	 * @param Cell The cell
	 * @param Clearance Cells each way of the cell's clearance cube
	 * @param SupportCells How many cells under the cube are looked at; 0: none, the cell is not grounded
	 * @param IsOpen Whether a cell is open space
	 * @return True when one of those cells is not open
	 */
	static bool IsGrounded(const FIntVector& Cell, int32 Clearance, int32 SupportCells, TFunctionRef<bool(const FIntVector&)> IsOpen);

	/**
	 * The side, in cells each way (0 to MaxHalf), of the largest open cube about a cell.
	 *
	 * @param Cell The cell
	 * @param MaxHalf The largest half-side tried
	 * @param IsOpen Whether a cell is open space
	 * @return -1 when the cell itself is closed; else the largest k in [0, MaxHalf] whose cube of 2k+1 cells about the cell is all open
	 */
	static int32 OpenCube(const FIntVector& Cell, int32 MaxHalf, TFunctionRef<bool(const FIntVector&)> IsOpen);
};
