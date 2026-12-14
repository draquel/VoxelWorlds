// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelConditioningLineShape.h"

class FVoxelValleyNetwork;

/**
 * Hydrology at a ravine (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5.1; D238): the line of a reach where its
 * descent comes onto a ravine. A brook that meets a ravine runs down its floor on the ravine's own centre line; between
 * the reach's line off the ravine and that centre line the stretch goes straight down the wall, runs a straight lead
 * over the floor, turns onto the centre line's direction by a circular arc of the bend bound's radius or more and eases onto the
 * centre line. Pure and thread-safe; plain positions on a heightmap world, measured in X and Y (Z is carried, not read).
 */
namespace VoxelHydrologyRavines
{
	/**
	 * The radii a stretch's arc may take, as multiples of GetStretchRadius, the largest first. A floor that falls steeply
	 * needs a wider arc than the bend bound's for the bed's target to hold a tenth of a voxel across each bend's
	 * bisector: the arc takes the smallest of these that holds it at the floor's grade (the largest when none does),
	 * and a smaller one where the floor is too narrow for it or too little line is left for the ease. A radius wider than
	 * the bound's is taken only with a lead of a spacing at least, so the vertex where the arc begins to turn lies on the floor.
	 */
	inline constexpr double StretchRadiusLadder[] = { 2.0, 1.5, 1.25, 1.0 };

	/**
	 * The stretch arc's smallest radius: the bend bound's corner radius (FVoxelConditioningLineShape::GetCornerRadius)
	 * over 0.95, since an arc at that radius, sampled a spacing apart along its quarter-spacing chords, turns by up to a
	 * tenth of a degree past the bound at some vertices.
	 * @param Spacing The reach's vertex spacing
	 * @param MaxTurn The bend bound, radians
	 * @return The radius, uu
	 */
	VOXELGENERATION_API double GetStretchRadius(double Spacing, double MaxTurn);

	/**
	 * The length along the centre line over which a stretch eases the offset its arc ends at onto the line: long enough
	 * that the smoothstep's bend at either end stays under half the bound, two spacings at least.
	 * @param Offset The arc's end's distance from the centre line, uu
	 * @param Spacing The reach's vertex spacing
	 * @param MaxTurn The bend bound, radians
	 * @return The ease's length along the line, uu (the ease ends on the first of the line's vertices at or past it)
	 */
	VOXELGENERATION_API double GetEaseLength(double Offset, double Spacing, double MaxTurn);

	/**
	 * The line of a reach from where its descent comes onto a ravine to where it leaves it (D238). The rule: the stretch
	 * leaves Before's last vertex on a heading (square to the centre line, or Before's own last heading), straight down
	 * the wall from the rim to the wall's foot; then a straight lead over the floor (up to two spacings, less where the
	 * floor is too narrow for it); then a circular arc onto the centre line's direction, of a radius of
	 * StretchRadiusLadder times GetStretchRadius (the bound's on a level floor, wider on a falling one, where it fits);
	 * then an ease of the offset left onto the centre
	 * line (GetEaseLength), ending on one of Line's vertices; then
	 * Line's vertices to its last. A Before of fewer than two vertices is a reach that begins on the ravine (a spring that
	 * lies on one): the stretch is Line itself, every zone Floor. Each vertex's Z is the line's floor on the floor and an
	 * interpolation from the floor to Before's last Z on the wall; the caller reads the ground again along the line.
	 * @param Before The reach's line before the ravine; its last vertex is the last off the ravine. Fewer than two vertices: the reach begins on the ravine
	 * @param Line The ravine's centre line from the entry's arc down (FVoxelValleyNetwork::GetRavineLine at Spacing)
	 * @param FloorHalfWidth The ravine's floor's half width
	 * @param OuterHalfWidth The ravine's outer half width (to the rim)
	 * @param Spacing The reach's vertex spacing
	 * @param MaxTurn The most a reach of this width may turn at a vertex, radians (GetMaxTurnForReach)
	 * @param bOwnHeading False: down the wall square to the centre line; true: on Before's own last heading
	 * @param OutPoints Receives the stretch, sampled a spacing apart along it from Before's last vertex (which is left
	 *        out, so the first vertex lies a spacing or a little less past it, before the rim when that vertex is more
	 *        than a spacing off it): down the wall, a straight lead on the floor, an arc onto the line's direction, an
	 *        ease onto the line, then Line's vertices to its last (emptied first)
	 * @param OutZones Receives each vertex's zone: Open beyond the outer half width (the approach from a Before's last
	 *        vertex farther out than the rim), Wall between it and the floor's half width, else Floor (emptied first)
	 * @param VoxelSize The world's voxel size, for the arc's radius on a falling floor (Line's Z is the floor's height);
	 *        0: the arc keeps the bound's radius where it fits, whatever the floor's grade
	 * @param OutArcFrom Receives the index in OutPoints of the first vertex of the arc and the ease (past the wall and
	 *        the lead), when not null: the vertices from it to OutLineFrom lie on the floor
	 * @param OutLineFrom Receives the index in OutPoints of Line's first own vertex (where the ease ends), when not null:
	 *        the vertices from it on lie on the centre line by construction
	 * @return False, with OutPoints and OutZones left empty, when Line has fewer than two vertices or Spacing or MaxTurn
	 *         is not positive; when the heading does not reach the floor within the entry's distance and four outer half
	 *         widths (a heading shallower than about 7 degrees to the line is refused); when no lead lets the arc fit on
	 *         the floor at the entry's heading (no vertex turns on a wall); when the heading runs so nearly against the
	 *         line's direction that no side to turn to can be chosen; or when the line ends before the ease does. The
	 *         caller then takes its next attempt or lays the run another way
	 */
	VOXELGENERATION_API bool MakeStretch(TConstArrayView<FVector> Before, TConstArrayView<FVector> Line, float FloorHalfWidth, float OuterHalfWidth,
		double Spacing, double MaxTurn, bool bOwnHeading, TArray<FVector>& OutPoints, TArray<FVoxelConditioningLineShape::ERiverProfileZone>& OutZones,
		double VoxelSize = 0.0, int32* OutArcFrom = nullptr, int32* OutLineFrom = nullptr);

	/**
	 * A ravine's line as a descent walks it (D238): the hydrology cells its centre line passes from the seed down, in
	 * order. A cell the line comes back to after leaving it ends the loop there (the cells between are left out), so no
	 * cell is listed twice and each listed cell is a neighbour (of eight) of the one before. The way on from a listed
	 * cell is the next listed cell, the cell's alone whichever descent comes to it.
	 */
	struct VOXELGENERATION_API FRavineCells
	{
		/** The ravine's seed */
		FIntPoint Seed = FIntPoint::ZeroValue;

		/** The cells, down the line */
		TArray<FIntPoint> Cells;

		/** Each cell's arc: the arc of the first line vertex that falls in it, uu from the seed (FindRavineAt's arc) */
		TArray<double> Arcs;

		/** Each cell's distance along the line in X and Y to that vertex, uu from the seed */
		TArray<double> Along;

		/** Each cell's place on the line: that vertex */
		TArray<FVector> Places;
	};

	/**
	 * A ravine's cells (FRavineCells), from its centre line sampled a quarter cell apart.
	 * @param Network The valley network the ravine belongs to
	 * @param Seed The ravine's seed
	 * @param CellSize The hydrology grid's cell size
	 * @param CellAt The hydrology cell a place lies in
	 * @param Out Receives the cells
	 * @return False when no kept ravine has that seed
	 */
	VOXELGENERATION_API bool MakeRavineCells(const FVoxelValleyNetwork& Network, const FIntPoint& Seed, double CellSize,
		TFunctionRef<FIntPoint(const FVector& Place)> CellAt, FRavineCells& Out);

	/**
	 * Where a descent that comes to a cell on a ravine joins its cells: the cell itself when it is one of them, else the
	 * first whose arc is at or past the cell's own arc on the line (the last when none is).
	 * @param Cells The ravine's cells
	 * @param Cell The cell the descent came to
	 * @param Arc The cell's arc on the ravine's line (FVoxelRavineAt::Arc at its place)
	 * @return The index in Cells, or INDEX_NONE when Cells is empty
	 */
	VOXELGENERATION_API int32 FindRavineEntry(const FRavineCells& Cells, const FIntPoint& Cell, double Arc);

	/** A cell of a river chain, as MakeChainLine reads it */
	struct FChainCell
	{
		/** The hydrology cell */
		FIntPoint Cell = FIntPoint::ZeroValue;

		/** Its place, where distances are measured (Z 0) */
		FVector Place = FVector::ZeroVector;

		/** Whether a descent followed a ravine's line through it; then Seed and Arc name the place on that line */
		bool bOnRavine = false;
		FIntPoint Seed = FIntPoint::ZeroValue;
		double Arc = 0.0;
	};

	/** A river chain's line where it follows ravines (MakeChainLine) */
	struct FChainLine
	{
		/** The vertices, about a spacing apart (Z 0) */
		TArray<FVector> Points;

		/** Each vertex's zone: Floor or Wall on a ravine, else Open */
		TArray<FVoxelConditioningLineShape::ERiverProfileZone> Zones;

		/** The runs on ravines' lines (a join's last cell counted as one), and of them those laid as rounded cells (not lined) */
		int32 NumRuns = 0;
		int32 NumUnlined = 0;

		/** A run on a ravine's line: the ravine, whether it was laid on the line (else as rounded cells) and whether it is a join's last cell */
		struct FRun
		{
			FIntPoint Seed = FIntPoint::ZeroValue;
			bool bLined = false;
			bool bJoin = false;
			/** A lined run: the first and the last of Points its stretch laid (INDEX_NONE when unlined) */
			int32 FirstVertex = INDEX_NONE;
			int32 LastVertex = INDEX_NONE;
			/**
			 * A lined run: the first of Points on its arc or its ease, and the first on the centre line by construction
			 * (past the ease; every vertex from it to LastVertex lies on the line); INDEX_NONE when none was kept
			 */
			int32 ArcVertex = INDEX_NONE;
			int32 LineVertex = INDEX_NONE;
		};

		/** The runs, in the order laid along the line */
		TArray<FRun> Runs;

		/** Whether every rounded piece came within the bend bound and no vertex turns by more than the bound's margin of it */
		bool bWithinBound = true;

		/**
		 * Why the line is not fit: a stretch onto a ravine refused on an attempt that may not fall back, a piece of places
		 * that could not be rounded within the bend bound, or the vertex that turns most past the bound's margin and where
		 * (on a ravine, off them, coming onto or leaving one); empty when the line is fit
		 */
		FString Fault;
	};

	/**
	 * The line of a river chain whose cells follow ravines (D238). The cells off a ravine are rounded as any chain's are;
	 * a run of two cells or more on one ravine's line (the arcs rising) is laid on that line: from the place of its first
	 * cell's arc to its last's (on to the ravine's end when the chain goes on past it and that end lies in the last cell),
	 * reached by MakeStretch from the rounded line before it (the line taken from where the approach comes square to it
	 * when that lies before the first cell's arc). The approach's places within the ravine's rim are left out; heading
	 * square to the line, the places off the ravine are rounded with the rim's place on that heading and a straight tail
	 * on into the ravine, the rounded line is cut at the rim and the stretch goes on on its heading there, so the turn
	 * square is made on open ground, never at the rim. Leaving a run, the line goes on in the run's last direction for a
	 * lead (the places within it left out), and the places after it are rounded holding that direction at their start, so the
	 * turn off the run is the rounding's, past the run's end. Where those places cannot be rounded so on the attempt that
	 * may fall back, the run is laid as its rounded cells instead, as a run whose stretch is refused (once per run). A cell on a ravine's line alone is the place of its arc on the line, but for a chain's last cell when the
	 * chain ends at a join there (JoinWithin over 0): the line comes over the rim as onto a run, runs straight on down the
	 * wall and ends where it first comes within JoinWithin of the joined reach's line (JoinLine), in that reach's water; a
	 * heading that never comes so near goes straight from the rim to the joined line's first vertex instead. A chain
	 * that starts on a run starts on the line itself.
	 * @param Network The valley network
	 * @param Cells The chain's cells
	 * @param Spacing The vertex spacing
	 * @param MaxTurn The bend bound of a reach this wide, radians
	 * @param VoxelSize The world's voxel size (MakeStretch's arc on a falling floor)
	 * @param ExitLead How far the line leaving a run goes on in the run's last direction, at most (half the way to the next place at most)
	 * @param bOwnHeading Onto a ravine on the approach's own heading (true) or square to the line (false)
	 * @param bFallback Whether a run whose stretch is refused, or after which the places cannot be rounded holding its last
	 *                  direction, is laid as rounded cells (else the line is not made: Fault)
	 * @param JoinWithin The half width of the reach the chain joins at its last cell, or 0 when it ends at no join
	 * @param JoinLine The line of the reach the chain joins, from its first vertex (the join); empty when it ends at no join
	 * @param CellAt The hydrology cell a place lies in
	 * @param Round Rounds a piece of raw places into vertices a spacing apart, holding the heading it is given at the piece's
	 *              start (a zero heading: the start's direction is free): false when not within the bend bound
	 * @param Out Receives the line
	 */
	VOXELGENERATION_API void MakeChainLine(const FVoxelValleyNetwork& Network, TConstArrayView<FChainCell> Cells, double Spacing, double MaxTurn, double VoxelSize,
		double ExitLead, bool bOwnHeading, bool bFallback, double JoinWithin, TConstArrayView<FVector> JoinLine, TFunctionRef<FIntPoint(const FVector& Place)> CellAt,
		TFunctionRef<bool(TConstArrayView<FVector> Raw, const FVector2D& StartHeading, TArray<FVector>& OutRounded)> Round, FChainLine& Out);
}
