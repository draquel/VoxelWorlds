// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Curves/CurveFloat.h"

/**
 * A curve over [-1, 1] baked to a table of evenly spaced samples, and the lookup of such a table: the continentalness
 * curves of a biome configuration and the curve tables the density shader reads (VOXELGEN_CURVE_TABLE_*,
 * TerrainRegions.ush) are baked and read through it.
 */
struct VOXELCORE_API FVoxelCurveBake
{
	/**
	 * Samples a curve at NumSamples points evenly spaced over [-1, 1] (sample i at -1 + 2 i / (NumSamples - 1)); a curve
	 * with no keys gives MissingValue at every sample.
	 * @param Curve The curve
	 * @param NumSamples Samples in the table (0 gives an empty table; 1 a sample at -1)
	 * @param MissingValue The value of every sample when the curve has no keys
	 * @param OutSamples The table, NumSamples entries
	 */
	static void Bake(const FRuntimeFloatCurve& Curve, int32 NumSamples, float MissingValue, TArray<float>& OutSamples);

	/**
	 * A baked table at a value: the value clamped to [-1, 1], then a lerp between the two neighbouring samples.
	 * MissingValue when the table has fewer than 2 samples.
	 * @param Samples The table (Bake)
	 * @param Value Where it is read
	 * @param MissingValue The value of a table of fewer than 2 samples
	 * @return The table's value
	 */
	static float Eval(const TArray<float>& Samples, float Value, float MissingValue);

	/**
	 * A hash of a table's bits, for the fingerprint; several tables chain by passing one's hash as the next one's Crc.
	 * @param Samples The table
	 * @param Crc The CRC to continue from (0 for a table on its own)
	 * @return The CRC of its floats' bytes
	 */
	static uint32 Hash(const TArray<float>& Samples, uint32 Crc = 0);
};
