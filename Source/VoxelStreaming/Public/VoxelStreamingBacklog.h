// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * What a chunk manager still has to do before its world is as finished as it gets for the view it streams for
 * (UVoxelChunkManager::GetStreamingBacklog). All zero means nothing is queued or in flight; the periodic passes (the LOD
 * evaluation, the scatter's distance pass) can still find new work on a later tick. For tools that wait for the
 * streaming, such as a video render's hold.
 */
struct FVoxelStreamingBacklog
{
	/** Chunks queued for generation or generating */
	int32 Generation = 0;

	/** Chunks queued for meshing or meshing */
	int32 Meshing = 0;

	/** Finished meshes waiting to go to the renderer */
	int32 Uploads = 0;

	/** Seam meshes being built */
	int32 Seams = 0;

	/** Far-field patches queued or building */
	int32 FarField = 0;

	/** Scatter's queued and running work, with the definitions whose assets are still loading */
	int32 Scatter = 0;

	/** Scatter instances not yet written to their components; these wait on an interval of world time */
	int32 ScatterWrites = 0;

	/**
	 * The water's work: lakes and river reaches whose meshes the tick budget left for later, water tiles to be meshed, chunks
	 * that pull their neighbours' water again; and one each for an edit's water still spreading and for generated hydrology
	 * still being worked out or not yet drawn
	 */
	int32 Water = 0;

	/** @return Every piece of work together */
	int32 Total() const { return Generation + Meshing + Uploads + Seams + FarField + Scatter + ScatterWrites + Water; }

	/** @return The counts by name, on one line */
	FString ToString() const
	{
		return FString::Printf(TEXT("gen=%d mesh=%d upload=%d seam=%d far=%d scatter=%d writes=%d water=%d"),
			Generation, Meshing, Uploads, Seams, FarField, Scatter, ScatterWrites, Water);
	}
};
