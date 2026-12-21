// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelHash.h"
#include "VoxelGenerationShared.ush"

/**
 * The deep rock's rule (G407; UVoxelBiomeConfiguration's Deep rock settings): whether a voxel at a material depth takes
 * the deep rock. The voxel's start depth is the minimum depth moved by up to half the blend depth either way, by a hash of
 * the voxel's dither key (the key the biome blend dither reads: FVoxelBiomeBlendDither::GridBase plus the local index in
 * generation, KeyAt for a reader of a position). The hash is the shared lattice hash (VoxelHash::Lattice) on the key with
 * VOXELGEN_DEEP_ROCK_SALT as its seed, its top 24 bits as a value in [0, 1). Mirrored bit for bit by GpuDeepRockApplies
 * (BiomeMaterial.ush): the value is an exact multiple of 2^-24 on both sides, and the threshold is formed in the same
 * order of single precision operations (the shader's is precise, so no multiply-add is fused).
 */
namespace VoxelDeepRock
{
	/**
	 * The deep rock's hash of a voxel: uniform on [0, 1) in multiples of 2^-24.
	 *
	 * @param DitherKey The voxel's dither key
	 * @return The hash's top 24 bits over 2^24
	 */
	FORCEINLINE float Hash01(const FIntVector& DitherKey)
	{
		return VoxelHash::Unit(VoxelHash::Lattice(static_cast<uint32>(DitherKey.X), static_cast<uint32>(DitherKey.Y),
			static_cast<uint32>(DitherKey.Z), VOXELGEN_DEEP_ROCK_SALT));
	}

	/**
	 * Whether a voxel takes the deep rock: MaterialDepth >= MinDepth + (Hash01(DitherKey) - 0.5) * BlendDepth. With a blend
	 * depth of 0 every voxel at MinDepth or deeper does, and none above it.
	 *
	 * @param MaterialDepth The voxel's depth under the surface in voxels, as the materials read it
	 * @param MinDepth The deep rock's depth (UVoxelBiomeConfiguration::DeepRockMinDepth)
	 * @param BlendDepth The band the change is dithered over (UVoxelBiomeConfiguration::DeepRockBlendDepth)
	 * @param DitherKey The voxel's dither key
	 * @return True where the voxel takes the deep rock
	 */
	FORCEINLINE bool Applies(float MaterialDepth, float MinDepth, float BlendDepth, const FIntVector& DitherKey)
	{
		// The multiply and the add in two statements, each rounded on its own: a compiler that contracts within a statement
		// (clang's default, -ffp-contract=on) cannot fuse them into a multiply-add, which rounds once and would part from the
		// shader's precise threshold (GpuDeepRockApplies)
		const float Offset = (Hash01(DitherKey) - 0.5f) * BlendDepth;
		const float Threshold = MinDepth + Offset;
		return MaterialDepth >= Threshold;
	}
}
