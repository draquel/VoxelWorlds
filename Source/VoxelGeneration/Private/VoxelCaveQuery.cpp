// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveQuery.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelRelief3D.h"

float FVoxelCaveQuery::SampleCaveDensityAt(
	const FVector& WorldPos,
	float SurfaceHeight,
	float VoxelSize,
	uint8 BiomeID,
	const UVoxelCaveConfiguration* CaveConfig,
	int32 WorldSeed,
	bool bIsUnderwater,
	float ReliefAmplitude,
	const FVoxelRelief3DParams* Relief)
{
	if (!CaveConfig || VoxelSize <= 0.0f)
	{
		return 0.0f;
	}

	// Depth below the terrain surface, in voxels: the vertical depth the CPU generator's caves read,
	// (TerrainHeight - WorldPos.Z) / VoxelSize. Caves only carve solid terrain below the surface; at or above the
	// surface there is nothing to carve.
	const float DepthBelowSurface = (SurfaceHeight - static_cast<float>(WorldPos.Z)) / VoxelSize;
	if (DepthBelowSurface <= 0.0f)
	{
		return 0.0f;
	}

	// In a column with the 3D relief the generator's caves read the depth under the lowest ground the relief can make
	// there, by the same call with the same inputs (FVoxelCPUNoiseGenerator, FVoxelSurfaceQuery::GenerateVoxelAt), so the
	// view shows the caves the chunk carves (G368).
	const float CaveDepth = (Relief && ReliefAmplitude > 0.0f)
		? FVoxelRelief3D::CaveDepthVoxels(*Relief, DepthBelowSurface, ReliefAmplitude, VoxelSize)
		: DepthBelowSurface;

	return FVoxelCPUNoiseGenerator::CalculateCaveDensity(
		WorldPos, CaveDepth, BiomeID, CaveConfig, WorldSeed, bIsUnderwater);
}
