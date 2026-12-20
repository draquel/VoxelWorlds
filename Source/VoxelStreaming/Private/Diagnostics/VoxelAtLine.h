// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The line voxel.World.VoxelAt logs (VoxelAtConsole.cpp), built from plain values so a headless test can call it
// (VoxelWorlds.Streaming.VoxelAt.Line).

#include "CoreMinimal.h"
#include "VoxelData.h"

namespace VoxelAtConsole
{
	/**
	 * The line of one voxel read from a resident chunk: "[VoxelAt] pos=(x,y,z) chunk=(cx,cy,cz) lod=<n> resident=1
	 * density=<0..255> material=<n> biome=<n> water=0|1 cave=0|1 underground=0|1", or where the chunk holds no voxel data
	 * "[VoxelAt] pos=(x,y,z) chunk=(cx,cy,cz) resident=0" and nothing else (G440).
	 * @param Position The position asked, world units
	 * @param Chunk The chunk holding the voxel read
	 * @param bResident Whether the chunk holds voxel data
	 * @param LODLevel The chunk's LOD level (not written when bResident is false)
	 * @param Voxel The voxel (not written when bResident is false)
	 * @return The line
	 */
	inline FString BuildLine(const FVector& Position, const FIntVector& Chunk, bool bResident, int32 LODLevel, const FVoxelData& Voxel)
	{
		FString Line = FString::Printf(TEXT("[VoxelAt] pos=(%.1f,%.1f,%.1f) chunk=(%d,%d,%d)"), Position.X, Position.Y, Position.Z, Chunk.X, Chunk.Y, Chunk.Z);
		if (!bResident)
		{
			return Line + TEXT(" resident=0");
		}
		return Line + FString::Printf(TEXT(" lod=%d resident=1 density=%d material=%d biome=%d water=%d cave=%d underground=%d"), LODLevel,
			static_cast<int32>(Voxel.Density), static_cast<int32>(Voxel.MaterialID), static_cast<int32>(Voxel.BiomeID), Voxel.HasWaterFlag() ? 1 : 0,
			Voxel.HasCaveFlag() ? 1 : 0, Voxel.HasUndergroundFlag() ? 1 : 0);
	}
}
