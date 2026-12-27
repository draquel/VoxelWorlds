// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelData.h"
#include "VoxelWorldModeTypes.h"
#include "VoxelWaterLevels.h"

struct FVoxelBiomeSnapshot;
struct FVoxelNoiseParams;
class IVoxelWorldMode;
class FSphericalPlanetWorldMode;
class FVoxelValleyNetwork;
class FVoxelCaveEntrances;
class UVoxelCaveConfiguration;

/**
 * The surface ladder's rungs (GLOSSARY.md), the layers a "where is the ground here" query answers from:
 * UVoxelChunkManager::QuerySurfacePoint takes one.
 */
enum class EVoxelSurfaceLayer : uint8
{
	/** The analytic surface without conditioning zones, caves or edits (IVoxelWorldMode::GetSurfaceOnUpLine). */
	Natural,
	/** The natural surface with the conditioning zones applied, and the block top on a cubic world: what generation makes. */
	Generated,
	/** The surface of the loaded voxels with edits (false where no loaded chunk holds it). */
	EditMerged
};

/**
 * A sampled terrain surface point with its conditions: from the procedural generator (FVoxelSurfaceQuery, no loaded chunk
 * data required) or from loaded, edit-merged voxels (UVoxelChunkManager::QueryEditMergedSurfacePoint). The geometry
 * (Position, Normal, Altitude) is FVoxelTerrainSurfacePoint's (code review CR2, CORE-24: one geometry struct); the
 * heightmap height is Position.Z, the planet's altitude is Altitude.
 */
struct VOXELGENERATION_API FVoxelSurfaceSample : public FVoxelTerrainSurfacePoint
{
	/** Slope angle in degrees (0 = flat, 90 = vertical), measured against Up. */
	float SlopeDegrees = 0.0f;

	/** Local up at the point: +Z in heightmap modes, the radial direction on a planet. */
	FVector Up = FVector::UpVector;

	/** Surface material ID (biome-blended; 0 when no biome config). */
	uint8 MaterialID = 0;

	/** Dominant biome ID (0 when no biome config). */
	uint8 BiomeID = 0;
};

/**
 * A surface point's material mix (G45, FVoxelSurfaceQuery::QueryPlanetSurfaceMaterialMixAt): its two leading surface
 * materials and the second's share of them, what the per-voxel material picks there cover on average.
 */
struct FVoxelSurfaceMaterialMix
{
	/** The leading material, then the second (the leading one again when there is no second) */
	uint8 Materials[2] = { 0, 0 };

	/**
	 * The second material's share of the two: in [0, 0.5] from the biomes' blend; up to the relief's FarFieldRockShare
	 * where the far field's terrain carries the relief's rock (FVoxelFarFieldSurface::SampleTerrainMaterialMix)
	 */
	float Weight = 0.0f;

	/** The dominant biome */
	uint8 BiomeID = 0;
};

/**
 * The climate at a position (FVoxelSurfaceQuery::QueryClimateAt, UVoxelChunkManager::GetClimateAt): the three
 * dimensionless fields the biome came from, as generation shaped them (latitude, lapse rate, equalisation), with the
 * surface they were read at. The weather system reads it (the weather plan's D66: VoxelWorlds has no unit; the weather
 * maps the temperature to degrees). Invalid (bValid false) without a valid biome snapshot: the fields are then 0.
 */
struct VOXELGENERATION_API FVoxelClimateSample
{
	/** Temperature in about [-1, 1], shaped as generation shapes it (the biome's input). */
	float Temperature = 0.0f;

	/** Moisture in about [-1, 1], shaped. */
	float Moisture = 0.0f;

	/** Continentalness in [-1, 1]; 0 where the biome configuration has it off. */
	float Continentalness = 0.0f;

	/** The erosion field at the column (FInfinitePlaneWorldMode::SampleErosion), the biome's input with its erosion ranges;
	 *  0 where the biome configuration has the field off and on a planet (which has none). */
	float Erosion = 0.0f;

	/** The generated surface's altitude over the datum on the position's up-line (what the lapse rate read), uu. */
	float SurfaceAltitude = 0.0f;

	/** sin(latitude) of the position on a planet (its direction's Z); 0 on a heightmap world. */
	float SinLatitude = 0.0f;

	/** Local up at the position (+Z in heightmap modes, radial on a planet). */
	FVector Up = FVector::UpVector;

	/** The dominant biome of the blend at these fields (0 when invalid). */
	uint8 BiomeID = 0;

	/** The biome snapshot was valid: the fields are generation's. */
	bool bValid = false;
};

/**
 * The 3D relief's top on a heightmap column (FVoxelSurfaceQuery::GetReliefTop): the highest crossing of the relief's
 * field, or the generated height where the column has no relief. Computed from the generator alone, with no chunk.
 */
struct FVoxelReliefTop
{
	/** World Z of the top */
	float Z = 0.0f;
	/** The generated height of the column (the conditioning applied) */
	float Height = 0.0f;
	/** The column's amplitude, in uu; 0: Z is Height */
	float Amplitude = 0.0f;
	/** The ground's unit normal at the top: the field's gradient negated where Amplitude > 0, the height's normal elsewhere */
	FVector3f Normal = FVector3f::UpVector;
};

/**
 * The generated heights of a square of neighbouring columns, each worked out at most once: a reader of a whole block of
 * columns (a map tile) hands one to FVoxelSurfaceQuery::GetReliefBlockTopNoNormal, whose slope weight reads the four columns
 * round each. A height is kept under the exact position it was sampled at and given to a question at that position alone,
 * so the answers are those without a memo, bit for bit. For one thread, one world mode, noise and conditioning.
 */
class FVoxelColumnHeightMemo
{
public:
	/**
	 * @param FirstX The first column's X (its corner); columns outside the square are sampled and not kept
	 * @param FirstY The first column's Y
	 * @param InVoxelSize The voxel size: the columns' step
	 * @param InColumns Columns along a side
	 */
	FVoxelColumnHeightMemo(double FirstX, double FirstY, float InVoxelSize, int32 InColumns)
		: First(FirstX, FirstY), VoxelSize(InVoxelSize), Columns(InColumns)
	{
		Xs.Init(TNumericLimits<double>::Max(), Columns);
		Ys.Init(TNumericLimits<double>::Max(), Columns);
		Heights.SetNumUninitialized(Columns * Columns);
		Known.Init(false, Columns * Columns);
	}

	/**
	 * @param X World X of a column
	 * @param Y World Y of the column
	 * @param Sample Samples the generated height at (X, Y)
	 * @return The height at (X, Y)
	 */
	template<typename FSampleFn>
	float Get(double X, double Y, FSampleFn&& Sample)
	{
		const int32 I = FMath::RoundToInt32((X - First.X) / VoxelSize);
		const int32 J = FMath::RoundToInt32((Y - First.Y) / VoxelSize);
		if (I < 0 || J < 0 || I >= Columns || J >= Columns || !Holds(Xs[I], X) || !Holds(Ys[J], Y))
		{
			return Sample();
		}
		const int32 Index = I + J * Columns;
		if (!Known[Index])
		{
			Heights[Index] = Sample();
			Known[Index] = true;
		}
		return Heights[Index];
	}

private:
	/** Whether a line of columns is at a coordinate: the first one asked names it */
	static bool Holds(double& Line, double Coordinate)
	{
		if (Line == TNumericLimits<double>::Max())
		{
			Line = Coordinate;
		}
		return Line == Coordinate;
	}

	FVector2D First;
	double VoxelSize;
	int32 Columns;
	TArray<double> Xs;
	TArray<double> Ys;
	TArray<float> Heights;
	TArray<bool> Known;
};

/**
 * Stateless, thread-safe surface queries against the procedural generator.
 *
 * Answers "what is the terrain surface at world X,Y" (height, normal, slope, biome,
 * material) by re-sampling IVoxelWorldMode + the biome noise pipeline — decoupled
 * from chunk streaming, so it works for any region whether or not a chunk is loaded.
 *
 * This is the shared core reused by:
 * - FVoxelTreeInjector (deterministic tree placement)
 * - VoxelPCG's Voxel Surface Sampler node (PCG point generation)
 *
 * All math here is pure and deterministic for a given (world mode, noise params,
 * seed, biome config). Safe to call off the game thread.
 */
class VOXELGENERATION_API FVoxelSurfaceQuery
{
public:
	// ==================== The ladder's rungs in every mode (code review CR2, CORE-27) ====================
	// One entry per question, taking the world mode and a world position: the generated surface (GetGeneratedSurface, one
	// sample), the conditions at a surface point (QuerySurfaceConditionsAt, QuerySurfaceMaterialMixAt) and everything at
	// once (SampleSurfacePoint). The Z-up and planet forms below them are their implementations, kept for the callers
	// whose arithmetic they are until those move (the far field, the map).

	/**
	 * The generated surface on the local up-line through a position, one sample (the surface ladder's generated rung,
	 * GLOSSARY.md): the natural surface (IVoxelWorldMode::GetSurfaceOnUpLine) with the conditioning there layered
	 * on as generation does (FVoxelConditioning::ApplyToHeight on a heightmap, ApplyToAltitude on a planet). The
	 * normal is local up; the block top of a cubic world is the chunk manager's (SnapToBlockTop), not applied here.
	 *
	 * @param WorldMode World mode
	 * @param WorldPos Any position on the up-line
	 * @param NoiseParams Terrain noise
	 * @param Conditioning The conditioning there (gathered for the place), or null / empty for the natural surface
	 * @param OutContinentalness Optional: on a planet the continentalness its height sampled (what its conditions reuse);
	 *        0 on a heightmap world (its conditions sample their own)
	 * @return The surface point, with Normal = local up
	 */
	static FVoxelTerrainSurfacePoint GetGeneratedSurface(
		const IVoxelWorldMode& WorldMode,
		const FVector& WorldPos,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		float* OutContinentalness = nullptr);

	/**
	 * The surface material and biome at a surface point, in any world mode: the same biome pipeline as generation
	 * (temperature / moisture / continentalness, the tiered blend, the blended material at depth 0 with the sea's variant
	 * under it, height rules). Heightmap modes: QuerySurfaceConditions at the point's (X, Y, Z); a planet:
	 * QueryPlanetSurfaceConditionsAt along the point's direction at its altitude (depth 0).
	 *
	 * @param WorldMode World mode
	 * @param Surface The surface point (GetGeneratedSurface or GetSurfaceOnUpLine)
	 * @param Continentalness On a planet, what GetGeneratedSurface returned for it (the blend reuses it); ignored elsewhere
	 * @param VoxelSize Voxel size (the dither's key)
	 * @param NoiseParams Terrain noise (its seed derives the climate seeds)
	 * @param BiomeSnapshot Value-captured biome data (FVoxelBiomeSnapshot::FromConfig)
	 * @param Water The world's water levels (UVoxelChunkManager::GetWaterLevels), sampled at the position
	 * @param OutSurfaceMaterial Surface material ID (0 when the snapshot is invalid)
	 * @param OutBiomeID Dominant biome ID (0 when the snapshot is invalid)
	 * @param Conditioning The conditioning there, or null: a conditioning line's band is the surface's material where one
	 *        lies (FVoxelConditioning::GetBandAt, after the height rules, as generation writes it)
	 */
	static void QuerySurfaceConditionsAt(
		const IVoxelWorldMode& WorldMode,
		const FVoxelTerrainSurfacePoint& Surface,
		float Continentalness,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		uint8& OutSurfaceMaterial, uint8& OutBiomeID,
		const struct FVoxelConditioning* Conditioning = nullptr);

	/**
	 * The surface material mix at a surface point, in any world mode (G45 / WM-MP1: what the per-voxel picks cover there
	 * on average, for the far field). Heightmap modes: QuerySurfaceMaterialMix at the point's (X, Y, Z); a planet:
	 * QueryPlanetSurfaceMaterialMixAt along its direction.
	 *
	 * A ravine's wall on a heightmap world reads its layers at the depth under the ground it was cut from, as
	 * QuerySurfaceConditionsAt's material does (D240).
	 *
	 * @param WorldMode World mode
	 * @param Surface The surface point
	 * @param Continentalness On a planet, what GetGeneratedSurface returned for it; ignored elsewhere
	 * @param VoxelSize Voxel size (the biomes' layers are measured in voxels: a ravine wall's depth is divided by it)
	 * @param NoiseParams Terrain noise
	 * @param BiomeSnapshot Value-captured biome data
	 * @param Water The world's water levels, sampled at the position
	 * @param Conditioning The conditioning there, or null: on a conditioning line's band the mix is the band's material alone
	 * @return The mix (material 0 and weight 0 when the snapshot is invalid)
	 */
	static FVoxelSurfaceMaterialMix QuerySurfaceMaterialMixAt(
		const IVoxelWorldMode& WorldMode,
		const FVoxelTerrainSurfacePoint& Surface,
		float Continentalness,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		const struct FVoxelConditioning* Conditioning = nullptr);

	/**
	 * The climate at a position, in any world mode (the weather plan's P2): the generated surface on the position's
	 * up-line (GetGeneratedSurface, with the zones there) and the three climate fields read at it exactly as the biome
	 * pipeline reads them (SampleHeightmapClimate on a heightmap world, SamplePlanetClimate on a planet: the same noise,
	 * seeds and shaping, so the sample's biome is the surface's), with the local up. The one runtime "climate at a
	 * position"; the editor's field preview is the other reader of the fields.
	 *
	 * @param WorldMode World mode
	 * @param WorldPos Any position on the up-line
	 * @param NoiseParams Terrain noise (its seed derives the climate seeds)
	 * @param BiomeSnapshot Value-captured biome data (FVoxelBiomeSnapshot::FromConfig)
	 * @param Conditioning The conditioning there, or null / empty for the natural surface
	 * @param OutSample The climate; invalid with the fields 0 when the snapshot is invalid (the up and the surface still filled)
	 * @return OutSample.bValid
	 */
	static bool QueryClimateAt(
		const IVoxelWorldMode& WorldMode,
		const FVector& WorldPos,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const struct FVoxelConditioning* Conditioning,
		FVoxelClimateSample& OutSample);

	/**
	 * The climate fields at a heightmap column, as the CPU generator and QuerySurfaceConditions read them: the temperature
	 * and moisture fields (FVoxelNoise::MakeFieldParams of the snapshot's seed offsets and frequencies) sampled at (X, Y,
	 * 0) and shaped (the lapse rate from the terrain height; no latitude), continentalness where the snapshot has it on,
	 * else 0; with OutErosion, the erosion field (FInfinitePlaneWorldMode::SampleErosion, 0 with the field off), which the
	 * biome blend's erosion gate reads. The one implementation the biome and the climate queries share.
	 *
	 * @param WorldX World X
	 * @param WorldY World Y
	 * @param TerrainHeight The surface's world Z there (the lapse rate's input)
	 * @param WorldSeed The world seed the climate seeds offset
	 * @param BiomeSnapshot Value-captured biome data; invalid: the fields are 0
	 * @param OutTemperature Shaped temperature
	 * @param OutMoisture Shaped moisture
	 * @param OutContinentalness Shaped continentalness, 0 when off
	 * @param OutErosion Where given, the column's erosion, 0 when off or when the snapshot is invalid
	 */
	static void SampleHeightmapClimate(
		float WorldX, float WorldY, float TerrainHeight,
		int32 WorldSeed,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		float& OutTemperature, float& OutMoisture, float& OutContinentalness, float* OutErosion = nullptr);

	/**
	 * The climate fields along a planet direction, as GenerateChunkSphericalPlanet and the planet queries read them: the
	 * planet noise at the direction's point on the datum sphere (FSphericalPlanetWorldMode::SampleClimate, WM-BP5), the
	 * temperature shaped by the latitude (the direction's Z) and the terrain altitude, the moisture shaped. The
	 * continentalness is the radial height's (SampleRadialDisplacement returns it) and is not sampled here.
	 *
	 * @param Direction Unit direction from the planet centre
	 * @param PlanetRadius The datum radius
	 * @param TerrainAltitude The terrain's altitude along the direction (the lapse rate's input)
	 * @param WorldSeed The world seed the climate seeds offset
	 * @param BiomeSnapshot Value-captured biome data; invalid: the fields are 0
	 * @param OutTemperature Shaped temperature
	 * @param OutMoisture Shaped moisture
	 */
	static void SamplePlanetClimate(
		const FVector& Direction,
		double PlanetRadius,
		float TerrainAltitude,
		int32 WorldSeed,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		float& OutTemperature, float& OutMoisture);

	/**
	 * The surface material the map draws at a surface point (code review CR2, REND-15), as the generators write it at
	 * the surface voxel: the biome pipeline when the world's biomes are on with a valid snapshot (QuerySurfaceConditions
	 * on a heightmap world, QueryPlanetSurfaceConditions on a planet), the static registry's blend over the generators'
	 * fallback climate fields when they are on without one, the world mode's material by depth otherwise.
	 *
	 * @param WorldMode World mode
	 * @param Position The surface point: (X, Y, height) on a heightmap world, centre + direction x (radius + altitude) on a planet
	 * @param Direction The planet's direction from the centre (unused on a heightmap world)
	 * @param SurfaceAltitude The surface's height (world Z) on a heightmap world, its altitude over the datum on a planet
	 * @param VoxelSize Voxel size
	 * @param NoiseParams Terrain noise
	 * @param BiomeSnapshot The biome snapshot (bIsValid picks the pipeline)
	 * @param bUseBiomes Whether the world's biomes are on
	 * @param Water The world's water levels (UVoxelChunkManager::GetWaterLevels), sampled at the position
	 * @param Conditioning The conditioning there, or null: a planet's conditioned terrain for the biome pipeline, and in
	 *        every world mode and pipeline a conditioning line's band where one lies
	 * @param FallbackTempNoise The fallback climate's temperature field (the generators' hardcoded one)
	 * @param FallbackMoistureNoise The fallback climate's moisture field
	 * @param ColumnHeight The column's generated height (world Z) where Position is not on it (a block world's made top,
	 *        D435), or null: a ravine's layer shift is worked out from the column's height, as generation does (D240), and
	 *        everything else from Position. Unused on a planet
	 * @return Surface material ID
	 */
	static uint8 QueryMapSurfaceMaterial(
		const IVoxelWorldMode& WorldMode,
		const FVector& Position,
		const FVector& Direction,
		float SurfaceAltitude,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		bool bUseBiomes,
		const FVoxelWaterLevels& Water,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelNoiseParams& FallbackTempNoise,
		const FVoxelNoiseParams& FallbackMoistureNoise,
		const float* ColumnHeight = nullptr);

	/**
	 * The voxel generation makes at a world position, by density alone (material 0, no flags): the signed distance to the
	 * generated surface on the position's up-line (GetGeneratedSurface: a heightmap's height, a planet's shell), less the
	 * cave carve where it is solid under the ground (FVoxelCPUNoiseGenerator::CalculateCaveDensity at its depth, for the
	 * biome generation gives it, under the sea or not). The one single-voxel entry for a reader that needs a voxel its own
	 * chunk data cannot show (scatter's voxels past a chunk's faces; code review CR2, SCAT-16). On a heightmap world with
	 * the steep-face density (IVoxelWorldMode::UsesSlopeCorrectedDensity), a voxel within VOXELGEN_DENSITY_REACH_VOXELS of
	 * the generated height has its distance divided by the slope divisor of the generated heights one voxel away in X and
	 * Y (four more GetGeneratedSurface samples with Conditioning), as the chunk makes it; the depth below the surface and
	 * the cave carve keep the vertical distance. Without the flag, or past the reach, no extra sample is taken.
	 *
	 * On a world with the 3D relief (IVoxelWorldMode::GetRelief3D) the column's amplitude is FVoxelRelief3D::AmplitudeBoundAt
	 * times the sea term (Water's sea) and the slope weight. The bound (a region mask sample and FVoxelRelief3D::KeepAt) is
	 * worked out for a voxel within the band of the setting's own amplitude, and with caves on for any voxel under the
	 * height. The slope weight, with the weight on and a bound over 0, takes the same four neighbour heights; it is asked
	 * for by the band's test of a voxel within the bound's band, and by the cave depth of a solid voxel under the height
	 * with caves on. A voxel in its column's band (FVoxelRelief3D::InBand) takes the relief's field, over its gradient's
	 * length within the density's reach (the relief's noise at the voxel and at its six neighbours a voxel away, the
	 * height's gradient from the neighbour heights): 7 noise samples, 1 beyond the reach, none outside the band. In a
	 * column whose amplitude is over 0 the cave carve reads FVoxelRelief3D::CaveDepthVoxels, in the band and under it,
	 * with no noise. A world without the relief takes none of this.
	 *
	 * On a world with a floor (WorldMode.GetUndergroundDepth() over 0, the floor at GetWorldBounds().MinZ; D228) the cave
	 * carve and the tube's carve fade out over the VOXELGEN_CAVE_FLOOR_FADE_VOXELS voxels above the floor and carve nothing
	 * at or under it, with the voxel's height over the floor as (WorldPos.Z - the floor) / VoxelSize, as the generators
	 * take it from the request (bCaveFloor, CaveFloorZ).
	 *
	 * @param WorldMode World mode
	 * @param WorldPos The voxel's sample position, as generation samples it
	 * @param VoxelSize Voxel size (depths are in voxels)
	 * @param NoiseParams Terrain noise
	 * @param Conditioning The conditioning there, or null: the generated surface when Surface is null, and the minimum
	 *        cave depth under its lines (FVoxelConditioning::GetMinCaveDepthAt) in either case
	 * @param Caves The world's cave configuration when its caves are on, else null
	 * @param Water The world's water levels (UVoxelChunkManager::GetWaterLevels), sampled at the position; with the
	 *        relief its sea and its bodies also weigh the column's amplitude. The relief's sea term reads this object's
	 *        sea, so it must be built from the same configuration as the chunks (FVoxelWaterLevels::FromConfig or the
	 *        chunk manager's). With the relief it must also hold every body within the relief's WaterMargin of the
	 *        position, as the chunk's generation request does: gathered over the positions' box grown by
	 *        FVoxelRelief3D::GrowWaterGatherBox (UVoxelChunkManager::GatherWaterLevelsForChunkReader); a narrower gather
	 *        gives a column a keep weight its chunk does not have
	 * @param bEnableBiomes Whether the world's biomes are on (the planet's biome for the cave overrides)
	 * @param BiomeHint The biome generation gives the position (a heightmap column's, which its chunk's voxels carry), or
	 *        -1: on a planet derived from its climate when a cave override needs it, behind
	 *        UVoxelCaveConfiguration::AnyLayerReachesDepth; 0 on a heightmap
	 * @param Surface The generated surface on the position's up-line when the caller has it (its height sampled where
	 *        the caller sampled it), else sampled here with Conditioning
	 * @param Continentalness What GetGeneratedSurface returned with Surface (a planet's biome reuses it)
	 * @param Entrances The world's store of cave entrance cells, or null: with it the density takes the tube's carve
	 *        (VoxelCaveEntranceCarve) after the caves, from the rows of the stored cells' tunnels near the point built with
	 *        the point as their origin; a cell not stored yet is left out (a reader sees a tunnel only where its cell is
	 *        computed). Without it the function is what it was
	 * @return The voxel's density (the material 0)
	 */
	static FVoxelData GenerateVoxelAt(
		const IVoxelWorldMode& WorldMode,
		const FVector& WorldPos,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const UVoxelCaveConfiguration* Caves,
		const FVoxelWaterLevels& Water,
		bool bEnableBiomes,
		int32 BiomeHint = -1,
		const FVoxelTerrainSurfacePoint* Surface = nullptr,
		float Continentalness = 0.0f,
		const FVoxelCaveEntrances* Entrances = nullptr);

	/**
	 * A heightmap column's 3D relief amplitude, as generation weighs it: FVoxelRelief3D::AmplitudeBoundAt times the sea
	 * term (FVoxelRelief3D::SeaKeep of Water's sea at the generated height) and, with the slope weight on, times
	 * FVoxelRelief3D::SlopeWeight of the height's gradient from the generated heights one voxel away in X and Y. The one
	 * formula GenerateVoxelAt and GetReliefTop read. The neighbour heights are sampled only when the slope weight needs
	 * them or OutHeightGradient is asked for.
	 *
	 * @param WorldMode World mode
	 * @param WorldX World X of the column
	 * @param WorldY World Y of the column
	 * @param VoxelSize Voxel size (the gradient's step)
	 * @param NoiseParams Terrain noise
	 * @param Conditioning The conditioning there, or null: the generated height and the keep weight read it
	 * @param Water The world's water levels: its sea weighs the sea term and its bodies the keep weight. It must hold every
	 *        body within the relief's WaterMargin of the column (FVoxelRelief3D::GrowWaterGatherBox), as the chunk's
	 *        generation request does
	 * @param OutHeight Optional: the generated height (GetGeneratedSurface's Position.Z); on a planet the surface point's world Z
	 * @param OutHeightGradient Optional: the generated height's central-difference gradient over one voxel on a heightmap
	 *        world (sampled for it when the amplitude did not need it); zero on a planet
	 * @param Memo Optional: the heights of the columns round here already sampled, read and filled
	 * @return The amplitude in uu; 0 on a world with no relief (no relief setting, a planet) and on a column
	 *         the relief is kept off (a pad, a road, a water body, a valley floor, outside the region mask)
	 */
	static float GetReliefColumnAmplitude(
		const IVoxelWorldMode& WorldMode,
		double WorldX, double WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelWaterLevels& Water,
		float* OutHeight = nullptr,
		FVector2f* OutHeightGradient = nullptr,
		FVoxelColumnHeightMemo* Memo = nullptr);

	/**
	 * The 3D relief's top on a heightmap column, without any chunk: the highest crossing of the relief's field, a floating
	 * piece of rock or a roof over a hollow included. The column's amplitude is GetReliefColumnAmplitude's. Where it is 0,
	 * the generated height, bit for bit, with the height's central-difference normal. Elsewhere the voxel grid's own Zs
	 * (GridOriginZ + k x VoxelSize) are walked down from the reach over the height to the reach under it, each tested solid
	 * as the chunk's voxel there is (its density against the surface threshold; the noise read at the column plus an offset
	 * in Z, as a chunk reads it), so ground thinner than a voxel that the grid misses is not taken; the first grid cell from
	 * air into the ground has the true field bisected in it 6 times and its last bracket interpolated. The normal is the
	 * field's gradient negated at the top (the noise's by central differences a voxel either way), up where the gradient is
	 * shorter than VOXELGEN_RELIEF_MIN_GRADIENT. A caller that needs the floor under a roof reads the voxels.
	 *
	 * @param WorldMode World mode
	 * @param WorldX World X of the column
	 * @param WorldY World Y of the column
	 * @param VoxelSize Voxel size (the walk's step and the gradients' step)
	 * @param NoiseParams Terrain noise
	 * @param Conditioning The conditioning there, or null
	 * @param Water The world's water levels, gathered as GetReliefColumnAmplitude asks
	 * @param GridOriginZ The Z of the voxel grid's origin: the world configuration's WorldOrigin.Z (the chunks' voxels lie
	 *        at GridOriginZ + k x VoxelSize). Not read where the amplitude is 0
	 * @return The top. On a planet: the generated surface point's world Z as Z and Height, amplitude 0, the local up as the
	 *         normal (a planet has no heightmap column and no relief)
	 */
	static FVoxelReliefTop GetReliefTop(
		const IVoxelWorldMode& WorldMode,
		double WorldX, double WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelWaterLevels& Water,
		double GridOriginZ);

	/**
	 * The made top of a block world's column: the top face of the highest block generation makes solid there, the 3D
	 * relief included, without any chunk (caves, cave entrances and trees are not read). The column holding the position is
	 * read at its corner, where the generator samples it (FVoxelBlockSurface::ColumnCorner). Where its amplitude is over 0
	 * the grid's layers are walked down as GetReliefTop walks them, with the same solid test (a layer over the column's band
	 * by the height's density, as its chunk makes it), and the first solid one's top face is the answer: a floating piece of
	 * rock or a roof over a hollow included. Where it is 0, on a pad, a road or a world with no relief, the block top of the
	 * generated height (FVoxelBlockSurface::BlockTopForHeight).
	 *
	 * @param WorldMode World mode
	 * @param WorldX World X of a position in the column
	 * @param WorldY World Y of a position in the column
	 * @param VoxelSize Voxel size
	 * @param NoiseParams Terrain noise
	 * @param Conditioning The conditioning at the column and the columns one voxel either way, or null
	 * @param Water The world's water levels, gathered as GetReliefColumnAmplitude asks
	 * @param GridOriginX The X of the voxel grid's origin: the world configuration's WorldOrigin.X
	 * @param GridOriginY The Y of the voxel grid's origin
	 * @param GridOriginZ The Z of the voxel grid's origin
	 * @return The top: Z the block's top face, Height the generated height at the corner, Amplitude the column's, Normal the
	 *         field's gradient negated where it crosses from the highest solid layer into the air over it (interpolated
	 *         between the two layers), the height's normal where the amplitude is 0. On a planet GetReliefTop's answer
	 */
	static FVoxelReliefTop GetReliefBlockTop(
		const IVoxelWorldMode& WorldMode,
		double WorldX, double WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelWaterLevels& Water,
		double GridOriginX, double GridOriginY, double GridOriginZ);

	/**
	 * GetReliefBlockTop without the normal, for a reader of many columns that shades from its own samples (the far field,
	 * the map): the same walk, so the same Z, Height and Amplitude, bit for bit, less the normal's six noise samples and the
	 * neighbour heights only it reads. The parameters are GetReliefBlockTop's.
	 *
	 * @param Memo Optional: the heights of the block of columns the caller reads, read and filled
	 * @return The top, its Normal up (not worked out)
	 */
	static FVoxelReliefTop GetReliefBlockTopNoNormal(
		const IVoxelWorldMode& WorldMode,
		double WorldX, double WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelWaterLevels& Water,
		double GridOriginX, double GridOriginY, double GridOriginZ,
		FVoxelColumnHeightMemo* Memo = nullptr);

	// ==================== A ravine's wall (D240) ====================

	/**
	 * The valley network whose ravines a heightmap world's surface material reads (a ravine's wall shows the ground's
	 * layers, D240): the world mode's network where it has ravines. A reader that takes its own depth (the far field, the
	 * tree injector) asks once and passes GetRavineLayerShiftVoxels' value where it is set, nothing where it is null.
	 *
	 * @param WorldMode World mode
	 * @return The network; null on a planet and on a world without valleys or without ravines
	 */
	static TSharedPtr<const FVoxelValleyNetwork> GetRavineNetwork(const IVoxelWorldMode& WorldMode);

	/**
	 * The depth, in voxels, a ravine's wall adds at a heightmap surface to the depth its material layer is chosen by
	 * (D240): FVoxelValleyNetwork::GetRavineMaterialShiftAt from the natural height it carves (its ground's) and the
	 * surface's height, over the voxel size, as a chunk's columns add it (FVoxelColumnHeights::RavineMaterialShift).
	 * Where the network checks the reach (FVoxelValleyNetwork::ChecksRavineReach) it asks first whether a ravine piece
	 * reaches the column (RavineReachesAt) and returns 0 where none does, before the natural height and the valleys'
	 * carve are evaluated: the same value either way (G380).
	 *
	 * @param Ravines The network (GetRavineNetwork)
	 * @param WorldX World X of the column
	 * @param WorldY World Y of the column
	 * @param SurfaceHeight The column's generated height (the conditioning applied)
	 * @param VoxelSize Voxel size
	 * @return The depth to add, in voxels: 0 off a ravine, on its floor and under the sea
	 */
	static float GetRavineLayerShiftVoxels(const FVoxelValleyNetwork& Ravines, float WorldX, float WorldY, float SurfaceHeight, float VoxelSize);

	// ==================== Heightmap (Z-up) forms ====================

	/** Terrain surface Z at a world X,Y: the natural surface (IVoxelWorldMode::GetSurfaceOnUpLine) in a heightmap mode. */
	static float GetSurfaceHeight(
		const IVoxelWorldMode& WorldMode,
		float WorldX, float WorldY,
		const FVoxelNoiseParams& NoiseParams);

	/**
	 * Slope angle (degrees) at a world X,Y, from a central-difference height gradient.
	 * VoxelSize is used as the sampling step.
	 */
	static float ComputeSlopeDegrees(
		const IVoxelWorldMode& WorldMode,
		float WorldX, float WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams);

	/**
	 * Surface normal at a world X,Y, from a central-difference height gradient.
	 * Returns a normalized up-facing vector (FVector(-dHdX, -dHdY, 1) normalized).
	 */
	static FVector ComputeSurfaceNormal(
		const IVoxelWorldMode& WorldMode,
		float WorldX, float WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams);

	/**
	 * Query surface material and biome at a world position.
	 * Uses the SAME biome pipeline as the CPU noise generator (temperature/moisture/continentalness
	 * noise -> tiered biome blend -> blended surface material -> height rules), via the shared
	 * FVoxelBiomeSnapshot algorithm cores.
	 *
	 * Takes a value snapshot instead of the UVoxelBiomeConfiguration UObject: build it once per
	 * batch with FVoxelBiomeSnapshot::FromConfig (game thread), then call this freely from any
	 * thread — including tasks that may outlive the world.
	 *
	 * @param BiomeSnapshot Value-captured biome data (FVoxelBiomeSnapshot::FromConfig)
	 * @param OutSurfaceMaterial Surface material ID (0 when the snapshot is invalid)
	 * @param OutBiomeID Dominant biome ID (0 when the snapshot is invalid)
	 * @param Conditioning The conditioning there, or null: a conditioning line's band is the surface's material where one
	 *        lies, after the height rules, as generation writes it (the biome is the column's own)
	 * @param MaterialDepthVoxels The depth the material reads, in voxels (the biomes' layers and the height rules), for the
	 *        voxel at the surface: 0, the surface's own material; the relief's underside depth
	 *        (VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS) gives what generation writes on a relief's underside or a rock face
	 *        there (FVoxelRelief3D::MaterialDepthVoxels). The line's band reads the vertical depth, 0, as generation's does
	 * @param LayerShiftVoxels The depth, in voxels, added to MaterialDepthVoxels for the biomes' layers alone (not the
	 *        height rules): a ravine's wall's (D240; FVoxelValleyNetwork::GetRavineMaterialShiftAt over the voxel size), 0 elsewhere
	 */
	static void QuerySurfaceConditions(
		float WorldX, float WorldY, float TerrainHeight, float VoxelSize,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		int32 WorldSeed,
		bool bEnableWaterLevel, float WaterLevel,
		uint8& OutSurfaceMaterial, uint8& OutBiomeID,
		const struct FVoxelConditioning* Conditioning = nullptr,
		float MaterialDepthVoxels = 0.0f,
		float LayerShiftVoxels = 0.0f);

	/**
	 * Convenience: sample everything (height, normal, slope, material, biome) at a world X,Y.
	 * Computes the height gradient once and derives both slope and normal from it.
	 * BiomeSnapshot as in QuerySurfaceConditions — hoist one per batch via FromConfig.
	 *
	 * @param Conditioning Optional conditioning there (POI pads and their falloff rings; gather it for the place,
	 *              e.g. UVoxelChunkManager::GatherConditioning): the generated surface, as the generator layers it
	 *              onto the natural height (FVoxelConditioning::ApplyToHeight), for the height, the gradient and the
	 *              material's water and height rules (world modes review G23). Planet zones are ignored. Null or empty:
	 *              the natural surface.
	 * @param Water The water levels over the column, read only for the relief's top (ReliefTopGridOriginZ set): every body
	 *              within the relief's water margin of the column, as FVoxelSurfaceQuery::GetReliefTop wants them. Null:
	 *              the sea alone, from bEnableWaterLevel and WaterLevel.
	 * @param ReliefTopGridOriginZ Unset: the sample is at the generated height (the sample of every caller that does not
	 *              stand a thing on the ground). Set: where the column's relief amplitude is over 0 the sample is at the
	 *              relief's top (GetReliefTop), its normal that top's, its slope that normal's angle to up, and its material
	 *              read at the top's Z; elsewhere, and on a world with no relief, the sample is the height's, bit for bit.
	 *              The value is the voxel grid's origin Z that GetReliefTop needs (the world configuration's WorldOrigin.Z).
	 *              A caller sets it only where UVoxelChunkManager::HasGeneratedRelief is true (D233).
	 */
	static FVoxelSurfaceSample SampleSurface(
		const IVoxelWorldMode& WorldMode,
		float WorldX, float WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		int32 WorldSeed,
		bool bEnableWaterLevel, float WaterLevel,
		const struct FVoxelConditioning* Conditioning = nullptr,
		const FVoxelWaterLevels* Water = nullptr,
		TOptional<double> ReliefTopGridOriginZ = TOptional<double>());

	/**
	 * Material and biome on a planet as GenerateChunkSphericalPlanet writes them for a voxel at a position, before caves
	 * and ores (spherical SP-A3): temperature, moisture and continentalness at the direction's point on the datum sphere,
	 * the biome blend, the blended material at the position's depth below the terrain (with the sea's variant when water
	 * is on), height rules by its altitude. Pass a surface point for the surface material (depth 0).
	 *
	 * @param Planet The planet world mode
	 * @param Position A surface point, or any position (its depth below the terrain along its direction is used)
	 * @param VoxelSize Voxel size (generation measures the depth in voxels)
	 * @param NoiseParams Terrain noise (the radial height; its seed derives the climate seeds)
	 * @param BiomeSnapshot Value-captured biome data (FVoxelBiomeSnapshot::FromConfig)
	 * @param Water The world's water levels (UVoxelChunkManager::GetWaterLevels): a sphere's on a planet
	 * @param OutSurfaceMaterial Surface material ID (0 when the snapshot is invalid)
	 * @param OutBiomeID Dominant biome ID (0 when the snapshot is invalid)
	 * @param Conditioning Optional conditioning there (its planet zones, spherical SP-B10): the terrain's radius is the conditioned one,
	 *              as generation's, so a pad's surface point reads the surface material at depth 0
	 */
	static void QueryPlanetSurfaceConditions(
		const FSphericalPlanetWorldMode& Planet,
		const FVector& Position,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		uint8& OutSurfaceMaterial, uint8& OutBiomeID,
		const struct FVoxelConditioning* Conditioning = nullptr);

	/**
	 * QueryPlanetSurfaceConditions from a terrain altitude the caller has already sampled (spherical Phase 6, WM-BP9: the
	 * far field samples the altitude of every patch vertex once and reads the material from it). The same arithmetic:
	 * QueryPlanetSurfaceConditions calls this after its own SampleRadialDisplacement.
	 *
	 * @param Planet The planet world mode
	 * @param Direction Unit direction from the planet centre
	 * @param TerrainAltitude The terrain's altitude along Direction (conditioned where zones apply)
	 * @param Continentalness The continentalness SampleRadialDisplacement returned for Direction (the biome blend reuses it)
	 * @param VoxelAltitude The queried point's altitude (TerrainAltitude for the surface material: depth 0)
	 * @param VoxelSize Voxel size (generation measures the depth in voxels)
	 * @param NoiseParams Terrain noise (its seed derives the climate seeds)
	 * @param BiomeSnapshot Value-captured biome data
	 * @param Water The world's water levels, sampled at the position
	 * @param OutSurfaceMaterial Surface material ID (0 when the snapshot is invalid)
	 * @param OutBiomeID Dominant biome ID (0 when the snapshot is invalid)
	 * @param Conditioning The conditioning there, or null: a conditioning line's band is the material to the band's depth
	 *        under the terrain, after the height rules, as generation writes it
	 */
	static void QueryPlanetSurfaceConditionsAt(
		const FSphericalPlanetWorldMode& Planet,
		const FVector& Direction,
		float TerrainAltitude,
		float Continentalness,
		double VoxelAltitude,
		float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		uint8& OutSurfaceMaterial, uint8& OutBiomeID,
		const struct FVoxelConditioning* Conditioning = nullptr);

	/**
	 * The surface material mix at a planet's surface point (G45): what QueryPlanetSurfaceConditionsAt's per-voxel picks cover
	 * there on average, for the far field, whose vertices lie km apart while a blend zone's picks change every few voxels.
	 * The blend's materials and shares at depth 0 (FVoxelBiomeSnapshot::GetBlendedMaterialShares, the sea's variant below it),
	 * height rules applied to each, summed per material; the two largest, with the second's share of the two.
	 *
	 * @param Planet The planet world mode
	 * @param Direction Unit direction from the planet centre
	 * @param TerrainAltitude The terrain's altitude along Direction (conditioned where zones apply)
	 * @param Continentalness The continentalness SampleRadialDisplacement returned for Direction
	 * @param NoiseParams Terrain noise (its seed derives the climate seeds)
	 * @param BiomeSnapshot Value-captured biome data
	 * @param Water The world's water levels, sampled at the position
	 * @param Conditioning The conditioning there, or null: on a conditioning line's band the mix is the band's material alone
	 * @return The mix (material 0 and weight 0 when the snapshot is invalid)
	 */
	static FVoxelSurfaceMaterialMix QueryPlanetSurfaceMaterialMixAt(
		const FSphericalPlanetWorldMode& Planet,
		const FVector& Direction,
		float TerrainAltitude,
		float Continentalness,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		const struct FVoxelConditioning* Conditioning = nullptr);

	/**
	 * The surface material mix at a heightmap world's surface point (world modes review WM-MP1, the heightmap far field):
	 * what QuerySurfaceConditions's per-voxel picks cover there on average. The climate and blend as QuerySurfaceConditions
	 * samples them, the blend's materials and shares at depth 0 (the sea's variant under WaterLevel), height rules applied
	 * to each, summed per material; the two largest, with the second's share of the two.
	 *
	 * @param WorldX World X
	 * @param WorldY World Y
	 * @param TerrainHeight The generated surface height there (conditioning zones included)
	 * @param BiomeSnapshot Value-captured biome data
	 * @param WorldSeed The terrain noise's seed (the climate seeds derive from it)
	 * @param bEnableWaterLevel Whether the world has a sea
	 * @param WaterLevel The sea's level (world Z)
	 * @param Conditioning The conditioning there, or null: on a conditioning line's band the mix is the band's material alone
	 * @param OutMaterialAtDepth Optional: the material QuerySurfaceConditions gives at MaterialDepthVoxels with the same
	 *        arguments, read from the same blend (the far field's relief rock reads its underside depth with the mix, the
	 *        climate sampled once)
	 * @param MaterialDepthVoxels The depth OutMaterialAtDepth reads, in voxels (QuerySurfaceConditions' MaterialDepthVoxels)
	 * @param VoxelSize Voxel size, for OutMaterialAtDepth's dither key (QuerySurfaceConditions' VoxelSize)
	 * @param LayerShiftVoxels The depth, in voxels, added for the biomes' layers alone (not the height rules), to the mix's
	 *        depth 0 and to OutMaterialAtDepth's: a ravine's wall's (D240; GetRavineLayerShiftVoxels), 0 elsewhere
	 * @return The mix (material 0 and weight 0 when the snapshot is invalid)
	 */
	static FVoxelSurfaceMaterialMix QuerySurfaceMaterialMix(
		float WorldX, float WorldY, float TerrainHeight,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		int32 WorldSeed,
		bool bEnableWaterLevel, float WaterLevel,
		const struct FVoxelConditioning* Conditioning = nullptr,
		uint8* OutMaterialAtDepth = nullptr, float MaterialDepthVoxels = 0.0f, float VoxelSize = 0.0f,
		float LayerShiftVoxels = 0.0f);

	/**
	 * Everything at the analytic surface on the local up-line through a position, in any world mode (spherical SP-A3):
	 * heightmap modes return SampleSurface at (X, Y) with Position (X, Y, Height); a planet the surface along the
	 * direction from its centre (GetSurfacePoint), the slope against local up, and QueryPlanetSurfaceConditions.
	 *
	 * @param WorldMode World mode
	 * @param WorldPos Any position on the up-line
	 * @param VoxelSize Voxel size (the heightmap gradient's step)
	 * @param NoiseParams Terrain noise
	 * @param BiomeSnapshot Value-captured biome data
	 * @param Water The world's water levels (UVoxelChunkManager::GetWaterLevels): the sea's plane, or a planet's sphere
	 * @param Conditioning Optional conditioning there: the generated surface and its conditions. On a planet its planet zones
	 *              (spherical SP-B10, GetConditionedSurfacePoint); in heightmap modes its heightmap zones (SampleSurface's, G23)
	 * @param ReliefTopGridOriginZ Heightmap modes: as SampleSurface's, the sample at the relief's top where the column's
	 *              amplitude is over 0 (Water then holds every body within the relief's water margin of the point). Unset:
	 *              the sample at the height, as before. A planet's sample ignores it.
	 * @return The surface sample
	 */
	static FVoxelSurfaceSample SampleSurfacePoint(
		const IVoxelWorldMode& WorldMode,
		const FVector& WorldPos, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const FVoxelBiomeSnapshot& BiomeSnapshot,
		const FVoxelWaterLevels& Water,
		const struct FVoxelConditioning* Conditioning = nullptr,
		TOptional<double> ReliefTopGridOriginZ = TOptional<double>());

	/**
	 * Find the topmost terrain surface in a vertical voxel column (index 0 = lowest Z, ascending).
	 *
	 * This is the near-band, EDIT-AWARE path: the caller assembles a column of edit-merged voxels
	 * (so digging/building is honored) and this finds the exact surface. Scans from the top for the
	 * highest solid voxel with air directly above, interpolates the density crossing at
	 * VOXEL_SURFACE_THRESHOLD, and reads the surface voxel's material/biome. Pure and deterministic.
	 *
	 * @param ColumnLowToHigh Voxels ordered from lowest to highest world Z
	 * @param BaseZ           World Z of ColumnLowToHigh[0]
	 * @param VoxelSize       World units per voxel (column step)
	 * @return false if the column has no air-over-solid transition (caller falls back to the generator)
	 */
	static bool ExtractSurfaceFromColumn(
		const TArray<FVoxelData>& ColumnLowToHigh,
		float BaseZ, float VoxelSize,
		float& OutHeight, uint8& OutMaterialID, uint8& OutBiomeID);

private:
	/** GetReliefBlockTop and GetReliefBlockTopNoNormal: one walk, the normal where asked for */
	static FVoxelReliefTop ReliefBlockTop(
		const IVoxelWorldMode& WorldMode,
		double WorldX, double WorldY, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams,
		const struct FVoxelConditioning* Conditioning,
		const FVoxelWaterLevels& Water,
		double GridOriginX, double GridOriginY, double GridOriginZ,
		bool bNormal, FVoxelColumnHeightMemo* Memo);
};
