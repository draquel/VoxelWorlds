// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCurveBake.h"

class UVoxelBiomeConfiguration;

/** A heightmap column's natural terrain, before the island's falloff, the valleys and the conditioning */
struct FVoxelTerrainColumnSample
{
	/** World Z of the natural height */
	float Height = 0.0f;
	/** The shaped continentalness the height read; 0 with continentalness off */
	float Continentalness = 0.0f;
	/** The shaped erosion the height read; 0 with the field off */
	float Erosion = 0.0f;
};

/**
 * Infinite Plane World Mode implementation.
 *
 * Generates heightmap-style terrain extending infinitely in X/Y with Z as height.
 * Terrain surface is determined by 2D noise (sampling only X,Y coordinates),
 * creating natural hills and valleys.
 *
 * Density Calculation (SDF):
 * - TerrainHeight = BaseHeight + SeaLevel + (NoiseValue * HeightScale)
 * - Density = TerrainHeight - WorldPos.Z
 * - Positive = solid (below surface), Negative = air (above surface)
 *
 * Material Assignment:
 * - Stone: depth > 4 voxels below surface
 * - Dirt: 1-4 voxels below surface
 * - Grass: at or near surface
 *
 * Configuration:
 * - SeaLevel: Base terrain elevation (world units)
 * - HeightScale: Noise amplitude multiplier for terrain height variation
 * - BaseHeight: Additional height offset
 *
 * @see IVoxelWorldMode
 */
class VOXELGENERATION_API FInfinitePlaneWorldMode : public IVoxelWorldMode
{
public:
	/**
	 * Construct with default terrain parameters.
	 */
	FInfinitePlaneWorldMode();

	/**
	 * Construct with specified terrain parameters.
	 *
	 * @param InTerrainParams Terrain generation parameters
	 */
	explicit FInfinitePlaneWorldMode(const FWorldModeTerrainParams& InTerrainParams);

	virtual ~FInfinitePlaneWorldMode() = default;

	// ==================== IVoxelWorldMode Interface ====================

	virtual float GetDensityAt(
		const FVector& WorldPos,
		int32 LODLevel,
		float NoiseValue) const override;

	/** The natural surface at (X, Y): (X, Y, GetTerrainHeightAt), Normal = +Z, the altitude above SeaLevel. */
	virtual FVoxelTerrainSurfacePoint GetSurfaceOnUpLine(const FVector& WorldPos, const FVoxelNoiseParams& NoiseParams) const override;

	/**
	 * This mode's terrain height at (X, Y): the natural surface's Z, what GetSurfaceOnUpLine returns as Position.Z (the
	 * heightmap modes' own height since code review CR2, CORE-25; code that works in every mode uses GetSurfaceOnUpLine).
	 *
	 * @param X World X coordinate
	 * @param Y World Y coordinate
	 * @param NoiseParams Noise parameters for terrain generation
	 * @return Z coordinate of the terrain surface at (X, Y)
	 */
	float GetTerrainHeightAt(
		float X,
		float Y,
		const FVoxelNoiseParams& NoiseParams) const;

	virtual FIntVector WorldToChunkCoord(
		const FVector& WorldPos,
		int32 ChunkSize,
		float VoxelSize) const override;

	virtual FVector ChunkCoordToWorld(
		const FIntVector& ChunkCoord,
		int32 ChunkSize,
		float VoxelSize,
		int32 LODLevel) const override;

	virtual int32 GetMinZ() const override;
	virtual int32 GetMaxZ() const override;

	virtual EWorldMode GetWorldModeType() const override { return EWorldMode::InfinitePlane; }
	virtual bool IsHeightmapBased() const override { return true; }

	virtual uint8 GetMaterialAtDepth(
		const FVector& WorldPos,
		float SurfaceHeight,
		float DepthBelowSurface) const override;

	// ==================== Terrain Configuration ====================

	/**
	 * Get the terrain parameters.
	 */
	const FWorldModeTerrainParams& GetTerrainParams() const { return TerrainParams; }

	/**
	 * Set the terrain parameters.
	 */
	void SetTerrainParams(const FWorldModeTerrainParams& InParams) { TerrainParams = InParams; RefreshFloorZ(); }

	/**
	 * Provide the biome configuration used for continentalness height modulation.
	 *
	 * When set (and continentalness is enabled on the config), GetTerrainHeightAt applies the SAME
	 * height modulation (BaseHeight offset + HeightScale multiplier) that generation applies, so the
	 * analytic height used for spawn / nav / POI placement matches the real generated surface.
	 *
	 * The config is snapshotted BY VALUE at this call (game thread) — the mode holds no UObject
	 * reference afterwards, so the instance is safe to share into background tasks that may outlive
	 * the world (e.g. VoxelMap tile generation). Config changes after this call are not picked up
	 * (configs are static after world init).
	 *
	 * @param InBiomeConfig Biome configuration, or null to use raw (un-modulated) base terrain height.
	 */
	virtual void SetBiomeContext(const UVoxelBiomeConfiguration* InBiomeConfig) override
	{
		BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(InBiomeConfig);
		RefreshFloorZ();
	}

	/** The world's valley network, carved into GetTerrainHeightAt's height (the valleys plan, section 6.3) */
	virtual void SetValleyNetwork(TSharedPtr<const FVoxelValleyNetwork> InValleys) override { Valleys = MoveTemp(InValleys); }
	virtual TSharedPtr<const FVoxelValleyNetwork> GetValleyNetwork() const override { return Valleys; }

	/** Whether the density ramps across a steep face (the terrain variety plan, D222) */
	virtual void SetSlopeCorrectedDensity(bool bInSlopeCorrected) override { bSlopeCorrectedDensity = bInSlopeCorrected; }
	virtual bool UsesSlopeCorrectedDensity() const override { return bSlopeCorrectedDensity; }

	/** The 3D relief (the terrain variety plan); a params with bEnabled false is stored as none */
	virtual void SetRelief3D(const FVoxelRelief3DParams& InRelief) override { Relief3D = InRelief; RefreshFloorZ(); }
	virtual const FVoxelRelief3DParams* GetRelief3D() const override { return Relief3D.bEnabled ? &Relief3D : nullptr; }
	/**
	 * How far the ground can lie from the terrain height in a column: the relief's ReachBelow() and ReachAbove() when
	 * the world has the relief, 0 and 0 when it has none.
	 *
	 * @param OutBelow How far the ground can lie under the height, in uu
	 * @param OutAbove How far the ground can lie over the height, in uu
	 */
	virtual void GetReliefReach(float& OutBelow, float& OutAbove) const override
	{
		OutBelow = Relief3D.bEnabled ? Relief3D.ReachBelow() : 0.0f;
		OutAbove = Relief3D.bEnabled ? Relief3D.ReachAbove() : 0.0f;
	}

	/** The underground depth (D228), uu: GetWorldBounds().MinZ is the lowest ground less it; negative or not finite is 0 */
	virtual void SetUndergroundDepth(double DepthUU) override
	{
		UndergroundDepth = FMath::IsFinite(DepthUU) ? FMath::Max(DepthUU, 0.0) : 0.0;
		RefreshFloorZ();
	}
	virtual double GetUndergroundDepth() const override { return UndergroundDepth; }

	/** The world's floor, GetWorldBounds().MinZ, as kept by RefreshFloorZ (D228) */
	virtual double GetFloorZ() const override { return KeptFloorZ; }

	/**
	 * The lowest ground's world Z: the bound GetWorldBounds() computes before it lowers MinZ by the underground depth, so
	 * it is exactly the bound of the same world at a depth of 0.
	 *
	 * @return The lowest ground's world Z
	 */
	virtual double GetSurfaceMinZ() const override { return static_cast<double>(GetSurfaceWorldBounds().MinZ); }

	/**
	 * The biome snapshot by value (SetBiomeContext snapshots a configuration): a synthetic continentalness, as the POI
	 * placement tests give a plane (code review CR2, POI-15).
	 * @param InSnapshot The snapshot to copy
	 */
	void SetBiomeSnapshot(const FVoxelBiomeSnapshot& InSnapshot)
	{
		BiomeSnapshot = InSnapshot;
		RefreshFloorZ();
	}

	/** This mode's vertical-cull bounds (GetWorldBounds' MinZ / MaxZ): the static using this mode's params + biome snapshot. */
	void GetTerrainHeightBounds(float& OutMin, float& OutMax) const
	{
		FInfinitePlaneWorldMode::GetTerrainHeightBounds(TerrainParams, &BiomeSnapshot, OutMin, OutMax);
	}

	// ==================== World Bounds and Local Frame (IVoxelWorldMode, WM-A2) ====================
	// A plane has no edge (IsInsideWorld keeps the default: always inside), up is +Z and the surface coordinate is
	// (0, X, Y) (the defaults); the datum is SeaLevel.

	/** Unbounded, with the terrain's height bounds (MinZ lowered by the underground depth) and the centre at (0, 0, SeaLevel). */
	virtual FVoxelWorldBounds GetWorldBounds() const override;

	/** Z above SeaLevel. */
	virtual float GetAltitude(const FVector& WorldPos) const override;

	/** (U, V, SeaLevel + Altitude). */
	virtual FVector SurfaceToWorld(const FVoxelSurfaceCoord& Coord, float Altitude) const override;

	/**
	 * Get sea level height.
	 */
	float GetSeaLevel() const { return TerrainParams.SeaLevel; }

	/**
	 * Get height scale (noise amplitude multiplier).
	 */
	float GetHeightScale() const { return TerrainParams.HeightScale; }

	/**
	 * Get base height offset.
	 */
	float GetBaseHeight() const { return TerrainParams.BaseHeight; }

	// ==================== Static Helpers ====================

	/**
	 * Sample 2D noise for terrain height: the fBm at (X, Y, 0), the one CPU entry of a heightmap world's terrain noise (the
	 * world's own form and the erosion's ridged form alike). A ridged Simplex sum reads the turned gradient table, every
	 * other sum the classic one (FVoxelNoise::HeightmapGradients; D235, G378), as the GPU's upload does.
	 *
	 * @param X World X coordinate
	 * @param Y World Y coordinate
	 * @param NoiseParams Noise generation parameters
	 * @return Noise value in range [-1, 1]
	 */
	static float SampleTerrainNoise2D(
		float X,
		float Y,
		const FVoxelNoiseParams& NoiseParams);

	/**
	 * The terrain height generation produces at (X,Y): SampleTerrainColumn's height (base noise with continentalness
	 * applied, and the erosion field's terms and the shape curve where the biome configuration turns them on). The one
	 * analytic height for code that runs off the chunk manager's world mode (POI placement and the pad
	 * conditioner, which must stay pure and thread-safe); GetTerrainHeightAt wraps it.
	 *
	 * @param X,Y           World XY sample position
	 * @param BaseParams    Un-modulated terrain params (SeaLevel, HeightScale, BaseHeight)
	 * @param NoiseParams   Terrain noise params
	 * @param BiomeSnapshot Value-captured biome data for continentalness, or null for the raw base height
	 * @return World Z of the generated terrain surface (before conditioning zones and edits)
	 */
	static float SampleTerrainHeight(
		float X,
		float Y,
		const FWorldModeTerrainParams& BaseParams,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot* BiomeSnapshot);

	/**
	 * The erosion field at a column (D225): the snapshot's 2-octave Simplex field (FVoxelNoise::MakeFieldParams, seed
	 * WorldSeed + ErosionSeedOffset) at (X, Y, 0), shaped by FVoxelBiomeSnapshot::ShapeErosion. It reads neither the
	 * height nor the climate nor the biomes. The one copy every reader of the erosion value calls.
	 *
	 * @param X,Y           World XY sample position
	 * @param WorldSeed     The world's seed (the terrain noise's)
	 * @param BiomeSnapshot Value-captured biome data with the erosion settings
	 * @return The shaped erosion; 0 with the field off
	 */
	static float SampleErosion(float X, float Y, int32 WorldSeed, const FVoxelBiomeSnapshot& BiomeSnapshot);

	/**
	 * The hill noise through the shape curve (D234): N + Weight * (Shape(N) - N), where Shape(N) is the snapshot's baked
	 * noise shape table at N (its lookup clamps N to [-1, 1]). A weight of 0 or less leaves N as it is. The GPU's
	 * height function makes the same operations in the same order.
	 *
	 * @param NoiseValue The hill noise's value, as it is about to be scaled into a height
	 * @param Weight     How far the shape acts: 0 not at all, 1 the whole curve (the erosion's shape weight; 1 with the field off)
	 * @param Snapshot   Value-captured biome data with bEnableNoiseShape on and BakedNoiseShape
	 * @return The reshaped noise value
	 */
	static FORCEINLINE float ApplyNoiseShape(float NoiseValue, float Weight, const FVoxelBiomeSnapshot& Snapshot)
	{
		if (Weight <= 0.0f)
		{
			return NoiseValue;
		}
		const float Shaped = FVoxelCurveBake::Eval(Snapshot.BakedNoiseShape, NoiseValue, NoiseValue);
		return NoiseValue + Weight * (Shaped - NoiseValue);
	}

	/**
	 * The one copy of a heightmap column's natural height: every CPU reader calls it (the plane, the island before
	 * its falloff, a chunk's column pass, the valley network). The terrain noise, then the continentalness-modulated
	 * params, then the height from the two; defined here so a column pass keeps it inlined. With the snapshot's erosion
	 * field on (D225), the field's tables at the column's erosion E give a ridge weight that blends the terrain noise
	 * toward its ridged form and a multiplier of the height scale. With the snapshot's noise shape on (D234), the noise then
	 * goes through the shape curve, weighted by the field's third table (1 with the field off). With both off the column
	 * runs the same operations as before either existed.
	 *
	 * @param X,Y           World XY sample position
	 * @param BaseParams    Un-modulated terrain params (SeaLevel, HeightScale, BaseHeight)
	 * @param NoiseParams   Terrain noise params
	 * @param BiomeSnapshot Value-captured biome data for continentalness, or null for the raw base height
	 * @return The column's natural height and the shaped fields it read
	 */
	static FORCEINLINE FVoxelTerrainColumnSample SampleTerrainColumn(
		float X,
		float Y,
		const FWorldModeTerrainParams& BaseParams,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot* BiomeSnapshot)
	{
		FVoxelTerrainColumnSample Sample;
		if (BiomeSnapshot && BiomeSnapshot->bEnableErosion)
		{
			// The erosion's tables at the column: the height scale's multiplier and the ridge weight
			Sample.Erosion = SampleErosion(X, Y, NoiseParams.Seed, *BiomeSnapshot);
			const float ErosionScale = FVoxelCurveBake::Eval(BiomeSnapshot->BakedErosionHeightScale, Sample.Erosion, 1.0f);
			const float Ridge = FVoxelCurveBake::Eval(BiomeSnapshot->BakedErosionRidge, Sample.Erosion, 0.0f);

			// The terrain noise as the world configures it (N0), its ridged form (N1), or the lerp N0 + Ridge (N1 - N0);
			// only the forms the weight needs are evaluated
			float NoiseValue;
			if (Ridge <= 0.0f)
			{
				NoiseValue = SampleTerrainNoise2D(X, Y, NoiseParams);
			}
			else
			{
				FVoxelNoiseParams RidgedParams = NoiseParams;
				RidgedParams.bRidged = true;
				const float Ridged = SampleTerrainNoise2D(X, Y, RidgedParams);
				if (Ridge >= 1.0f)
				{
					NoiseValue = Ridged;
				}
				else
				{
					const float Plain = SampleTerrainNoise2D(X, Y, NoiseParams);
					NoiseValue = Plain + Ridge * (Ridged - Plain);
				}
			}

			// The shape curve, weighted by the erosion's shape weight
			if (BiomeSnapshot->bEnableNoiseShape)
			{
				const float ShapeWeight = FVoxelCurveBake::Eval(BiomeSnapshot->BakedErosionShapeWeight, Sample.Erosion, 1.0f);
				NoiseValue = ApplyNoiseShape(NoiseValue, ShapeWeight, *BiomeSnapshot);
			}

			// SeaLevel + (BaseHeight + Offset) + N * ((HeightScale * ContScale) * ErosionScale)
			FWorldModeTerrainParams EffectiveParams =
				ComputeEffectiveTerrainParams(X, Y, BaseParams, NoiseParams, BiomeSnapshot, Sample.Continentalness);
			EffectiveParams.HeightScale *= ErosionScale;
			Sample.Height = NoiseToTerrainHeight(NoiseValue, EffectiveParams);
			return Sample;
		}
		float NoiseValue = SampleTerrainNoise2D(X, Y, NoiseParams);
		if (BiomeSnapshot && BiomeSnapshot->bEnableNoiseShape)
		{
			// With no erosion field the shape weight is 1 everywhere: the whole curve
			NoiseValue = ApplyNoiseShape(NoiseValue, 1.0f, *BiomeSnapshot);
		}
		const FWorldModeTerrainParams EffectiveParams =
			ComputeEffectiveTerrainParams(X, Y, BaseParams, NoiseParams, BiomeSnapshot, Sample.Continentalness);
		Sample.Height = NoiseToTerrainHeight(NoiseValue, EffectiveParams);
		return Sample;
	}

	/**
	 * Convert terrain noise to height.
	 *
	 * @param NoiseValue Noise sample in range [-1, 1]
	 * @param TerrainParams Terrain configuration
	 * @return World Z height for terrain surface
	 */
	static float NoiseToTerrainHeight(
		float NoiseValue,
		const FWorldModeTerrainParams& TerrainParams);

	/**
	 * Apply continentalness height modulation to base terrain params — the SINGLE SOURCE OF TRUTH
	 * shared by chunk generation and the analytic GetTerrainHeightAt query.
	 *
	 * Samples the continentalness noise field at (X,Y) (same params as generation: 2-octave Simplex,
	 * seed = BaseNoiseParams.Seed + snapshot seed offset) and offsets BaseHeight / scales HeightScale via
	 * the snapshot's baked continentalness curves. Returns BaseParams unchanged when BiomeSnapshot is
	 * null or continentalness is disabled. Pure and thread-safe (the snapshot is plain data — build it
	 * once per batch with FVoxelBiomeSnapshot::FromConfig, on the game thread).
	 *
	 * @param X,Y             World XY sample position
	 * @param BaseParams      Un-modulated terrain params
	 * @param BaseNoiseParams Terrain noise params (only Seed is used, to derive the continentalness seed)
	 * @param BiomeSnapshot   Value-captured biome data providing continentalness curves, or null
	 * @param OutContinentalness Sampled continentalness in [-1,1] (0 when disabled) — reusable by callers
	 * @return Effective terrain params with continentalness applied
	 */
	static FWorldModeTerrainParams ComputeEffectiveTerrainParams(
		float X,
		float Y,
		const FWorldModeTerrainParams& BaseParams,
		const FVoxelNoiseParams& BaseNoiseParams,
		const FVoxelBiomeSnapshot* BiomeSnapshot,
		float& OutContinentalness);

	/**
	 * ComputeEffectiveTerrainParams with the continentalness field sampled at a 3D point: (X, Y, 0) in heightmap modes
	 * (the XY overload calls this), the point on the datum sphere on a planet (FSphericalPlanetWorldMode, spherical
	 * SP-B5). Same noise field, same curves.
	 *
	 * @param SamplePos       Where the continentalness noise is sampled
	 * @param BaseParams      Un-modulated terrain params
	 * @param BaseNoiseParams Terrain noise params (only Seed is used, to derive the continentalness seed)
	 * @param BiomeSnapshot   Value-captured biome data providing continentalness curves, or null
	 * @param OutContinentalness Sampled continentalness in [-1,1] (0 when disabled)
	 * @return Effective terrain params with continentalness applied
	 */
	static FWorldModeTerrainParams ComputeEffectiveTerrainParamsAt(
		const FVector& SamplePos,
		const FWorldModeTerrainParams& BaseParams,
		const FVoxelNoiseParams& BaseNoiseParams,
		const FVoxelBiomeSnapshot* BiomeSnapshot,
		float& OutContinentalness);

	/**
	 * Worst-case terrain-height bounds [OutMin, OutMax] over ALL (X,Y) for this heightmap mode — the
	 * authority for vertical chunk-culling bounds (VoxelLOD). Co-located with the height math so it
	 * stays in sync as height-affecting features are added (add a feature -> update it here, next to
	 * NoiseToTerrainHeight / ComputeEffectiveTerrainParams).
	 *
	 * Accounts for the base noise amplitude (BaseHeight ± HeightScale), continentalness (height
	 * offset range + max scale multiplier) and the gain of the erosion field's height scale and the noise shape curve
	 * (FVoxelBiomeSnapshot::GetTerrainNoiseGain). The returned range is a conservative superset that CONTAINS
	 * every value the generator can produce at any (X,Y), so culling to it can never remove a chunk that
	 * holds real terrain. Callers add their own per-chunk buffer for meshing / edit slack.
	 *
	 * @param BaseParams    Un-modulated terrain params (SeaLevel, BaseHeight, HeightScale)
	 * @param BiomeSnapshot Value-captured biome data for the continentalness extent, or null (base range only)
	 * @param OutMin,OutMax  Guaranteed-containing terrain height range (world Z)
	 */
	static void GetTerrainHeightBounds(
		const FWorldModeTerrainParams& BaseParams,
		const FVoxelBiomeSnapshot* BiomeSnapshot,
		float& OutMin,
		float& OutMax);

	/**
	 * Calculate signed distance to terrain surface.
	 *
	 * @param WorldZ World Z coordinate of sample point
	 * @param TerrainHeight Z height of terrain surface at this X,Y
	 * @return Signed distance (positive = below surface/solid)
	 */
	static float CalculateSignedDistance(
		float WorldZ,
		float TerrainHeight);

	/**
	 * Convert signed distance to voxel density [0-255].
	 * Uses smooth falloff for surface blending.
	 *
	 * @param SignedDistance Distance to surface (positive = inside)
	 * @param VoxelSize Size of voxel for normalization
	 * @return Density value where 127 = surface threshold
	 */
	static uint8 SignedDistanceToDensity(
		float SignedDistance,
		float VoxelSize);

private:
	/** Terrain generation parameters */
	FWorldModeTerrainParams TerrainParams;

	/**
	 * Value-captured biome data for continentalness height modulation in GetTerrainHeightAt
	 * (snapshotted from the config in SetBiomeContext). Plain data, no UObject reference — safe on
	 * any thread and for tasks that outlive the world. Default (never set) => raw base terrain height.
	 */
	FVoxelBiomeSnapshot BiomeSnapshot;

	/** The world's valleys (null: none), applied after continentalness, before the conditioning (SetValleyNetwork) */
	TSharedPtr<const FVoxelValleyNetwork> Valleys;

	/** Whether the density ramps across a steep face (SetSlopeCorrectedDensity; D222) */
	bool bSlopeCorrectedDensity = false;

	/** The 3D relief's parameters (SetRelief3D) */
	FVoxelRelief3DParams Relief3D;

	/** How far under the lowest ground the world goes (SetUndergroundDepth; D228), uu; 0: no floor under the ground */
	double UndergroundDepth = 0.0;

	/** GetWorldBounds().MinZ, kept for GetFloorZ: worked out by the constructors and every setter whose state the bounds read */
	double KeptFloorZ = 0.0;

	/** Work GetWorldBounds().MinZ out again into KeptFloorZ, after a change to what the bounds read (D228) */
	void RefreshFloorZ() { KeptFloorZ = static_cast<double>(GetWorldBounds().MinZ); }

	/**
	 * The world's bounds without the underground depth: the terrain's height bounds, widened by the relief's reach.
	 * GetWorldBounds lowers its MinZ by the depth; GetSurfaceMinZ reads its MinZ.
	 *
	 * @return The bounds with MinZ at the lowest ground
	 */
	FVoxelWorldBounds GetSurfaceWorldBounds() const;

	/** Practical vertical limits for chunk generation */
	static constexpr int32 MIN_Z_CHUNKS = -64;
	static constexpr int32 MAX_Z_CHUNKS = 64;
};
