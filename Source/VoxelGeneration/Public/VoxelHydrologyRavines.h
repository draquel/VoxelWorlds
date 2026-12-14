// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelConditioningLineShape.h"

/**
 * Hydrology at a ravine (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5.1; D238): the line of a reach where its
 * descent comes onto a ravine. A brook that meets a ravine runs down its floor on the ravine's own centre line; between
 * the reach's line off the ravine and that centre line the stretch goes straight down the wall, runs a straight lead
 * over the floor, turns onto the centre line's direction by a circular arc of the bend bound's radius and eases onto the
 * centre line. Pure and thread-safe; plain positions on a heightmap world, measured in X and Y (Z is carried, not read).
 */
namespace VoxelHydrologyRavines
{
	/**
	 * The line of a reach from where its descent comes onto a ravine to where it leaves it (D238). The rule: the stretch
	 * leaves Before's last vertex on a heading (square to the centre line, or Before's own last heading), straight down
	 * the wall from the rim to the wall's foot; then a straight lead over the floor (up to two spacings, less where the
	 * floor is too narrow for it); then a circular arc of FVoxelConditioningLineShape::GetCornerRadius onto the centre
	 * line's direction; then an ease of the offset left onto the centre line, ending on one of Line's vertices; then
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
	 * @param OutZones Receives each vertex's zone: Wall while past the floor's half width, else Floor (emptied first)
	 * @return False, with OutPoints and OutZones left empty, when Line has fewer than two vertices or Spacing or MaxTurn
	 *         is not positive; when the heading does not reach the floor within the entry's distance and four outer half
	 *         widths (a heading shallower than about 7 degrees to the line is refused); when no lead lets the arc fit on
	 *         the floor at the entry's heading (no vertex turns on a wall); when the heading runs so nearly against the
	 *         line's direction that no side to turn to can be chosen; or when the line ends before the ease does. The
	 *         caller then takes its next attempt or lays the run another way
	 */
	VOXELGENERATION_API bool MakeStretch(TConstArrayView<FVector> Before, TConstArrayView<FVector> Line, float FloorHalfWidth, float OuterHalfWidth,
		double Spacing, double MaxTurn, bool bOwnHeading, TArray<FVector>& OutPoints, TArray<FVoxelConditioningLineShape::ERiverProfileZone>& OutZones);
}
