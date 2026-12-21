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
	/**
	 * Cells each way that must be open about a passable cell: a passable cell has every cell of the cube of 2k+1 cells
	 * about it open. Not read when ClearanceCells is set
	 */
	int32 Clearance = 1;
	/** The cells about a cell that must be open for it to be passable (offsets, the cell itself included); empty: the cube of Clearance */
	TArray<FIntVector> ClearanceCells;
	/** The search box's lowest corner, inclusive; a cell outside the box is never asked and counts as closed */
	FIntVector BoxMin = FIntVector(-400, -400, -334);
	/** The search box's highest corner, inclusive */
	FIntVector BoxMax = FIntVector(400, 400, 67);
	/**
	 * States popped before the search gives up (a state is a cell with its rise, fall and gap runs: a cell may be popped
	 * more than once). A cell holds at most (MaxRiseCells + 1) x (MaxFallCells + 1) x (MaxGapCells + 1) states: on the
	 * reference line at a grid of 0.25 m (no rise limit, fall 1 m = 4 cells, gap 1.5 m = 6 cells) 1 x 5 x 7 = 35. The
	 * shortest-path pass takes at most 400 million states (reached cells times that count), which an int32 holds
	 */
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
	/**
	 * Whether MaxFallCells counts the cells down since the last grounded cell (a level step over air keeps the count,
	 * a grounded cell ends it); false: a run of consecutive steps down, as before. Read only with the support rule
	 * (SupportCells over 0): without it no cell is grounded, and the run is the consecutive one
	 */
	bool bFallSinceGrounded = false;
	/**
	 * With the support rule: how far under a cell a floor must lie for the cell to be stood on; 0: SupportCells, as before.
	 * A cell stood on (this floor in its own column, and the edge rule's) takes the place of a grounded cell for the level
	 * steps and the gap count, the fall counted since the ground, the search's end, Deepest, Grounded and LongestFallCells;
	 * SupportCells alone (a floor near) still decides a step up. With StandCells 0 and no EdgeColumns the two are the same
	 * test, the support rule as it was (D254)
	 */
	int32 StandCells = 0;
	/**
	 * Columns (offsets in X and Y about a cell, from MakeEdgeColumns) that must each hold a floor for the cell to be stood
	 * on, within EdgeDepthCells under it: a walker kept one footprint clear of a drop it may not fall; empty: no edge rule
	 */
	TArray<FIntPoint> EdgeColumns;
	/**
	 * How far under a cell, the cell's own height included, an edge column's floor may lie: the column's cells from the
	 * cell's lowest support depth (as IsGrounded counts it) down EdgeDepthCells more. A closed cell beside the cell (a wall)
	 * is a floor at its own height
	 */
	int32 EdgeDepthCells = 0;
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
	 * least Z among the grounded reached cells (stood on, with StandCells or EdgeColumns set), and the start when no such
	 * cell was reached
	 */
	FIntVector Deepest = FIntVector::ZeroValue;
	/** From Start to Deepest, each a face neighbour of the one before; empty when no start was found or the path was too large to find */
	TArray<FIntVector> Path;
	/**
	 * The longest unbroken run of downward steps on the path (a level or upward step ends it) that ends on or passes
	 * through cells that are not grounded: the tallest drop the path asks of a walker. Without the support rule every run
	 * counts. With bFallSinceGrounded (and the support rule) the most steps down between two grounded cells of the path,
	 * level steps over air between them included. Grounded here is stood on when StandCells or EdgeColumns are set
	 */
	int32 LongestFallCells = 0;
	/** How many of the reached cells are grounded, stood on with StandCells or EdgeColumns set (0 without the support rule) */
	int32 Grounded = 0;
	/** The shortest-path pass would need more than 400 million states (reached cells times rise, fall and gap runs): no path was taken */
	bool bPathTooLarge = false;
	/** Path cells with a floor within StandCells under them that the edge rule keeps from being stood on (0 without EdgeColumns) */
	int32 ExposedPathCells = 0;
};

/** Why a stored path breaks a rule set (FVoxelCaveRoute::CheckPath) */
enum class EVoxelCaveRouteBreak : uint8
{
	/** The path obeys the rules */
	None,
	/** The cell is not a face neighbour of the one before */
	NotAStep,
	/** The cell is not passable at the rules' clearance or stencil */
	NotPassable,
	/** A step up onto a cell with no floor within SupportCells under it */
	Climb,
	/** A level step over a cell not stood on, more than MaxGapCells since the last cell stood on */
	Gap,
	/** A fall longer than MaxFallCells */
	Fall,
	/** A run of steps up longer than MaxRiseCells */
	Rise,
	/** The path's last cell is not stood on (with the support rule) */
	EndNotStood
};

/** What CheckPath found: the first cell the rules refuse (or none) and the path's cells stood on and kept off by the edge rule */
struct VOXELGENERATION_API FVoxelCaveRouteCheck
{
	/** The index in the path of the first cell the rules refuse; INDEX_NONE: the path obeys them */
	int32 Index = INDEX_NONE;
	/** Why that cell is refused; None when the path obeys the rules */
	EVoxelCaveRouteBreak Why = EVoxelCaveRouteBreak::None;
	/** Path cells stood on, over the whole path */
	int32 Stood = 0;
	/** Path cells with a floor within StandCells under them kept from being stood on by the edge rule alone, over the whole path */
	int32 Exposed = 0;
};

/**
 * A search over cells of open space for the deepest place reachable from a start, and a shortest path to it: the
 * cave route diagnostic's core (voxel.World.Caves.Route). Pure: it reads the world only through the IsOpen it is
 * handed, so it runs on any thread and in a headless test on a field written by hand.
 *
 * The flood takes the lowest waiting cell first and steps to the six face neighbours inside the box. A cell is reached
 * when it is passable (every cell of the cube of 2 x Clearance + 1 cells about it open, or of the stencil ClearanceCells
 * when one is given, such as the pawn's capsule from CapsuleCells). With MaxRiseCells over 0 a step
 * up adds one to the current run of upward steps, a level step ends the run and a step down takes one off it (never
 * under 0: the run is the cells climbed above the last level step, so stepping down and up again in a shaft does not
 * reset it); a step that would make the run longer than MaxRiseCells is not taken, and a cell reached again by a
 * shorter run is taken again. With MaxFallCells over 0 a run of steps down longer than it is not taken (with
 * bFallSinceGrounded and the support rule, the steps down since the last grounded cell, level steps over air between). With
 * SupportCells over 0 the steps are directed: a step down is always allowed, a step up only onto a grounded cell, a
 * level step onto a grounded cell or, over cells that are not, while the level steps since the last grounded cell number
 * at most MaxGapCells (1: stepping off an edge; more: a gap strided over), and the search ends on a grounded cell. The path is a shortest one (fewest steps) through the reached
 * cells that obeys the same rules. With StandCells or EdgeColumns set (the hold rule set, D254) grounded splits in two: a
 * step up needs a floor within SupportCells, and everything else a grounded cell decides needs a cell stood on (a floor
 * within StandCells and every edge column floored). CheckPath replays a stored path under the same step rules.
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
	 * @param IsNoFloor Optional, read only with the support rule: whether a closed cell is no floor (water, say: closed to
	 *        the walk and not stood on), asked of cells IsOpen closed; null: every closed cell is a floor, as before
	 * @return The start taken, the counts, the deepest or goal cell and the path; bStartFound false with an empty path when
	 *         neither the start cell nor a cell within StartSnapCells of it is passable
	 */
	static FVoxelCaveRouteResult Search(const FVoxelCaveRouteParams& Params, TFunctionRef<bool(const FIntVector&)> IsOpen,
		TFunction<bool(const FIntVector&)> IsGoal = nullptr, TFunction<bool(const FIntVector&)> IsNoFloor = nullptr);

	/**
	 * Search from each start in turn until one leaves its start by LeaveCells or more, or reaches the goal. Each start is
	 * searched as Search does, the box about it; the result's cells (Start, Deepest, Path) are in the starts' frame, the
	 * frame IsOpen and IsGoal are asked in.
	 *
	 * @param Params The search's parameters, the box relative to each start
	 * @param Starts Tried in order
	 * @param LeaveCells How far under its start a route must reach to be kept (the start taken, after its snap)
	 * @param IsOpen Whether a cell (in the starts' frame) is open space
	 * @param IsGoal Whether a reached passable cell (in the starts' frame) ends a start's search
	 * @param OutStartIndex The start whose result is returned (the deepest when none leaves); INDEX_NONE when Starts is empty
	 * @return That start's result; NodesPopped is the sum over the starts tried
	 */
	static FVoxelCaveRouteResult SearchFromStarts(const FVoxelCaveRouteParams& Params, TConstArrayView<FIntVector> Starts, int32 LeaveCells,
		TFunctionRef<bool(const FIntVector&)> IsOpen, TFunctionRef<bool(const FIntVector&)> IsGoal, int32& OutStartIndex);

	/**
	 * The cells whose centres lie in a vertical capsule standing on a cell's bottom face, centred on its axis.
	 *
	 * @param RadiusUU The capsule's radius
	 * @param HalfHeightUU Its half height, the caps included (taken as at least the radius)
	 * @param GridUU The cell's size
	 * @return The offsets, (0,0,0) included and first, then the rest from the lowest layer up
	 */
	static TArray<FIntVector> CapsuleCells(double RadiusUU, double HalfHeightUU, double GridUU);

	/**
	 * The cells whose cubes (side GridUU, centred on the cell) hold a point inside the same capsule as CapsuleCells' (vertical,
	 * standing on the cell's bottom face, centred on its axis): every cell the capsule touches, where CapsuleCells keeps only
	 * those whose centres it holds. A cube that meets the capsule only on its surface is left out, so the lowest layer is
	 * CapsuleCells' own (Z 0) and the floor under a cell is read as before. For radius 34, half height 88 at grid 25: the 3 x 3
	 * columns from Z 0 to 6 and the centre cell at Z 7, 64 cells (CapsuleCells: the 5 columns of a cross from Z 0 to 6, 35).
	 * The hold rule set's stencil (D254, G456: a wall between the cross's columns closes the capsule's way). With a step
	 * height, a cell the touch adds (one CapsuleCells does not hold) is left out when its cube's top face lies at or under
	 * the step height over the feet (the cube of layer Z k spans k to k + 1 cells over them): a lip the pawn steps over
	 * does not close its way. For (34, 88, 25) with a step of 50 that leaves out Z 0 and 1 of the four diagonal columns, 56
	 * cells; every cell CapsuleCells holds stays.
	 *
	 * @param RadiusUU The capsule's radius
	 * @param HalfHeightUU Its half height, the caps included (taken as at least the radius)
	 * @param GridUU The cell's size
	 * @param StepHeightUU The pawn's step height over its feet; 0 (the default): every touched cell
	 * @return The offsets, (0,0,0) included and first, then the rest by Z, then Y, then X ascending; (0,0,0) alone when GridUU
	 *         is not over 0
	 */
	static TArray<FIntVector> CapsuleCellsTouched(double RadiusUU, double HalfHeightUU, double GridUU, double StepHeightUU = 0.0);

	/**
	 * The columns whose centres lie within a radius of a cell's axis, for the edge rule (FVoxelCaveRouteParams::EdgeColumns).
	 *
	 * @param RadiusUU The radius (the pawn's capsule radius and a margin, say)
	 * @param GridUU The cell's size
	 * @return The offsets in X and Y: (0,0) first, then by distance from the axis, ties by Y then X; (0,0) alone when GridUU
	 *         is not over 0
	 */
	static TArray<FIntPoint> MakeEdgeColumns(double RadiusUU, double GridUU);

	/**
	 * Replays a path under a rule set as the search would step it: the start's label as Search sets it (the gap count full
	 * when the start is not stood on), each step tried by the same rise, climb, gap and fall rules, every cell passable, the
	 * last cell stood on. The box is the path's bounds grown by the rules' reach (the stencil or clearance cube, the
	 * support, stand and edge depths, the edge columns); Params' own box is not read, so a cell outside the box the path
	 * was searched in is asked of IsOpen.
	 *
	 * @param Params The rule set: the clearance or stencil, the rise, fall, support, stand, gap and edge rules
	 * @param Path The cells, start first, in the frame IsOpen is asked in
	 * @param IsOpen Whether a cell is open space
	 * @param IsNoFloor Optional: whether a closed cell is no floor, as Search reads it; null: every closed cell is a floor
	 * @return The index of the first cell refused and why (INDEX_NONE and None for a path that obeys the rules, an empty
	 *         path among them), and the path's cells stood on and exposed
	 */
	static FVoxelCaveRouteCheck CheckPath(const FVoxelCaveRouteParams& Params, TConstArrayView<FIntVector> Path,
		TFunctionRef<bool(const FIntVector&)> IsOpen, TFunction<bool(const FIntVector&)> IsNoFloor = nullptr);

	/**
	 * Whether a cell stands on a floor: in its own column, one of the SupportCells cells directly under its clearance cube
	 * (Z - Clearance - 1 down to Z - Clearance - SupportCells) is not open. With a stencil (ClearanceCells) the search
	 * passes the depth of the stencil's lowest cells under the cell (the negated least Z: 0 for the capsule, which stands
	 * on the cell) as Clearance.
	 *
	 * @param Cell The cell
	 * @param Clearance Cells each way of the cell's clearance cube: how far under the cell the support's cells begin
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
