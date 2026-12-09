// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UVoxelWorldConfiguration;

/**
 * Where a world's terrain shape settings apply (the terrain variety plan; D220): the flag is read on the infinite
 * plane and the island with smooth meshing. A planet or a block world that names the asset generates as before and
 * has no fingerprint term.
 */
struct VOXELGENERATION_API FVoxelTerrainShape
{
	/** The version of the fingerprint's term: moves when what the settings mean changes */
	static constexpr int32 FingerprintVersion = 1;

	/**
	 * @param Config The world's configuration
	 * @return True when an asset is named, its flag is on, the world is an InfinitePlane or an IslandBowl, and the
	 *         meshing mode is not Cubic
	 */
	static bool UsesSlopeCorrectedDensity(const UVoxelWorldConfiguration& Config);

	/**
	 * @param Config The world's configuration
	 * @return "TerrainShape=1:%08X" (the version and the settings' hash) when UsesSlopeCorrectedDensity, else empty
	 */
	static FString GetFingerprintTerm(const UVoxelWorldConfiguration& Config);
};
