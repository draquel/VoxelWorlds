// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UVoxelWorldConfiguration;

/**
 * Cave entrances (D227, D241): seeded tunnels from the surface that end in a cave, on the heightmap worlds meshed smooth
 * (the infinite plane and the island) whose caves are on with an enabled layer. The settings are on the cave
 * configuration (FVoxelCaveEntranceSettings); this is where the worlds they apply to are decided, and the save
 * fingerprint's term. A world that has not turned them on generates what it did and has no term.
 */
class VOXELGENERATION_API FVoxelCaveEntrances
{
public:
	/** The version of the fingerprint's term: moves when what the settings mean changes */
	static constexpr int32 Version = 1;

	/**
	 * The worlds cave entrances apply to: an infinite plane or an island with smooth meshing, caves on in the world and in
	 * its cave configuration, with at least one enabled layer. A planet and a block world ignore them (the settings warning
	 * says so).
	 *
	 * @param Config The world's configuration
	 * @return True when the world's caves can have entrances
	 */
	static bool AppliesToWorld(const UVoxelWorldConfiguration& Config);

	/**
	 * The save fingerprint's term of the entrance settings.
	 *
	 * @param Config The world's configuration
	 * @return "CaveEntrances=%d:%08X" (the version and the hash of the sanitised settings' description) when AppliesToWorld
	 *         and the entrances are on, else empty
	 */
	static FString GetFingerprintTerm(const UVoxelWorldConfiguration& Config);
};
