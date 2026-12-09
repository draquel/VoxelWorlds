// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelTerrainShape.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"

bool FVoxelTerrainShape::UsesSlopeCorrectedDensity(const UVoxelWorldConfiguration& Config)
{
	return Config.TerrainShapeConfiguration != nullptr
		&& Config.TerrainShapeConfiguration->Settings.bSlopeCorrectedDensity
		&& (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl)
		&& Config.MeshingMode != EMeshingMode::Cubic;
}

FString FVoxelTerrainShape::GetFingerprintTerm(const UVoxelWorldConfiguration& Config)
{
	if (!UsesSlopeCorrectedDensity(Config))
	{
		return FString();
	}
	return FString::Printf(TEXT("TerrainShape=%d:%08X"), FingerprintVersion, Config.TerrainShapeConfiguration->Settings.GetGenerationHash());
}
