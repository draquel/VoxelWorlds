// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * The hydrology survey's reading of the ground the 3D relief made (voxel.Water.Hydrology.Survey on a world with the
 * relief; D435). Nothing here changes what a world generates.
 */
namespace VoxelHydrologyMadeGround
{
	/**
	 * The largest relief amplitude that counts as none, in uu. Where the relief's region mask fades out it leaves columns
	 * amplitudes over 0 (1.2e-26 at one point of VoxelDemo's) that move no block: the ground there is the ground without the
	 * relief.
	 */
	constexpr float NoReliefAmplitudeUU = 0.001f;

	/**
	 * Whether a column's relief amplitude counts as none: the survey's edge point over the made ground there is not the
	 * relief's doing (edges_over_made_no_relief).
	 * @param AmplitudeUU The column's amplitude (FVoxelReliefTop::Amplitude), in uu
	 * @return Whether it is at or under NoReliefAmplitudeUU
	 */
	inline bool IsReliefAmplitudeNone(float AmplitudeUU)
	{
		return AmplitudeUU <= NoReliefAmplitudeUU;
	}
}
