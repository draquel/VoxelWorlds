// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelCoreTypes.h"
#include "VoxelHash.h"

/**
 * A noise-space point split for precision (spherical Phase 6, WM-BP5): the integer lattice cell holding it and the
 * fraction within that cell. For Simplex the split is in the skewed lattice; for Perlin, Cellular and Voronoi in the
 * cube lattice. The cell wraps mod 2^32 (the lattice hash reads only its 32 bits), so any double position splits.
 */
struct VOXELGENERATION_API FVoxelNoiseSplit
{
	/** Lattice cell (wrapping). */
	FIntVector Cell = FIntVector::ZeroValue;

	/** Fraction within the cell, in [0, 1) on each axis. */
	FVector3f Frac = FVector3f::ZeroVector;
};

/** Which table of twelve gradients the Simplex kernel reads (D235, G378) */
enum class EVoxelSimplexGradients : uint8
{
	/** The published table, the twelve edge midpoints of a cube: every field but a heightmap world's ridged sum */
	Classic,
	/** The same twelve turned by one fixed rotation off the lattice's edges: a heightmap world's ridged sum */
	Turned
};

/**
 * The terrain noise of every world mode: the noise every field samples (terrain, continentalness, temperature, moisture,
 * caves and ores), on the CPU and, bit for bit in its algebra, on the GPU (VoxelNoise.ush). FVoxelCPUNoiseGenerator::FBM3D,
 * the heightmap entry point, comes through here (planets since spherical Phase 6, WM-BP5, D22; heightmap worlds since the
 * world modes review's MP4, D39, GenerationVersion 3; named FVoxelPlanetNoise until CR3, CORE-28).
 *
 * Two things differ from the classic table noise heightmap worlds sampled before MP4 (the tests' VoxelClassicNoiseControl::ClassicFBM3D):
 *
 * - A hashed integer lattice (LatticeHash, the ore Rarity hash's mixing) instead of Ken Perlin's 256-entry permutation
 *   table, so the noise has no period: the old table repeated every field every 256 lattice units, a 1,000 km planet's
 *   terrain 61 times around its equator.
 * - Split-origin sampling: a sample point is an origin, split in double into an integer lattice cell and a float fraction
 *   per octave (Split), plus a small float offset in noise units. Every float operation sees only values of the size of
 *   a cell, so the noise is exact to float precision at any distance from the centre (a float position at 1e8 uu is 8 uu
 *   coarse: 10 uu terraces in the terrain's top octave on Review_Planet_L). The CPU splits each sample at the point
 *   itself (FBM3D(Position)); the GPU splits a per-chunk origin on the CPU and adds each voxel's offset (FBM3D(Origin,
 *   Offset) is that form on the CPU, for parity and tests).
 *
 * - A continuous Simplex kernel (G43, PlanetGenerationVersion 6): the classic (0.6 - d^2)^4 corner weight stepped where
 *   a sample crossed into the next simplex (up to 136 uu along Review_Planet_L's cube face edges, where every octave's
 *   boundary lies); it is now that weight less its value and slope at d^2 = 0.5 (the classic one is the tests' control,
 *   VoxelClassicNoiseControl).
 *
 * - Two gradient tables for the Simplex kernel (EVoxelSimplexGradients; D235, G378): the classic twelve, six of which
 *   (the rows of mixed sign, as (1, -1, 0)) are each orthogonal to three of the simplex lattice's edge directions, so the
 *   ridged form, a crest where an octave crosses 0, ran in long straight creases on a flat sample plane; and those twelve
 *   turned by one fixed rotation (VOXELGEN_SIMPLEX_GRAD3_TURNED). Only a heightmap world's ridged sum reads the turned
 *   table (HeightmapGradients); every other field, the plain form and every planet read the classic one, with the bits
 *   they had.
 *
 * The octave loop (frequencies multiplied in float, amplitudes, normalisation) is FVoxelCPUNoiseGenerator::FBM3D's.
 *
 * Thread safety: stateless, any thread.
 * @see WORLD_MODES_REVIEW_PLAN.md §20.1 (WM-BP5, D22), Shaders/Private/VoxelNoise.ush
 */
class VOXELGENERATION_API FVoxelNoise
{
public:
	/** Most octaves a field has (FVoxelNoiseParams::Octaves' ClampMax). */
	static constexpr int32 MaxOctaves = 16;

	/** The lattice hash: VoxelHash::Lattice (the one mix generation shares, mirrored by VoxelHash.ush). */
	static uint32 LatticeHash(uint32 X, uint32 Y, uint32 Z, int32 Seed)
	{
		return VoxelHash::Lattice(X, Y, Z, Seed);
	}

	/**
	 * Split a noise-space point (a position already multiplied by the octave's frequency) into its lattice cell and
	 * fraction, in double: in the skewed lattice for Simplex, the cube lattice otherwise.
	 *
	 * @param NoisePoint The point in noise units
	 * @param Type Noise type
	 * @return The split
	 */
	static FVoxelNoiseSplit Split(const FVector& NoisePoint, EVoxelNoiseType Type);

	/**
	 * One octave of noise at Origin + Offset.
	 *
	 * @param Origin The split origin
	 * @param Offset The sample's offset from the origin in noise units (unskewed; small: a few cells for float precision)
	 * @param Type Noise type (Cellular: F1 mapped to [-1, 1]; Voronoi: F2 - F1 mapped to [-1, 1], as the heightmap FBM)
	 * @param Seed The field's seed
	 * @param Gradients The gradient table Simplex reads (the other types ignore it)
	 * @return Noise in about [-1, 1]
	 */
	static float Sample(const FVoxelNoiseSplit& Origin, const FVector3f& Offset, EVoxelNoiseType Type, int32 Seed,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/**
	 * Simplex noise at Origin + Offset (Origin split in the skewed lattice): about [-1, 1], continuous across simplices.
	 *
	 * @param Origin The split origin
	 * @param Offset The sample's offset from the origin in noise units
	 * @param Seed The field's seed
	 * @param Gradients The gradient table the corners read
	 * @return Noise in about [-1, 1]
	 */
	static float Simplex(const FVoxelNoiseSplit& Origin, const FVector3f& Offset, int32 Seed,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/** Perlin (improved gradient) noise at Origin + Offset: about [-1, 1]. */
	static float Perlin(const FVoxelNoiseSplit& Origin, const FVector3f& Offset, int32 Seed);

	/**
	 * Cellular (Worley) noise at Origin + Offset: the distances to the nearest two feature points over the 3x3x3 cells
	 * around the sample, one feature point per cell from the hash.
	 *
	 * @param OutF1 Nearest distance
	 * @param OutF2 Second nearest distance
	 * @param OutCellID Optional: a [0, 1) value per nearest cell (Voronoi)
	 */
	static void Cellular(const FVoxelNoiseSplit& Origin, const FVector3f& Offset, int32 Seed, float& OutF1, float& OutF2, float* OutCellID = nullptr);

	/**
	 * Each octave's frequency as the FBM loop computes it: Frequency, then multiplied by Lacunarity in float per octave.
	 *
	 * @param Params Noise parameters
	 * @param OutFrequencies MaxOctaves floats
	 * @return The number of octaves (Params.Octaves clamped to [1, MaxOctaves])
	 */
	static int32 OctaveFrequencies(const FVoxelNoiseParams& Params, float* OutFrequencies);

	/**
	 * One ridged octave (FVoxelNoiseParams::bRidged): (1 - |n|)^2, a crest where the sample crosses 0. NoiseRidgedOctave
	 * in VoxelNoise.ush is the same.
	 *
	 * @param Value The octave's sample, about [-1, 1]
	 * @return The ridged value, in [0, 1]
	 */
	static float RidgedOctave(float Value)
	{
		const float Ridge = 1.0f - FMath::Abs(Value);
		return Ridge * Ridge;
	}

	/**
	 * The normalised octave sum as the fBm returns it: unchanged, or for a ridged sum in [0, 1] mapped to [-1, 1].
	 *
	 * @param Normalised The octave sum over the sum of the weights
	 * @param bRidged FVoxelNoiseParams::bRidged
	 * @return The fBm value, about [-1, 1]
	 */
	static float FinishFBM(float Normalised, bool bRidged)
	{
		return bRidged ? Normalised * 2.0f - 1.0f : Normalised;
	}

	/**
	 * fBm at a position, each octave split at the point itself (the CPU paths: generation, the surface function, the
	 * surface queries, the map).
	 *
	 * @param Position Sample position in uu (double): relative to the planet centre on a planet, the world position on a
	 *                 heightmap world
	 * @param Params Noise parameters
	 * @param Gradients The gradient table a Simplex sum reads
	 * @return Noise in about [-1, 1]
	 */
	static float FBM3D(const FVector& Position, const FVoxelNoiseParams& Params,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/**
	 * fBm at Origin + Offset: Origin split per octave (SplitOctaves), Offset scaled by each octave's frequency in float.
	 * The GPU's form (NoiseFBM3D), on the CPU for parity and tests.
	 *
	 * @param Origin Origin in uu (double)
	 * @param Offset The sample's offset from Origin in uu (float; within a chunk or so)
	 * @param Params Noise parameters
	 * @param Gradients The gradient table a Simplex sum reads
	 * @return Noise in about [-1, 1]
	 */
	static float FBM3D(const FVector& Origin, const FVector3f& Offset, const FVoxelNoiseParams& Params,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/** An fBm's origin with its per-octave splits and frequencies worked out: what a caller with many offsets about one origin keeps. */
	struct FFBMOrigin
	{
		int32 Count = 0;
		float Frequencies[MaxOctaves];
		FVoxelNoiseSplit Splits[MaxOctaves];
	};

	/**
	 * An origin's splits for FBM3DAt.
	 *
	 * @param Origin Origin in uu (double)
	 * @param Params Noise parameters
	 * @param Out The origin's octaves
	 */
	static void MakeFBMOrigin(const FVector& Origin, const FVoxelNoiseParams& Params, FFBMOrigin& Out);

	/**
	 * FBM3D at Origin + Offset from an origin split once: the same value.
	 *
	 * @param Origin The origin, from MakeFBMOrigin with the same Params
	 * @param Offset The sample's offset from the origin in uu
	 * @param Params Noise parameters
	 * @param Gradients The gradient table a Simplex sum reads
	 * @return Noise in about [-1, 1]
	 */
	static float FBM3DAt(const FFBMOrigin& Origin, const FVector3f& Offset, const FVoxelNoiseParams& Params,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/**
	 * The table a heightmap world's terrain sum reads: Turned for a ridged sum, else Classic. The one rule the CPU's
	 * heightmap (FInfinitePlaneWorldMode::SampleTerrainNoise2D) and the GPU's upload read (D235, G378); only Simplex reads
	 * a table, so a ridged sum of another type is unchanged by it.
	 *
	 * @param Params The terrain's noise parameters
	 * @return The gradient table
	 */
	static EVoxelSimplexGradients HeightmapGradients(const FVoxelNoiseParams& Params);

	/**
	 * Row Index (0 to 11) of a gradient table, for tests and documents.
	 *
	 * @param Gradients The table
	 * @param Index The row, 0 to 11 (taken modulo 12)
	 * @return The gradient
	 */
	static FVector3f SimplexGradient(EVoxelSimplexGradients Gradients, int32 Index);

	/**
	 * The per-octave splits of an origin, what the GPU generator uploads for a chunk (2 float4s each).
	 *
	 * @param Origin Origin in uu (double)
	 * @param Params Noise parameters (type, frequency, lacunarity, octaves)
	 * @param OutSplits MaxOctaves splits
	 * @return The number of octaves written
	 */
	static int32 SplitOctaves(const FVector& Origin, const FVoxelNoiseParams& Params, FVoxelNoiseSplit* OutSplits);

	/**
	 * The 2-octave Simplex field the planet's continentalness, temperature and moisture use (the heightmap modes' climate
	 * parameters).
	 *
	 * @param Seed The field's seed
	 * @param Frequency The field's frequency
	 * @return Noise parameters
	 */
	static FVoxelNoiseParams MakeFieldParams(int32 Seed, float Frequency);

	// ==================== Double reference (tests) ====================

	/**
	 * One octave with the same lattice and hash, every step in double (Noise.SplitOrigin's reference).
	 *
	 * @param NoisePoint The point in noise units
	 * @param Type Noise type
	 * @param Seed The field's seed
	 * @param Gradients The gradient table Simplex reads (the other types ignore it)
	 * @return Noise in about [-1, 1]
	 */
	static double ReferenceSample(const FVector& NoisePoint, EVoxelNoiseType Type, int32 Seed,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);

	/**
	 * fBm with ReferenceSample, the frequencies as OctaveFrequencies gives them.
	 *
	 * @param Position Sample position in uu
	 * @param Params Noise parameters
	 * @param Gradients The gradient table a Simplex sum reads
	 * @return Noise in about [-1, 1]
	 */
	static double ReferenceFBM3D(const FVector& Position, const FVoxelNoiseParams& Params,
		EVoxelSimplexGradients Gradients = EVoxelSimplexGradients::Classic);
};
