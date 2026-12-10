// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelTerrainShapeConfiguration.h"
#include "Misc/Crc.h"

bool FVoxelTerrainShapeSettings::ChangesGeneration() const
{
	return bSlopeCorrectedDensity;
}

FString FVoxelTerrainShapeSettings::DescribeGeneration() const
{
	// Every setting that changes a voxel, in a fixed order and format: two worlds whose lines are equal shape their
	// terrain alike. Nothing on: empty.
	FString Line;
	if (bSlopeCorrectedDensity)
	{
		Line += TEXT("SlopeDensity=1");
	}
	return Line;
}

uint32 FVoxelTerrainShapeSettings::GetGenerationHash() const
{
	return FCrc::StrCrc32(*DescribeGeneration());
}
