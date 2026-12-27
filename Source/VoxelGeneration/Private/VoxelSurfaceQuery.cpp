// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelSurfaceQuery.h"
#include "VoxelDeepRock.h"
#include "IVoxelWorldMode.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelWaterLevels.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelNoise.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelBiomeRegistry.h"
#include "VoxelBiomeBlendDither.h"
#include "VoxelTerrainShape.h"
#include "VoxelRelief3D.h"
#include "VoxelBlockSurface.h"
#include "VoxelValleyNetwork.h"
#include "VoxelGeneration.h"
#include "Misc/ScopeLock.h"
#include "VoxelGenerationShared.ush"

namespace
{
	/**
	 * The depth, in voxels, a ravine's wall adds at a heightmap surface to the depth its material layer is chosen by
	 * (D240): the network's GetRavineMaterialShiftAt from the natural height it carves (its ground's) and the generated
	 * height there, over the voxel size, as the chunk's columns add it. 0 on a world without ravines, and 0 at once where
	 * no ravine piece reaches the column (FVoxelValleyNetwork::RavineReachesAt, asked when the network checks the reach; G380).
	 * @param WorldMode A heightmap world mode
	 * @param WorldX, WorldY The column
	 * @param SurfaceHeight The column's generated height (the conditioning applied)
	 * @param VoxelSize The voxel size
	 * @return The depth to add, in voxels: 0 off a ravine, on its floor and on a world without ravines
	 */
	float RavineLayerShiftVoxels(const IVoxelWorldMode& WorldMode, float WorldX, float WorldY, float SurfaceHeight, float VoxelSize)
	{
		const TSharedPtr<const FVoxelValleyNetwork> Ravines = FVoxelSurfaceQuery::GetRavineNetwork(WorldMode);
		return Ravines.IsValid() ? FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Ravines, WorldX, WorldY, SurfaceHeight, VoxelSize) : 0.0f;
	}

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

	/** A heightmap column's generated height, from a memo of heights where the caller keeps one */
	FORCEINLINE float GeneratedHeight(const IVoxelWorldMode& WorldMode, const FVector& ColumnPos, const FVoxelNoiseParams& NoiseParams,
		const FVoxelConditioning* Conditioning, FVoxelColumnHeightMemo* Memo)
	{
		const auto Sample = [&]()
		{
			return static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(WorldMode, ColumnPos, NoiseParams, Conditioning).Position.Z);
		};
		return Memo ? Memo->Get(ColumnPos.X, ColumnPos.Y, Sample) : Sample();
	}

	/**
	 * The generated heights one voxel away in X and Y from a heightmap column (-X, +X, -Y, +Y: the columns a chunk reads,
	 * with the same conditioning), for the steep-face density's slope divisor and the relief's height gradient.
	 */
	void NeighbourGeneratedHeights(const IVoxelWorldMode& WorldMode, const FVector& ColumnPos, float VoxelSize,
		const FVoxelNoiseParams& NoiseParams, const FVoxelConditioning* Conditioning, float OutHeights[4], FVoxelColumnHeightMemo* Memo = nullptr)
	{
		auto NeighbourHeight = [&](double OffsetX, double OffsetY)
		{
			return GeneratedHeight(WorldMode, ColumnPos + FVector(OffsetX, OffsetY, 0.0), NoiseParams, Conditioning, Memo);
		};
		OutHeights[0] = NeighbourHeight(-VoxelSize, 0.0);
		OutHeights[1] = NeighbourHeight(VoxelSize, 0.0);
		OutHeights[2] = NeighbourHeight(0.0, -VoxelSize);
		OutHeights[3] = NeighbourHeight(0.0, VoxelSize);
	}

	/** The height's gradient from the four neighbour heights: the chunk's unclamped central difference */
	FORCEINLINE FVector2f HeightGradientOf(const float Heights[4], float VoxelSize)
	{
		return FVector2f((Heights[1] - Heights[0]) / (2.0f * VoxelSize), (Heights[3] - Heights[2]) / (2.0f * VoxelSize));
	}

	/**
	 * The first factors of a column's relief amplitude: FVoxelRelief3D::AmplitudeBoundAt (the setting's amplitude, the
	 * region mask, the keep weight) times the sea term, which reads the world's sea as the chunk reads the request's
	 * water level. The slope weight is ReliefSlopeWeighted's.
	 */
	float ReliefSeaKeptBound(const IVoxelWorldMode& WorldMode, const FVoxelRelief3DParams& Relief, double WorldX, double WorldY,
		float Height, const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water)
	{
		float Bound = FVoxelRelief3D::AmplitudeBoundAt(WorldMode, WorldX, WorldY, Conditioning, Water);
		if (Bound > 0.0f)
		{
			const FVoxelSeaSurface& Sea = Water.GetSea();
			Bound *= FVoxelRelief3D::SeaKeep(Relief, Height, Sea.bEnabled && !Sea.bRadial, static_cast<float>(Sea.PlaneZ));
		}
		return Bound;
	}

	/**
	 * The column's amplitude from ReliefSeaKeptBound's value: times the slope weight of the height's gradient where the
	 * setting is on and the bound is over 0. The gradient is asked for only then, so a caller samples the neighbour
	 * heights lazily.
	 */
	template<typename FHeightGradientFn>
	FORCEINLINE float ReliefSlopeWeighted(const FVoxelRelief3DParams* Relief, float Bound, FHeightGradientFn&& HeightGradient)
	{
		return Bound > 0.0f && Relief && Relief->bSlopeWeight
			? Bound * FVoxelRelief3D::SlopeWeight(*Relief, HeightGradient().Size())
			: Bound;
	}

	/**
	 * The relief's noise gradient, per uu, by central differences one voxel either way of a point given as an origin plus
	 * an offset (FVoxelRelief3D::Noise's form): six noise samples.
	 */
	FVector3f ReliefNoiseGradient(const FVoxelRelief3DParams& Relief, const FVector& Origin, const FVector3f& Offset, float VoxelSize)
	{
		auto NoiseAt = [&](float OffsetX, float OffsetY, float OffsetZ)
		{
			return FVoxelRelief3D::Noise(Relief, Origin, Offset + FVector3f(OffsetX, OffsetY, OffsetZ));
		};
		const float Step = 2.0f * VoxelSize;
		return FVector3f(
			(NoiseAt(VoxelSize, 0.0f, 0.0f) - NoiseAt(-VoxelSize, 0.0f, 0.0f)) / Step,
			(NoiseAt(0.0f, VoxelSize, 0.0f) - NoiseAt(0.0f, -VoxelSize, 0.0f)) / Step,
			(NoiseAt(0.0f, 0.0f, VoxelSize) - NoiseAt(0.0f, 0.0f, -VoxelSize)) / Step);
	}

	/**
	 * The density a voxel in its column's band takes, as the chunk makes it: the relief's field at the voxel, within the
	 * density's reach over its gradient's length (the noise's gradient by ReliefNoiseGradient, the height's from the
	 * caller), beyond it alone, mapped by SignedDistanceToDensity. The height's gradient is asked for only within the reach.
	 * @param OutField Optional: the field at the voxel
	 */
	template<typename FHeightGradientFn>
	uint8 ReliefBandDensity(const FVoxelRelief3DParams& Relief, float Height, float VoxelZ, float Amplitude, const FVector& Origin,
		const FVector3f& Offset, float VoxelSize, FHeightGradientFn&& HeightGradient, float* OutField = nullptr)
	{
		const float Field = FVoxelRelief3D::Field(Relief, Height, VoxelZ, Amplitude, FVoxelRelief3D::Noise(Relief, Origin, Offset));
		if (OutField)
		{
			*OutField = Field;
		}
		if (FMath::Abs(Field) < VOXELGEN_DENSITY_REACH_VOXELS * VoxelSize)
		{
			const FVector3f NoiseGradient = ReliefNoiseGradient(Relief, Origin, Offset, VoxelSize);
			const FVector3f Gradient = FVoxelRelief3D::FieldGradient(Relief, Height, VoxelZ, Amplitude, HeightGradient(), NoiseGradient);
			return FInfinitePlaneWorldMode::SignedDistanceToDensity(Field / FVoxelRelief3D::GradientDivisor(Gradient), VoxelSize);
		}
		return FInfinitePlaneWorldMode::SignedDistanceToDensity(Field, VoxelSize);
	}

	/** The relief's field on a column at an offset from its height; Noise is the relief's about the column at the height */
	FORCEINLINE float ReliefColumnField(const FVoxelRelief3DParams& Relief, float Height, float Amplitude, const FVoxelRelief3D::FNoiseAbout& Noise, float Offset)
	{
		return FVoxelRelief3D::Field(Relief, Height, Height + Offset, Amplitude, Noise.At(FVector3f(0.0f, 0.0f, Offset)));
	}

	/** Where WalkReliefColumn stopped: the cell of the voxel grid the topmost crossing lies in, as offsets from the height */
	struct FReliefWalk
	{
		/** The grid Z in the air over the crossing and the field there */
		float AirOffset = 0.0f;
		float AirField = 0.0f;
		/** The first solid grid Z under it and the field there */
		float SolidOffset = 0.0f;
		float SolidField = 0.0f;
		/** The solid grid Z's index above the grid's origin: the voxel layer */
		int64 SolidIndex = 0;
		/** The walk's first grid Z is solid already: both ends of the bracket are that Z */
		bool bTopSolid = false;

		/**
		 * The zero within the bracket, by linear interpolation of its two fields (the air one under 0). The ratio is clamped
		 * to the bracket: a solid end solid by the density's rounding, or the lowest grid Z forced solid, can carry a field
		 * under 0, and the line through two fields under 0 crosses outside the bracket.
		 * @return The crossing's offset from the height
		 */
		float CrossingOffset() const
		{
			const float Span = SolidField - AirField;
			return Span > 0.0f ? AirOffset + (SolidOffset - AirOffset) * FMath::Clamp(-AirField / Span, 0.0f, 1.0f) : SolidOffset;
		}
	};

	/**
	 * Walks the voxel grid's own Zs (GridOriginZ + k x VoxelSize, where the chunks sample) down a column with the relief,
	 * from the reach over the height to the reach under it, to the first one in the ground, so the walk sees the ground the
	 * chunk shows: a solid slab thinner than a voxel that falls between two grid Zs is air to the chunk and to the walk
	 * (R11). The noise is read at the column plus an offset in Z, as a chunk reads it at its origin plus an offset. The
	 * field is at most 0 over the reach and at least 0 under it (|noise| <= 1), so a crossing exists; the first grid Z in
	 * the ground after one in the air brackets the topmost crossing, a roof over a hollow included.
	 * @param Relief The parameters
	 * @param Height The column's generated height
	 * @param Amplitude The column's amplitude, over 0
	 * @param HeightGradient Gives the height's gradient there; asked for only where a density's rounding decides a layer
	 * @param Origin The column's X and Y at the height
	 * @param Noise The relief's noise about Origin
	 * @param VoxelSize The voxel size
	 * @param GridOriginZ The Z of the voxel grid's origin
	 * @param bBandOnly Take a grid Z over the column's band (FVoxelRelief3D::InBand) as air whatever its field: the first one
	 *        can lie a hair over the band, where the chunk takes the height's own density
	 * @return The bracket
	 */
	template<typename FHeightGradientFn>
	FReliefWalk WalkReliefColumn(const FVoxelRelief3DParams& Relief, float Height, float Amplitude, FHeightGradientFn&& HeightGradient,
		const FVector& Origin, const FVoxelRelief3D::FNoiseAbout& Noise, float VoxelSize, double GridOriginZ, bool bBandOnly)
	{
		const float Reach = FVoxelRelief3D::Reach(Relief, Amplitude);
		// Whether the voxel at a grid Z is solid, as the chunk decides it: the density ReliefBandDensity gives, against the
		// surface threshold. Its sign is the field's but in a hair under 0 (SignedDistanceToDensity truncates 127.5 to the
		// threshold), so only there is the density worked out; a field at or over 0 is solid, one under -0.01 of a voxel
		// times the largest gradient divisor is air whatever the divisor.
		const float SureAirField = -0.01f * VoxelSize * FMath::Sqrt(1.0f + VOXELGEN_MAX_DENSITY_SLOPE * VOXELGEN_MAX_DENSITY_SLOPE);
		auto SolidAt = [&](float GridZ, float& OutField)
		{
			const float Offset = GridZ - Height;
			OutField = ReliefColumnField(Relief, Height, Amplitude, Noise, Offset);
			if (bBandOnly && Offset > 0.0f && !FVoxelRelief3D::InBand(Relief, Height, GridZ, Amplitude))
			{
				return false;
			}
			if (OutField >= 0.0f)
			{
				return true;
			}
			if (OutField < SureAirField)
			{
				return false;
			}
			return ReliefBandDensity(Relief, Height, GridZ, Amplitude, Origin, FVector3f(0.0f, 0.0f, Offset), VoxelSize,
				HeightGradient) >= VOXEL_SURFACE_THRESHOLD;
		};
		// The grid's indices: the lowest grid Z at or over the reach over the height, the highest at or under the reach under it
		const int64 TopIndex = FMath::CeilToInt64((static_cast<double>(Height) + Reach / Relief.AboveHeightPull - GridOriginZ) / VoxelSize);
		const int64 BottomIndex = FMath::FloorToInt64((static_cast<double>(Height) - Reach - GridOriginZ) / VoxelSize);
		auto GridZAt = [GridOriginZ, VoxelSize](int64 Index) { return static_cast<float>(GridOriginZ + static_cast<double>(Index) * VoxelSize); };

		FReliefWalk Walk;
		Walk.AirOffset = GridZAt(TopIndex) - Height;
		Walk.SolidOffset = Walk.AirOffset;
		Walk.SolidIndex = TopIndex;
		Walk.bTopSolid = SolidAt(GridZAt(TopIndex), Walk.AirField);
		Walk.SolidField = Walk.AirField;
		if (Walk.bTopSolid)
		{
			return Walk;
		}
		for (int64 Index = TopIndex - 1; ; --Index)
		{
			const float GridZ = GridZAt(Index);
			float Field = 0.0f;
			// The lowest grid Z is the ground whatever its rounding: the field there is at least 0 but for float error
			if (SolidAt(GridZ, Field) || Index <= BottomIndex)
			{
				Walk.SolidOffset = GridZ - Height;
				Walk.SolidField = Field;
				Walk.SolidIndex = Index;
				return Walk;
			}
			Walk.AirOffset = GridZ - Height;
			Walk.AirField = Field;
		}
	}

	/**
	 * The relief's surface normal on a column at an offset from its height: the field's gradient negated, from the noise's
	 * gradient a voxel either way and the height's; up where the gradient is shorter than VOXELGEN_RELIEF_MIN_GRADIENT.
	 */
	FVector3f ReliefColumnNormal(const FVoxelRelief3DParams& Relief, float Height, float Amplitude, const FVector2f& HeightGradient,
		const FVector& Origin, float Offset, float VoxelSize)
	{
		const FVector3f NoiseGradient = ReliefNoiseGradient(Relief, Origin, FVector3f(0.0f, 0.0f, Offset), VoxelSize);
		const FVector3f Gradient = FVoxelRelief3D::FieldGradient(Relief, Height, Height + Offset, Amplitude, HeightGradient, NoiseGradient);
		const float GradientLength = Gradient.Size();
		return GradientLength >= VOXELGEN_RELIEF_MIN_GRADIENT ? -Gradient / GradientLength : FVector3f::UpVector;
	}
}

TSharedPtr<const FVoxelValleyNetwork> FVoxelSurfaceQuery::GetRavineNetwork(const IVoxelWorldMode& WorldMode)
{
	if (WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet)
	{
		return nullptr;
	}
	TSharedPtr<const FVoxelValleyNetwork> Valleys = WorldMode.GetValleyNetwork();
	if (!Valleys.IsValid() || !Valleys->HasRavines())
	{
		return nullptr;
	}
	if (!Valleys->GetGround().Height)
	{
		// The shift reads the natural height the network carves (its ground's): without one the readers' walls read the
		// surface's layers while the chunks' read the ground's. Said once per network, not once per sample.
		static FCriticalSection WarnedLock;
		static TArray<TWeakPtr<const FVoxelValleyNetwork>> Warned;
		FScopeLock Lock(&WarnedLock);
		Warned.RemoveAll([](const TWeakPtr<const FVoxelValleyNetwork>& Network) { return !Network.IsValid(); });
		if (!Warned.ContainsByPredicate([&Valleys](const TWeakPtr<const FVoxelValleyNetwork>& Network) { return Network.Pin() == Valleys; }))
		{
			Warned.Add(Valleys);
			UE_LOG(LogVoxelGeneration, Warning,
				TEXT("A valley network with ravines has no ground height function: the surface query's readers (the map, the far field, the trees) read a ravine wall's material at the surface's layers, not the ground's (D240)"));
		}
		return nullptr;
	}
	return Valleys;
}

float FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(const FVoxelValleyNetwork& Ravines, float WorldX, float WorldY, float SurfaceHeight, float VoxelSize)
{
	if (VoxelSize <= 0.0f || !Ravines.GetGround().Height)
	{
		return 0.0f;
	}
	// No ravine piece reaches the column: the shift is 0, so neither the natural height nor the valleys' carve is
	// evaluated (G380)
	if (Ravines.ChecksRavineReach() && !Ravines.RavineReachesAt(WorldX, WorldY))
	{
		return 0.0f;
	}
	const double Natural = Ravines.GetGround().Height(WorldX, WorldY);
	return Ravines.GetRavineMaterialShiftAt(WorldX, WorldY, Natural, SurfaceHeight) / VoxelSize;
}

void FVoxelSurfaceQuery::SampleHeightmapClimate(
	float WorldX, float WorldY, float TerrainHeight,
	int32 WorldSeed,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	float& OutTemperature, float& OutMoisture, float& OutContinentalness, float* OutErosion)
{
	OutTemperature = 0.0f;
	OutMoisture = 0.0f;
	OutContinentalness = 0.0f;
	if (OutErosion)
	{
		*OutErosion = 0.0f;
	}
	if (!BiomeSnapshot.bIsValid)
	{
		return;
	}
	if (OutErosion)
	{
		// The erosion field (0 with it off): the biome blend's erosion gate reads it as the generator's column pass samples it
		*OutErosion = FInfinitePlaneWorldMode::SampleErosion(WorldX, WorldY, WorldSeed, BiomeSnapshot);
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
	// The climate reads the generated height, not the 3D relief's top: the climate and the biome blend are one value over
	// a column, and a knoll's top must not give a column another biome than the voxels under it have (D233).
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
			BiomeSnapshot, OutSample.Temperature, OutSample.Moisture, OutSample.Continentalness, &OutSample.Erosion);
		OutSample.BiomeID = BiomeSnapshot.GetBiomeBlend(OutSample.Temperature, OutSample.Moisture, OutSample.Continentalness,
			OutSample.Erosion).GetDominantBiome();
	}
	else
	{
		// A planet: the fields along the direction at the terrain's altitude; the continentalness the radial height sampled.
		// A planet has no erosion field: the sample's Erosion stays 0 and no biome's erosion range is read.
		const FSphericalPlanetWorldMode& Planet = static_cast<const FSphericalPlanetWorldMode&>(WorldMode);
		const FVector Direction = FSphericalPlanetWorldMode::GetDirectionFromCenter(WorldPos, Planet.GetPlanetParams().PlanetCenter);
		OutSample.SinLatitude = static_cast<float>(Direction.Z);
		OutSample.Continentalness = Continentalness;
		SamplePlanetClimate(Direction, Planet.GetPlanetParams().PlanetRadius, Surface.Altitude, NoiseParams.Seed, BiomeSnapshot,
			OutSample.Temperature, OutSample.Moisture);
		OutSample.BiomeID = BiomeSnapshot.GetBiomeBlendWithoutErosion(OutSample.Temperature, OutSample.Moisture,
			OutSample.Continentalness).GetDominantBiome();
	}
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
		const float X = static_cast<float>(Surface.Position.X), Y = static_cast<float>(Surface.Position.Y), Z = static_cast<float>(Surface.Position.Z);
		QuerySurfaceConditions(X, Y, Z, VoxelSize, BiomeSnapshot, NoiseParams.Seed,
			Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level), OutSurfaceMaterial, OutBiomeID, Conditioning,
			0.0f, RavineLayerShiftVoxels(WorldMode, X, Y, Z, VoxelSize));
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
	float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	const FVoxelWaterLevels& Water,
	const FVoxelConditioning* Conditioning)
{
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		const FColumnWater Over = WaterOver(Water, Surface.Position);
		const float X = static_cast<float>(Surface.Position.X), Y = static_cast<float>(Surface.Position.Y), Z = static_cast<float>(Surface.Position.Z);
		// A ravine's wall reads the depth under the ground it was cut from, as QuerySurfaceConditionsAt's material (D240)
		return QuerySurfaceMaterialMix(X, Y, Z, BiomeSnapshot, NoiseParams.Seed, Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level),
			Conditioning, nullptr, 0.0f, 0.0f, RavineLayerShiftVoxels(WorldMode, X, Y, Z, VoxelSize));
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
	const FVoxelNoiseParams& FallbackMoistureNoise,
	const float* ColumnHeight)
{
	const bool bPlanet = WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet;
	// A ravine's wall on a heightmap world: the depth its material layer is chosen by, as generation's (D240), from the
	// column's height: the surface's world Z (a heightmap's altitude is measured from the sea level), or ColumnHeight where
	// the relief moved the surface off it
	const float LayerShiftVoxels = bPlanet ? 0.0f
		: RavineLayerShiftVoxels(WorldMode, static_cast<float>(Position.X), static_cast<float>(Position.Y), ColumnHeight ? *ColumnHeight : static_cast<float>(Position.Z), VoxelSize);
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
				MaterialID, BiomeID, Conditioning, 0.0f, LayerShiftVoxels);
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
		MaterialID = FVoxelBiomeRegistry::GetBlendedMaterial(Blend, LayerShiftVoxels,
			FVoxelBlendDitherKey(FVoxelBiomeBlendDither::KeyAt(Position, VoxelSize), NoiseParams.Seed));
	}
	else
	{
		// Legacy: the world mode's hardcoded material by depth (the surface's at depth 0, a ravine wall's shifted), in uu.
		MaterialID = WorldMode.GetMaterialAtDepth(Position,
			bPlanet ? static_cast<float>(static_cast<const FSphericalPlanetWorldMode&>(WorldMode).GetPlanetParams().PlanetRadius + SurfaceAltitude) : SurfaceAltitude,
			LayerShiftVoxels * VoxelSize);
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
	float Continentalness,
	const FVoxelCaveEntrances* Entrances)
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
				NeighbourGeneratedHeights(WorldMode, WorldPos, VoxelSize, NoiseParams, Conditioning, NeighbourHeights);
				bNeighbourHeights = true;
			}
			return NeighbourHeights;
		};
		auto HeightGradient = [&]() { return HeightGradientOf(GetNeighbourHeights(), VoxelSize); };

		// The 3D relief: the column's amplitude is the bound (the setting's amplitude, the region mask, the keep weight)
		// times the sea term and the slope weight, as FVoxelColumnHeights makes it and GetReliefColumnAmplitude reads it
		// (the same helpers, taken lazily here). A world without the relief, or a column whose bound is 0, takes none of
		// what follows. Nor does a voxel outside the band of the setting's own amplitude (the most any column has) that no
		// cave can carve (over the height, or with caves off): nothing reads the amplitude there.
		const FVoxelRelief3DParams* Relief = WorldMode.GetRelief3D();
		float AmplitudeBound = 0.0f;
		if (Relief && (FVoxelRelief3D::InBand(*Relief, GeneratedHeight, VoxelZ, Relief->Amplitude) || (Caves && DepthBelowSurface > 0.0f)))
		{
			AmplitudeBound = ReliefSeaKeptBound(WorldMode, *Relief, WorldPos.X, WorldPos.Y, GeneratedHeight, Conditioning, Water);
		}
		// The slope weight is taken once, when first read: it needs the four neighbour heights
		float ColumnAmplitude = -1.0f;
		auto GetColumnAmplitude = [&]()
		{
			if (ColumnAmplitude < 0.0f)
			{
				ColumnAmplitude = ReliefSlopeWeighted(Relief, AmplitudeBound, HeightGradient);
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
			Density = ReliefBandDensity(*Relief, GeneratedHeight, VoxelZ, GetColumnAmplitude(), WorldPos, FVector3f::ZeroVector, VoxelSize, HeightGradient);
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

	// The voxel's height over the world's floor in voxels (D228), as the request's floor gives it to the generators: the world
	// mode's GetFloorZ() (its GetWorldBounds().MinZ, kept by the mode) where its underground depth is over 0. Worked out only
	// where a cave or a tube can carve; without a floor it is the default, which changes nothing.
	auto GetVoxelsAboveFloor = [&WorldMode, &WorldPos, VoxelSize]()
	{
		return WorldMode.GetUndergroundDepth() > 0.0
			? static_cast<float>((WorldPos.Z - WorldMode.GetFloorZ()) / VoxelSize)
			: TNumericLimits<float>::Max();
	};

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
				? Snapshot.GetBiomeBlendWithoutErosion(Temperature, Moisture, Continentalness).GetDominantBiome()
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
			bUnderwater, PlanetParams, MinDepthUnderLines, 0, GetVoxelsAboveFloor());
		if (Carve > 0.0f)
		{
			Density = static_cast<uint8>(FMath::Clamp(FMath::Max(0.0f, static_cast<float>(Density) - Carve * 255.0f), 0.0f, 255.0f));
		}
	}

	// The cave entrances' tubes after the caves, as the chunk carves them: rows of the stored tunnels near the point, with
	// the point as their origin (so P is zero). A cell not stored yet is left out without a word. Over a world's floor the
	// tube fades out as the caves do (D228).
	if (Entrances)
	{
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::BuildForBox(*Entrances, WorldPos, FBox(WorldPos, WorldPos), Rows, EVoxelCaveEntranceUnstored::Skip);
		if (Rows.Num() > 0)
		{
			const float VoxelsAboveFloor = GetVoxelsAboveFloor();
			const float FloorFade = VoxelsAboveFloor < VOXELGEN_CAVE_FLOOR_FADE_VOXELS ? FVoxelCPUNoiseGenerator::GetCaveFloorFade(VoxelsAboveFloor) : 1.0f;
			VoxelCaveEntranceCarve::Apply(Rows.DistanceAt(FVector3f::ZeroVector), VoxelSize, Density, FloorFade);
		}
	}
	return FVoxelData(0, Density);
}

float FVoxelSurfaceQuery::GetReliefColumnAmplitude(
	const IVoxelWorldMode& WorldMode,
	double WorldX, double WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Water,
	float* OutHeight,
	FVector2f* OutHeightGradient,
	FVoxelColumnHeightMemo* Memo)
{
	const FVector ColumnPos(WorldX, WorldY, 0.0);
	const float Height = GeneratedHeight(WorldMode, ColumnPos, NoiseParams, Conditioning, Memo);
	if (OutHeight)
	{
		*OutHeight = Height;
	}
	if (OutHeightGradient)
	{
		*OutHeightGradient = FVector2f::ZeroVector;
	}
	if (WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet)
	{
		return 0.0f;
	}

	// The neighbour heights, sampled once and only when the slope weight or the caller reads the gradient
	float NeighbourHeights[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	bool bNeighbourHeights = false;
	auto HeightGradient = [&]()
	{
		if (!bNeighbourHeights)
		{
			NeighbourGeneratedHeights(WorldMode, ColumnPos, VoxelSize, NoiseParams, Conditioning, NeighbourHeights, Memo);
			bNeighbourHeights = true;
		}
		return HeightGradientOf(NeighbourHeights, VoxelSize);
	};
	if (OutHeightGradient)
	{
		*OutHeightGradient = HeightGradient();
	}

	// GetRelief3D is null on a world with no relief, a planet included (FVoxelRelief3D::UsesRelief3D)
	const FVoxelRelief3DParams* Relief = WorldMode.GetRelief3D();
	if (!Relief)
	{
		return 0.0f;
	}
	return ReliefSlopeWeighted(Relief, ReliefSeaKeptBound(WorldMode, *Relief, WorldX, WorldY, Height, Conditioning, Water), HeightGradient);
}

FVoxelReliefTop FVoxelSurfaceQuery::GetReliefTop(
	const IVoxelWorldMode& WorldMode,
	double WorldX, double WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Water,
	double GridOriginZ)
{
	FVoxelReliefTop Top;
	if (WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet)
	{
		// A planet has no heightmap column: its generated surface on the up-line, with the local up
		const FVoxelTerrainSurfacePoint Surface = GetGeneratedSurface(WorldMode, FVector(WorldX, WorldY, 0.0), NoiseParams, Conditioning);
		Top.Height = static_cast<float>(Surface.Position.Z);
		Top.Z = Top.Height;
		Top.Normal = FVector3f(Surface.Normal);
		return Top;
	}

	FVector2f HeightGradient = FVector2f::ZeroVector;
	Top.Amplitude = GetReliefColumnAmplitude(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams, Conditioning, Water, &Top.Height, &HeightGradient);
	Top.Z = Top.Height;
	if (Top.Amplitude <= 0.0f)
	{
		// No relief on the column: the height, with its central-difference normal (ComputeSurfaceNormal's formula)
		Top.Normal = FVector3f(-HeightGradient.X, -HeightGradient.Y, 1.0f).GetSafeNormal();
		return Top;
	}

	// The walk brackets the topmost crossing in one cell of the voxel grid; the true field's crossing is bisected in it
	const FVoxelRelief3DParams& Relief = *WorldMode.GetRelief3D();
	const FVector Origin(WorldX, WorldY, static_cast<double>(Top.Height));
	const FVoxelRelief3D::FNoiseAbout Noise(Relief, Origin);
	FReliefWalk Walk = WalkReliefColumn(Relief, Top.Height, Top.Amplitude, [&HeightGradient]() { return HeightGradient; }, Origin, Noise, VoxelSize,
		GridOriginZ, /*bBandOnly*/ false);
	if (!Walk.bTopSolid)
	{
		for (int32 Bisection = 0; Bisection < 6; ++Bisection)
		{
			const float MidOffset = 0.5f * (Walk.AirOffset + Walk.SolidOffset);
			const float MidField = ReliefColumnField(Relief, Top.Height, Top.Amplitude, Noise, MidOffset);
			if (MidField >= 0.0f)
			{
				Walk.SolidOffset = MidOffset;
				Walk.SolidField = MidField;
			}
			else
			{
				Walk.AirOffset = MidOffset;
				Walk.AirField = MidField;
			}
		}
	}
	const float CrossingOffset = Walk.CrossingOffset();
	Top.Z = Top.Height + CrossingOffset;
	Top.Normal = ReliefColumnNormal(Relief, Top.Height, Top.Amplitude, HeightGradient, Origin, CrossingOffset, VoxelSize);
	return Top;
}

FVoxelReliefTop FVoxelSurfaceQuery::GetReliefBlockTop(
	const IVoxelWorldMode& WorldMode,
	double WorldX, double WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Water,
	double GridOriginX, double GridOriginY, double GridOriginZ)
{
	return ReliefBlockTop(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams, Conditioning, Water, GridOriginX, GridOriginY, GridOriginZ, /*bNormal*/ true, nullptr);
}

FVoxelReliefTop FVoxelSurfaceQuery::GetReliefBlockTopNoNormal(
	const IVoxelWorldMode& WorldMode,
	double WorldX, double WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Water,
	double GridOriginX, double GridOriginY, double GridOriginZ,
	FVoxelColumnHeightMemo* Memo)
{
	return ReliefBlockTop(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams, Conditioning, Water, GridOriginX, GridOriginY, GridOriginZ, /*bNormal*/ false, Memo);
}

FVoxelReliefTop FVoxelSurfaceQuery::ReliefBlockTop(
	const IVoxelWorldMode& WorldMode,
	double WorldX, double WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Water,
	double GridOriginX, double GridOriginY, double GridOriginZ,
	bool bNormal, FVoxelColumnHeightMemo* Memo)
{
	if (WorldMode.GetWorldModeType() == EWorldMode::SphericalPlanet)
	{
		// A planet has no block column: its generated surface, as GetReliefTop gives it
		return GetReliefTop(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams, Conditioning, Water, GridOriginZ);
	}

	// The column at its corner, where its chunk samples it
	const double CornerX = FVoxelBlockSurface::ColumnCorner(WorldX, GridOriginX, VoxelSize);
	const double CornerY = FVoxelBlockSurface::ColumnCorner(WorldY, GridOriginY, VoxelSize);
	FVoxelReliefTop Top;
	FVector2f HeightGradient = FVector2f::ZeroVector;
	Top.Amplitude = GetReliefColumnAmplitude(WorldMode, CornerX, CornerY, VoxelSize, NoiseParams, Conditioning, Water, &Top.Height,
		bNormal ? &HeightGradient : nullptr, Memo);
	// The highest layer the height alone makes solid: the answer with no relief on the column
	int64 Layer = FVoxelBlockSurface::TopSolidLayerForHeight(Top.Height, GridOriginZ, VoxelSize);
	if (Top.Amplitude <= 0.0f)
	{
		if (bNormal)
		{
			Top.Normal = FVector3f(-HeightGradient.X, -HeightGradient.Y, 1.0f).GetSafeNormal();
		}
	}
	else
	{
		const FVoxelRelief3DParams& Relief = *WorldMode.GetRelief3D();
		const FVector Origin(CornerX, CornerY, static_cast<double>(Top.Height));
		// Without the normal the gradient is sampled only where the walk asks for it: the same four heights
		const auto WalkGradient = [&]()
		{
			if (bNormal)
			{
				return HeightGradient;
			}
			float Heights[4];
			NeighbourGeneratedHeights(WorldMode, FVector(CornerX, CornerY, 0.0), VoxelSize, NoiseParams, Conditioning, Heights, Memo);
			return HeightGradientOf(Heights, VoxelSize);
		};
		const FVoxelRelief3D::FNoiseAbout Noise(Relief, Origin);
		const FReliefWalk Walk = WalkReliefColumn(Relief, Top.Height, Top.Amplitude, WalkGradient, Origin, Noise, VoxelSize, GridOriginZ, /*bBandOnly*/ true);
		if (bNormal)
		{
			Top.Normal = ReliefColumnNormal(Relief, Top.Height, Top.Amplitude, HeightGradient, Origin, Walk.CrossingOffset(), VoxelSize);
		}
		// The chunk takes the relief's field inside the column's band alone. Over a band thinner than a voxel the height's
		// own density decides, and by its rounding it can make solid a layer a hair over the height, which the walk calls air
		const float HeightLayerZ = static_cast<float>(GridOriginZ + static_cast<double>(Layer) * VoxelSize);
		if (Layer <= Walk.SolidIndex || FVoxelRelief3D::InBand(Relief, Top.Height, HeightLayerZ, Top.Amplitude))
		{
			Layer = Walk.SolidIndex;
		}
	}
	Top.Z = static_cast<float>(FVoxelBlockSurface::LayerTop(Layer, GridOriginZ, VoxelSize));
	return Top;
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

namespace
{
	/**
	 * The surface voxel's material from a column's biome blend at a material depth (0: the surface's own), blend zones
	 * dithered at the surface's voxel (G39), the height rules applied; a conditioning line's band is the caller's.
	 * Generation reads a relief voxel's material at the depth under the relief's surface, deep on an underside, with the
	 * voxel's own Z for the height rules: the depth at the surface's Z is that voxel. One body for QuerySurfaceConditions
	 * and QuerySurfaceMaterialMix's material at a depth, so the two read the same bits from one blend. A ravine's wall
	 * adds LayerShiftVoxels to the depth the layers are chosen by, not to the height rules' (D240), as generation does.
	 */
	uint8 BlendMaterialAtDepth(const FVoxelBiomeSnapshot& BiomeSnapshot, const FBiomeBlend& Blend, float WorldX, float WorldY,
		float TerrainHeight, float VoxelSize, int32 WorldSeed, bool bEnableWaterLevel, float WaterLevel, float MaterialDepthVoxels,
		float LayerShiftVoxels)
	{
		const FVoxelBlendDitherKey Dither(FVoxelBiomeBlendDither::KeyAt(FVector(WorldX, WorldY, TerrainHeight), VoxelSize), WorldSeed);
		const bool bIsUnderwater = bEnableWaterLevel && TerrainHeight < WaterLevel;
		const float LayerDepth = LayerShiftVoxels != 0.0f ? MaterialDepthVoxels + LayerShiftVoxels : MaterialDepthVoxels;
		const uint8 Material = bIsUnderwater
			? BiomeSnapshot.GetBlendedMaterialWithWater(Blend, LayerDepth, TerrainHeight, WaterLevel, Dither)
			: BiomeSnapshot.GetBlendedMaterial(Blend, LayerDepth, Dither);
		// Height material rules (snow on peaks, etc.)
		return BiomeSnapshot.ApplyHeightMaterialRules(Material, TerrainHeight, MaterialDepthVoxels);
	}

	/**
	 * The deep rock over a surface voxel's material at a material depth, as generation writes it after the band and before
	 * the ores (G407): the surface's voxel's dither key, the key BlendMaterialAtDepth reads. Heightmap worlds' readers only.
	 * @return The deep rock's material where its rule holds at the depth, Material otherwise
	 */
	uint8 ApplyDeepRockAtDepth(const FVoxelBiomeSnapshot& BiomeSnapshot, uint8 Material, float WorldX, float WorldY,
		float TerrainHeight, float VoxelSize, float MaterialDepthVoxels)
	{
		if (!BiomeSnapshot.bEnableDeepRock)
		{
			return Material;
		}
		return VoxelDeepRock::Applies(MaterialDepthVoxels, BiomeSnapshot.DeepRockMinDepth, BiomeSnapshot.DeepRockBlendDepth,
			FVoxelBiomeBlendDither::KeyAt(FVector(WorldX, WorldY, TerrainHeight), VoxelSize))
			? BiomeSnapshot.DeepRockMaterialID : Material;
	}
}

void FVoxelSurfaceQuery::QuerySurfaceConditions(
	float WorldX, float WorldY, float TerrainHeight, float VoxelSize,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	int32 WorldSeed,
	bool bEnableWaterLevel, float WaterLevel,
	uint8& OutSurfaceMaterial, uint8& OutBiomeID,
	const FVoxelConditioning* Conditioning,
	float MaterialDepthVoxels,
	float LayerShiftVoxels)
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
	float Temperature = 0.0f, Moisture = 0.0f, Continentalness = 0.0f, Erosion = 0.0f;
	SampleHeightmapClimate(WorldX, WorldY, TerrainHeight, WorldSeed, BiomeSnapshot, Temperature, Moisture, Continentalness, &Erosion);

	// Select biome (continentalness, and the erosion where the field is on, for the tiered gates)
	FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness, Erosion);
	OutBiomeID = Blend.GetDominantBiome();

	// The surface voxel's material at its material depth (0: the surface's own), the height rules applied
	OutSurfaceMaterial = BlendMaterialAtDepth(BiomeSnapshot, Blend, WorldX, WorldY, TerrainHeight, VoxelSize, WorldSeed, bEnableWaterLevel,
		WaterLevel, MaterialDepthVoxels, LayerShiftVoxels);

	// A conditioning line's band, after the height rules, as generation writes it.
	if (HasLines(Conditioning))
	{
		Conditioning->GetBandAt(WorldX, WorldY, OutSurfaceMaterial);
	}

	// The deep rock at the material depth, after the band, as generation writes it (G407)
	OutSurfaceMaterial = ApplyDeepRockAtDepth(BiomeSnapshot, OutSurfaceMaterial, WorldX, WorldY, TerrainHeight, VoxelSize, MaterialDepthVoxels);
}

FVoxelSurfaceSample FVoxelSurfaceQuery::SampleSurface(
	const IVoxelWorldMode& WorldMode,
	float WorldX, float WorldY, float VoxelSize,
	const FVoxelNoiseParams& NoiseParams,
	const FVoxelBiomeSnapshot& BiomeSnapshot,
	int32 WorldSeed,
	bool bEnableWaterLevel, float WaterLevel,
	const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels* Water,
	TOptional<double> ReliefTopGridOriginZ)
{
	FVoxelSurfaceSample Sample;

	// The relief's top (D233): where the column has the relief the sample stands on the highest ground generation makes there.
	// The material and the slope come from that top (the height rules and the water test read its Z; the normal is the
	// field's); the biome is the column's own, as everywhere (the climate reads X and Y). A column with no relief falls to
	// the height's sample below, bit for bit.
	if (ReliefTopGridOriginZ.IsSet() && WorldMode.GetRelief3D())
	{
		const FVoxelWaterLevels SeaOnly = bEnableWaterLevel
			? FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(WaterLevel))
			: FVoxelWaterLevels();
		const FVoxelReliefTop Top = GetReliefTop(WorldMode, WorldX, WorldY, VoxelSize, NoiseParams, Conditioning, Water ? *Water : SeaOnly,
			ReliefTopGridOriginZ.GetValue());
		if (Top.Amplitude > 0.0f)
		{
			Sample.Position = FVector(WorldX, WorldY, Top.Z);
			Sample.Normal = FVector(Top.Normal).GetSafeNormal();
			Sample.SlopeDegrees = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)));
			QuerySurfaceConditions(WorldX, WorldY, Top.Z, VoxelSize, BiomeSnapshot, WorldSeed, bEnableWaterLevel, WaterLevel,
				Sample.MaterialID, Sample.BiomeID, Conditioning, 0.0f, RavineLayerShiftVoxels(WorldMode, WorldX, WorldY, Top.Height, VoxelSize));
			Sample.Altitude = WorldMode.GetAltitude(Sample.Position);
			return Sample;
		}
	}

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

	// A ravine's wall reads the depth under the ground it was cut from, as generation does (D240)
	QuerySurfaceConditions(
		WorldX, WorldY, CentreHeight, VoxelSize,
		BiomeSnapshot, WorldSeed, bEnableWaterLevel, WaterLevel,
		Sample.MaterialID, Sample.BiomeID, Conditioning, 0.0f, RavineLayerShiftVoxels(WorldMode, WorldX, WorldY, CentreHeight, VoxelSize));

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

	// A planet has no erosion field: no biome's erosion range is read
	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlendWithoutErosion(Temperature, Moisture, Continentalness);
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
	// A planet has no erosion field: no biome's erosion range is read
	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlendWithoutErosion(Temperature, Moisture, Continentalness);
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
	const FVoxelConditioning* Conditioning,
	uint8* OutMaterialAtDepth, float MaterialDepthVoxels, float VoxelSize,
	float LayerShiftVoxels)
{
	FVoxelSurfaceMaterialMix Mix;
	if (!BiomeSnapshot.bIsValid)
	{
		uint8 OnlyBand = 0;
		if (HasLines(Conditioning) && Conditioning->GetBandAt(WorldX, WorldY, OnlyBand))
		{
			SetBandMix(Mix, OnlyBand);
		}
		if (OutMaterialAtDepth)
		{
			// As QuerySurfaceConditions with no biome pipeline: the band's material, or 0
			*OutMaterialAtDepth = Mix.Materials[0];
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
	// The erosion field, as SampleHeightmapClimate samples it (0 with the field off)
	const float Erosion = FInfinitePlaneWorldMode::SampleErosion(WorldX, WorldY, WorldSeed, BiomeSnapshot);
	const FBiomeBlend Blend = BiomeSnapshot.GetBiomeBlend(Temperature, Moisture, Continentalness, Erosion);
	Mix.BiomeID = Blend.GetDominantBiome();

	// On a conditioning line's band the surface is the band's material alone (the biome stays the column's).
	uint8 Band = 0;
	const bool bBand = HasLines(Conditioning) && Conditioning->GetBandAt(WorldX, WorldY, Band);
	if (OutMaterialAtDepth)
	{
		// QuerySurfaceConditions' material at the depth, from this blend (the same climate, so the same blend): the band
		// over it where one lies, as there
		*OutMaterialAtDepth = bBand ? Band : BlendMaterialAtDepth(BiomeSnapshot, Blend, WorldX, WorldY, TerrainHeight, VoxelSize, WorldSeed,
			bEnableWaterLevel, WaterLevel, MaterialDepthVoxels, LayerShiftVoxels);
		// ... and the deep rock over both, as there (G407)
		*OutMaterialAtDepth = ApplyDeepRockAtDepth(BiomeSnapshot, *OutMaterialAtDepth, WorldX, WorldY, TerrainHeight, VoxelSize, MaterialDepthVoxels);
	}
	if (bBand)
	{
		SetBandMix(Mix, Band);
		return Mix;
	}

	// The blend's surface materials and shares, height rules applied to each, merged per material (as the planet's mix).
	// The layers are read at the surface's depth, 0, or a ravine wall's under the ground it was cut from (D240); the
	// height rules at the surface's.
	uint8 Materials[MAX_BIOME_BLEND];
	float Shares[MAX_BIOME_BLEND];
	const int32 Num = BiomeSnapshot.GetBlendedMaterialShares(Blend, LayerShiftVoxels, bEnableWaterLevel, TerrainHeight, WaterLevel, Materials, Shares);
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
	const FVoxelConditioning* Conditioning,
	TOptional<double> ReliefTopGridOriginZ)
{
	if (WorldMode.GetWorldModeType() != EWorldMode::SphericalPlanet)
	{
		// Heightmap modes: the (X, Y) sample with the zones there, and the water over that column (a level is a world Z).
		const FColumnWater Over = WaterOver(Water, WorldPos);
		return SampleSurface(WorldMode, static_cast<float>(WorldPos.X), static_cast<float>(WorldPos.Y), VoxelSize, NoiseParams,
			BiomeSnapshot, NoiseParams.Seed, Over.bWater && !Water.IsRadial(), static_cast<float>(Over.Level), Conditioning, &Water, ReliefTopGridOriginZ);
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
