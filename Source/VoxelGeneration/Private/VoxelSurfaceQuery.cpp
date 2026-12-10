// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelSurfaceQuery.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelWaterLevels.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelNoise.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelCaveConfiguration.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelBiomeRegistry.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelTerrainShape.h"
#include "VoxelRelief3D.h"
#include "VoxelGenerationShared.ush"

namespace
{
	/** The natural height at a heightmap (X, Y), as the modes sample it (the X and Y floats). */
	FORCEINLINE float NaturalHeight(const IVoxelWorldMode& WorldMode, float WorldX, float WorldY, const FVoxelNoiseParams& NoiseParams)
	{
		return static_cast<float>(WorldMode.GetSurfaceOnUpLine(FVector(WorldX, WorldY, 0.0), NoiseParams).Position.Z);
	}

	/** The water over a column, as the material rules take it: whether a body covers it, and that body's level there. */
	struct FColumnWater
	{
		bool bWater = false;
		/** World Z, or the distance from the planet centre (FVoxelWaterBody::Level) */
		double Level = 0.0;
		/** A lake's minimum cave depth over its footprint, in voxels (FVoxelWaterBody::MinCaveDepth); 0 otherwise */
		float MinCaveDepth = 0.0f;
	};

	/** The water levels' sample at a position, reduced to what the surface's material needs. */
	FORCEINLINE FColumnWater WaterOver(const FVoxelWaterLevels& Water, const FVector& WorldPos)
	{
		FVoxelWaterSample Sample;
		FColumnWater Over;
		Over.bWater = Water.Sample(WorldPos, Sample);
		Over.Level = Sample.SurfaceLevel;
		Over.MinCaveDepth = Sample.MinCaveDepth;
		return Over;
	}

	/** Whether a conditioning has lines, which may paint a band or deepen the caves (the one test a set with no line pays). */
	FORCEINLINE bool HasLines(const FVoxelConditioning* Conditioning)
	{
		return Conditioning && Conditioning->Lines.Num() > 0;
	}

	/** A mix that is one material alone: a conditioning line's band. */
	FORCEINLINE void SetBandMix(FVoxelSurfaceMaterialMix& Mix, uint8 Band)
	{
		Mix.Materials[0] = Band;
		Mix.Materials[1] = Band;
		Mix.Weight = 0.0f;
	}
}

void FVoxelSurfaceQuery::SampleHeightmapClimate(
	float WorldX, float WorldY, float TerrainHeight,
	int32 WorldSeed,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	float& OutTemperature, float& OutMoisture, float& OutContinentalness)
{
	OutTemperature = 0.0f;
	OutMoisture = 0.0f;
	OutContinentalness = 0.0f;
	if (!BiomeSnapshot.bIsValid)
	{
		return;
	}
	// The fields the CPU generator samples (FVoxelNoise::MakeFieldParams: simplex, two octaves), at (X, Y, 0): the climate is 2D.
	const FVector BiomeSamplePos(WorldX, WorldY, 0.0f);
	OutTemperature = BiomeSnapshot.ShapeTemperature(
		FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.TemperatureSeedOffset, BiomeSnapshot.TemperatureNoiseFrequency)),
		TerrainHeight, 0.0f, false);
	OutMoisture = BiomeSnapshot.ShapeMoisture(
		FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.MoistureSeedOffset, BiomeSnapshot.MoistureNoiseFrequency)));
	if (BiomeSnapshot.bEnableContinentalness)
	{
		OutContinentalness = BiomeSnapshot.ShapeContinentalness(
			FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.ContinentalnessSeedOffset, BiomeSnapshot.ContinentalnessNoiseFrequency)));
	}
}

void FVoxelSurfaceQuery::SamplePlanetClimate(
	const FVector& Direction,
	double PlanetRadius,
	float TerrainAltitude,
	int32 WorldSeed,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	float& OutTemperature, float& OutMoisture)
{
	OutTemperature = 0.0f;
	OutMoisture = 0.0f;
	if (!BiomeSnapshot.bIsValid)
	{
		return;
	}
	FSphericalPlanetWorldMode::SampleClimate(Direction, PlanetRadius,
		FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.TemperatureSeedOffset, BiomeSnapshot.TemperatureNoiseFrequency),
		FVoxelNoise::MakeFieldParams(WorldSeed + BiomeSnapshot.MoistureSeedOffset, BiomeSnapshot.MoistureNoiseFrequency),
		OutTemperature, OutMoisture);
	OutTemperature = BiomeSnapshot.ShapeTemperature(OutTemperature, TerrainAltitude, static_cast<float>(Direction.Z), true);
	OutMoisture = BiomeSnapshot.ShapeMoisture(OutMoisture);
}

bool FVoxelSurfaceQuery::QueryClimateAt(
	const IVoxelWorldMode& WorldMode,
	const FVector& WorldPos,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelConditioning* Conditioning,
	FVoxelClimateSample& OutSample)
{
	OutSample = FVoxelClimateSample();
	float Continentalness = 0.0f;
	const FVoxelTerrainSurfacePoint Surface = GetGeneratedSurface(WorldMode, WorldPos, NoiseParams, Conditioning, &Continentalness);
	OutSample.SurfaceAltitude = Surface.Altitude;
	OutSample.Up = WorldMode.GetUpVector(WorldPos);
	OutSample.bValid = BiomeSnapshot.bIsValid;
	if (!OutSample.bValid)
	{
		return false;
	}
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// A heightmap column: the fields at (X, Y) with the surface's height; the seed is the noise's (the configuration's world seed).
		SampleHeightmapClimate(static_cast<float>(WorldPos.X), static_cast<float>(WorldPos.Y), static_cast<float>(Surface.Position.Z), NoiseParams.Seed,
			BiomeSnapshot, OutSample.Temperature, OutSample.Moisture, OutSample.Continentalness);
	}
	else
	{
		// A planet: the fields along the direction at the terrain's altitude; the continentalness the radial height sampled.
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
		const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Planet.GetPlanetParams().PlanetCenter);
		OutSample.SinLatitude = static_cast<float>(Direction.Z);
		OutSample.Continentalness = Continentalness;
		SamplePlanetClimate(Direction, Planet.GetPlanetParams().PlanetRadius, Surface.Altitude, NoiseParams.Seed, BiomeSnapshot,
			OutSample.Temperature, OutSample.Moisture);
	}
	OutSample.BiomeID = BiomeSnapshot.GetBiomeBlend(OutSample.Temperature, OutSample.Moisture, OutSample.Continentalness).GetDominantBiome();
	return true;
}

FVoxelTerrainSurfacePoint FVoxelSurfaceQuery::GetGeneratedSurface(
	const IVoxelWorldMode& WorldMode,
	const FVector& WorldPos,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	float* OutContinentalness)
{
	const bool bConditioned = Conditioning && !Conditioning->IsEmpty();
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// The natural height with the heightmap zones layered on as the generator does (G23).
		FVoxelTerrainSurfacePoint Point = WorldMode.GetSurfaceOnUpLine(WorldPos, NoiseParams);
		if (bConditioned)
		{
			Point.Position.Z = Conditioning->ApplyToHeight(WorldPos.X, WorldPos.Y, static_cast<float>(Point.Position.Z));
			Point.Altitude = WorldMode.GetAltitude(Point.Position);
		}
		if (OutContinentalness)
		{
			*OutContinentalness = 0.0f;
		}
		return Point;
	}

	// A planet: the radial height (its continentalness kept for the blend) with the planet zones applied, as
	// GenerateChunkSphericalPlanet blends them (SP-B10); the point as centre + direction x (R + altitude), in double.
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Params.PlanetCenter);
	float Continentalness = 0.0f;
	float Altitude = FSphericalPlanetWorldMode::SampleRadialDisplacement(
		Direction, Params.PlanetRadius, Planet.GetTerrainParams(), NoiseParams, &Planet.GetBiomeSnapshot(), &Continentalness);
	Altitude = Planet.ApplyValleys(Direction, Altitude);
	if (bConditioned)
	{
		Altitude = Conditioning->ApplyToAltitude(Direction, Params.PlanetRadius, Altitude);
	}
	if (OutContinentalness)
	{
		*OutContinentalness = Continentalness;
	}
	FVoxelTerrainSurfacePoint Point;
	Point.Altitude = Altitude;
	Point.Position = Params.PlanetCenter + Direction * (static_cast<double>(Params.PlanetRadius) + static_cast<double>(Altitude));
	Point.Normal = Direction;
	return Point;
}

void FVoxelSurfaceQuery::QuerySurfaceConditionsAt(
	const IVoxelWorldMode& WorldMode,
	const FVoxelTerrainSurfacePoint& Surface,
	float Continentalness,
	float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	uint8& OutSurfaceMaterial, uint8& OutBiomeID,
	const FVoxelConditioning* Conditioning)
{
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		const FColumnWater Over = WaterOver(Water, Surface.Position);
		QuerySurfaceConditions(static_cast<float>(Surface.Position.X), static_cast<float>(Surface.Position.Y),
			static_cast<float>(Surface.Position.Z), VoxelSize, BiomeSnapshot, NoiseParams.Seed,
			Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level), OutSurfaceMaterial, OutBiomeID, Conditioning);
		return;
	}
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
	const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(Surface.Position, Planet.GetPlanetParams().PlanetCenter);
	QueryPlanetSurfaceConditionsAt(Planet, Direction, Surface.Altitude, Continentalness, static_cast<double>(Surface.Altitude), VoxelSize,
		NoiseParams, BiomeSnapshot, Water, OutSurfaceMaterial, OutBiomeID, Conditioning);
}

FVoxelSurfaceMaterialMix FVoxelSurfaceQuery::QuerySurfaceMaterialMixAt(
	const IVoxelWorldMode& WorldMode,
	const FVoxelTerrainSurfacePoint& Surface,
	float Continentalness,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	const FVoxelConditioning* Conditioning)
{
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		const FColumnWater Over = WaterOver(Water, Surface.Position);
		return QuerySurfaceMaterialMix(static_cast<float>(Surface.Position.X), static_cast<float>(Surface.Position.Y),
			static_cast<float>(Surface.Position.Z), BiomeSnapshot, NoiseParams.Seed, Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level),
			Conditioning);
	}
	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
	const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(Surface.Position, Planet.GetPlanetParams().PlanetCenter);
	return QueryPlanetSurfaceMaterialMixAt(Planet, Direction, Surface.Altitude, Continentalness, NoiseParams, BiomeSnapshot, Water, Conditioning);
}

uint8 FVoxelSurfaceQuery::QueryMapSurfaceMaterial(
	const IVoxelWorldMode& WorldMode,
	const FVector& Position,
	const FVector& Direction,
	float SurfaceAltitude,
	float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	bool bUseBiomes,
	const FVoxelWaterLevels& Water,
	const FVoxelConditioning* Conditioning,
	const FVoxelNoiseParams& FallbackTempNoise,
	const FVoxelNoiseParams& FallbackMoistureNoise)
{
	const bool bPlanet = WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet;
	uint8 MaterialID = 0;
	if (bUseBiomes && BiomeSnapshot.bIsValid)
	{
		// The SAME shared pipeline as chunk generation, tree placement and PCG (temperature / moisture / continentalness
		// noise -> tiered biome blend -> blended material -> priority-sorted height rules).
		uint8 BiomeID = 0;
		if (bPlanet)
		{
			QueryPlanetSurfaceConditions(static_cast<const FSphericalPlanetWorldMode&>(WorldMode), Position, VoxelSize, NoiseParams, BiomeSnapshot, Water,
				MaterialID, BiomeID, Conditioning);
		}
		else
		{
			const FColumnWater Over = WaterOver(Water, Position);
			QuerySurfaceConditions(
				static_cast<float>(Position.X), static_cast<float>(Position.Y), SurfaceAltitude, VoxelSize,
				BiomeSnapshot, NoiseParams.Seed, Over.bWater, static_cast<float>(Over.Level),
				MaterialID, BiomeID, Conditioning);
		}
		return MaterialID;
	}
	else if (bUseBiomes)
	{
		// No valid biome config: static registry fallback (matches the CPU generators' hardcoded climate fields).
		float Temperature = 0.0f;
		float Moisture = 0.0f;
		if (bPlanet)
		{
			// The planet generator's climate: the planet noise on the datum sphere (WM-BP5)
			FSphericalPlanetWorldMode::SampleClimate(Direction, static_cast<const FSphericalPlanetWorldMode&>(WorldMode).GetPlanetParams().PlanetRadius,
				FallbackTempNoise, FallbackMoistureNoise, Temperature, Moisture);
		}
		else
		{
			const FVector BiomeSamplePos(Position.X, Position.Y, 0.0f);
			Temperature = FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, FallbackTempNoise);
			Moisture = FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, FallbackMoistureNoise);
		}
		const FBiomeBlend Blend = FVoxelBiomeRegistry::GetBiomeBlend(Temperature, Moisture, 0.15f);
		MaterialID = FVoxelBiomeRegistry::GetBlendedMaterial(Blend, 0.0f,
			FVoxelBlendDitherKey(FVoxelBiomeBlendDither::KeyAt(Position, VoxelSize), NoiseParams.Seed));
	}
	else
	{
		// Legacy: the world mode's hardcoded material by depth (the surface's at depth 0).
		MaterialID = WorldMode.GetMaterialAtDepth(Position,
			bPlanet ? static_cast<float>(static_cast<const FSphericalPlanetWorldMode&>(WorldMode).GetPlanetParams().PlanetRadius + SurfaceAltitude) : SurfaceAltitude,
			0.0f);
	}
	// A conditioning line's band, as the generators' fallback and legacy pipelines write it over their material.
	if (HasLines(Conditioning))
	{
		if (bPlanet)
		{
			Conditioning->GetBandOnSphere(Direction, static_cast<const FSphericalPlanetWorldMode&>(WorldMode).GetPlanetParams().PlanetRadius, MaterialID);
		}
		else
		{
			Conditioning->GetBandAt(Position.X, Position.Y, MaterialID);
		}
	}
	return MaterialID;
}

FVoxelData FVoxelSurfaceQuery::GenerateVoxelAt(
	const IVoxelWorldMode& WorldMode,
	const FVector& WorldPos,
	float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const UVoxelCaveConfiguration* Caves,
	const FVoxelWaterLevels& Water,
	bool bEnableBiomes,
	int32 BiomeHint,
	const FVoxelTerrainSurfacePoint* Surface,
	float Continentalness)
{
	FVoxelTerrainSurfacePoint Sampled;
	if (!Surface)
	{
		Sampled = GetGeneratedSurface(WorldMode, WorldPos, NoiseParams, Conditioning, &Continentalness);
		Surface = &Sampled;
	}

	// The generators' density and depth: a heightmap's signed distance to the generated height (InfinitePlane and
	// IslandBowl alike), a planet's shell distance to the generated altitude along the voxel's direction.
	uint8 Density = 0;
	float DepthBelowSurface = 0.0f;
	// The depth the cave carve reads: the vertical depth, and in a heightmap column with the 3D relief the depth under the
	// lowest ground the relief can make there (FVoxelRelief3D::CaveDepthVoxels), as the chunk takes it
	float CaveDepth = 0.0f;
	bool bUnderwater = false;
	const FSphericalPlanetParams* PlanetParams = nullptr;
	FVector Direction = FVector::UpVector;
	const bool bPlanet = WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet;
	// The water over the voxel's column: a level is world Z on a heightmap world, the distance from the centre on a planet.
	const FColumnWater Over = WaterOver(Water, WorldPos);
	if (!bPlanet)
	{
		const float GeneratedHeight = static_cast<float>(Surface->Position.Z);
		const float VoxelZ = static_cast<float>(WorldPos.Z);
		const float SignedDistance = FInfinitePlaneWorldMode::CalculateSignedDistance(VoxelZ, GeneratedHeight);
		const float DensityReach = VOXELGEN_DENSITY_REACH_VOXELS * VoxelSize;
		DepthBelowSurface = (GeneratedHeight - VoxelZ) / VoxelSize;
		CaveDepth = DepthBelowSurface;
		bUnderwater = Over.bWater && GeneratedHeight < Over.Level;

		// The generated heights one voxel away in X and Y (-X, +X, -Y, +Y; the columns a chunk reads, with the same
		// conditioning), sampled once, on the first read: the steep-face density's slope divisor and the relief's height
		// gradient and slope weight read them.
		float NeighbourHeights[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
		bool bNeighbourHeights = false;
		auto GetNeighbourHeights = [&]() -> const float*
		{
			if (!bNeighbourHeights)
			{
				auto NeighbourHeight = [&](double OffsetX, double OffsetY)
				{
					return static_cast<float>(GetGeneratedSurface(WorldMode, WorldPos + FVector(OffsetX, OffsetY, 0.0), NoiseParams, Conditioning).Position.Z);
				};
				NeighbourHeights[0] = NeighbourHeight(-VoxelSize, 0.0);
				NeighbourHeights[1] = NeighbourHeight(VoxelSize, 0.0);
				NeighbourHeights[2] = NeighbourHeight(0.0, -VoxelSize);
				NeighbourHeights[3] = NeighbourHeight(0.0, VoxelSize);
				bNeighbourHeights = true;
			}
			return NeighbourHeights;
		};
		// The height's gradient, the chunk's unclamped central difference
		auto HeightGradient = [&]()
		{
			const float* H = GetNeighbourHeights();
			return FVector2f((H[1] - H[0]) / (2.0f * VoxelSize), (H[3] - H[2]) / (2.0f * VoxelSize));
		};

		// The 3D relief: the column's amplitude is the bound (the setting's amplitude, the region mask, the keep weight)
		// times the sea term and the slope weight, as FVoxelColumnHeights makes it. A world without the relief, or a column
		// whose bound is 0, takes none of what follows. Nor does a voxel outside the band of the setting's own amplitude (the
		// most any column has) that no cave can carve (over the height, or with caves off): nothing reads the amplitude there.
		const FVoxelRelief3DParams* Relief = WorldMode.GetRelief3D();
		float AmplitudeBound = 0.0f;
		if (Relief && (FVoxelRelief3D::InBand(*Relief, GeneratedHeight, VoxelZ, Relief->Amplitude) || (Caves && DepthBelowSurface > 0.0f)))
		{
			AmplitudeBound = FVoxelRelief3D::AmplitudeBoundAt(WorldMode, WorldPos.X, WorldPos.Y, Conditioning, Water);
			if (AmplitudeBound > 0.0f)
			{
				// The sea term reads the world's sea, as the chunk reads the request's water level
				const FVoxelSeaSurface& Sea = Water.GetSea();
				AmplitudeBound *= FVoxelRelief3D::SeaKeep(*Relief, GeneratedHeight, Sea.bEnabled && !Sea.bRadial, static_cast<float>(Sea.PlaneZ));
			}
		}
		// The slope weight is taken once, when first read: it needs the four neighbour heights
		float ColumnAmplitude = -1.0f;
		auto GetColumnAmplitude = [&]()
		{
			if (ColumnAmplitude < 0.0f)
			{
				ColumnAmplitude = AmplitudeBound > 0.0f && Relief->bSlopeWeight
					? AmplitudeBound * FVoxelRelief3D::SlopeWeight(*Relief, HeightGradient().Size())
					: AmplitudeBound;
			}
			return ColumnAmplitude;
		};

		// The band's test with the bound first: the band only narrows as the amplitude falls, so a voxel outside the bound's
		// band takes no neighbour height for the slope weight
		const bool bInBand = AmplitudeBound > 0.0f
			&& FVoxelRelief3D::InBand(*Relief, GeneratedHeight, VoxelZ, AmplitudeBound)
			&& FVoxelRelief3D::InBand(*Relief, GeneratedHeight, VoxelZ, GetColumnAmplitude());
		if (bInBand)
		{
			// The relief's field at the voxel, as the chunk takes it. Within the density's reach, over its gradient's length:
			// the noise's gradient by central differences of the six neighbours one voxel away, the height's from the four
			// neighbour heights. Beyond it the density is saturated either way, so no neighbour is sampled.
			const float Amplitude = GetColumnAmplitude();
			auto NoiseAt = [&](float OffsetX, float OffsetY, float OffsetZ)
			{
				return FVoxelRelief3D::Noise(*Relief, WorldPos, FVector3f(OffsetX, OffsetY, OffsetZ));
			};
			const float Field = FVoxelRelief3D::Field(*Relief, GeneratedHeight, VoxelZ, Amplitude, NoiseAt(0.0f, 0.0f, 0.0f));
			if (FMath::Abs(Field) < DensityReach)
			{
				const float Step = 2.0f * VoxelSize;
				const FVector3f NoiseGradient(
					(NoiseAt(VoxelSize, 0.0f, 0.0f) - NoiseAt(-VoxelSize, 0.0f, 0.0f)) / Step,
					(NoiseAt(0.0f, VoxelSize, 0.0f) - NoiseAt(0.0f, -VoxelSize, 0.0f)) / Step,
					(NoiseAt(0.0f, 0.0f, VoxelSize) - NoiseAt(0.0f, 0.0f, -VoxelSize)) / Step);
				const FVector3f Gradient = FVoxelRelief3D::FieldGradient(*Relief, GeneratedHeight, VoxelZ, Amplitude, HeightGradient(), NoiseGradient);
				Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(Field / FVoxelRelief3D::GradientDivisor(Gradient), VoxelSize);
			}
			else
			{
				Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(Field, VoxelSize);
			}
		}
		else
		{
			float DensityDistance = SignedDistance;
			// The steep-face density: within the reach of the surface the distance goes over the column's slope divisor, from
			// the generated heights one voxel away in X and Y, as the chunk does. Past the reach the density is saturated
			// whatever the divisor, so those voxels take no extra sample.
			if (WorldMode.UsesSlopeCorrectedDensity() && FMath::Abs(SignedDistance) < DensityReach)
			{
				const float* H = GetNeighbourHeights();
				DensityDistance = SignedDistance / FVoxelTerrainShape::SlopeDivisor(H[0], H[1], H[2], H[3], VoxelSize);
			}
			Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(DensityDistance, VoxelSize);
		}

		// A cave in a column with the relief reads the depth under the lowest ground the relief can make there, in the band
		// and under it (no noise). The cave depth, and the slope weight it asks for, are worked out only where a cave can
		// carve (caves on, the voxel solid); the bound above (the mask sample and KeepAt) already ran for any voxel under
		// the height with caves on.
		if (Caves && Density >= VOXEL_SURFACE_THRESHOLD && AmplitudeBound > 0.0f)
		{
			const float Amplitude = GetColumnAmplitude();
			if (Amplitude > 0.0f)
			{
				CaveDepth = FVoxelRelief3D::CaveDepthVoxels(*Relief, DepthBelowSurface, Amplitude, VoxelSize);
			}
		}
	}
	else
	{
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
		const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
		const float Altitude = Surface->Altitude;
		Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Params.PlanetCenter);
		const double Distance = FSphericalPlanetWorldMode::CalculateRadialDistance(WorldPos, Params.PlanetCenter);
		const float SignedDistance = FSphericalPlanetWorldMode::ShellSignedDistance(Distance, Params.PlanetRadius + Altitude, Params);
		Density = FInfinitePlaneWorldMode::SignedDistanceToDensity(SignedDistance, VoxelSize);
		DepthBelowSurface = static_cast<float>((static_cast<double>(Altitude) - (Distance - Params.PlanetRadius)) / VoxelSize);
		CaveDepth = DepthBelowSurface;
		bUnderwater = Over.bWater && static_cast<double>(Altitude) < Over.Level - Params.PlanetRadius;
		PlanetParams = &Params;
	}

	// The cave carve where the voxel is solid and its cave depth is under the ground, as generation applies it. Without a
	// biome hint the biome costs two climate fields on a planet, so the depth is checked against the layers' windows first (G72).
	if (Caves && Density >= VOXEL_SURFACE_THRESHOLD && CaveDepth > 0.0f
		&& (BiomeHint >= 0 || Caves->AnyLayerReachesDepth(CaveDepth)))
	{
		uint8 BiomeID = BiomeHint >= 0 ? static_cast<uint8>(BiomeHint) : 0;
		if (BiomeHint < 0 && bPlanet && Caves->BiomeOverrides.Num() > 0 && bEnableBiomes)
		{
			const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
			const FVoxelBiomeSnapshot& Snapshot = Planet.GetBiomeSnapshot();
			const FVoxelNoiseParams TemperatureParams = FVoxelNoise::MakeFieldParams(NoiseParams.Seed + Snapshot.TemperatureSeedOffset,
				Snapshot.TemperatureNoiseFrequency);
			const FVoxelNoiseParams MoistureParams = FVoxelNoise::MakeFieldParams(NoiseParams.Seed + Snapshot.MoistureSeedOffset,
				Snapshot.MoistureNoiseFrequency);
			float Temperature = 0.0f;
			float Moisture = 0.0f;
			FSphericalPlanetWorldMode::SampleClimate(Direction, PlanetParams->PlanetRadius, TemperatureParams, MoistureParams, Temperature, Moisture);
			if (Snapshot.bIsValid)
			{
				Temperature = Snapshot.ShapeTemperature(Temperature, Surface->Altitude, static_cast<float>(Direction.Z), true);
				Moisture = Snapshot.ShapeMoisture(Moisture);
			}
			BiomeID = Snapshot.bIsValid
				? Snapshot.GetBiomeBlend(Temperature, Moisture, Continentalness).GetDominantBiome()
				: FVoxelBiomeRegistry::GetBiomeBlend(Temperature, Moisture, 0.15f).GetDominantBiome();
		}
		// The lines over the column keep caves under their minimum depth, as generation does; so does a lake over its
		// footprint (the chunk's water columns carry the same depth to the generators).
		float MinDepthUnderLines = Over.MinCaveDepth;
		if (HasLines(Conditioning))
		{
			MinDepthUnderLines = FMath::Max(MinDepthUnderLines, bPlanet
				? Conditioning->GetMinCaveDepthOnSphere(Direction, PlanetParams->PlanetRadius)
				: Conditioning->GetMinCaveDepthAt(WorldPos.X, WorldPos.Y));
		}
		const float Carve = FVoxelCPUNoiseGenerator::CalculateCaveDensity(WorldPos, CaveDepth, BiomeID, Caves, NoiseParams.Seed,
			bUnderwater, PlanetParams, MinDepthUnderLines);
		if (Carve > 0.0f)
		{
			Density = static_cast<uint8>(FMath::Clamp(FMath::Max(0.0f, static_cast<float>(Density) - Carve * 255.0f), 0.0f, 255.0f));
		}
	}
	return FVoxelData(0, Density);
}

float FVoxelSurfaceQuery::GetSurfaceHeight(
	const IVoxelWorldMode& WorldMode,
	float WorldX, float WorldY,
	const FVoxelNoiseParams& NoiseParams)
{
	return NaturalHeight(WorldMode, WorldX, WorldY, NoiseParams);
}

float FVoxelSurfaceQuery::ComputeSlopeDegrees(
	const IVoxelWorldMode& WorldMode,
	float WorldX, float WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams)
{
	// Sample terrain height at 4 neighboring positions to compute gradient
	const float Step = VoxelSize;

	const float HX0 = NaturalHeight(WorldMode, WorldX - Step, WorldY, NoiseParams);
	const float HX1 = NaturalHeight(WorldMode, WorldX + Step, WorldY, NoiseParams);
	const float HY0 = NaturalHeight(WorldMode, WorldX, WorldY - Step, NoiseParams);
	const float HY1 = NaturalHeight(WorldMode, WorldX, WorldY + Step, NoiseParams);

	// Central difference gradient
	const float DX = (HX1 - HX0) / (2.0f * Step);
	const float DY = (HY1 - HY0) / (2.0f * Step);

	// Slope angle from gradient magnitude
	const float GradientMag = FMath::Sqrt(DX * DX + DY * DY);
	return FMath::RadiansToDegrees(FMath::Atan(GradientMag));
}

FVector FVoxelSurfaceQuery::ComputeSurfaceNormal(
	const IVoxelWorldMode& WorldMode,
	float WorldX, float WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams)
{
	const float Step = VoxelSize;

	const float HX0 = NaturalHeight(WorldMode, WorldX - Step, WorldY, NoiseParams);
	const float HX1 = NaturalHeight(WorldMode, WorldX + Step, WorldY, NoiseParams);
	const float HY0 = NaturalHeight(WorldMode, WorldX, WorldY - Step, NoiseParams);
	const float HY1 = NaturalHeight(WorldMode, WorldX, WorldY + Step, NoiseParams);

	const float DX = (HX1 - HX0) / (2.0f * Step);
	const float DY = (HY1 - HY0) / (2.0f * Step);

	// For a height field z = h(x,y), the surface normal is (-dh/dx, -dh/dy, 1) normalized.
	return FVector(-DX, -DY, 1.0f).GetSafeNormal();
}

void FVoxelSurfaceQuery::QuerySurfaceConditions(
	float WorldX, float WorldY, float TerrainHeight, float VoxelSize,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	int32 WorldSeed,
	bool bEnableWaterLevel, float WaterLevel,
	uint8& OutSurfaceMaterial, uint8& OutBiomeID,
	const FVoxelConditioning* Conditioning)
{
	OutSurfaceMaterial = 0;
	OutBiomeID = 0;

	if (!BiomeSnapshot.bIsValid)
	{
		// No biome pipeline: a conditioning line's band is still the surface's material, as the generators' other
		// pipelines write it.
		if (HasLines(Conditioning))
		{
			Conditioning->GetBandAt(WorldX, WorldY, OutSurfaceMaterial);
		}
		return;
	}

	// The climate fields as the CPU generator samples them (the shared sampler)
	float Temperature = 0.0f, Moisture = 0.0f, Continentalness = 0.0f;
	SampleHeightmapClimate(WorldX, WorldY, TerrainHeight, WorldSeed, BiomeSnapshot, Temperature, Moisture, Continentalness);

	// Select biome (now with continentalness for proper tiered gating)
	FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness);
	OutBiomeID = Blend.GetDominantBiome();

	// Get surface material (depth = 0 for surface), blend zones dithered at the surface's voxel (G39)
	const FVoxelBlendDitherKey Dither(FVoxelBiomeBlendDither::KeyAt(FVector(WorldX, WorldY, TerrainHeight), VoxelSize), WorldSeed);
	const bool bIsUnderwater = bEnableWaterLevel && TerrainHeight < WaterLevel;
	if (bIsUnderwater)
	{
		OutSurfaceMaterial = BiomeSnapshot.GetBlendedMaterialWithWater(Blend, 0.0f, TerrainHeight, WaterLevel, Dither);
	}
	else
	{
		OutSurfaceMaterial = BiomeSnapshot.GetBlendedMaterial(Blend, 0.0f, Dither);
	}

	// Apply height material rules (snow on peaks, etc.)
	OutSurfaceMaterial = BiomeSnapshot.ApplyHeightMaterialRules(OutSurfaceMaterial, TerrainHeight, 0.0f);

	// A conditioning line's band, after the height rules, as generation writes it.
	if (HasLines(Conditioning))
	{
		Conditioning->GetBandAt(WorldX, WorldY, OutSurfaceMaterial);
	}
}

FVoxelSurfaceSample FVoxelSurfaceQuery::SampleSurface(
	const IVoxelWorldMode& WorldMode,
	float WorldX, float WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	int32 WorldSeed,
	bool bEnableWaterLevel, float WaterLevel,
	const FVoxelConditioning* Conditioning)
{
	FVoxelSurfaceSample Sample;

	// The generated height: the natural height with the conditioning zones layered on as the generator does (G23).
	const bool bConditioned = Conditioning && !Conditioning->IsEmpty();
	auto Height = [&](float X, float Y)
	{
		const float Natural = NaturalHeight(WorldMode, X, Y, NoiseParams);
		return bConditioned ? Conditioning->ApplyToHeight(X, Y, Natural) : Natural;
	};

	// Center height + 4-neighbor heights (compute gradient once, derive slope and normal).
	const float Step = VoxelSize;
	const float CentreHeight = Height(WorldX, WorldY);

	const float HX0 = Height(WorldX - Step, WorldY);
	const float HX1 = Height(WorldX + Step, WorldY);
	const float HY0 = Height(WorldX, WorldY - Step);
	const float HY1 = Height(WorldX, WorldY + Step);

	const float DX = (HX1 - HX0) / (2.0f * Step);
	const float DY = (HY1 - HY0) / (2.0f * Step);

	const float GradientMag = FMath::Sqrt(DX * DX + DY * DY);
	Sample.SlopeDegrees = FMath::RadiansToDegrees(FMath::Atan(GradientMag));
	Sample.Normal = FVector(-DX, -DY, 1.0f).GetSafeNormal();

	QuerySurfaceConditions(
		WorldX, WorldY, CentreHeight, VoxelSize,
		BiomeSnapshot, WorldSeed, bEnableWaterLevel, WaterLevel,
		Sample.MaterialID, Sample.BiomeID, Conditioning);

	Sample.Position = FVector(WorldX, WorldY, CentreHeight);
	Sample.Altitude = WorldMode.GetAltitude(Sample.Position);
	return Sample;
}

void FVoxelSurfaceQuery::QueryPlanetSurfaceConditions(
	const FSphericalPlanetWorldMode& Planet,
	const FVector& Position,
	float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	uint8& OutSurfaceMaterial, uint8& OutBiomeID,
	const FVoxelConditioning* Conditioning)
{
	OutSurfaceMaterial = 0;
	OutBiomeID = 0;
	// Without a biome pipeline the one thing to name is a conditioning line's band (QueryPlanetSurfaceConditionsAt).
	if (!BiomeSnapshot.bIsValid && !HasLines(Conditioning))
	{
		return;
	}

	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(Position, Params.PlanetCenter);

	// GenerateChunkSphericalPlanet's order and arithmetic: the radial height (its continentalness reused for the blend),
	// the depth in voxels and the altitude, climate at the datum-sphere point, the blend, the material (the sea's
	// variant when water is on), height rules by the altitude. At a surface point the depth is 0.
	float Continentalness = 0.0f;
	float TerrainAltitude = FSphericalPlanetWorldMode::SampleRadialDisplacement(
		Direction, Params.PlanetRadius, Planet.GetTerrainParams(), NoiseParams, BiomeSnapshot.bIsValid ? &BiomeSnapshot : &Planet.GetBiomeSnapshot(), &Continentalness);
	// The valleys, as the generator carves them before the conditioning (the valleys plan's V5)
	TerrainAltitude = Planet.ApplyValleys(Direction, TerrainAltitude);
	if (Conditioning && !Conditioning->IsEmpty())
	{
		// The conditioned terrain (SP-B10), as the generator blends it.
		TerrainAltitude = Conditioning->ApplyToAltitude(Direction, Params.PlanetRadius, TerrainAltitude);
	}
	// Altitudes, formed in double (WM-BP4), as the generator compares them.
	const double VoxelAltitude = FSphericalPlanetWorldMode::CalculateRadialDistance(Position, Params.PlanetCenter) - Params.PlanetRadius;
	QueryPlanetSurfaceConditionsAt(Planet, Direction, TerrainAltitude, Continentalness, VoxelAltitude, VoxelSize, NoiseParams,
		BiomeSnapshot, Water, OutSurfaceMaterial, OutBiomeID, Conditioning);
}

void FVoxelSurfaceQuery::QueryPlanetSurfaceConditionsAt(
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
	const FVoxelConditioning* Conditioning)
{
	OutSurfaceMaterial = 0;
	OutBiomeID = 0;
	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	const float DepthBelowSurface = static_cast<float>((static_cast<double>(TerrainAltitude) - VoxelAltitude) / FMath::Max(VoxelSize, KINDA_SMALL_NUMBER));
	if (!BiomeSnapshot.bIsValid)
	{
		// No biome pipeline: a conditioning line's band is still the material to its depth, as the generators' other
		// pipelines write it.
		uint8 OnlyBand = 0;
		float OnlyBandDepth = 0.0f;
		if (HasLines(Conditioning) && Conditioning->GetBandOnSphere(Direction, Params.PlanetRadius, OnlyBand, &OnlyBandDepth) && DepthBelowSurface < OnlyBandDepth)
		{
			OutSurfaceMaterial = OnlyBand;
		}
		return;
	}
	const float Altitude = static_cast<float>(VoxelAltitude);

	// Climate as generation samples it: the planet noise at the direction's point on the datum sphere (WM-BP5)
	float Temperature = 0.0f, Moisture = 0.0f;
	SamplePlanetClimate(Direction, Params.PlanetRadius, TerrainAltitude, NoiseParams.Seed, BiomeSnapshot, Temperature, Moisture);

	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness);
	OutBiomeID = Blend.GetDominantBiome();
	// Blend zones dithered at the voxel's key (G39): its position along the direction, in double
	const FVoxelBlendDitherKey Dither(FVoxelBiomeBlendDither::KeyAt(
		Params.PlanetCenter + Direction * (Params.PlanetRadius + VoxelAltitude), VoxelSize), NoiseParams.Seed);
	// The water over the terrain along the direction: its level less the datum radius is the altitude generation compares.
	const FColumnWater Over = WaterOver(Water, Params.PlanetCenter + Direction * (Params.PlanetRadius + static_cast<double>(TerrainAltitude)));
	OutSurfaceMaterial = (Over.bWater && Water.IsRadial())
		? BiomeSnapshot.GetBlendedMaterialWithWater(Blend, DepthBelowSurface, TerrainAltitude, static_cast<float>(Over.Level - Params.PlanetRadius), Dither)
		: BiomeSnapshot.GetBlendedMaterial(Blend, DepthBelowSurface, Dither);
	OutSurfaceMaterial = BiomeSnapshot.ApplyHeightMaterialRules(OutSurfaceMaterial, Altitude, DepthBelowSurface);

	// A conditioning line's band to its depth under the terrain, after the height rules, as generation writes it.
	if (HasLines(Conditioning))
	{
		uint8 Band = 0;
		float BandDepth = 0.0f;
		if (Conditioning->GetBandOnSphere(Direction, Params.PlanetRadius, Band, &BandDepth) && DepthBelowSurface < BandDepth)
		{
			OutSurfaceMaterial = Band;
		}
	}
}

FVoxelSurfaceMaterialMix FVoxelSurfaceQuery::QueryPlanetSurfaceMaterialMixAt(
	const FSphericalPlanetWorldMode& Planet,
	const FVector& Direction,
	float TerrainAltitude,
	float Continentalness,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	const FVoxelConditioning* Conditioning)
{
	FVoxelSurfaceMaterialMix Mix;
	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	if (!BiomeSnapshot.bIsValid)
	{
		uint8 OnlyBand = 0;
		if (HasLines(Conditioning) && Conditioning->GetBandOnSphere(Direction, Params.PlanetRadius, OnlyBand))
		{
			SetBandMix(Mix, OnlyBand);
		}
		return Mix;
	}

	// Climate and the blend as QueryPlanetSurfaceConditionsAt has them
	float Temperature = 0.0f, Moisture = 0.0f;
	SamplePlanetClimate(Direction, Params.PlanetRadius, TerrainAltitude, NoiseParams.Seed, BiomeSnapshot, Temperature, Moisture);
	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness);
	Mix.BiomeID = Blend.GetDominantBiome();

	// On a conditioning line's band the surface is the band's material alone (the biome stays the column's).
	uint8 Band = 0;
	if (HasLines(Conditioning) && Conditioning->GetBandOnSphere(Direction, Params.PlanetRadius, Band))
	{
		SetBandMix(Mix, Band);
		return Mix;
	}

	// The blend's surface materials and shares, height rules applied to each, merged per material.
	uint8 Materials[MAX_BIOME_BLEND];
	float Shares[MAX_BIOME_BLEND];
	const FColumnWater Over = WaterOver(Water, Params.PlanetCenter + Direction * (Params.PlanetRadius + static_cast<double>(TerrainAltitude)));
	const bool bWater = Over.bWater && Water.IsRadial();
	const int32 Num = BiomeSnapshot.GetBlendedMaterialShares(Blend, 0.0f, bWater, TerrainAltitude,
		static_cast<float>(Over.Level - Params.PlanetRadius), Materials, Shares);
	uint8 Merged[MAX_BIOME_BLEND];
	float MergedShares[MAX_BIOME_BLEND];
	int32 MergedNum = 0;
	for (int32 i = 0; i < Num; ++i)
	{
		const uint8 Material = BiomeSnapshot.ApplyHeightMaterialRules(Materials[i], TerrainAltitude, 0.0f);
		int32 Slot = 0;
		while (Slot < MergedNum && Merged[Slot] != Material)
		{
			++Slot;
		}
		if (Slot == MergedNum)
		{
			Merged[MergedNum] = Material;
			MergedShares[MergedNum] = 0.0f;
			++MergedNum;
		}
		MergedShares[Slot] += Shares[i];
	}
	// The two largest.
	int32 First = 0;
	for (int32 i = 1; i < MergedNum; ++i)
	{
		First = MergedShares[i] > MergedShares[First] ? i : First;
	}
	int32 Second = -1;
	for (int32 i = 0; i < MergedNum; ++i)
	{
		if (i != First && (Second < 0 || MergedShares[i] > MergedShares[Second]))
		{
			Second = i;
		}
	}
	Mix.Materials[0] = Merged[First];
	Mix.Materials[1] = Second >= 0 ? Merged[Second] : Merged[First];
	const float Pair = MergedShares[First] + (Second >= 0 ? MergedShares[Second] : 0.0f);
	Mix.Weight = (Second >= 0 && Pair > 0.0f) ? MergedShares[Second] / Pair : 0.0f;
	return Mix;
}

FVoxelSurfaceMaterialMix FVoxelSurfaceQuery::QuerySurfaceMaterialMix(
	float WorldX, float WorldY, float TerrainHeight,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	int32 WorldSeed,
	bool bEnableWaterLevel, float WaterLevel,
	const FVoxelConditioning* Conditioning)
{
	FVoxelSurfaceMaterialMix Mix;
	if (!BiomeSnapshot.bIsValid)
	{
		uint8 OnlyBand = 0;
		if (HasLines(Conditioning) && Conditioning->GetBandAt(WorldX, WorldY, OnlyBand))
		{
			SetBandMix(Mix, OnlyBand);
		}
		return Mix;
	}

	// The climate and the blend as QuerySurfaceConditions samples them (the same noise parameters).
	auto ClimateParams = [WorldSeed](int32 SeedOffset, float Frequency)
	{
		FVoxelNoiseParams Params;
		Params.NoiseType = EVoxelNoiseType::Simplex;
		Params.Octaves = 2;
		Params.Persistence = 0.5f;
		Params.Lacunarity = 2.0f;
		Params.Seed = WorldSeed + SeedOffset;
		Params.Frequency = Frequency;
		return Params;
	};
	const FVector BiomeSamplePos(WorldX, WorldY, 0.0f);
	const float Temperature = BiomeSnapshot.ShapeTemperature(
		FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, ClimateParams(BiomeSnapshot.TemperatureSeedOffset, BiomeSnapshot.TemperatureNoiseFrequency)),
		TerrainHeight, 0.0f, false);
	const float Moisture = BiomeSnapshot.ShapeMoisture(
		FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, ClimateParams(BiomeSnapshot.MoistureSeedOffset, BiomeSnapshot.MoistureNoiseFrequency)));
	const float Continentalness = BiomeSnapshot.bEnableContinentalness
		? BiomeSnapshot.ShapeContinentalness(
			FVoxelCPUNoiseGenerator::FBM3D(BiomeSamplePos, ClimateParams(BiomeSnapshot.ContinentalnessSeedOffset, BiomeSnapshot.ContinentalnessNoiseFrequency)))
		: 0.0f;
	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness);
	Mix.BiomeID = Blend.GetDominantBiome();

	// On a conditioning line's band the surface is the band's material alone (the biome stays the column's).
	uint8 Band = 0;
	if (HasLines(Conditioning) && Conditioning->GetBandAt(WorldX, WorldY, Band))
	{
		SetBandMix(Mix, Band);
		return Mix;
	}

	// The blend's surface materials and shares, height rules applied to each, merged per material (as the planet's mix).
	uint8 Materials[MAX_BIOME_BLEND];
	float Shares[MAX_BIOME_BLEND];
	const int32 Num = BiomeSnapshot.GetBlendedMaterialShares(Blend, 0.0f, bEnableWaterLevel, TerrainHeight, WaterLevel, Materials, Shares);
	uint8 Merged[MAX_BIOME_BLEND];
	float MergedShares[MAX_BIOME_BLEND];
	int32 MergedNum = 0;
	for (int32 i = 0; i < Num; ++i)
	{
		const uint8 Material = BiomeSnapshot.ApplyHeightMaterialRules(Materials[i], TerrainHeight, 0.0f);
		int32 Slot = 0;
		while (Slot < MergedNum && Merged[Slot] != Material)
		{
			++Slot;
		}
		if (Slot == MergedNum)
		{
			Merged[MergedNum] = Material;
			MergedShares[MergedNum] = 0.0f;
			++MergedNum;
		}
		MergedShares[Slot] += Shares[i];
	}
	int32 First = 0;
	for (int32 i = 1; i < MergedNum; ++i)
	{
		First = MergedShares[i] > MergedShares[First] ? i : First;
	}
	int32 Second = -1;
	for (int32 i = 0; i < MergedNum; ++i)
	{
		if (i != First && (Second < 0 || MergedShares[i] > MergedShares[Second]))
		{
			Second = i;
		}
	}
	if (MergedNum == 0)
	{
		return Mix;
	}
	Mix.Materials[0] = Merged[First];
	Mix.Materials[1] = Second >= 0 ? Merged[Second] : Merged[First];
	const float Pair = MergedShares[First] + (Second >= 0 ? MergedShares[Second] : 0.0f);
	Mix.Weight = (Second >= 0 && Pair > 0.0f) ? MergedShares[Second] / Pair : 0.0f;
	return Mix;
}

FVoxelSurfaceSample FVoxelSurfaceQuery::SampleSurfacePoint(
	const IVoxelWorldMode& WorldMode,
	const FVector& WorldPos, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	const FVoxelConditioning* Conditioning)
{
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// Heightmap modes: the (X, Y) sample with the zones there, and the water over that column (a level is a world Z).
		const FColumnWater Over = WaterOver(Water, WorldPos);
		return SampleSurface(WorldMode, static_cast<float>(WorldPos.X), static_cast<float>(WorldPos.Y), VoxelSize, NoiseParams,
			BiomeSnapshot, NoiseParams.Seed, Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level), Conditioning);
	}

	const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
	const FVoxelTerrainSurfacePoint Surface = (Conditioning && !Conditioning->IsEmpty())
		? Planet.GetConditionedSurfacePoint(WorldPos, NoiseParams, *Conditioning)
		: Planet.GetSurfacePoint(WorldPos, NoiseParams);
	FVoxelSurfaceSample Sample;
	Sample.Position = Surface.Position;
	Sample.Normal = Surface.Normal;
	Sample.Up = Planet.GetUpVector(Surface.Position);
	Sample.Altitude = Surface.Altitude;
	Sample.SlopeDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector::DotProduct(Sample.Normal, Sample.Up), -1.0, 1.0)));
	QueryPlanetSurfaceConditions(Planet, Surface.Position, VoxelSize, NoiseParams, BiomeSnapshot, Water, Sample.MaterialID, Sample.BiomeID, Conditioning);
	return Sample;
}

bool FVoxelSurfaceQuery::ExtractSurfaceFromColumn(
	const TArray<FVoxelData>& ColumnLowToHigh,
	float BaseZ, float VoxelSize,
	float& OutHeight, uint8& OutMaterialID, uint8& OutBiomeID)
{
	const int32 Num = ColumnLowToHigh.Num();
	if (Num < 2)
	{
		return false;
	}

	// Scan top-down for the highest solid voxel that has air directly above it (= the top surface).
	for (int32 i = Num - 2; i >= 0; --i)
	{
		const FVoxelData& Cur = ColumnLowToHigh[i];
		const FVoxelData& Above = ColumnLowToHigh[i + 1];
		if (Cur.IsSolid() && Above.IsAir())
		{
			// Density crosses the surface threshold between voxel i (>=threshold) and i+1 (<threshold).
			const float D0 = static_cast<float>(Cur.Density);
			const float D1 = static_cast<float>(Above.Density);
			const float Denom = D1 - D0;
			float T = 0.5f;
			if (FMath::Abs(Denom) > KINDA_SMALL_NUMBER)
			{
				T = FMath::Clamp((static_cast<float>(VOXEL_SURFACE_THRESHOLD) - D0) / Denom, 0.0f, 1.0f);
			}

			OutHeight = BaseZ + (static_cast<float>(i) + T) * VoxelSize;
			OutMaterialID = Cur.MaterialID;
			OutBiomeID = Cur.BiomeID;
			return true;
		}
	}

	return false;
}
