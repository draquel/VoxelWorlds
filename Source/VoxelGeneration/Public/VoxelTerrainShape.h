// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UVoxelWorldConfiguration;

/**
 * Where a world's terrain shape settings apply (the terrain variety plan; D220): the steep-face flag is read on the
 * infinite plane and the island with smooth meshing. The 3D relief is read on those two in any meshing mode
 * (FVoxelRelief3D::UsesRelief3D, D435). A planet that names the asset, and a block world whose asset has the flag alone,
 * generate as before and have no fingerprint term.
 */
struct VOXELGENERATION_API FVoxelTerrainShape
{
	/** The version of the fingerprint's term: moves when what the settings mean changes */
	static constexpr int32 FingerprintVersion = 1;

	/**
	 * The worlds the steep-face density applies to (D220): the one copy of that rule. The 3D relief has its own, wider
	 * world test, block worlds included (FVoxelRelief3D::UsesRelief3D, D435).
	 * @param Config The world's configuration
	 * @return True when the world is an InfinitePlane or an IslandBowl and the meshing mode is not Cubic
	 */
	static bool AppliesToWorld(const UVoxelWorldConfiguration& Config);

	/**
	 * @param Config The world's configuration
	 * @return True when an asset is named, its flag or its 3D relief is on, the world is an InfinitePlane or an IslandBowl, and the
	 *         meshing mode is not Cubic
	 */
	static bool UsesSlopeCorrectedDensity(const UVoxelWorldConfiguration& Config);

	/**
	 * @param Config The world's configuration
	 * @return "TerrainShape=1:%08X" (the version and the settings' hash) when UsesSlopeCorrectedDensity or
	 *         FVoxelRelief3D::UsesRelief3D (a block relief world), else empty
	 */
	static FString GetFingerprintTerm(const UVoxelWorldConfiguration& Config);

	/**
	 * The steep-face density's divisor of a column: the density is made from the vertical distance to the column's height
	 * over it, so across a steep face it ramps across the face. sqrt(1 + min(Gx^2 + Gy^2, VOXELGEN_MAX_DENSITY_SLOPE^2)),
	 * Gx = (HeightXPlus - HeightXMinus) / (2 * VoxelSize), Gy likewise. The density shader must use the same formula and
	 * constants, in the same order.
	 * @param HeightXMinus The height of the column at -1 voxel in X
	 * @param HeightXPlus The height of the column at +1 voxel in X
	 * @param HeightYMinus The height of the column at -1 voxel in Y
	 * @param HeightYPlus The height of the column at +1 voxel in Y
	 * @param VoxelSize The voxel size (the columns' spacing)
	 * @return The divisor, in [1, sqrt(1 + VOXELGEN_MAX_DENSITY_SLOPE^2)]
	 */
	static float SlopeDivisor(float HeightXMinus, float HeightXPlus, float HeightYMinus, float HeightYPlus, float VoxelSize);
};
