// Copyright Daniel Raquel. All Rights Reserved.

#include "InfinitePlaneWorldMode.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelNoise.h"

FInfinitePlaneWorldMode::FInfinitePlaneWorldMode()
	: TerrainParams()
{
	RefreshFloorZ();
}

FInfinitePlaneWorldMode::FInfinitePlaneWorldMode(const FWorldModeTerrainParams& InTerrainParams)
	: TerrainParams(InTerrainParams)
{
	RefreshFloorZ();
}

float FInfinitePlaneWorldMode::GetDensityAt(
	const FVector& WorldPos,
	int32 LODLevel,
	float NoiseValue) const
{
	// For InfinitePlane, we interpret NoiseValue as terrain height noise
	// Calculate terrain height at this X,Y from the noise value
	float TerrainHeight = NoiseToTerrainHeight(NoiseValue, TerrainParams);

	// Calculate signed distance to surface
	// Positive = below surface (solid), Negative = above surface (air)
	return CalculateSignedDistance(WorldPos.Z, TerrainHeight);
}

FVoxelTerrainSurfacePoint FInfinitePlaneWorldMode::GetSurfaceOnUpLine(const FVector& WorldPos, const FVoxelNoiseParams& NoiseParams) const
{
	FVoxelTerrainSurfacePoint Point;
	Point.Position = FVector(WorldPos.X, WorldPos.Y, GetTerrainHeightAt(static_cast<float>(WorldPos.X), static_cast<float>(WorldPos.Y), NoiseParams));
	Point.Altitude = GetAltitude(Point.Position);
	return Point;
}

float FInfinitePlaneWorldMode::GetTerrainHeightAt(
	float X,
	float Y,
	const FVoxelNoiseParams& NoiseParams) const
{
	// Match generation: modulate the terrain params by continentalness so the analytic height equals
	// the real generated surface (spawn / nav / POI placement). Generation applies continentalness
	// whenever a biome config has it enabled; mirror that here.
	const float Natural = SampleTerrainHeight(X, Y, TerrainParams, NoiseParams, &BiomeSnapshot);
	// The valleys (the valleys plan, section 6.2) and their ravines (D237): carved into the natural height, as generation carves them
	return Valleys.IsValid() ? static_cast<float>(Valleys->ApplyToHeight(X, Y, Natural)) : Natural;
}

float FInfinitePlaneWorldMode::SampleTerrainHeight(
	float X,
	float Y,
	const FWorldModeTerrainParams& BaseParams,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot* BiomeSnapshot)
{
	return SampleTerrainColumn(X, Y, BaseParams, NoiseParams, BiomeSnapshot).Height;
}

float FInfinitePlaneWorldMode::SampleErosion(float X, float Y, int32 WorldSeed, const FVoxelBiomeSnapshot& BiomeSnapshot)
{
	if (!BiomeSnapshot.bEnableErosion)
	{
		return 0.0f;
	}
	// Continentalness's sibling: the same kind of field at (X, Y, 0), with its own seed and frequency
	const FVoxelNoiseParams ErosionNoiseParams =
		FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.ErosionSeedOffset, BiomeSnapshot.ErosionNoiseFrequency);
	return BiomeSnapshot.ShapeErosion(FVoxelCPUNoiseGenerator::FBM3D(FVector(X, Y, 0.0f), ErosionNoiseParams));
}

FIntVector FInfinitePlaneWorldMode::WorldToChunkCoord(
	const FVector& WorldPos,
	int32 ChunkSize,
	float VoxelSize) const
{
	float ChunkWorldSize = ChunkSize * VoxelSize;

	return FIntVector(
		FMath::FloorToInt(WorldPos.X / ChunkWorldSize),
		FMath::FloorToInt(WorldPos.Y / ChunkWorldSize),
		FMath::FloorToInt(WorldPos.Z / ChunkWorldSize)
	);
}

FVector FInfinitePlaneWorldMode::ChunkCoordToWorld(
	const FIntVector& ChunkCoord,
	int32 ChunkSize,
	float VoxelSize,
	int32 LODLevel) const
{
	float ChunkWorldSize = ChunkSize * VoxelSize * FMath::Pow(2.0f, static_cast<float>(LODLevel));

	return FVector(ChunkCoord) * ChunkWorldSize;
}

int32 FInfinitePlaneWorldMode::GetMinZ() const
{
	return MIN_Z_CHUNKS;
}

int32 FInfinitePlaneWorldMode::GetMaxZ() const
{
	return MAX_Z_CHUNKS;
}

uint8 FInfinitePlaneWorldMode::GetMaterialAtDepth(
	const FVector& WorldPos,
	float SurfaceHeight,
	float DepthBelowSurface) const
{
	// Material IDs:
	// 0 = Grass (at surface)
	// 1 = Dirt (1-3 voxel depths below surface)
	// 2 = Stone (deep underground)

	if (DepthBelowSurface <= 0.0f)
	{
		// At or above surface - air (no material)
		return 0;
	}
	else if (DepthBelowSurface < 100.0f) // ~1 voxel at default size
	{
		// Near surface - grass
		return 0;
	}
	else if (DepthBelowSurface < 400.0f) // ~1-4 voxels
	{
		// Subsurface - dirt
		return 1;
	}
	else
	{
		// Deep underground - stone
		return 2;
	}
}

// ==================== Static Helpers ====================

float FInfinitePlaneWorldMode::SampleTerrainNoise2D(
	float X,
	float Y,
	const FVoxelNoiseParams& NoiseParams)
{
	// The fBm on the plane z = 0, on the gradient table the heightmap's rule names: the turned one for a ridged sum, whose
	// crests on the classic table run in straight lines (D235, G378), else the classic one. The world's ridged flag and the
	// erosion's ridged form both come through here.
	return FVoxelNoise::FBM3D(FVector(X, Y, 0.0), NoiseParams, FVoxelNoise::HeightmapGradients(NoiseParams));
}

float FInfinitePlaneWorldMode::NoiseToTerrainHeight(
	float NoiseValue,
	const FWorldModeTerrainParams& TerrainParams)
{
	// Noise value is in range [-1, 1]:
	//   TerrainHeight = SeaLevel + BaseHeight + (NoiseValue * HeightScale)
	//
	// Intentionally UNCLAMPED, to stay bit-identical with the GPU generator's NoiseToTerrainHeight
	// (Shaders/Private/WorldModeSDF.ush), which applies no height clamp. A former CPU-only clamp to
	// [MinHeight,MaxHeight] silently clipped peaks/valleys the GPU still generated, so the analytic
	// height diverged from the real (GPU) surface above ~10000 uu. The height range is bounded by the
	// caller's HeightScale (+ continentalness); chunk generation is bounded by GetMinZ()/GetMaxZ().
	return TerrainParams.SeaLevel + TerrainParams.BaseHeight + (NoiseValue * TerrainParams.HeightScale);
}

FWorldModeTerrainParams FInfinitePlaneWorldMode::ComputeEffectiveTerrainParams(
	float X,
	float Y,
	const FWorldModeTerrainParams& BaseParams,
	const FVoxelNoiseParams& BaseNoiseParams,
	const FVoxelBiomeSnapshot* BiomeSnapshot,
	float& OutContinentalness)
{
	return ComputeEffectiveTerrainParamsAt(FVector(X, Y, 0.0f), BaseParams, BaseNoiseParams, BiomeSnapshot, OutContinentalness);
}

FWorldModeTerrainParams FInfinitePlaneWorldMode::ComputeEffectiveTerrainParamsAt(
	const FVector& SamplePos,
	const FWorldModeTerrainParams& BaseParams,
	const FVoxelNoiseParams& BaseNoiseParams,
	const FVoxelBiomeSnapshot* BiomeSnapshot,
	float& OutContinentalness)
{
	OutContinentalness = 0.0f;
	FWorldModeTerrainParams Effective = BaseParams;

	// Continentalness modulates height independently of biome material selection (matches
	// FVoxelCPUNoiseGenerator::GenerateChunkHeightmap, which gates only on bEnableContinentalness).
	if (BiomeSnapshot && BiomeSnapshot->bEnableContinentalness)
	{
		// Same continentalness noise field as generation: 2-octave Simplex, seed offset from the config.
		FVoxelNoiseParams ContinentalnessNoiseParams;
		ContinentalnessNoiseParams.NoiseType = EVoxelNoiseType::Simplex;
		ContinentalnessNoiseParams.Octaves = 2;
		ContinentalnessNoiseParams.Persistence = 0.5f;
		ContinentalnessNoiseParams.Lacunarity = 2.0f;
		ContinentalnessNoiseParams.Seed = BaseNoiseParams.Seed + BiomeSnapshot->ContinentalnessSeedOffset;
		ContinentalnessNoiseParams.Frequency = BiomeSnapshot->ContinentalnessNoiseFrequency;

		OutContinentalness = BiomeSnapshot->ShapeContinentalness(FVoxelCPUNoiseGenerator::FBM3D(SamplePos, ContinentalnessNoiseParams));

		float HeightOffset = 0.0f;
		float HeightScaleMult = 1.0f;
		BiomeSnapshot->GetContinentalnessTerrainParams(OutContinentalness, HeightOffset, HeightScaleMult);
		Effective.BaseHeight += HeightOffset;
		Effective.HeightScale *= HeightScaleMult;
	}

	return Effective;
}

FVoxelWorldBounds FInfinitePlaneWorldMode::GetWorldBounds() const
{
	FVoxelWorldBounds Bounds = GetSurfaceWorldBounds();
	// The world goes its underground depth under the lowest ground (D228); at 0 the bound is the lowest ground's
	if (UndergroundDepth > 0.0)
	{
		Bounds.MinZ = static_cast<float>(static_cast<double>(Bounds.MinZ) - UndergroundDepth);
	}
	return Bounds;
}

FVoxelWorldBounds FInfinitePlaneWorldMode::GetSurfaceWorldBounds() const
{
	FVoxelWorldBounds Bounds;
	Bounds.Shape = EVoxelWorldBoundsShape::Unbounded;
	Bounds.Center = FVector(0.0, 0.0, TerrainParams.SeaLevel);
	GetTerrainHeightBounds(Bounds.MinZ, Bounds.MaxZ);
	// The relief's ground lies under and over the height by up to its reach (0, 0 without one: nothing changes)
	float ReachBelow = 0.0f;
	float ReachAbove = 0.0f;
	GetReliefReach(ReachBelow, ReachAbove);
	Bounds.MinZ -= ReachBelow;
	Bounds.MaxZ += ReachAbove;
	return Bounds;
}

float FInfinitePlaneWorldMode::GetAltitude(const FVector& WorldPos) const
{
	return static_cast<float>(WorldPos.Z) - TerrainParams.SeaLevel;
}

FVector FInfinitePlaneWorldMode::SurfaceToWorld(const FVoxelSurfaceCoord& Coord, float Altitude) const
{
	return FVector(Coord.UV.X, Coord.UV.Y, TerrainParams.SeaLevel + Altitude);
}

void FInfinitePlaneWorldMode::GetTerrainHeightBounds(
	const FWorldModeTerrainParams& BaseParams,
	const FVoxelBiomeSnapshot* BiomeSnapshot,
	float& OutMin,
	float& OutMax)
{
	// Height at any (X,Y): SeaLevel + (BaseHeight + Offset(cont)) + Noise * (HeightScale * Mult(cont)),
	// with Noise in [-1,1]. Bound each modulated term by its extreme over the continentalness curves.
	float MinOffset = 0.0f;
	float MaxOffset = 0.0f;
	float MaxScaleMult = 1.0f; // no continentalness => full HeightScale amplitude
	if (BiomeSnapshot)
	{
		BiomeSnapshot->GetContinentalnessExtremes(MinOffset, MaxOffset, MaxScaleMult);
	}

	const float Center = BaseParams.SeaLevel + BaseParams.BaseHeight;
	float Amplitude = BaseParams.HeightScale * MaxScaleMult; // Noise = +/-1 reaches +/- this
	// The erosion field multiplies the amplitude by at most its gain (D225); the gain is exactly 1 without the field, and
	// the multiplication is skipped then so the bounds keep their bits
	if (BiomeSnapshot)
	{
		const float Gain = BiomeSnapshot->GetTerrainNoiseGain();
		if (Gain != 1.0f)
		{
			Amplitude *= Gain;
		}
	}

	// Conservative decoupled bounds: the true extremes are within these (offset and multiplier are
	// correlated via the same continentalness value, so decoupling only widens the range — never
	// clips real terrain).
	OutMin = Center + MinOffset - Amplitude;
	OutMax = Center + MaxOffset + Amplitude;
}

float FInfinitePlaneWorldMode::CalculateSignedDistance(
	float WorldZ,
	float TerrainHeight)
{
	// Signed distance: positive = inside terrain (solid), negative = outside (air)
	// Distance = TerrainHeight - WorldZ
	// If WorldZ < TerrainHeight, we're below surface (positive distance = solid)
	// If WorldZ > TerrainHeight, we're above surface (negative distance = air)
	return TerrainHeight - WorldZ;
}

uint8 FInfinitePlaneWorldMode::SignedDistanceToDensity(
	float SignedDistance,
	float VoxelSize)
{
	// Convert signed distance to density [0-255]
	// 127 = surface threshold
	// <127 = air, >127 = solid

	// Normalize by voxel size for smooth density falloff
	// A distance of +/- VoxelSize maps to density extremes
	float NormalizedDistance = SignedDistance / VoxelSize;

	// Clamp to [-1, 1] range
	float Clamped = FMath::Clamp(NormalizedDistance, -1.0f, 1.0f);

	// Map to [0, 255] where 127 is surface
	// Positive (solid/inside) maps to 127-255
	// Negative (air/outside) maps to 0-127
	float Density = (Clamped + 1.0f) * 127.5f;

	return static_cast<uint8>(FMath::Clamp(Density, 0.0f, 255.0f));
}
