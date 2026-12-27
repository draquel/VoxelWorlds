// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelTerrainShapeConfiguration.h"
#include "Misc/Crc.h"

FString FVoxelRelief3DSettings::DescribeGeneration() const
{
	if (!IsActive())
	{
		return FString();
	}
	return FString::Printf(
		TEXT("Relief3D=%d;Amp=%.6g;Wave=%.6g;Oct=%d;VScale=%.6g;Bias=%.6g;Pull=%.6g;Seed=%d;Mask=%d;MaskWave=%.6g;MaskThr=%.6g;MaskFade=%.6g;SlopeW=%d;SlopeStart=%.6g;SlopeFull=%.6g;SlopeMin=%.6g;WaterMargin=%.6g;NoSea=%d"),
		bEnabled ? 1 : 0, Amplitude, Wavelength, Octaves, VerticalScale, Bias, AboveHeightPull, SeedOffset,
		bRegionMask ? 1 : 0, MaskWavelength, MaskThreshold, MaskFade,
		bSlopeWeight ? 1 : 0, SlopeWeightStart, SlopeWeightFull, MinSlopeWeight, WaterMargin, bSuppressUnderSea ? 1 : 0);
}

bool FVoxelTerrainShapeSettings::ChangesGeneration() const
{
	return bSlopeCorrectedDensity || Relief3D.IsActive();
}

FString FVoxelTerrainShapeSettings::DescribeGeneration() const
{
	// Every setting that changes a voxel, in a fixed order and format: two worlds whose lines are equal shape their
	// terrain alike. Nothing on: empty.
	const FString ReliefLine = Relief3D.DescribeGeneration();
	FString Line;
	// On a smooth world the relief brings the steep-face density, so it counts as the flag (a block world's line says the
	// same: the meshing mode is its own field of the fingerprint); a world with the flag alone describes itself as before
	if (bSlopeCorrectedDensity || !ReliefLine.IsEmpty())
	{
		Line += TEXT("SlopeDensity=1");
	}
	if (!ReliefLine.IsEmpty())
	{
		Line += TEXT(";") + ReliefLine;
	}
	return Line;
}

uint32 FVoxelTerrainShapeSettings::GetGenerationHash() const
{
	return FCrc::StrCrc32(*DescribeGeneration());
}
