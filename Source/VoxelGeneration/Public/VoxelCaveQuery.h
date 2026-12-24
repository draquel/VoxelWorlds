// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

class UVoxelCaveConfiguration;
struct FVoxelRelief3DParams;

/**
 * Stateless, thread-safe cave queries against the procedural generator.
 *
 * The cave-layer sibling of FVoxelSurfaceQuery: answers "how carved is world position P" by
 * re-running the CPU generator's cave-carving math (FVoxelCPUNoiseGenerator::CalculateCaveDensity),
 * decoupled from chunk streaming so it works for any region whether or not a chunk is loaded.
 *
 * Deterministic for a given (cave config, seed). Safe to call off the game thread. Used by the
 * editor field-visualization tools (cave-presence heatmap) and available to gameplay/AI that
 * needs "is there a cave here" without a resident chunk.
 *
 * @see FVoxelSurfaceQuery
 * @see FVoxelCPUNoiseGenerator::CalculateCaveDensity
 */
class VOXELGENERATION_API FVoxelCaveQuery
{
public:
	/**
	 * Cave carve density [0,1] at an explicit world position. 0 = solid (no carving),
	 * 1 = fully carved (open cave).
	 *
	 * Mirrors generation-time carving exactly (FVoxelCPUNoiseGenerator::GenerateChunkHeightmap):
	 * depth below the surface is measured in voxels, and only positions strictly BELOW the terrain
	 * surface carve — at or above the surface this returns 0 (there is no solid terrain to carve).
	 * It reads the vertical depth under SurfaceHeight. On a world with the 3D relief the generator's caves read, in a
	 * column whose relief amplitude is over 0, the depth under the lowest ground the relief can make there
	 * (FVoxelRelief3D::CaveDepthVoxels); the caller passes the column's amplitude and the relief's parameters for that
	 * (G368). With the defaults (no amplitude, no relief) the result is the vertical depth's, as before.
	 *
	 * @param WorldPos      World position to sample.
	 * @param SurfaceHeight Terrain surface Z at WorldPos.XY (e.g. FVoxelSurfaceQuery::GetSurfaceHeight).
	 * @param VoxelSize     World units per voxel (depth below surface is measured in voxels).
	 * @param BiomeID       Surface biome ID for per-biome cave overrides; 0 if unknown.
	 * @param CaveConfig    Cave configuration; null => returns 0.
	 * @param WorldSeed     World seed.
	 * @param bIsUnderwater Whether the surface column is submerged (suppresses caves per config).
	 * @param ReliefAmplitude The column's 3D relief amplitude in uu (FVoxelSurfaceQuery::GetReliefColumnAmplitude); 0 = no relief there
	 * @param Relief        The world's relief parameters (IVoxelWorldMode::GetRelief3D); null = no relief. Read only where ReliefAmplitude is over 0
	 * @param FloorZ        The world's floor, world Z (IVoxelWorldMode::GetWorldBounds().MinZ where its GetUndergroundDepth() is
	 *                      over 0; D228): the carve fades out over the VOXELGEN_CAVE_FLOOR_FADE_VOXELS voxels above it and is
	 *                      0 at and under it, as generation carves. Null = no floor
	 * @return Carve density in [0,1].
	 */
	static float SampleCaveDensityAt(
		const FVector& WorldPos,
		float SurfaceHeight,
		float VoxelSize,
		uint8 BiomeID,
		const UVoxelCaveConfiguration* CaveConfig,
		int32 WorldSeed,
		bool bIsUnderwater = false,
		float ReliefAmplitude = 0.0f,
		const FVoxelRelief3DParams* Relief = nullptr,
		const double* FloorZ = nullptr);
};
