// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * What the chunk showcase draws at a stage, from the stage number alone. Each step from a whole stage to the next sends one
 * front across the tile, from one band before its near corner to one band past its far corner; distances are along the
 * tile's diagonal, in uu.
 */
struct FVoxelShowcaseState
{
	/** The front behind which the ground has risen from the flat map (stage 0 to 1) */
	double Rise = 0.0;

	/** The front behind which the biome colours are drawn (1 to 2) */
	double Biome = 0.0;

	/** The front behind which the terrain's materials are drawn (2 to 3) */
	double Terrain = 0.0;

	/** The front behind which the plants grow (3 to 4) */
	double Plants = 0.0;

	/**
	 * @param Stage 0 to 5
	 * @param SweepLength The tile's diagonal
	 * @param Band How far past a corner a front starts and ends
	 */
	static FVoxelShowcaseState At(double Stage, double SweepLength, double Band)
	{
		const auto Front = [=](double First) { return FMath::Lerp(-Band, SweepLength + Band, FMath::Clamp(Stage - First, 0.0, 1.0)); };
		FVoxelShowcaseState State;
		State.Rise = Front(0.0);
		State.Biome = Front(1.0);
		State.Terrain = Front(2.0);
		State.Plants = Front(3.0);
		return State;
	}

	/** @return A plant's scale, 0 to 1: it grows over one band behind the front. */
	static double PlantScale(double Distance, double Front, double Band)
	{
		return FMath::SmoothStep(0.0, 1.0, (Front - Distance) / Band);
	}

	/**
	 * @param Window 0 the one chunk to 1 the whole tile
	 * @param Dark The brightness outside the window
	 * @return The brightness of the tile's sides: they light up as a whole, while the window opens over its second half
	 */
	static double SideLight(double Window, double Dark)
	{
		return FMath::Lerp(Dark, 1.0, FMath::SmoothStep(0.5, 1.0, Window));
	}

	/**
	 * @param Ring 1 the tiles around the middle one, 2 those around them
	 * @param Rings How many rings there are; they come one after another between stages 4 and 5
	 * @return How far a ring has come, 0 to 1: fast out of the depth, where it is not seen, and slowing into its place
	 */
	static double RingIn(double Stage, int32 Ring, int32 Rings)
	{
		const double Left = 1.0 - FMath::Clamp((Stage - 4.0) * Rings - (Ring - 1), 0.0, 1.0);
		return 1.0 - Left * Left * Left;
	}
};
