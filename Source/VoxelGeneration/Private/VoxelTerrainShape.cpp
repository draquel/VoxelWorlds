// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelTerrainShape.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelGenerationShared.ush"

bool FVoxelTerrainShape::AppliesToWorld(const UVoxelWorldConfiguration& Config)
{
	return (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl)
		&& Config.MeshingMode != EMeshingMode::Cubic;
}

bool FVoxelTerrainShape::UsesSlopeCorrectedDensity(const UVoxelWorldConfiguration& Config)
{
	// On the worlds these settings apply to, the 3D relief brings the steep-face density with it. A block world has the
	// relief without it (D435), which is why AppliesToWorld stays off block worlds
	return Config.TerrainShapeConfiguration != nullptr
		&& (Config.TerrainShapeConfiguration->Settings.bSlopeCorrectedDensity || Config.TerrainShapeConfiguration->Settings.Relief3D.IsActive())
		&& AppliesToWorld(Config);
}

FString FVoxelTerrainShape::GetFingerprintTerm(const UVoxelWorldConfiguration& Config)
{
	// The steep-face density or the relief: a block world takes the relief alone (D435)
	if (!UsesSlopeCorrectedDensity(Config) && !FVoxelRelief3D::UsesRelief3D(Config))
	{
		return FString();
	}
	return FString::Printf(TEXT("TerrainShape=%d:%08X"), FingerprintVersion, Config.TerrainShapeConfiguration->Settings.GetGenerationHash());
}

float FVoxelTerrainShape::SlopeDivisor(float HeightXMinus, float HeightXPlus, float HeightYMinus, float HeightYPlus, float VoxelSize)
{
	// The column's gradient by central differences over its four neighbours, its square clamped at the steepest slope
	// the divisor follows (VoxelGenerationShared.ush). The density shader must use the same formula, constants and order.
	const float Gx = (HeightXPlus - HeightXMinus) / (2.0f * VoxelSize);
	const float Gy = (HeightYPlus - HeightYMinus) / (2.0f * VoxelSize);
	const float SlopeSquared = FMath::Min(Gx * Gx + Gy * Gy, VOXELGEN_MAX_DENSITY_SLOPE * VOXELGEN_MAX_DENSITY_SLOPE);
	return FMath::Sqrt(1.0f + SlopeSquared);
}
