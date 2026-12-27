// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelFarField.h"
#include "VoxelStreaming.h"
#include "VoxelChunkManagerPrivate.h"
#include "VoxelTickBudget.h"
#include "VoxelCubeSphere.h"
#include "VoxelPlanetOcean.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelRelief3D.h"
#include "VoxelGenerationShared.ush"
#include "VoxelBlockSurface.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWorldConfiguration.h"
#include "SphericalPlanetWorldMode.h"
#include "IVoxelWorldMode.h"
#include "Async/Async.h"
#include "HAL/IConsoleManager.h"

namespace VoxelFarFieldPrivate
{
	/** The angle between two unit directions, precise for small angles (atan2 of the cross and dot products). */
	double AngleBetween(const FVector& A, const FVector& B)
	{
		return FMath::Atan2(FVector::CrossProduct(A, B).Size(), FVector::DotProduct(A, B));
	}

	/** The most common value of four (the first of the most common on a tie). */
	int32 MajorityOfFour(const uint16 Values[4])
	{
		int32 Best = 0;
		int32 BestCount = 0;
		for (int32 i = 0; i < 4; ++i)
		{
			int32 Count = 0;
			for (int32 j = 0; j < 4; ++j)
			{
				Count += Values[j] == Values[i] ? 1 : 0;
			}
			if (Count > BestCount)
			{
				Best = i;
				BestCount = Count;
			}
		}
		return Best;
	}

	/** The largest distance from a point to the segment's point at the same parameter (a polyline's chord against its vertices). */
	double ChordGap(const FVector& Point, const FVector& A, const FVector& B, double T)
	{
		return FVector::Dist(Point, FMath::Lerp(A, B, T));
	}

	/** The distance from a point to a box's nearest point (0 inside) and to its farthest corner. */
	double DistanceToBoxMin(const FVector2D& Point, const FBox2D& Box)
	{
		const double DX = FMath::Max(FMath::Max(Box.Min.X - Point.X, Point.X - Box.Max.X), 0.0);
		const double DY = FMath::Max(FMath::Max(Box.Min.Y - Point.Y, Point.Y - Box.Max.Y), 0.0);
		return FMath::Sqrt(DX * DX + DY * DY);
	}

	double DistanceToBoxMax(const FVector2D& Point, const FBox2D& Box)
	{
		const double DX = FMath::Max(FMath::Abs(Point.X - Box.Min.X), FMath::Abs(Point.X - Box.Max.X));
		const double DY = FMath::Max(FMath::Abs(Point.Y - Box.Min.Y), FMath::Abs(Point.Y - Box.Max.Y));
		return FMath::Sqrt(DX * DX + DY * DY);
	}

	/** The world bounds' footprint box (invalid for an unbounded world). */
	FBox2D BoundsBox(const FVoxelWorldBounds& Bounds)
	{
		if (!Bounds.IsBounded())
		{
			return FBox2D(ForceInit);
		}
		const FVector2D Centre(Bounds.Center.X, Bounds.Center.Y);
		return FBox2D(Centre - Bounds.HalfExtent, Centre + Bounds.HalfExtent);
	}
}

// ==================== FVoxelFarFieldPatchKey ====================

FVector FVoxelFarFieldPatchKey::GetDirection(double FU, double FV) const
{
	// FVoxelCubeSphere::SurfaceToDirection, with the face's edge exactly at a gnomonic coordinate of +-1 (tan(pi / 4) is
	// 0.9999999999999999): a vertex on a cube edge is then the same direction from both faces, exactly on the plane
	// x = +-y, y = +-z or x = +-z the edge lies in. The terrain steps across those planes (simplex noise, G43), so two
	// faces sampling a shared edge a rounding apart drew it on opposite sides of the step.
	const double Size = GetUVSize();
	const FVector2D Min = GetUVMin();
	auto Gnomonic = [](double U)
	{
		return U == 1.0 ? 1.0 : (U == -1.0 ? -1.0 : FVoxelCubeSphere::GnomonicFromWarp(U));
	};
	FVector N, T, B;
	FVoxelCubeSphere::GetFaceAxes(Face, N, T, B);
	return (N + Gnomonic(Min.X + FU * Size) * T + Gnomonic(Min.Y + FV * Size) * B).GetSafeNormal();
}

// ==================== FVoxelFarFieldSettings ====================

int32 FVoxelFarFieldSettings::ComputeEdgeLevel(double InRadius, double InChunkWorldSize)
{
	if (InRadius <= 0.0 || InChunkWorldSize <= 0.0)
	{
		return 0;
	}
	const double Ratio = UE_DOUBLE_HALF_PI * InRadius / InChunkWorldSize;
	if (Ratio < 2.0)
	{
		return 0;
	}
	return FMath::Clamp(FMath::FloorToInt32(FMath::Log2(Ratio)), 0, 27);
}

int32 FVoxelFarFieldSettings::ComputeHeightmapEdgeLevel(int32 InRootChunks)
{
	if (InRootChunks <= 1)
	{
		return 0;
	}
	// Integer: a float log2 of 64 lands under 6.
	return FMath::Clamp(static_cast<int32>(FMath::FloorLog2(static_cast<uint32>(InRootChunks))), 0, 27);
}

int32 FVoxelFarFieldSettings::ComputeHeightmapRootChunks(double Reach, double InChunkWorldSize)
{
	if (InChunkWorldSize <= 0.0 || Reach <= 0.0)
	{
		return 64;
	}
	// A root tile about a quarter of the reach (a few rows of roots about the camera, each kept built as a planet's six
	// are), a power of two from 4 to 4,096 chunks: 64 with 6,400 uu chunks and the 2,000,000 uu default, 256 with 1,600.
	const double Chunks = 0.25 * Reach / InChunkWorldSize;
	const uint32 Rounded = FMath::RoundUpToPowerOfTwo(static_cast<uint32>(FMath::Clamp(Chunks, 4.0, 4096.0)));
	// Round to the nearest power of two rather than up (96 -> 64, not 128).
	const uint32 Below = Rounded / 2;
	return static_cast<int32>((Chunks - Below < Rounded - Chunks && Below >= 4) ? Below : Rounded);
}

// ==================== FVoxelFarFieldSurface ====================

TSharedPtr<const FVoxelFarFieldSurface> FVoxelFarFieldSurface::Make(const UVoxelWorldConfiguration& Config, const TSharedPtr<IVoxelWorldMode>& InWorldMode,
	const FVoxelWaterLevels& InWater)
{
	if (!InWorldMode.IsValid())
	{
		return nullptr;
	}
	const EWorldMode Mode = InWorldMode->GetWorldModeType();
	if (Mode != EWorldMode::SphericalPlanet && Mode != EWorldMode::InfinitePlane && Mode != EWorldMode::IslandBowl)
	{
		return nullptr;
	}
	TSharedPtr<FVoxelFarFieldSurface> Surface = MakeShared<FVoxelFarFieldSurface>();
	Surface->WorldMode = InWorldMode;
	Surface->NoiseParams = Config.GetNoiseParams();
	if (Config.bEnableBiomes)
	{
		Surface->Biomes = FVoxelBiomeSnapshot::FromConfig(Config.BiomeConfiguration);
	}
	Surface->Water = InWater;
	Surface->VoxelSize = Config.VoxelSize;
	// A heightmap world (WM-MP1): the generated height at (X, Y), the climate from the terrain's seed, the block top in a
	// cubic world (WM-C5: the walking surface up to a block over the isosurface).
	Surface->bHeightmap = Mode != EWorldMode::SphericalPlanet;
	Surface->WorldSeed = Config.GetNoiseParams().Seed;
	Surface->bBlockSurface = Surface->bHeightmap && FVoxelBlockSurface::UsesBlockSurface(Config);
	Surface->WorldOrigin = Config.WorldOrigin;
	// A ravine's wall reads the depth under the ground it was cut from (D240)
	Surface->Ravines = Surface->bHeightmap ? FVoxelSurfaceQuery::GetRavineNetwork(*InWorldMode) : nullptr;
	return Surface;
}

float FVoxelFarFieldSurface::SampleHeight(double WorldX, double WorldY, const FVoxelConditioning& Conditioning) const
{
	double X = WorldX;
	double Y = WorldY;
	if (bBlockSurface)
	{
		// The block column's height is sampled at its lower corner (FVoxelBlockSurface): the surface is that column's block top.
		X = FVoxelBlockSurface::ColumnCorner(WorldX, WorldOrigin.X, VoxelSize);
		Y = FVoxelBlockSurface::ColumnCorner(WorldY, WorldOrigin.Y, VoxelSize);
	}
	float Height = static_cast<float>(WorldMode->GetSurfaceOnUpLine(FVector(X, Y, 0.0), NoiseParams).Position.Z);
	if (!Conditioning.IsEmpty())
	{
		Height = Conditioning.ApplyToHeight(X, Y, Height);
	}
	if (bBlockSurface)
	{
		return static_cast<float>(FVoxelBlockSurface::BlockTopForHeight(Height, WorldOrigin.Z, VoxelSize));
	}
	return Height;
}

float FVoxelFarFieldSurface::RavineLayerShiftVoxels(double WorldX, double WorldY, float Height) const
{
	return Ravines.IsValid()
		? FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Ravines, static_cast<float>(WorldX), static_cast<float>(WorldY), Height, VoxelSize)
		: 0.0f;
}

void FVoxelFarFieldSurface::SampleConditionsXY(double WorldX, double WorldY, float Height, uint8& OutMaterial, uint8& OutBiome,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Over, float ShiftHeight, float MaterialDepthVoxels) const
{
	// A ravine's wall reads its layers at the depth under the ground it was cut from, as generation does (D240)
	const float LayerShiftVoxels = RavineLayerShiftVoxels(WorldX, WorldY, ShiftHeight);
	if (Biomes.bIsValid)
	{
		// The water over this column (a heightmap world's level is a world Z).
		FVoxelWaterSample Column;
		const bool bWater = Over.Sample(FVector(WorldX, WorldY, Height), Column);
		FVoxelSurfaceQuery::QuerySurfaceConditions(static_cast<float>(WorldX), static_cast<float>(WorldY), Height, VoxelSize, Biomes, WorldSeed,
			bWater, static_cast<float>(Column.SurfaceLevel), OutMaterial, OutBiome, Conditioning, MaterialDepthVoxels, LayerShiftVoxels);
		return;
	}
	// No biomes: generation's material by depth (the surface's at depth 0; the world mode takes its depth in uu), a
	// conditioning line's band over it.
	const float LayerDepthVoxels = LayerShiftVoxels != 0.0f ? MaterialDepthVoxels + LayerShiftVoxels : MaterialDepthVoxels;
	OutMaterial = WorldMode->GetMaterialAtDepth(FVector(WorldX, WorldY, Height), Height, LayerDepthVoxels * VoxelSize);
	OutBiome = 0;
	if (Conditioning && Conditioning->Lines.Num() > 0)
	{
		Conditioning->GetBandAt(WorldX, WorldY, OutMaterial);
	}
}

FVoxelSurfaceMaterialMix FVoxelFarFieldSurface::SampleMaterialMixXY(double WorldX, double WorldY, float Height, const FVoxelConditioning* Conditioning,
	const FVoxelWaterLevels& Over, float ShiftHeight) const
{
	if (Biomes.bIsValid)
	{
		FVoxelWaterSample Column;
		const bool bWater = Over.Sample(FVector(WorldX, WorldY, Height), Column);
		return FVoxelSurfaceQuery::QuerySurfaceMaterialMix(static_cast<float>(WorldX), static_cast<float>(WorldY), Height, Biomes, WorldSeed,
			bWater, static_cast<float>(Column.SurfaceLevel), Conditioning, nullptr, 0.0f, 0.0f, RavineLayerShiftVoxels(WorldX, WorldY, ShiftHeight));
	}
	FVoxelSurfaceMaterialMix Mix;
	uint8 Biome = 0;
	SampleConditionsXY(WorldX, WorldY, Height, Mix.Materials[0], Biome, Conditioning, Over, ShiftHeight);
	Mix.Materials[1] = Mix.Materials[0];
	Mix.BiomeID = Biome;
	return Mix;
}

const FSphericalPlanetWorldMode& FVoxelFarFieldSurface::GetPlanet() const
{
	return static_cast<const FSphericalPlanetWorldMode&>(*WorldMode);
}

float FVoxelFarFieldSurface::SampleAltitude(const FVector& Direction, const FVoxelConditioning& Conditioning, float* OutContinentalness) const
{
	// GetConditionedTerrainAltitude, keeping the continentalness for the material's biome blend.
	const FSphericalPlanetWorldMode& Planet = GetPlanet();
	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	float Continentalness = 0.0f;
	float Altitude = FSphericalPlanetWorldMode::SampleRadialDisplacement(Direction, Params.PlanetRadius, Planet.GetTerrainParams(),
		NoiseParams, &Planet.GetBiomeSnapshot(), &Continentalness);
	Altitude = Planet.ApplyValleys(Direction, Altitude);
	if (!Conditioning.IsEmpty())
	{
		Altitude = Conditioning.ApplyToAltitude(Direction, Params.PlanetRadius, Altitude);
	}
	if (OutContinentalness)
	{
		*OutContinentalness = Continentalness;
	}
	return Altitude;
}

void FVoxelFarFieldSurface::SampleConditions(const FVector& Direction, float Altitude, float Continentalness, uint8& OutMaterial, uint8& OutBiome,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Over) const
{
	const FSphericalPlanetWorldMode& Planet = GetPlanet();
	if (Biomes.bIsValid)
	{
		FVoxelSurfaceQuery::QueryPlanetSurfaceConditionsAt(Planet, Direction, Altitude, Continentalness, Altitude, VoxelSize, NoiseParams,
			Biomes, Over, OutMaterial, OutBiome, Conditioning);
		return;
	}
	// No biomes: generation's material by depth (the surface's at depth 0), a conditioning line's band over it.
	const FSphericalPlanetParams& Params = Planet.GetPlanetParams();
	OutMaterial = Planet.GetMaterialAtDepth(Params.PlanetCenter + Direction * (Params.PlanetRadius + Altitude), Altitude, 0.0f);
	OutBiome = 0;
	if (Conditioning && Conditioning->Lines.Num() > 0)
	{
		Conditioning->GetBandOnSphere(Direction, Params.PlanetRadius, OutMaterial);
	}
}

FVoxelSurfaceMaterialMix FVoxelFarFieldSurface::SampleMaterialMix(const FVector& Direction, float Altitude, float Continentalness,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Over) const
{
	const FSphericalPlanetWorldMode& Planet = GetPlanet();
	if (Biomes.bIsValid)
	{
		return FVoxelSurfaceQuery::QueryPlanetSurfaceMaterialMixAt(Planet, Direction, Altitude, Continentalness, NoiseParams, Biomes, Over, Conditioning);
	}
	FVoxelSurfaceMaterialMix Mix;
	uint8 Biome = 0;
	SampleConditions(Direction, Altitude, Continentalness, Mix.Materials[0], Biome, Conditioning, Over);
	Mix.Materials[1] = Mix.Materials[0];
	Mix.BiomeID = Biome;
	return Mix;
}

float FVoxelFarFieldSurface::SampleAltitude(const FVoxelFarFieldSample& Sample, const FVoxelConditioning& Conditioning, float* OutContinentalness) const
{
	if (bHeightmap)
	{
		if (OutContinentalness)
		{
			*OutContinentalness = 0.0f;
		}
		return SampleHeight(Sample.XY.X, Sample.XY.Y, Conditioning);
	}
	return SampleAltitude(Sample.Direction, Conditioning, OutContinentalness);
}

void FVoxelFarFieldSurface::SampleConditions(const FVoxelFarFieldSample& Sample, float Altitude, float Continentalness, uint8& OutMaterial, uint8& OutBiome,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels* WaterOver) const
{
	const FVoxelWaterLevels& Over = WaterOver ? *WaterOver : Water;
	if (bHeightmap)
	{
		SampleConditionsXY(Sample.XY.X, Sample.XY.Y, Altitude, OutMaterial, OutBiome, Conditioning, Over, Altitude);
		return;
	}
	SampleConditions(Sample.Direction, Altitude, Continentalness, OutMaterial, OutBiome, Conditioning, Over);
}

FVoxelSurfaceMaterialMix FVoxelFarFieldSurface::SampleMaterialMix(const FVoxelFarFieldSample& Sample, float Altitude, float Continentalness,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels* WaterOver) const
{
	const FVoxelWaterLevels& Over = WaterOver ? *WaterOver : Water;
	if (bHeightmap)
	{
		return SampleMaterialMixXY(Sample.XY.X, Sample.XY.Y, Altitude, Conditioning, Over, Altitude);
	}
	return SampleMaterialMix(Sample.Direction, Altitude, Continentalness, Conditioning, Over);
}

const FVoxelRelief3DParams* FVoxelFarFieldSurface::GetFarFieldRelief() const
{
	if (!bHeightmap || !WorldMode.IsValid())
	{
		return nullptr;
	}
	const FVoxelRelief3DParams* Relief = WorldMode->GetRelief3D();
	if (bBlockSurface)
	{
#if !UE_BUILD_SHIPPING
		// The measurement switch puts a block world's patches back on the height, as its other readers of the made top
		if (CVarReliefReadersOnHeight.GetValueOnAnyThread() != 0)
		{
			return nullptr;
		}
#endif
		return Relief;
	}
	return Relief && (Relief->FarFieldRockShare > 0.0f || Relief->Bias != 0.0f) ? Relief : nullptr;
}

float FVoxelFarFieldSurface::SampleTerrainAltitudeWith(const FVoxelRelief3DParams* Relief, const FVoxelFarFieldSample& Sample, const FVoxelConditioning& Conditioning,
	const FVoxelWaterLevels* WaterOver, float* OutContinentalness, float* OutReliefAmplitude, double SampleSpacing, float* OutHeight) const
{
	if (OutReliefAmplitude)
	{
		*OutReliefAmplitude = 0.0f;
	}
	const FVoxelWaterLevels& Over = WaterOver ? *WaterOver : Water;
	if (Relief && bBlockSurface)
	{
		if (FVoxelRelief3D::Resolves(*Relief, SampleSpacing))
		{
			// The top face of the highest block generation makes in the column (D435)
			const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefBlockTopNoNormal(*WorldMode, Sample.XY.X, Sample.XY.Y, VoxelSize, NoiseParams,
				&Conditioning, Over, WorldOrigin.X, WorldOrigin.Y, WorldOrigin.Z);
			if (OutHeight)
			{
				*OutHeight = Top.Height;
			}
			if (OutContinentalness)
			{
				*OutContinentalness = 0.0f;
			}
			if (OutReliefAmplitude)
			{
				*OutReliefAmplitude = Top.Amplitude;
			}
			return Top.Z;
		}
		if (Relief->FarFieldRockShare <= 0.0f)
		{
			// Nothing beyond the altitude reads the amplitude: the rock share alone does
			OutReliefAmplitude = nullptr;
		}
	}
	if (!Relief || (Relief->Bias == 0.0f && !OutReliefAmplitude))
	{
		// No relief read here: the height, as every other reader of the surface has it
		const float Altitude = SampleAltitude(Sample, Conditioning, OutContinentalness);
		if (OutHeight)
		{
			*OutHeight = Altitude;
		}
		return Altitude;
	}
	// The column's amplitude as generation weighs it (the one formula, D233's readers'), with the generated height it
	// samples: the height SampleHeight gives on a smooth heightmap world (GetGeneratedSurface with the conditioning), so
	// the height is not sampled twice. The slope weight reads the heights a voxel either way of the column, as the chunk's.
	// A block column is read at its lower corner, as SampleHeight reads it.
	const double X = bBlockSurface ? FVoxelBlockSurface::ColumnCorner(Sample.XY.X, WorldOrigin.X, VoxelSize) : Sample.XY.X;
	const double Y = bBlockSurface ? FVoxelBlockSurface::ColumnCorner(Sample.XY.Y, WorldOrigin.Y, VoxelSize) : Sample.XY.Y;
	float Height = 0.0f;
	const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*WorldMode, X, Y, VoxelSize, NoiseParams,
		&Conditioning, Over, &Height);
	if (OutHeight)
	{
		*OutHeight = Height;
	}
	if (OutContinentalness)
	{
		*OutContinentalness = 0.0f;
	}
	if (OutReliefAmplitude)
	{
		*OutReliefAmplitude = Amplitude;
	}
	// Where the relief's ground lies on average: its field's zero with the noise at its mean, 0 (the pull over the height
	// in it); with a bias of 0 the height itself, bit for bit
	const float Mean = FVoxelRelief3D::MeanSurfaceZ(*Relief, Height, Amplitude);
	return bBlockSurface ? static_cast<float>(FVoxelBlockSurface::BlockTopForHeight(Mean, WorldOrigin.Z, VoxelSize)) : Mean;
}

FVoxelSurfaceMaterialMix FVoxelFarFieldSurface::SampleTerrainMaterialMixWith(const FVoxelRelief3DParams* Relief, const FVoxelFarFieldSample& Sample,
	float Altitude, float Continentalness, float ReliefAmplitude, const FVoxelConditioning* Conditioning, const FVoxelWaterLevels* WaterOver,
	const float* ColumnHeight) const
{
	// The altitude decides the height rules, the water and the depth; a ravine's layer shift is the column's, from its height
	const float ShiftHeight = ColumnHeight ? *ColumnHeight : Altitude;
	if (!Relief || Relief->FarFieldRockShare <= 0.0f || ReliefAmplitude <= 0.0f || Relief->Amplitude <= 0.0f)
	{
		if (bHeightmap)
		{
			return SampleMaterialMixXY(Sample.XY.X, Sample.XY.Y, Altitude, Conditioning, WaterOver ? *WaterOver : Water, ShiftHeight);
		}
		return SampleMaterialMix(Sample, Altitude, Continentalness, Conditioning, WaterOver);
	}
	// The mix, and the rock the relief exposes: the material generation writes on its underside or a rock face here (the
	// surface's material read at the underside depth, FVoxelRelief3D::MaterialDepthVoxels), never a fixed id. With biomes
	// both come from one climate and blend (QuerySurfaceMaterialMix's material at a depth: QuerySurfaceConditions' bits);
	// without, the mix and the material by depth are two cheap reads. GetFarFieldRelief holds on heightmap worlds alone.
	const FVoxelWaterLevels& Over = WaterOver ? *WaterOver : Water;
	FVoxelSurfaceMaterialMix Mix;
	uint8 Rock = 0;
	if (Biomes.bIsValid)
	{
		FVoxelWaterSample Column;
		const bool bWater = Over.Sample(FVector(Sample.XY.X, Sample.XY.Y, Altitude), Column);
		Mix = FVoxelSurfaceQuery::QuerySurfaceMaterialMix(static_cast<float>(Sample.XY.X), static_cast<float>(Sample.XY.Y), Altitude, Biomes, WorldSeed,
			bWater, static_cast<float>(Column.SurfaceLevel), Conditioning, &Rock, VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS, VoxelSize,
			RavineLayerShiftVoxels(Sample.XY.X, Sample.XY.Y, ShiftHeight));
	}
	else
	{
		Mix = SampleMaterialMixXY(Sample.XY.X, Sample.XY.Y, Altitude, Conditioning, Over, ShiftHeight);
		uint8 Biome = 0;
		SampleConditionsXY(Sample.XY.X, Sample.XY.Y, Altitude, Rock, Biome, Conditioning, Over, ShiftHeight, VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS);
	}
	if (Rock == Mix.Materials[0])
	{
		// The surface is that rock already
		return Mix;
	}
	// Its share in proportion to the column's amplitude; it takes the second place when that is empty or holds less
	const float RockWeight = Relief->FarFieldRockShare * FMath::Min(ReliefAmplitude / Relief->Amplitude, 1.0f);
	if (Mix.Materials[1] == Mix.Materials[0] || RockWeight > Mix.Weight)
	{
		Mix.Materials[1] = Rock;
		Mix.Weight = RockWeight;
	}
	return Mix;
}

// ==================== FVoxelFarField: statics ====================

bool FVoxelFarField::IsBelowHorizon(const FVector& Center, double OccluderRadius, const FVector& Camera, const FVector& CapDirection,
	double CapAngle, double TopRadius)
{
	const FVector ToCamera = Camera - Center;
	const double CameraDistance = ToCamera.Size();
	if (OccluderRadius <= 0.0 || CameraDistance <= OccluderRadius)
	{
		return false;
	}
	// The camera sees the occluding sphere out to the angle where its line of sight grazes it; a top at TopRadius stays in
	// view for as much again past that.
	const double CameraAngle = FMath::Acos(FMath::Clamp(OccluderRadius / CameraDistance, -1.0, 1.0));
	const double TopAngle = TopRadius > OccluderRadius ? FMath::Acos(FMath::Clamp(OccluderRadius / TopRadius, -1.0, 1.0)) : 0.0;
	const double Angle = VoxelFarFieldPrivate::AngleBetween(ToCamera / CameraDistance, CapDirection);
	return Angle - CapAngle > CameraAngle + TopAngle;
}

bool FVoxelFarField::ShouldDrawSea(double SeaRadius, double MaxSag, int32 MinSegments, int32 MaxSegments)
{
	if (SeaRadius <= 0.0)
	{
		return false;
	}
	const int32 Segments = FVoxelPlanetOcean::ChooseSegments(SeaRadius, MaxSag, MinSegments, MaxSegments);
	return FVoxelPlanetOcean::MeasureMaxSag(SeaRadius, Segments) > MaxSag;
}

// ==================== FVoxelFarFieldFrame ====================

FVoxelFarFieldSample FVoxelFarFieldFrame::SampleOf(const FVoxelFarFieldPatchKey& Key, double FU, double FV) const
{
	FVoxelFarFieldSample Sample;
	if (Settings.bHeightmap)
	{
		Sample.XY = Key.GetPoint2D(Settings.GridOrigin, Settings.GetRootTileSize(), FU, FV);
		return Sample;
	}
	Sample.Direction = Key.GetDirection(FU, FV);
	return Sample;
}

FVoxelFarFieldSample FVoxelFarFieldFrame::SampleAt(const FVector& WorldPoint, bool bNormalize) const
{
	FVoxelFarFieldSample Sample;
	if (Settings.bHeightmap)
	{
		Sample.XY = FVector2D(WorldPoint.X, WorldPoint.Y);
		return Sample;
	}
	Sample.Direction = bNormalize ? (WorldPoint - Settings.Center).GetSafeNormal() : WorldPoint - Settings.Center;
	return Sample;
}

FVoxelFarFieldSample FVoxelFarFieldFrame::Normalized(const FVoxelFarFieldSample& Sample) const
{
	if (Settings.bHeightmap)
	{
		return Sample;
	}
	return FVoxelFarFieldSample::OfDirection(Sample.Direction.GetSafeNormal());
}

FVector FVoxelFarFieldFrame::PointAt(const FVoxelFarFieldSample& Sample, double Altitude, double Sink) const
{
	if (Settings.bHeightmap)
	{
		return FVector(Sample.XY.X, Sample.XY.Y, Altitude - Sink);
	}
	return Settings.Center + Sample.Direction * (Settings.Radius + Altitude - Sink);
}

double FVoxelFarFieldFrame::ErrorAt(const FVector& DrawnPoint, double Altitude, double Sink) const
{
	if (Settings.bHeightmap)
	{
		return FMath::Abs(DrawnPoint.Z - (Altitude - Sink));
	}
	return FMath::Abs(FVector::Dist(DrawnPoint, Settings.Center) - (Settings.Radius + Altitude - Sink));
}

FVector FVoxelFarFieldFrame::OriginOf(const FVoxelFarFieldPatchKey& Key, const FVoxelFarFieldSurface& Surface, const FVoxelConditioning& Conditioning) const
{
	const FVoxelFarFieldSample Centre = SampleOf(Key, 0.5, 0.5);
	if (Settings.bHeightmap)
	{
		return FVector(Centre.XY.X, Centre.XY.Y, Surface.SampleAltitude(Centre, Conditioning));
	}
	return Settings.Center + Centre.Direction * Settings.Radius;
}

FVector FVoxelFarFieldFrame::GetFaceTangent(const FVoxelFarFieldPatchKey& Key) const
{
	if (Settings.bHeightmap)
	{
		return FVector::ForwardVector;
	}
	FVector FaceN, FaceT, FaceB;
	FVoxelCubeSphere::GetFaceAxes(Key.Face, FaceN, FaceT, FaceB);
	return FaceT;
}

bool FVoxelFarFieldFrame::HasSea() const
{
	return Settings.bSea && (Settings.bHeightmap || Settings.SeaRadius > 0.0);
}

double FVoxelFarFieldFrame::GetSeaAltitude() const
{
	return Settings.bHeightmap ? Settings.SeaZ : Settings.SeaRadius - Settings.Radius;
}

FVector FVoxelFarFieldFrame::SeaPointAt(const FVoxelFarFieldSample& Sample) const
{
	if (Settings.bHeightmap)
	{
		return FVector(Sample.XY.X, Sample.XY.Y, Settings.SeaZ);
	}
	return Settings.Center + Sample.Direction * Settings.SeaRadius;
}

double FVoxelFarFieldFrame::SeaSagAt(const FVector& DrawnMiddle) const
{
	// The sag at the drawn diagonal's middle, its deepest point under the sphere (a plane has none).
	if (Settings.bHeightmap)
	{
		return 0.0;
	}
	return Settings.SeaRadius - FVector::Dist(DrawnMiddle, Settings.Center);
}

FVector2f FVoxelFarFieldFrame::FSeaUV::At(const FVoxelFarFieldSample& Sample, int32 I, int32 J, int32 Q) const
{
	if (bHeightmap)
	{
		return FVector2f(static_cast<float>(Sample.XY.X / VoxelDiv), static_cast<float>(Sample.XY.Y / VoxelDiv));
	}
	return FVector2f(
		static_cast<float>((UVMin.X + UVSize * I / Q) * Scale - Offset.X),
		static_cast<float>((UVMin.Y + UVSize * J / Q) * Scale - Offset.Y));
}

FVoxelFarFieldFrame::FSeaUV FVoxelFarFieldFrame::MakeSeaUV(const FVoxelFarFieldPatchKey& Key) const
{
	// UV0 counts voxels of arc along the face as the sea sphere's does, less a whole number of Period per patch: the
	// pattern continues across patches and the floats stay small at any radius. On a heightmap world (WM-MP1) it is world
	// X and Y over the voxel size as the tiles' and the far ocean's (one seamless pattern across the three).
	FSeaUV UV;
	UV.bHeightmap = Settings.bHeightmap;
	UV.VoxelDiv = FMath::Max(Settings.VoxelSize, 1.0);
	if (!Settings.bHeightmap)
	{
		UV.UVMin = Key.GetUVMin();
		UV.UVSize = Key.GetUVSize();
	}
	UV.Scale = UE_DOUBLE_PI / 4.0 * Settings.SeaRadius / FMath::Max(Settings.VoxelSize, 1.0);
	constexpr double Period = 1024.0;
	UV.Offset = FVector2D(
		FMath::FloorToDouble((UV.UVMin.X + 0.5 * UV.UVSize) * UV.Scale / Period) * Period,
		FMath::FloorToDouble((UV.UVMin.Y + 0.5 * UV.UVSize) * UV.Scale / Period) * Period);
	return UV;
}

bool FVoxelFarFieldFrame::IsUnderSea(const FVector& Camera) const
{
	if (Settings.bHeightmap)
	{
		return Camera.Z < Settings.SeaZ;
	}
	return FVector::DistSquared(Camera, Settings.Center) < Settings.SeaRadius * Settings.SeaRadius;
}

FVoxelFarFieldFootprint FVoxelFarFieldFrame::MakeFootprint(const FVoxelFarFieldPatchKey& Key) const
{
	FVoxelFarFieldFootprint Footprint;
	if (Settings.bHeightmap)
	{
		// No cap on a heightmap world: the patch's footprint box is its extent.
		Footprint.Box = Key.GetBox2D(Settings.GridOrigin, Settings.GetRootTileSize());
		return Footprint;
	}
	// The cap: its centre direction and the largest angle from it to a corner (the patch is bounded by great-circle arcs,
	// so a corner is its farthest point).
	Footprint.CapDirection = Key.GetDirection(0.5, 0.5);
	Footprint.CapAngle = 0.0;
	for (int32 Corner = 0; Corner < 4; ++Corner)
	{
		const FVector CornerDirection = Key.GetDirection(Corner & 1, Corner >> 1);
		Footprint.CapAngle = FMath::Max(Footprint.CapAngle, VoxelFarFieldPrivate::AngleBetween(Footprint.CapDirection, CornerDirection));
	}
	return Footprint;
}

FVoxelFarFieldRegion FVoxelFarFieldFrame::RegionOf(const FVoxelFarFieldFootprint& Footprint) const
{
	FVoxelFarFieldRegion Region;
	if (Settings.bHeightmap)
	{
		Region.Box = Footprint.Box;
		return Region;
	}
	Region.bCap = true;
	Region.Direction = Footprint.CapDirection;
	Region.AngularRadius = Footprint.CapAngle;
	return Region;
}

FVoxelFarFieldRegion FVoxelFarFieldFrame::RegionOfZone(const FVoxelConditioningZone& Zone) const
{
	FVoxelFarFieldRegion Region;
	if (Settings.bHeightmap)
	{
		if (!Zone.IsRadial())
		{
			const FVector2D Reach(Zone.InnerRadius + Zone.FalloffWidth);
			Region.Box = FBox2D(Zone.Center - Reach, Zone.Center + Reach);
		}
		return Region;
	}
	if (Zone.IsRadial() && Settings.Radius > 0.0)
	{
		Region.bCap = true;
		Region.Direction = Zone.Direction;
		Region.AngularRadius = (Zone.InnerRadius + Zone.FalloffWidth) / Settings.Radius;
	}
	return Region;
}

FVoxelFarFieldRegion FVoxelFarFieldFrame::RegionOfLine(const FVoxelConditioningLine& Line) const
{
	FVoxelFarFieldRegion Region;
	if (Settings.bHeightmap)
	{
		// Invalid for a planet line or an empty one.
		Region.Box = Line.GetBounds2D();
		return Region;
	}
	if (Settings.Radius > 0.0 && Line.GetCap(Settings.Radius, Region.Direction, Region.AngularRadius))
	{
		Region.bCap = true;
	}
	return Region;
}

bool FVoxelFarFieldFrame::Intersects(const FVoxelFarFieldFootprint& Footprint, const FVoxelFarFieldRegion& Region) const
{
	if (Settings.bHeightmap)
	{
		return Region.Box.bIsValid && Footprint.Box.Intersect(Region.Box);
	}
	return Region.bCap && VoxelFarFieldPrivate::AngleBetween(Footprint.CapDirection, Region.Direction) <= Footprint.CapAngle + Region.AngularRadius;
}

bool FVoxelFarFieldFrame::TakesZones(const FVoxelFarFieldFootprint& Footprint) const
{
	if (Settings.bHeightmap)
	{
		return Footprint.Box.GetSize().X <= Settings.ZoneGatherMax;
	}
	return Footprint.CapAngle <= Settings.ZoneGatherMax;
}

double FVoxelFarFieldFrame::LeastLineHalfWidth(int32 Level) const
{
	return FVoxelConditioningLine::CoarseHalfWidthPerSpacing * Settings.GetPatchArc(Level) / FMath::Max(Settings.PatchQuads, 2);
}

FVoxelFarFieldRegion FVoxelFarFieldFrame::GrownBy(const FVoxelFarFieldRegion& Region, double Distance) const
{
	FVoxelFarFieldRegion Grown = Region;
	if (Grown.bCap)
	{
		Grown.AngularRadius += Distance / FMath::Max(Settings.Radius, 1.0);
	}
	else if (Grown.Box.bIsValid)
	{
		Grown.Box = Grown.Box.ExpandBy(Distance);
	}
	return Grown;
}

bool FVoxelFarFieldFrame::GetColumn(const FVoxelFarFieldFootprint& Footprint, FIntPoint& OutColumn) const
{
	if (!Settings.bHeightmap)
	{
		return false;
	}
	const FVector2D Centre = Footprint.Box.GetCenter();
	OutColumn = FIntPoint(FMath::FloorToInt32((Centre.X - Settings.GridOrigin.X) / Settings.ChunkWorldSize),
		FMath::FloorToInt32((Centre.Y - Settings.GridOrigin.Y) / Settings.ChunkWorldSize));
	return true;
}

FVoxelFarFieldFrame::FGround FVoxelFarFieldFrame::GroundOf(const FVector& Viewer, double GroundRadius) const
{
	FGround Ground;
	Ground.Radius = GroundRadius;
	Ground.XY = FVector2D(Viewer.X, Viewer.Y);
	Ground.Direction = (Viewer - Settings.Center).GetSafeNormal();
	if (Ground.Direction.IsNearlyZero())
	{
		Ground.Direction = FVector::UpVector;
	}
	return Ground;
}

double FVoxelFarFieldFrame::GroundDistanceMin(const FGround& Ground, const FVoxelFarFieldFootprint& Footprint) const
{
	if (Settings.bHeightmap)
	{
		return VoxelFarFieldPrivate::DistanceToBoxMin(Ground.XY, Footprint.Box);
	}
	const double Angle = VoxelFarFieldPrivate::AngleBetween(Ground.Direction, Footprint.CapDirection) - Footprint.CapAngle;
	return Ground.Radius * FMath::Max(Angle, 0.0);
}

double FVoxelFarFieldFrame::GroundDistanceMax(const FGround& Ground, const FVoxelFarFieldFootprint& Footprint) const
{
	if (Settings.bHeightmap)
	{
		return VoxelFarFieldPrivate::DistanceToBoxMax(Ground.XY, Footprint.Box);
	}
	return Ground.Radius * (VoxelFarFieldPrivate::AngleBetween(Ground.Direction, Footprint.CapDirection) + Footprint.CapAngle);
}

double FVoxelFarFieldFrame::CameraDistanceMin(const FVector& Camera, const FVoxelFarFieldFootprint& Footprint) const
{
	if (Settings.bHeightmap)
	{
		return VoxelFarFieldPrivate::DistanceToBoxMin(FVector2D(Camera.X, Camera.Y), Footprint.Box);
	}
	const FVector CapPoint = Settings.Center + Footprint.CapDirection * Settings.Radius;
	return FMath::Max(FVector::Dist(Camera, CapPoint) - Footprint.CapAngle * Settings.Radius, 0.0);
}

bool FVoxelFarFieldFrame::IsCulled(const FVector& Camera, const FVoxelFarFieldFootprint& Footprint, float MaxAltitude) const
{
	if (Settings.bHeightmap)
	{
		// A plane has no horizon: a patch is culled past the far distance from the camera, and on a bounded world when its
		// footprint lies wholly outside the world's box (the sea in the box's corners past an island's circle stays: the
		// far ocean's open sea starts at the box).
		if (Settings.FarDistance > 0.0 && CameraDistanceMin(Camera, Footprint) > Settings.FarDistance)
		{
			return true;
		}
		const FBox2D Bounds = VoxelFarFieldPrivate::BoundsBox(Settings.Bounds);
		return Bounds.bIsValid && !Bounds.Intersect(Footprint.Box);
	}
	double Top = Settings.Radius + MaxAltitude;
	if (Settings.bSea)
	{
		Top = FMath::Max(Top, Settings.SeaRadius);
	}
	return FVoxelFarField::IsBelowHorizon(Settings.Center, Settings.Radius + Settings.MinAltitude - Settings.Sink, Camera,
		Footprint.CapDirection, Footprint.CapAngle, Top);
}

double FVoxelFarFieldFrame::CullMargin(const FVector& Camera, const FVoxelFarFieldFootprint& Footprint, float MaxAltitude, bool& bOutAngle) const
{
	if (Settings.bHeightmap)
	{
		// IsCulled's far distance against the camera's distance along the plane, which a camera move changes by at most the
		// move; the world's box is fixed.
		bOutAngle = false;
		return Settings.FarDistance > 0.0 ? FMath::Abs(CameraDistanceMin(Camera, Footprint) - Settings.FarDistance) : UE_DOUBLE_BIG_NUMBER;
	}
	// IsBelowHorizon's test, its two sides apart: the angle from the camera's direction to the cap's edge, against the angle
	// the camera sees the occluder out to and the cap's top past it.
	bOutAngle = true;
	const double Occluder = Settings.Radius + Settings.MinAltitude - Settings.Sink;
	if (Occluder <= 0.0)
	{
		return UE_DOUBLE_BIG_NUMBER;
	}
	const FVector ToCamera = Camera - Settings.Center;
	const double CameraDistance = ToCamera.Size();
	if (CameraDistance <= Occluder)
	{
		return 0.0;
	}
	double Top = Settings.Radius + MaxAltitude;
	if (Settings.bSea)
	{
		Top = FMath::Max(Top, Settings.SeaRadius);
	}
	const double CameraAngle = FMath::Acos(FMath::Clamp(Occluder / CameraDistance, -1.0, 1.0));
	const double TopAngle = Top > Occluder ? FMath::Acos(FMath::Clamp(Occluder / Top, -1.0, 1.0)) : 0.0;
	const double Angle = VoxelFarFieldPrivate::AngleBetween(ToCamera / CameraDistance, Footprint.CapDirection);
	return FMath::Abs(Angle - Footprint.CapAngle - (CameraAngle + TopAngle));
}

double FVoxelFarFieldFrame::HorizonDrift(const FVector& From, double Move) const
{
	if (Settings.bHeightmap || Move <= 0.0)
	{
		return 0.0;
	}
	const double Occluder = Settings.Radius + Settings.MinAltitude - Settings.Sink;
	if (Occluder <= 0.0)
	{
		return 0.0;
	}
	const double Distance = (From - Settings.Center).Size();
	if (Distance - Move <= Occluder)
	{
		return UE_DOUBLE_BIG_NUMBER;
	}
	// The camera's direction turns by at most asin(Move / Distance); the horizon's angle acos(Occluder / distance) rises with
	// the distance, which lies within Move of Distance.
	const double Turn = FMath::Asin(FMath::Min(Move / Distance, 1.0));
	const double Here = FMath::Acos(FMath::Clamp(Occluder / Distance, -1.0, 1.0));
	const double Rise = FMath::Acos(FMath::Clamp(Occluder / (Distance + Move), -1.0, 1.0)) - Here;
	const double Fall = Here - FMath::Acos(FMath::Clamp(Occluder / (Distance - Move), -1.0, 1.0));
	return Turn + FMath::Max(Rise, Fall);
}

double FVoxelFarFieldFrame::GroundMargin(const FGround& Ground, double Distance, double Threshold) const
{
	const double Margin = FMath::Abs(Distance - Threshold);
	return Settings.bHeightmap ? Margin : Margin / FMath::Max(Ground.Radius, 1.0);
}

double FVoxelFarFieldFrame::GroundMove(const FGround& From, const FGround& To, double ThresholdMax) const
{
	if (Settings.bHeightmap)
	{
		return FVector2D::Distance(From.XY, To.XY);
	}
	// A distance over the ground radius is an angle the directions' angle moves; a threshold over it moves with the radius.
	return VoxelFarFieldPrivate::AngleBetween(From.Direction, To.Direction)
		+ ThresholdMax * FMath::Abs(1.0 / FMath::Max(To.Radius, 1.0) - 1.0 / FMath::Max(From.Radius, 1.0));
}

bool FVoxelFarFieldFrame::GetRootKeys(const FVector& Camera, TArray<FVoxelFarFieldPatchKey>& OutKeys) const
{
	if (!Settings.bHeightmap)
	{
		for (int32 Face = 0; Face < 6; ++Face)
		{
			OutKeys.Add(FVoxelFarFieldPatchKey(Face, 0, 0, 0));
		}
		return true;
	}
	const double RootTileSize = Settings.GetRootTileSize();
	if (RootTileSize <= 0.0)
	{
		return false;
	}
	// The root tiles wanted: those overlapping the square of FarDistance about the camera, and on a bounded world only those
	// overlapping the world's box. Without either limit, the tile under the camera alone.
	const FVector2D CameraXY(Camera.X, Camera.Y);
	FBox2D Region(ForceInit);
	if (Settings.FarDistance > 0.0)
	{
		Region = FBox2D(CameraXY - FVector2D(Settings.FarDistance), CameraXY + FVector2D(Settings.FarDistance));
	}
	const FBox2D Bounds = VoxelFarFieldPrivate::BoundsBox(Settings.Bounds);
	if (Bounds.bIsValid)
	{
		if (Region.bIsValid)
		{
			Region = FBox2D(FVector2D::Max(Region.Min, Bounds.Min), FVector2D::Min(Region.Max, Bounds.Max));
			Region.bIsValid = Region.Min.X <= Region.Max.X && Region.Min.Y <= Region.Max.Y;
		}
		else
		{
			Region = Bounds;
		}
	}
	if (!Region.bIsValid && Settings.FarDistance <= 0.0 && !Bounds.bIsValid)
	{
		Region = FBox2D(CameraXY, CameraXY);
	}
	if (!Region.bIsValid)
	{
		return true;
	}
	const FVector2D GridXY(Settings.GridOrigin.X, Settings.GridOrigin.Y);
	int32 X0 = FMath::FloorToInt32((Region.Min.X - GridXY.X) / RootTileSize);
	int32 Y0 = FMath::FloorToInt32((Region.Min.Y - GridXY.Y) / RootTileSize);
	int32 X1 = FMath::FloorToInt32((Region.Max.X - GridXY.X) / RootTileSize);
	int32 Y1 = FMath::FloorToInt32((Region.Max.Y - GridXY.Y) / RootTileSize);
	// A bound on the tree count (a far distance many times a root tile): the nearest tiles to the camera.
	constexpr int32 MaxRootsPerAxis = 64;
	const int32 CameraX = FMath::FloorToInt32((CameraXY.X - GridXY.X) / RootTileSize);
	const int32 CameraY = FMath::FloorToInt32((CameraXY.Y - GridXY.Y) / RootTileSize);
	if (X1 - X0 + 1 > MaxRootsPerAxis)
	{
		X0 = FMath::Max(X0, CameraX - MaxRootsPerAxis / 2);
		X1 = FMath::Min(X1, X0 + MaxRootsPerAxis - 1);
	}
	if (Y1 - Y0 + 1 > MaxRootsPerAxis)
	{
		Y0 = FMath::Max(Y0, CameraY - MaxRootsPerAxis / 2);
		Y1 = FMath::Min(Y1, Y0 + MaxRootsPerAxis - 1);
	}
	// Nearest tiles first: a root leaves a hole until it is built, and the build requests take their order from here
	// only through their distance (RequestBuild), so the order of the visits does not matter for drawing.
	for (int32 Y = Y0; Y <= Y1; ++Y)
	{
		for (int32 X = X0; X <= X1; ++X)
		{
			OutKeys.Add(FVoxelFarFieldPatchKey(FVoxelFarFieldPatchKey::HeightmapFace, 0, X, Y));
		}
	}
	return true;
}

bool FVoxelFarFieldFrame::RootKeyOf(const FVoxelFarFieldSample& Sample, FVoxelFarFieldPatchKey& OutKey) const
{
	if (!Settings.bHeightmap)
	{
		const FVoxelSurfaceCoord Coord = FVoxelCubeSphere::DirectionToSurface(Sample.Direction);
		OutKey = FVoxelFarFieldPatchKey(Coord.Face, 0, 0, 0);
		return true;
	}
	const double RootTileSize = Settings.GetRootTileSize();
	if (RootTileSize <= 0.0)
	{
		return false;
	}
	const double LocalX = (Sample.XY.X - Settings.GridOrigin.X) / RootTileSize;
	const double LocalY = (Sample.XY.Y - Settings.GridOrigin.Y) / RootTileSize;
	OutKey = FVoxelFarFieldPatchKey(FVoxelFarFieldPatchKey::HeightmapFace, 0, FMath::FloorToInt32(LocalX), FMath::FloorToInt32(LocalY));
	return true;
}

FVoxelFarFieldPatchKey FVoxelFarFieldFrame::ChildKeyOf(const FVoxelFarFieldPatchKey& Key, const FVoxelFarFieldSample& Sample) const
{
	// The child holding the sample: the cell indices at the next level.
	const int32 ChildLevel = Key.Level + 1;
	if (Settings.bHeightmap)
	{
		const double RootTileSize = Settings.GetRootTileSize();
		const double LocalX = (Sample.XY.X - Settings.GridOrigin.X) / RootTileSize;
		const double LocalY = (Sample.XY.Y - Settings.GridOrigin.Y) / RootTileSize;
		const double Cells = static_cast<double>(1ll << ChildLevel);
		return FVoxelFarFieldPatchKey(Key.Face, ChildLevel, FMath::FloorToInt32(LocalX * Cells), FMath::FloorToInt32(LocalY * Cells));
	}
	const FVoxelSurfaceCoord Coord = FVoxelCubeSphere::DirectionToSurface(Sample.Direction);
	const double ChildSize = 2.0 / static_cast<double>(1ll << ChildLevel);
	const int32 Cells = 1 << ChildLevel;
	const int32 X = FMath::Clamp(FMath::FloorToInt32((Coord.UV.X + 1.0) / ChildSize), 0, Cells - 1);
	const int32 Y = FMath::Clamp(FMath::FloorToInt32((Coord.UV.Y + 1.0) / ChildSize), 0, Cells - 1);
	return FVoxelFarFieldPatchKey(Key.Face, ChildLevel, X, Y);
}

void FVoxelFarField::BuildPatch(const FVoxelFarFieldSettings& Settings, const FVoxelFarFieldSurface& Surface,
	const FVoxelConditioning& Conditioning, const FVoxelFarFieldPatchKey& Key, FVoxelFarFieldPatchMesh& Out, const FVoxelWaterLevels* WaterOver)
{
	using namespace VoxelFarFieldPrivate;
	const double StartTime = FPlatformTime::Seconds();

	Out = FVoxelFarFieldPatchMesh();
	Out.Key = Key;
	Out.ZoneCount = Conditioning.Zones.Num();
	Out.LineCount = Conditioning.Lines.Num();

	const int32 Q = FMath::Max(Settings.PatchQuads, 2);
	const int32 Row = Q + 1;
	const double Sink = Settings.Sink;
	const bool bEdgeLeaf = Key.Level >= Settings.EdgeLevel;
	// The surface frame (code review CR2, STREAM-18): a planet's sphere, or a heightmap world's plane (WM-MP1: the patch a
	// tile of the XY plane, the surface the generated height, local up +Z, the "altitude" of a sample its world Z).
	// Everything below reads the surface through it and never asks which it is.
	const FVoxelFarFieldFrame Frame(Settings);
	Out.Origin = Frame.OriginOf(Key, Surface, Conditioning);
	const FVector Origin = Out.Origin;

	// The grid with one ring of samples past the patch's edges (G x G, index -1 .. Q + 1): the normals' central differences
	// at the edges then match the neighbour's of the same level.
	const int32 G = Q + 3;
	auto GridIndex = [G](int32 I, int32 J) { return (I + 1) + (J + 1) * G; };
	TArray<FVoxelFarFieldSample> Samples; // each grid point's sample: local up (the radial direction; +Z on a heightmap world) and its (X, Y)
	TArray<double> Altitudes;
	TArray<float> Continentalness;
	Samples.SetNum(G * G);
	Altitudes.SetNumUninitialized(G * G);
	Continentalness.SetNumUninitialized(G * G);
	// The 3D relief where the far field reads it (D224 (a)): every altitude the patch samples is the relief's mean surface,
	// from the column's amplitude and the bias (with a bias of 0, the height), and each vertex keeps its column's amplitude for its
	// material's share of rock. On a block world a patch whose vertices resolve the relief takes the made top of each column
	// instead (D435). Without it (a planet, no relief, a smooth world's relief with no rock share and no bias) no amplitude
	// is computed and every sample is SampleAltitude's, as before. Asked once: every sample of the build is read with this
	// answer, also when the development switch changes meanwhile.
	const FVoxelRelief3DParams* Relief = Surface.GetFarFieldRelief();
	const double VertexSpacing = Settings.GetPatchArc(Key.Level) / Q;
	const bool bMadeTop = Relief && Surface.bBlockSurface && FVoxelRelief3D::Resolves(*Relief, VertexSpacing);
	const bool bReliefMoves = Relief && (bMadeTop || Relief->Bias != 0.0f);
	const bool bRockShare = Relief && Relief->FarFieldRockShare > 0.0f;
	TArray<float> Amplitudes;
	if (Relief)
	{
		Amplitudes.SetNumZeroed(G * G);
	}
	// On a block world with the relief, each grid column's generated height, which a ravine's layer shift is worked out from
	// (a smooth world's from the altitude); on the made top also how far that lies from the height's block top
	const bool bBlockRelief = Relief && Surface.bBlockSurface;
	TArray<float> Heights;
	TArray<double> TopOffsets;
	if (bBlockRelief)
	{
		Heights.SetNumUninitialized(G * G);
	}
	if (bMadeTop)
	{
		TopOffsets.SetNumUninitialized(G * G);
	}
	// A terrain altitude, counting the column amplitudes it computes (SampleTerrainAltitude's rule: for a made top, with the
	// bias, or asked for with a rock share)
	auto TerrainAltitude = [&](const FVoxelFarFieldSample& Sample, float* OutContinentalness, float* OutAmplitude, float* OutHeight = nullptr)
	{
		Out.ReliefColumnSamples += bReliefMoves || (bRockShare && OutAmplitude) ? 1 : 0;
		return static_cast<double>(Surface.SampleTerrainAltitudeWith(Relief, Sample, Conditioning, WaterOver, OutContinentalness, OutAmplitude, VertexSpacing, OutHeight));
	};
	for (int32 J = -1; J <= Q + 1; ++J)
	{
		for (int32 I = -1; I <= Q + 1; ++I)
		{
			const int32 Index = GridIndex(I, J);
			const FVoxelFarFieldSample Sample = Frame.SampleOf(Key, static_cast<double>(I) / Q, static_cast<double>(J) / Q);
			float Cont = 0.0f;
			Samples[Index] = Sample;
			// The ring past the edges serves the normals alone: no material there, so no amplitude unless the bias needs one
			const bool bVertex = I >= 0 && I <= Q && J >= 0 && J <= Q;
			Altitudes[Index] = TerrainAltitude(Sample, &Cont, Relief && bVertex ? &Amplitudes[Index] : nullptr, bBlockRelief ? &Heights[Index] : nullptr);
			if (bMadeTop)
			{
				TopOffsets[Index] = Altitudes[Index] - FVoxelBlockSurface::BlockTopForHeight(Heights[Index], Surface.WorldOrigin.Z, Surface.VoxelSize);
			}
			Continentalness[Index] = Cont;
		}
	}
	// The analytic surface (for normals) and the drawn, sunk one, in double.
	auto SurfacePoint = [&](int32 I, int32 J)
	{
		const int32 Index = GridIndex(I, J);
		return Frame.PointAt(Samples[Index], Altitudes[Index]);
	};
	auto DrawnPoint = [&](int32 I, int32 J)
	{
		const int32 Index = GridIndex(I, J);
		return Frame.PointAt(Samples[Index], Altitudes[Index], Sink);
	};

	// Normals from the grid; materials and biomes at the patch's vertices.
	TArray<FVector3f> Normals;
	TArray<uint8> Materials;
	TArray<uint8> Biomes;
	TArray<FVoxelSurfaceMaterialMix> Mixes; // G45: each vertex's material mix, which the quads blend
	Normals.SetNumUninitialized(Row * Row);
	Materials.SetNumUninitialized(Row * Row);
	Biomes.SetNumUninitialized(Row * Row);
	Mixes.SetNum(Row * Row);
	Out.MinAltitude = TNumericLimits<float>::Max();
	Out.MaxAltitude = TNumericLimits<float>::Lowest();
	for (int32 J = 0; J <= Q; ++J)
	{
		for (int32 I = 0; I <= Q; ++I)
		{
			const int32 Index = GridIndex(I, J);
			const FVector DU = SurfacePoint(I + 1, J) - SurfacePoint(I - 1, J);
			const FVector DV = SurfacePoint(I, J + 1) - SurfacePoint(I, J - 1);
			FVector Normal = FVector::CrossProduct(DU, DV).GetSafeNormal();
			if (Normal.IsNearlyZero() || FVector::DotProduct(Normal, Samples[Index].Direction) <= 0.0)
			{
				Normal = Samples[Index].Direction;
			}
			Normals[I + J * Row] = FVector3f(Normal);
			FVoxelSurfaceMaterialMix& Mix = Mixes[I + J * Row];
			Mix = Surface.SampleTerrainMaterialMixWith(Relief, Samples[Index], static_cast<float>(Altitudes[Index]), Continentalness[Index],
				Relief ? Amplitudes[Index] : 0.0f, &Conditioning, WaterOver, bBlockRelief ? &Heights[Index] : nullptr);
			Materials[I + J * Row] = Mix.Materials[0];
			Biomes[I + J * Row] = Mix.BiomeID;
			Out.MinAltitude = FMath::Min(Out.MinAltitude, static_cast<float>(Altitudes[Index]));
			Out.MaxAltitude = FMath::Max(Out.MaxAltitude, static_cast<float>(Altitudes[Index]));
		}
	}

	// The quads' centres: the drawn triangles' shared diagonal (A-D) against the surface there (the error), the dips the sea
	// test needs, and the surface chunks between the vertices. Nothing is drawn at a centre, so on the made top no column is
	// walked there: the height's block top is read, moved by the quad's four corners' mean offset of the made top from it.
	// With no relief on the corners that is the height's block top, as on a block world without the relief.
	TArray<double> CentreAltitudes;
	CentreAltitudes.SetNumUninitialized(Q * Q);
	TSet<FIntVector> SurfaceChunks;
	auto ChunkOf = [&Settings](const FVector& Point)
	{
		const FVector Local = (Point - Settings.GridOrigin) / FMath::Max(Settings.ChunkWorldSize, 1.0);
		return FIntVector(FMath::FloorToInt32(Local.X), FMath::FloorToInt32(Local.Y), FMath::FloorToInt32(Local.Z));
	};
	for (int32 J = 0; J < Q; ++J)
	{
		for (int32 I = 0; I < Q; ++I)
		{
			const FVector A = DrawnPoint(I, J);
			const FVector D = DrawnPoint(I + 1, J + 1);
			const FVector Middle = (A + D) * 0.5;
			const FVoxelFarFieldSample MiddleSample = Frame.SampleAt(Middle);
			double Altitude;
			double Lowest;
			if (bMadeTop)
			{
				const double HeightTop = Surface.SampleAltitude(MiddleSample, Conditioning);
				Altitude = HeightTop + 0.25 * (TopOffsets[GridIndex(I, J)] + TopOffsets[GridIndex(I + 1, J)]
					+ TopOffsets[GridIndex(I, J + 1)] + TopOffsets[GridIndex(I + 1, J + 1)]);
				// The relief fades out towards the sea: a dip under it is the height's
				Lowest = FMath::Min(HeightTop, Altitude);
			}
			else
			{
				Altitude = TerrainAltitude(MiddleSample, nullptr, nullptr);
				Lowest = Altitude;
			}
			Out.Error = FMath::Max(Out.Error, Frame.ErrorAt(Middle, Altitude, Sink));
			const FVector MiddleSurface = Frame.PointAt(MiddleSample, Altitude);
			CentreAltitudes[I + J * Q] = Lowest;
			Out.MinAltitude = FMath::Min(Out.MinAltitude, static_cast<float>(Altitude));
			Out.MaxAltitude = FMath::Max(Out.MaxAltitude, static_cast<float>(Altitude));
			if (bEdgeLeaf)
			{
				SurfaceChunks.Add(ChunkOf(MiddleSurface));
			}
		}
	}
	if (bEdgeLeaf)
	{
		// Every vertex's chunk, and the chunks a vertex spacing away along each axis: a chunk the surface passes through
		// between vertices is caught too, so a patch does not hide over a chunk that is not drawn. The limit is a step in the
		// natural ground of more than a spacing between two vertices: a chunk in the middle of it can be missed.
		const double Reach = Settings.GetPatchArc(Key.Level) / Q;
		for (int32 J = 0; J <= Q; ++J)
		{
			for (int32 I = 0; I <= Q; ++I)
			{
				const FVector Point = SurfacePoint(I, J);
				SurfaceChunks.Add(ChunkOf(Point));
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					FVector Offset = FVector::ZeroVector;
					Offset[Axis] = Reach;
					SurfaceChunks.Add(ChunkOf(Point + Offset));
					SurfaceChunks.Add(ChunkOf(Point - Offset));
				}
			}
		}
		// Between two vertices a made top can stand anywhere in the relief's reach of the height, far over or under both: a
		// patch with relief on it waits for every layer that reach crosses at each vertex and a spacing beside it. The voxel
		// window keeps a column's natural surface range, the reach in it, and a chunk and a half past it, so it loads them all
		// but where conditioning moves the ground more than a chunk and a half less a spacing. The limit above, a step in the
		// natural ground, holds here too: it can leave a chunk out of the ones waited for, not out of the ones loaded.
		if (bMadeTop && Amplitudes.ContainsByPredicate([](float Amplitude) { return Amplitude > 0.0f; }))
		{
			for (int32 J = 0; J <= Q; ++J)
			{
				for (int32 I = 0; I <= Q; ++I)
				{
					const int32 Index = GridIndex(I, J);
					const FVector2D& XY = Samples[Index].XY;
					const double Low = Heights[Index] - Relief->ReachBelow() - Reach;
					const double High = Heights[Index] + Relief->ReachAbove() + Surface.VoxelSize + Reach;
					for (const FVector2D& Beside : { FVector2D(0.0, 0.0), FVector2D(Reach, 0.0), FVector2D(-Reach, 0.0), FVector2D(0.0, Reach), FVector2D(0.0, -Reach) })
					{
						FIntVector Chunk = ChunkOf(FVector(XY + Beside, Low));
						const int32 Top = ChunkOf(FVector(XY + Beside, High)).Z;
						for (; Chunk.Z <= Top; ++Chunk.Z)
						{
							SurfaceChunks.Add(Chunk);
						}
					}
				}
			}
		}
		Out.SurfaceChunks = SurfaceChunks.Array();
	}

	// Skirts: deep enough to close the gap to the same edge drawn by a coarser neighbour (every 2^D-th of this patch's edge
	// vertices joined by chords, D up to SkirtLevels) and to a finer one (the surface between this patch's edge vertices,
	// sampled 2^SkirtLevels times finer).
	// A made top is not walked for a skirt: nothing is drawn there, and the walk bounds it. The first solid layer lies within
	// the column's reach of its height, FVoxelRelief3D::Reach of the amplitude, itself at most AmplitudeBoundAt, so the made
	// top lies within that reach and a block of the height's block top. A finer neighbour's surface between two of this
	// patch's edge vertices is then no farther from their chord than the height's block top there plus as much.
	// A patch on the mean surface's block top adds the same: the made top lies within the amplitude and a block of that one,
	// the noise being within one of its mean, and the reach is at least the amplitude.
	const int32 Fine = 1 << FMath::Clamp(Settings.SkirtLevels, 0, 5);
	const bool bFinerMadeTop = Relief && Surface.bBlockSurface && FVoxelRelief3D::Resolves(*Relief, VertexSpacing / Fine);
	const FVoxelWaterLevels& SkirtWater = WaterOver ? *WaterOver : Surface.Water;
	double CoarseGap = 0.0;
	double FineGap = 0.0;
	for (int32 Edge = 0; Edge < 4; ++Edge)
	{
		// Edge vertex k (0..Q) and its grid indices: 0 = J 0, 1 = I Q, 2 = J Q, 3 = I 0.
		auto EdgeIJ = [Edge, Q](int32 K, int32& OutI, int32& OutJ)
		{
			switch (Edge)
			{
			case 0: OutI = K; OutJ = 0; break;
			case 1: OutI = Q; OutJ = K; break;
			case 2: OutI = K; OutJ = Q; break;
			default: OutI = 0; OutJ = K; break;
			}
		};
		TArray<FVector, TInlineAllocator<65>> EdgePoints;
		for (int32 K = 0; K <= Q; ++K)
		{
			int32 I, J;
			EdgeIJ(K, I, J);
			EdgePoints.Add(DrawnPoint(I, J));
		}
		for (int32 Level = 1; Level <= Settings.SkirtLevels; ++Level)
		{
			const int32 Step = 1 << Level;
			if (Step > Q)
			{
				break;
			}
			for (int32 K0 = 0; K0 + Step <= Q; K0 += Step)
			{
				for (int32 K = K0 + 1; K < K0 + Step; ++K)
				{
					CoarseGap = FMath::Max(CoarseGap, ChordGap(EdgePoints[K], EdgePoints[K0], EdgePoints[K0 + Step],
						static_cast<double>(K - K0) / Step));
				}
			}
		}
		if (Fine > 1)
		{
			for (int32 K = 0; K < Q; ++K)
			{
				int32 I0, J0, I1, J1;
				EdgeIJ(K, I0, J0);
				EdgeIJ(K + 1, I1, J1);
				for (int32 S = 1; S < Fine; ++S)
				{
					const double T = static_cast<double>(S) / Fine;
					const double FU = (FMath::Lerp(static_cast<double>(I0), static_cast<double>(I1), T)) / Q;
					const double FV = (FMath::Lerp(static_cast<double>(J0), static_cast<double>(J1), T)) / Q;
					const FVoxelFarFieldSample Sample = Frame.SampleOf(Key, FU, FV);
					const double Altitude = bMadeTop ? static_cast<double>(Surface.SampleAltitude(Sample, Conditioning)) : TerrainAltitude(Sample, nullptr, nullptr);
					double Gap = ChordGap(Frame.PointAt(Sample, Altitude, Sink), EdgePoints[K], EdgePoints[K + 1], T);
					if (bFinerMadeTop)
					{
						const float Bound = FVoxelRelief3D::AmplitudeBoundAt(*Surface.WorldMode,
							FVoxelBlockSurface::ColumnCorner(Sample.XY.X, Surface.WorldOrigin.X, Surface.VoxelSize),
							FVoxelBlockSurface::ColumnCorner(Sample.XY.Y, Surface.WorldOrigin.Y, Surface.VoxelSize), &Conditioning, SkirtWater);
						Gap += Bound > 0.0f ? FVoxelRelief3D::Reach(*Relief, Bound) + Settings.VoxelSize : 0.0;
					}
					FineGap = FMath::Max(FineGap, Gap);
				}
			}
		}
	}
	// A patch on the made top can meet a coarser one on the mean surface's block top (FVoxelRelief3D::Resolves ends within the
	// levels a neighbour may be apart). The coarser one's chord is this patch's with each end moved from the made top to the
	// mean surface's block top, at most as far as the largest such distance on this patch's edges, whose vertices it shares.
	if (bMadeTop && Fine > 1 && !FVoxelRelief3D::Resolves(*Relief, VertexSpacing * Fine))
	{
		double Apart = 0.0;
		for (int32 K = 0; K <= Q; ++K)
		{
			for (const int32 Index : { GridIndex(K, 0), GridIndex(Q, K), GridIndex(K, Q), GridIndex(0, K) })
			{
				Apart = FMath::Max(Apart, FMath::Abs(Altitudes[Index] - FVoxelBlockSurface::BlockTopForHeight(
					FVoxelRelief3D::MeanSurfaceZ(*Relief, Heights[Index], Amplitudes[Index]), Surface.WorldOrigin.Z, Surface.VoxelSize)));
			}
		}
		CoarseGap += Apart;
	}
	const double SkirtDepth = FMath::Max(CoarseGap, FineGap);
	// A little more than the largest gap, and never less than a sliver of the vertex spacing.
	const double Spacing = Settings.GetPatchArc(Key.Level) / Q;
	Out.SkirtDepth = SkirtDepth * 1.25 + FMath::Max(1.0, 0.02 * Spacing);

	// ---- The terrain surface: one material and biome per quad, a grid vertex per (material, biome) it touches ----
	const FVector FaceT = Frame.GetFaceTangent(Key);

	FVoxelFarFieldSection& Terrain = Out.Terrain;
	const int32 ExpectedVertices = Row * Row + 4 * Q * 4;
	Terrain.Positions.Reserve(ExpectedVertices);
	Terrain.Normals.Reserve(ExpectedVertices);
	Terrain.Tangents.Reserve(ExpectedVertices);
	Terrain.UV0.Reserve(ExpectedVertices);
	Terrain.UV1.Reserve(ExpectedVertices);
	Terrain.Colors.Reserve(ExpectedVertices);
	Terrain.Triangles.Reserve(Q * Q * 6 + 4 * Q * 12);

	FBox Bounds(ForceInit);
	// Colour: R the quad's second material (the material itself without one), G the biome, A 255 less the second's weight
	// at the vertex (G45; 255 = none, as every voxel chunk vertex).
	auto AddVertex = [&](FVoxelFarFieldSection& Section, const FVector& WorldPoint, const FVector3f& Normal, const FVector& Direction,
		const FVector2f& UV0, uint8 Material, uint8 Biome, uint8 Secondary, float SecondaryWeight)
	{
		const int32 Index = Section.Positions.Num();
		Section.Positions.Add(FVector3f(WorldPoint - Origin));
		Section.Normals.Add(Normal);
		Section.Tangents.Add(FVector3f((FaceT - FVector::DotProduct(FaceT, Direction) * Direction).GetSafeNormal()));
		Section.UV0.Add(UV0);
		Section.UV1.Add(FVector2f(static_cast<float>(Material), 0.0f));
		const uint8 Alpha = static_cast<uint8>(255 - FMath::Clamp(FMath::RoundToInt32(SecondaryWeight * 255.0f), 0, 255));
		Section.Colors.Add(FColor(Secondary, Biome, 0, Alpha));
		Bounds += WorldPoint;
		return Index;
	};
	// A terrain vertex as the voxel vertex factory presents one (FVoxelLocalVertex::FromVoxelVertex with the planet's radial
	// face up, VoxelSceneProxy's ConvertVertex): the tangent cross(Z, N) (X at the poles), and UV1.y the face type against
	// local up (0 top, 1 side, 2 bottom). The terrain material's shading reads both, and the far field must shade as the
	// voxel surface it continues (a different tangent frame drew it visibly darker at the window's edge).
	auto AddTerrainVertex = [&](const FVector& WorldPoint, const FVector3f& Normal, const FVector& Direction, const FVector2f& UV0,
		uint8 Material, uint8 Biome, uint8 Secondary, float SecondaryWeight)
	{
		const int32 Index = AddVertex(Terrain, WorldPoint, Normal, Direction, UV0, Material, Biome, Secondary, SecondaryWeight);
		const FVector3f Reference = FMath::Abs(Normal.Z) < 0.999f ? FVector3f(0.0f, 0.0f, 1.0f) : FVector3f(1.0f, 0.0f, 0.0f);
		Terrain.Tangents[Index] = FVector3f::CrossProduct(Reference, Normal).GetSafeNormal();
		const float Along = FVector3f::DotProduct(Normal, FVector3f(Direction));
		Terrain.UV1[Index].Y = Along > 0.7f ? 0.0f : (Along < -0.7f ? 2.0f : 1.0f);
		return Index;
	};
	// The terrain's UV0 as the voxel meshers make it (FVoxelCPUDualContourMesher::EmitVertex): the position projected on the
	// plane of the normal's dominant axis, in voxels, here relative to the patch's origin so the values stay small (the
	// absolute face coordinate in voxels reaches 1e6 on a 1,000 km planet, where a float keeps 1/16 of a texture tile).
	const double InvVoxel = 1.0 / FMath::Max(Settings.VoxelSize, 1.0);
	auto TerrainUV0 = [&](const FVector& WorldPoint, const FVector3f& Normal)
	{
		const FVector Local = (WorldPoint - Origin) * InvVoxel;
		const float AX = FMath::Abs(Normal.X), AY = FMath::Abs(Normal.Y), AZ = FMath::Abs(Normal.Z);
		if (AZ >= AX && AZ >= AY)
		{
			return FVector2f(static_cast<float>(Local.X), static_cast<float>(Local.Y));
		}
		if (AX >= AY)
		{
			return FVector2f(static_cast<float>(Local.Y), static_cast<float>(Local.Z));
		}
		return FVector2f(static_cast<float>(Local.X), static_cast<float>(Local.Z));
	};

	// Quad keys: the material (bits 0-7), the second material (8-15) and the biome (16-23). Without the blend the most common
	// (material, biome) of the corners, its second material itself. With it (G45) the two largest shares of the corners'
	// mixes, and the most common biome.
	auto PackKey = [](uint8 Material, uint8 Secondary, uint8 Biome)
	{
		return static_cast<uint32>(Material) | (static_cast<uint32>(Secondary) << 8) | (static_cast<uint32>(Biome) << 16);
	};
	auto KeyMaterial = [](uint32 Key) { return static_cast<uint8>(Key & 0xFF); };
	auto KeySecondary = [](uint32 Key) { return static_cast<uint8>((Key >> 8) & 0xFF); };
	auto KeyBiome = [](uint32 Key) { return static_cast<uint8>((Key >> 16) & 0xFF); };
	// A vertex mix's share of a material.
	auto ShareOf = [](const FVoxelSurfaceMaterialMix& Mix, uint8 Material)
	{
		const float Second = Mix.Materials[1] != Mix.Materials[0] ? Mix.Weight : 0.0f;
		return (Mix.Materials[0] == Material ? 1.0f - Second : 0.0f) + (Mix.Materials[1] == Material && Mix.Materials[1] != Mix.Materials[0] ? Second : 0.0f);
	};
	TArray<uint32> QuadKeys;
	QuadKeys.SetNumUninitialized(Q * Q);
	for (int32 J = 0; J < Q; ++J)
	{
		for (int32 I = 0; I < Q; ++I)
		{
			const int32 Corners[4] = { I + J * Row, (I + 1) + J * Row, I + (J + 1) * Row, (I + 1) + (J + 1) * Row };
			// The corners' shares per material; the largest two.
			uint8 Candidates[8];
			float Totals[8];
			int32 Num = 0;
			auto Add = [&](uint8 Material, float Share)
			{
				if (Share <= 0.0f)
				{
					return;
				}
				int32 Slot = 0;
				while (Slot < Num && Candidates[Slot] != Material)
				{
					++Slot;
				}
				if (Slot == Num)
				{
					Candidates[Num] = Material;
					Totals[Num] = 0.0f;
					++Num;
				}
				Totals[Slot] += Share;
			};
			uint16 BiomeKeys[4];
			for (int32 c = 0; c < 4; ++c)
			{
				const FVoxelSurfaceMaterialMix& Mix = Mixes[Corners[c]];
				Add(Mix.Materials[0], ShareOf(Mix, Mix.Materials[0]));
				if (Mix.Materials[1] != Mix.Materials[0])
				{
					Add(Mix.Materials[1], ShareOf(Mix, Mix.Materials[1]));
				}
				BiomeKeys[c] = Mix.BiomeID;
			}
			int32 First = 0;
			for (int32 k = 1; k < Num; ++k)
			{
				First = Totals[k] > Totals[First] ? k : First;
			}
			int32 Second = -1;
			for (int32 k = 0; k < Num; ++k)
			{
				if (k != First && (Second < 0 || Totals[k] > Totals[Second]))
				{
					Second = k;
				}
			}
			const uint8 Primary = Num > 0 ? Candidates[First] : Materials[Corners[0]];
			const uint8 Secondary = Second >= 0 ? Candidates[Second] : Primary;
			QuadKeys[I + J * Q] = PackKey(Primary, Secondary, static_cast<uint8>(BiomeKeys[MajorityOfFour(BiomeKeys)]));
		}
	}
	// The second material's weight at a grid vertex for a quad's pair: its share of the pair in the vertex's mix.
	auto CornerWeight = [&](int32 I, int32 J, uint32 QuadKey)
	{
		const uint8 Primary = KeyMaterial(QuadKey);
		const uint8 Secondary = KeySecondary(QuadKey);
		if (Primary == Secondary)
		{
			return 0.0f;
		}
		const FVoxelSurfaceMaterialMix& Mix = Mixes[I + J * Row];
		const float P = ShareOf(Mix, Primary);
		const float S = ShareOf(Mix, Secondary);
		return (P + S) > 0.0f ? S / (P + S) : 0.0f;
	};
	// Grid vertex variants: quad key -> vertex index.
	struct FVariant
	{
		uint32 Key;
		int32 Index;
	};
	TArray<TArray<FVariant, TInlineAllocator<2>>> Variants;
	Variants.SetNum(Row * Row);
	auto GetVertex = [&](int32 I, int32 J, uint32 QuadKey)
	{
		TArray<FVariant, TInlineAllocator<2>>& List = Variants[I + J * Row];
		for (const FVariant& Variant : List)
		{
			if (Variant.Key == QuadKey)
			{
				return Variant.Index;
			}
		}
		const int32 GridIdx = GridIndex(I, J);
		const FVector Point = DrawnPoint(I, J);
		const int32 Index = AddTerrainVertex(Point, Normals[I + J * Row], Samples[GridIdx].Direction, TerrainUV0(Point, Normals[I + J * Row]),
			KeyMaterial(QuadKey), KeyBiome(QuadKey), KeySecondary(QuadKey), CornerWeight(I, J, QuadKey));
		List.Add({ QuadKey, Index });
		return Index;
	};
	for (int32 J = 0; J < Q; ++J)
	{
		for (int32 I = 0; I < Q; ++I)
		{
			const uint32 QuadKey = QuadKeys[I + J * Q];
			// Corners A (i, j), B (i+1, j), D (i+1, j+1), C (i, j+1) run counter-clockwise seen from outside (T x B = N); UE's
			// front faces take them as (A, D, B), (A, C, D), as the sea sphere's quads do.
			const int32 A = GetVertex(I, J, QuadKey);
			const int32 B = GetVertex(I + 1, J, QuadKey);
			const int32 Cc = GetVertex(I, J + 1, QuadKey);
			const int32 D = GetVertex(I + 1, J + 1, QuadKey);
			Terrain.Triangles.Append({ A, D, B, A, Cc, D });
		}
	}
	Out.TerrainSurfaceVertices = Terrain.Positions.Num();

	// Skirts: each edge dropped along local down by SkirtDepth, both windings, in the material of the quad each segment hangs
	// from. The top is the surface's own vertices; a bottom vertex is shared by the segments of one material either side.
	TMap<uint64, int32> SkirtBottoms;
	auto GetBottom = [&](int32 I, int32 J, uint32 QuadKey)
	{
		const uint64 BottomKey = (static_cast<uint64>(I + J * Row) << 32) | QuadKey;
		if (const int32* Found = SkirtBottoms.Find(BottomKey))
		{
			return *Found;
		}
		const int32 GridIdx = GridIndex(I, J);
		const FVector Point = DrawnPoint(I, J) - Samples[GridIdx].Direction * Out.SkirtDepth;
		const int32 Index = AddTerrainVertex(Point, Normals[I + J * Row], Samples[GridIdx].Direction, TerrainUV0(Point, Normals[I + J * Row]),
			KeyMaterial(QuadKey), KeyBiome(QuadKey), KeySecondary(QuadKey), CornerWeight(I, J, QuadKey));
		SkirtBottoms.Add(BottomKey, Index);
		return Index;
	};
	for (int32 Edge = 0; Edge < 4; ++Edge)
	{
		for (int32 K = 0; K < Q; ++K)
		{
			int32 I0, J0, I1, J1, QI, QJ;
			switch (Edge)
			{
			case 0: I0 = K; J0 = 0; I1 = K + 1; J1 = 0; QI = K; QJ = 0; break;
			case 1: I0 = Q; J0 = K; I1 = Q; J1 = K + 1; QI = Q - 1; QJ = K; break;
			case 2: I0 = K; J0 = Q; I1 = K + 1; J1 = Q; QI = K; QJ = Q - 1; break;
			default: I0 = 0; J0 = K; I1 = 0; J1 = K + 1; QI = 0; QJ = K; break;
			}
			const uint32 QuadKey = QuadKeys[QI + QJ * Q];
			const int32 T0 = GetVertex(I0, J0, QuadKey);
			const int32 T1 = GetVertex(I1, J1, QuadKey);
			const int32 B0 = GetBottom(I0, J0, QuadKey);
			const int32 B1 = GetBottom(I1, J1, QuadKey);
			Terrain.Triangles.Append({ T0, T1, B1, T0, B1, B0, T0, B1, T1, T0, B0, B1 });
		}
	}

	// ---- The sea: at the sea radius, over the cells whose terrain lies near or under it ----
	// The sea is a smooth sphere: a coarser grid than the terrain's (SeaQuads a side, SeaStep terrain quads to a cell) sags
	// under a uu where it is close and keeps the sea's vertices a sixteenth of the terrain's. A cell is drawn when any terrain
	// quad in it reaches near or under the sea. On a heightmap world (WM-MP1) the sea is the WaterLevel plane, where the
	// water tiles lie. The sea's points and UVs are the frame's (FVoxelFarFieldFrame::SeaPointAt, MakeSeaUV).
	if (Frame.HasSea())
	{
		const double SeaAltitude = Frame.GetSeaAltitude();
		const FVoxelFarFieldFrame::FSeaUV SeaUV = Frame.MakeSeaUV(Key);
		const int32 SeaStep = FMath::Max(1, Q / FMath::Clamp(FVoxelFarFieldSettings::SeaQuads, 1, Q));
		const uint8 SeaMaterial = FVoxelPlanetOcean::WaterMaterialID;
		TArray<int32> SeaVertex;
		SeaVertex.Init(INDEX_NONE, Row * Row);
		FVoxelFarFieldSection& Sea = Out.Sea;
		auto GetSeaVertex = [&](int32 I, int32 J)
		{
			int32& Index = SeaVertex[I + J * Row];
			if (Index == INDEX_NONE)
			{
				const FVoxelFarFieldSample& Sample = Samples[GridIndex(I, J)];
				Index = AddVertex(Sea, Frame.SeaPointAt(Sample), FVector3f(Sample.Direction), Sample.Direction, SeaUV.At(Sample, I, J, Q),
					SeaMaterial, 0, SeaMaterial, 0.0f);
			}
			return Index;
		};
		bool bAnyLand = false;
		for (int32 J0 = 0; J0 < Q; J0 += SeaStep)
		{
			for (int32 I0 = 0; I0 < Q; I0 += SeaStep)
			{
				const int32 I1 = FMath::Min(I0 + SeaStep, Q);
				const int32 J1 = FMath::Min(J0 + SeaStep, Q);
				bool bWet = false;
				for (int32 J = J0; J < J1; ++J)
				{
					for (int32 I = I0; I < I1; ++I)
					{
						const double Lowest = FMath::Min(
							FMath::Min(FMath::Min(Altitudes[GridIndex(I, J)], Altitudes[GridIndex(I + 1, J)]),
								FMath::Min(Altitudes[GridIndex(I, J + 1)], Altitudes[GridIndex(I + 1, J + 1)])),
							CentreAltitudes[I + J * Q]);
						const double Highest = FMath::Max(
							FMath::Max(Altitudes[GridIndex(I, J)], Altitudes[GridIndex(I + 1, J)]),
							FMath::Max(Altitudes[GridIndex(I, J + 1)], Altitudes[GridIndex(I + 1, J + 1)]));
						bAnyLand |= Highest - Sink > SeaAltitude;
						bWet |= Lowest - Sink < SeaAltitude + Settings.SeaMargin;
					}
				}
				if (!bWet)
				{
					continue;
				}
				const int32 A = GetSeaVertex(I0, J0);
				const int32 B = GetSeaVertex(I1, J0);
				const int32 Cc = GetSeaVertex(I0, J1);
				const int32 D = GetSeaVertex(I1, J1);
				Sea.Triangles.Append({ A, D, B, A, Cc, D });
				// The sag at the drawn diagonal's middle, its deepest point under the sphere (a plane has none).
				const FVector Middle = (FVector(Sea.Positions[A]) + FVector(Sea.Positions[D])) * 0.5 + Origin;
				Out.SeaSag = FMath::Max(Out.SeaSag, Frame.SeaSagAt(Middle));
			}
		}
		Out.bHasSea = Sea.Triangles.Num() > 0;
		Out.bHasLand = bAnyLand;
	}

	Out.BoundsCenter = Bounds.IsValid ? Bounds.GetCenter() : Origin;
	Out.BoundsRadius = Bounds.IsValid ? Bounds.GetExtent().Size() : 0.0;
	Out.BuildMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
}

// ==================== FVoxelFarField ====================

FVoxelFarField::FVoxelFarField() = default;

FVoxelFarField::~FVoxelFarField()
{
	Reset();
}

void FVoxelFarField::Initialize(const FVoxelFarFieldSettings& InSettings, TSharedPtr<const FVoxelFarFieldSurface> InSurface)
{
	Reset();
	Settings = InSettings;
	Settings.PatchQuads = FMath::Clamp(Settings.PatchQuads, 2, 64);
	Settings.EdgeLevel = FMath::Clamp(Settings.EdgeLevel, 0, 27);
	Settings.SkirtLevels = FMath::Clamp(Settings.SkirtLevels, 0, 5);
	Frame = FVoxelFarFieldFrame(Settings);
	Surface = MoveTemp(InSurface);
}

void FVoxelFarField::Reset()
{
	Patches.Reset();
	Roots.Reset();
	// Builds in flight finish into the old sink, which goes when they let it go.
	Sink = MakeShared<FBuildSink, ESPMode::ThreadSafe>();
	Requests.Reset();
	BuiltThisUpdate.Reset();
	PendingBuildCount = 0;
	BuildsInFlight = 0;
	DrawnPatchCount = 0;
	BuiltSinceRead = 0;
	MeshMemoryBytes = 0;
	bHasLastCamera = false;
	Surface.Reset();
	ChunkPatches.Reset();
	DrawnPatches.Reset();
	CoveredTrackedSince = 0;
	bSettled = false;
	bInvalidated = true;
	bLastUpdateSkipped = false;
	++SettleEpoch;
	SubtreesSkipped = 0;
	PatchesSkipped = 0;
}

FVoxelFarField::FPatchState* FVoxelFarField::FindPatchMutable(uint64 PackedKey)
{
	TUniquePtr<FPatchState>* Found = Patches.Find(PackedKey);
	return Found ? Found->Get() : nullptr;
}

const FVoxelFarField::FPatchState* FVoxelFarField::FindPatch(uint64 PackedKey) const
{
	const TUniquePtr<FPatchState>* Found = Patches.Find(PackedKey);
	return Found ? Found->Get() : nullptr;
}

FVoxelFarField::FPatchState& FVoxelFarField::GetOrAddPatch(const FVoxelFarFieldPatchKey& Key)
{
	TUniquePtr<FPatchState>& Slot = Patches.FindOrAdd(Key.Pack());
	if (!Slot)
	{
		Slot = MakeUnique<FPatchState>();
		Slot->Key = Key;
		static_cast<FVoxelFarFieldFootprint&>(*Slot) = Frame.MakeFootprint(Key);
		++SelectionChanges;
	}
	return *Slot;
}

void FVoxelFarField::RemovePatch(uint64 PackedKey)
{
	if (TUniquePtr<FPatchState>* Found = Patches.Find(PackedKey))
	{
		UnindexChunks(**Found);
		Patches.Remove(PackedKey);
		++SelectionChanges;
	}
}

void FVoxelFarField::ForEachPatch(TFunctionRef<void(const FPatchState&)> VisitPatch) const
{
	for (const TPair<uint64, TUniquePtr<FPatchState>>& Pair : Patches)
	{
		VisitPatch(*Pair.Value);
	}
}

const FVoxelFarField::FPatchState* FVoxelFarField::FindDrawnPatchAt(const FVector& WorldPoint, bool bTerrainOnly) const
{
	return FindDrawnPatch(Frame.SampleAt(WorldPoint, /*bNormalize*/ false), bTerrainOnly);
}

const FVoxelFarField::FPatchState* FVoxelFarField::FindDrawnPatch(const FVoxelFarFieldSample& Sample, bool bTerrainOnly) const
{
	const FVoxelFarFieldSample Lookup = Frame.Normalized(Sample);
	FVoxelFarFieldPatchKey Key;
	if (!Frame.RootKeyOf(Lookup, Key))
	{
		return nullptr;
	}
	while (true)
	{
		const FPatchState* Patch = FindPatch(Key.Pack());
		if (!Patch)
		{
			return nullptr;
		}
		if (Patch->bDrawTerrain || (!bTerrainOnly && Patch->bDrawSea))
		{
			return Patch;
		}
		if (!Patch->bHasChildren)
		{
			return nullptr;
		}
		Key = Frame.ChildKeyOf(Key, Lookup);
	}
}

void FVoxelFarField::ReleaseMesh(uint64 PackedKey)
{
	if (FPatchState* Patch = FindPatchMutable(PackedKey))
	{
		if (Patch->Mesh.IsValid())
		{
			MeshMemoryBytes -= static_cast<int64>(Patch->Mesh->GetAllocatedSize());
			Patch->Mesh.Reset();
		}
	}
}

void FVoxelFarField::InvalidateRegion(const FVoxelFarFieldRegion& Region)
{
	if (!Region.IsValid())
	{
		return;
	}
	// Where a block world's patches read the 3D relief, a zone reaches the columns a voxel round it and a body of water those
	// within the relief's water margin of it (the patch gathers over as much, LaunchBuilds).
	const FVoxelRelief3DParams* Relief = Surface.IsValid() && Surface->bBlockSurface ? Surface->GetFarFieldRelief() : nullptr;
	const double ReliefReach = Relief ? FMath::Max(static_cast<double>(Relief->WaterMargin), Settings.VoxelSize) : 0.0;
	for (TPair<uint64, TUniquePtr<FPatchState>>& Pair : Patches)
	{
		FPatchState& Patch = *Pair.Value;
		// A patch takes a line as at least its least half width wide, so it is changed that far outside the line's reach.
		if (Patch.bBuilt && Frame.TakesZones(Patch)
			&& Frame.Intersects(Patch, Frame.GrownBy(Region, Frame.LeastLineHalfWidth(Patch.Key.Level) + ReliefReach)))
		{
			Patch.bDirty = true;
			bInvalidated = true;
		}
	}
}

double FVoxelFarField::GetGroundDistanceMin(const FPatchState& Patch) const
{
	return Frame.GroundDistanceMin(Ground, Patch);
}

double FVoxelFarField::GetGroundDistanceMax(const FPatchState& Patch) const
{
	return Frame.GroundDistanceMax(Ground, Patch);
}

bool FVoxelFarField::IsEdgePatch(const FPatchState& Patch) const
{
	return View.EdgeRadius > 0.0 && GetGroundDistanceMin(Patch) < View.EdgeRadius * (Patch.bHasChildren ? 1.1 : 1.0);
}

FIntVector FVoxelFarField::GetChunkOf(const FVector& WorldPoint) const
{
	const FVector Local = (WorldPoint - Settings.GridOrigin) / FMath::Max(Settings.ChunkWorldSize, 1.0);
	return FIntVector(FMath::FloorToInt32(Local.X), FMath::FloorToInt32(Local.Y), FMath::FloorToInt32(Local.Z));
}

bool FVoxelFarField::UpdateCovered(FPatchState& Patch)
{
	const bool bCovered = TestCovered(Patch);
	// G304: an answer the next version change tests again (a stale one, kept at this version, or one older than the changed
	// chunks' record) settles its subtree at this version only.
	if (Patch.bCoveredStale || Patch.CoveredVersion < CoveredTrackedSince)
	{
		Scan.bAtVersion = true;
	}
	// A covered edge patch hides (SetDrawn), and past the prebuild radius stands in without a mesh (IsLazy), once its chunks
	// have been drawn HideDelay: until then the rule is due at a later update, which a skip must not pass over (G293).
	if (bCovered && !(View.Time - Patch.CoveredSince >= View.HideDelay))
	{
		PendingHideFrom = FMath::Min(PendingHideFrom, Patch.CoveredSince);
	}
	return bCovered;
}

void FVoxelFarField::IndexChunks(FPatchState& Patch, const TArray<FIntVector>& Chunks)
{
	UnindexChunks(Patch);
	const uint64 Key = Patch.Key.Pack();
	Patch.IndexedChunks = Chunks;
	for (const FIntVector& Chunk : Patch.IndexedChunks)
	{
		ChunkPatches.FindOrAdd(Chunk).AddUnique(Key);
	}
	Patch.bChunksIndexed = true;
}

void FVoxelFarField::UnindexChunks(FPatchState& Patch)
{
	if (!Patch.bChunksIndexed)
	{
		return;
	}
	const uint64 Key = Patch.Key.Pack();
	for (const FIntVector& Chunk : Patch.IndexedChunks)
	{
		if (TArray<uint64, TInlineAllocator<2>>* Keys = ChunkPatches.Find(Chunk))
		{
			Keys->RemoveSingleSwap(Key, EAllowShrinking::No);
			if (Keys->Num() == 0)
			{
				ChunkPatches.Remove(Chunk);
			}
		}
	}
	Patch.IndexedChunks.Reset();
	Patch.bChunksIndexed = false;
}

void FVoxelFarField::MarkChangedChunks()
{
	if (View.ChunkStateVersion < 0)
	{
		return;
	}
	if (!View.ChangedChunks)
	{
		// Which chunks changed is not known: every answer worked out up to now is tested again at the next change of the
		// version, as before G293 (answers worked out in this update too: a change told to no one may follow them).
		CoveredTrackedSince = View.ChunkStateVersion + 1;
		return;
	}
	// Every chunk told, also at an unchanged version (the renderer's chunks and the loaded set move without it): a stale
	// answer is tested at the next change of the version, as the full walk tests every answer then.
	for (const FIntVector& Chunk : *View.ChangedChunks)
	{
		if (const TArray<uint64, TInlineAllocator<2>>* Keys = ChunkPatches.Find(Chunk))
		{
			for (const uint64 Key : *Keys)
			{
				if (FPatchState* Patch = FindPatchMutable(Key))
				{
					Patch->bCoveredStale = true;
					// Its cover is asked again at the next version change: the subtrees over it are walked (G304).
					Unsettle(Patch->Key);
				}
			}
		}
	}
}

bool FVoxelFarField::TestCovered(FPatchState& Patch)
{
	if (View.ChunkStateVersion >= 0 && Patch.CoveredVersion == View.ChunkStateVersion)
	{
		return Patch.bCovered;
	}
	// The chunk-state version moved, but no chunk under the patch changed state since its test (G293: the chunks that changed
	// are known since then, and none of its chunks is among them): its chunks are drawn as they were, and the test would give
	// its answer again. While the voxel window fills, the version moves every frame and every edge patch was tested again.
	const bool bKept = View.ChangedChunks != nullptr && View.ChunkStateVersion >= 0 && Patch.CoveredVersion >= 0
		&& Patch.CoveredVersion >= CoveredTrackedSince && !Patch.bCoveredStale;
	if (bKept && !View.bCheck)
	{
		Patch.CoveredVersion = View.ChunkStateVersion;
		++CoveredKept;
		return Patch.bCovered;
	}
	if (!Patch.bBuilt && Patch.SampleChunks.Num() == 0 && Surface.IsValid())
	{
		// The lazy test for an edge patch that is not built: the chunks at a 9 x 9 grid of its surface (spacing at most a
		// quarter of a chunk), without conditioning.
		const FVoxelConditioning NoConditioning;
		TSet<FIntVector> Chunks;
		for (int32 J = 0; J <= 8; ++J)
		{
			for (int32 I = 0; I <= 8; ++I)
			{
				const FVoxelFarFieldSample Sample = Frame.SampleOf(Patch.Key, I / 8.0, J / 8.0);
				Chunks.Add(GetChunkOf(Frame.PointAt(Sample, Surface->SampleAltitude(Sample, NoConditioning))));
			}
		}
		Patch.SampleChunks = Chunks.Array();
	}
	const TArray<FIntVector>& Chunks = Patch.bBuilt ? Patch.SurfaceChunks : Patch.SampleChunks;
	bool bCovered = Chunks.Num() > 0 && ChunkDrawn != nullptr;
	++CoveredTests;
	if (bCovered)
	{
		for (const FIntVector& Chunk : Chunks)
		{
			++CoveredChunkLookups;
			if (!(*ChunkDrawn)(Chunk))
			{
				bCovered = false;
				break;
			}
		}
	}
	CoveredChecks += bKept ? 1 : 0;
	if (bKept && bCovered != Patch.bCovered)
	{
		// The checking mode: the kept answer would have been wrong (a chunk under the patch changed without being told).
		++CoveredDifferences;
		UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.FarFieldCheck: the covered answer kept for %s was %d, its test gives %d (chunk-state version %lld, tested at %lld)"),
			*Patch.Key.ToString(), Patch.bCovered ? 1 : 0, bCovered ? 1 : 0, View.ChunkStateVersion, Patch.CoveredVersion);
	}
	if (bCovered != Patch.bCovered)
	{
		++SelectionChanges;
	}
	if (bCovered && !Patch.bCovered)
	{
		Patch.CoveredSince = View.Time;
	}
	if (!bCovered)
	{
		Patch.CoveredSince = -1.0;
	}
	Patch.bCovered = bCovered;
	Patch.CoveredVersion = View.ChunkStateVersion;
	Patch.bCoveredStale = false;
	// The chunks the test read, in the chunk index (once per chunk set: the samples', then the built patch's).
	if (!Patch.bChunksIndexed || Patch.IndexedChunks.Num() != Chunks.Num() || Patch.IndexedChunks != Chunks)
	{
		IndexChunks(Patch, Chunks);
	}
	return bCovered;
}

bool FVoxelFarField::IsCulled(const FPatchState& Patch) const
{
	return Frame.IsCulled(View.Camera, Patch, Patch.bBuilt ? Patch.MaxAltitude : Settings.MaxAltitude);
}

bool FVoxelFarField::WantsSplit(const FPatchState& Patch) const
{
	if (Patch.Key.Level >= Settings.EdgeLevel)
	{
		return false;
	}
	if (IsEdgePatch(Patch))
	{
		return true;
	}
	const double Distance = FMath::Max(FVector::Dist(View.Camera, Patch.BoundsCenter) - Patch.BoundsRadius, 1.0);
	double Error = Patch.Error;
	if (Settings.bSea && Patch.bHasSea)
	{
		Error = FMath::Max(Error, Patch.SeaSag);
	}
	const double Pixels = Error * View.PixelsPerRadian / Distance;
	return Pixels > View.MaxScreenError * (Patch.bHasChildren ? 0.7 : 1.0);
}

void FVoxelFarField::RequestBuild(FPatchState& Patch)
{
	if (Patch.bBuilding || (Patch.bResident && !Patch.bDirty))
	{
		return;
	}
	// Nearest first; a root leaves a hole until it is built, so roots go before everything. The root offset must leave the
	// distance its precision: 1e30 + a distance is 1e30 in a double, which sorted every non-root request alike, so with a
	// few builds a tick the patches under the camera could starve behind thousands of far ones (found on a plane, WM-MP1).
	const double Distance = Frame.CameraDistanceMin(View.Camera, Patch);
	Requests.Add({ Patch.Key.Pack(), (Patch.Key.Level == 0 ? 0.0 : 1.0e12) + Distance });
}

bool FVoxelFarField::IsLazy(FPatchState& Patch, const FPatchState& Parent)
{
	// An edge patch with nothing to draw stands in without a mesh: every chunk under it drawn, no sea, and not near the
	// window's edge (those are built while covered, ready for when their chunks unload).
	if (Patch.Key.Level < Settings.EdgeLevel || Patch.bResident)
	{
		return false;
	}
	bool bMayHaveSea = Settings.bSea && (Patch.bBuilt ? Patch.bHasSea : (Parent.bBuilt ? Parent.bHasSea : true));
	FIntPoint Column;
	if (bMayHaveSea && WaterTileQuery && Frame.GetColumn(Patch, Column))
	{
		// A heightmap column's water tile draws its sea: a covered edge patch over one has nothing to draw, sea included,
		// so it can be lazy (otherwise, released once hidden, it was built again a few seconds later and its parent stood
		// in over the window for the frames the build took, over and over while the viewer stood still).
		bMayHaveSea = !WaterTileQuery(Column);
		// A tile comes and goes with a chunk-state version change, not a changed chunk (G304).
		Scan.bAtVersion = true;
	}
	if (bMayHaveSea)
	{
		return false;
	}
	// Covered is enough wherever the patch lies (VP4); near the window's edge its build is requested meanwhile (Visit),
	// and nothing stands in for it in the meantime. Past the prebuild radius only once its chunks have been drawn
	// HideDelay: a chunk that has just appeared fades in over where the patch's mesh would be.
	const bool bCovered = UpdateCovered(Patch);
	if (bSubtreeRecord)
	{
		NoteGroundMargin(GetGroundDistanceMax(Patch), View.PrebuildRadius);
	}
	return bCovered && (GetGroundDistanceMax(Patch) < View.PrebuildRadius || View.Time - Patch.CoveredSince >= View.HideDelay);
}

bool FVoxelFarField::IsKeptBuilt(const FPatchState& Patch) const
{
	// Roots (the fallback of last resort) and edge patches near the window's edge (shown the moment their chunks unload).
	return Patch.Key.Level == 0
		|| (Patch.Key.Level >= Settings.EdgeLevel && GetGroundDistanceMin(Patch) < View.EdgeRadius
			&& GetGroundDistanceMax(Patch) >= View.PrebuildRadius);
}

void FVoxelFarField::SetDrawn(FPatchState& Patch)
{
	bool bTerrain = true;
	if (Patch.Key.Level >= Settings.EdgeLevel && UpdateCovered(Patch) && Patch.CoveredSince >= 0.0
		&& View.Time - Patch.CoveredSince >= View.HideDelay)
	{
		bTerrain = false;
	}
	Patch.bDrawTerrain = bTerrain;
	// On a heightmap world the water tiles draw the sea over the streamed columns (a planet has no tiles: the far field's
	// sea is the only one), so an edge patch's sea hides where its column's tile is drawn, and without a tile query with its
	// terrain (WM-MP1). The ring between the window's load and unload horizons holds chunks without tiles: its sea stays.
	bool bSea = Settings.bSea && Patch.bHasSea;
	FIntPoint Column;
	if (bSea && Patch.Key.Level >= Settings.EdgeLevel && Frame.GetColumn(Patch, Column))
	{
		bSea = WaterTileQuery ? !WaterTileQuery(Column) : bTerrain;
		if (WaterTileQuery)
		{
			Scan.bAtVersion = true; // a tile comes and goes with a chunk-state version change, not a changed chunk (G304)
		}
	}
	Patch.bDrawSea = bSea;
	if (Patch.bDrawTerrain || Patch.bDrawSea)
	{
		Patch.LastDrawnTime = View.Time;
	}
}

void FVoxelFarField::ClearDrawnSubtree(const FPatchState& Patch)
{
	if (!Patch.bHasChildren)
	{
		return;
	}
	for (int32 Index = 0; Index < 4; ++Index)
	{
		if (FPatchState* Child = FindPatchMutable(Patch.Key.GetChild(Index).Pack()))
		{
			// Drawn until now in this update (its visit drew it at this time; a settled subtree skipped kept its flags, G304).
			if (Child->bDrawTerrain || Child->bDrawSea)
			{
				Child->LastDrawnTime = View.Time;
			}
			Child->bDrawTerrain = false;
			Child->bDrawSea = false;
			Child->bSubtreeSettled = false;
			ClearDrawnSubtree(*Child);
		}
	}
}

void FVoxelFarField::ReleasePatch(FPatchState& Patch, FVoxelFarFieldChanges& OutChanges)
{
	if (!Patch.bResident)
	{
		return;
	}
	const uint64 Key = Patch.Key.Pack();
	// Built this update and gone already: the owner never sees it.
	if (BuiltThisUpdate.Remove(Key) > 0)
	{
		OutChanges.Built.Remove(Key);
	}
	else
	{
		OutChanges.Removed.Add(Key);
	}
	if (Patch.Mesh.IsValid())
	{
		MeshMemoryBytes -= static_cast<int64>(Patch.Mesh->GetAllocatedSize());
		Patch.Mesh.Reset();
	}
	Patch.bResident = false;
	Patch.bDrawTerrain = false;
	Patch.bDrawSea = false;
	Patch.bAppliedTerrain = false;
	Patch.bAppliedSea = false;
	++TotalReleased;
	++SelectionChanges;
	Unsettle(Patch.Key);
}

void FVoxelFarField::PruneChildren(FPatchState& Patch, FVoxelFarFieldChanges& OutChanges)
{
	if (!Patch.bHasChildren)
	{
		return;
	}
	for (int32 Index = 0; Index < 4; ++Index)
	{
		const uint64 ChildKey = Patch.Key.GetChild(Index).Pack();
		TUniquePtr<FPatchState>* Found = Patches.Find(ChildKey);
		if (!Found)
		{
			continue;
		}
		FPatchState& Child = **Found;
		PruneChildren(Child, OutChanges);
		ReleasePatch(Child, OutChanges);
		RemovePatch(ChildKey);
	}
	Patch.bHasChildren = false;
}

bool FVoxelFarField::VisitPatch(FPatchState& VisitedPatch, FVoxelFarFieldChanges& OutChanges)
{
	FPatchState* Patch = &VisitedPatch;
	++Scan.Patches;
	// A rebuild wanted or in flight: its subtree is not settled (G304).
	Scan.Pending += Patch->bDirty || Patch->bBuilding ? 1 : 0;
	Patch->bDrawTerrain = false;
	Patch->bDrawSea = false;
	const bool bCulledBefore = Patch->bCulled;
	Patch->bCulled = IsCulled(*Patch);
	SelectionChanges += Patch->bCulled != bCulledBefore ? 1 : 0;
	if (bSubtreeRecord)
	{
		ScanCull(*Patch);
	}
	if (Patch->bCulled)
	{
		PruneChildren(*Patch, OutChanges);
		// A root is built while culled too (F4.2), so after a teleport onto a face the camera never saw it stands in at once.
		if (Patch->Key.Level == 0)
		{
			RequestBuild(*Patch);
		}
		return true;
	}
	// Coming up over the horizon as the camera moves (VP4): nothing was drawn for it, so it waits for its build drawing
	// nothing (a stand-in would replace everything drawn under that ancestor, the horizon and the voxel window included).
	// After a cut (a teleport) it may lie in full view: the ancestor stands in as before, or there would be a hole.
	const bool bWaitsUndrawn = bCulledBefore && !bCameraCut;
	// An edge patch standing in without a mesh (its parent found it lazy this update: never built, or released while
	// covered) covers its area by drawing nothing; anything else unbuilt is built first.
	if (Patch->bLazy)
	{
		++CoveredEdgeVisits;
		if (bSubtreeRecord)
		{
			ScanEdgeRadii(*Patch);
		}
		// Near the window's edge it is wanted built for when its chunks unload (VP4): built meanwhile, still drawing nothing.
		if (IsKeptBuilt(*Patch))
		{
			RequestBuild(*Patch);
		}
		return true;
	}
	if (!Patch->bBuilt)
	{
		NoteUnready(*Patch);
		RequestBuild(*Patch);
		return bWaitsUndrawn;
	}
	if (Patch->bDirty && Patch->bResident)
	{
		RequestBuild(*Patch);
	}

	bool bSplit = WantsSplit(*Patch);
	if (bSubtreeRecord)
	{
		ScanSplit(*Patch);
	}
	bool bStandInOverWindow = false;
	if (!bSplit && Patch->bHasChildren && !Patch->bResident)
	{
		// Merging needs this patch's mesh back: its children keep drawing until it is built again.
		RequestBuild(*Patch);
		bSplit = true;
	}
	if (bSplit)
	{
		if (!Patch->bHasChildren)
		{
			for (int32 Index = 0; Index < 4; ++Index)
			{
				GetOrAddPatch(Patch->Key.GetChild(Index));
			}
			Patch->bHasChildren = true;
		}
		bool bCovered = true;
		const int64 CoveredEdgeVisitsBefore = CoveredEdgeVisits;
		for (int32 Index = 0; Index < 4; ++Index)
		{
			FPatchState* Child = FindPatchMutable(Patch->Key.GetChild(Index).Pack());
			if (!Child)
			{
				bCovered = false;
				++Scan.Pending;
				continue;
			}
			const bool bLazy = IsLazy(*Child, *Patch);
			SelectionChanges += bLazy != Child->bLazy ? 1 : 0;
			Child->bLazy = bLazy;
			bCovered &= Visit(Child->Key.Pack(), OutChanges);
		}
		if (bCovered)
		{
			return true;
		}
		// The subtree does not cover the area yet (builds in flight): this patch draws it, nothing under it does.
		ClearDrawnSubtree(*Patch);
		// Over edge patches the voxel chunks cover, the stand-in shows through the voxel terrain wherever its chords rise
		// over it (VP4).
		bStandInOverWindow = CoveredEdgeVisits > CoveredEdgeVisitsBefore;
	}
	else
	{
		PruneChildren(*Patch, OutChanges);
	}
	if (Patch->bResident)
	{
		SetDrawn(*Patch);
		if (Patch->Key.Level >= Settings.EdgeLevel && Patch->bCovered)
		{
			++CoveredEdgeVisits;
		}
		if (bStandInOverWindow && Patch->bDrawTerrain)
		{
			++StandInCount;
			StandInMinLevel = StandInMinLevel < 0 ? Patch->Key.Level : FMath::Min(StandInMinLevel, Patch->Key.Level);
		}
		return true;
	}
	NoteUnready(*Patch);
	RequestBuild(*Patch);
	return bWaitsUndrawn;
}

bool FVoxelFarField::Visit(uint64 PackedKey, FVoxelFarFieldChanges& OutChanges)
{
	FPatchState* Patch = FindPatchMutable(PackedKey);
	if (!Patch)
	{
		++Scan.Pending;
		return false;
	}
	if (!bSubtreeRecord)
	{
		return VisitPatch(*Patch, OutChanges);
	}
	// G304: a settled subtree whose decisions the camera and the viewer have not moved past selects what it did.
	const bool bMaySkip = CanSkipSubtree(*Patch);
	if (bMaySkip && !View.bCheck)
	{
		return SkipSubtree(*Patch);
	}
	// The checking mode visits it and compares with what the skip would have kept.
	const uint32 HashBefore = bMaySkip ? HashSubtree(*Patch) : 0;
	const bool bReturnKept = Patch->bSettledReturn;
	const int32 CoveredEdgeVisitsKept = Patch->SettledCoveredEdgeVisits;
	const int32 StandInsKept = Patch->SettledStandIns;

	// The subtree's own scan and counts, folded into the enclosing visit's after.
	const FSubtreeScan Outer = Scan;
	Scan = FSubtreeScan();
	const int32 SelectionBefore = SelectionChanges;
	const int32 RequestsBefore = Requests.Num();
	const int32 ChangesBefore = OutChanges.Built.Num() + OutChanges.Removed.Num();
	const int64 CoveredEdgeVisitsBefore = CoveredEdgeVisits;
	const int32 StandInsBefore = StandInCount;
	const int32 StandInMinOuter = StandInMinLevel;
	StandInMinLevel = -1;
	const double HideFromOuter = PendingHideFrom;
	PendingHideFrom = TNumericLimits<double>::Max();

	const bool bResult = VisitPatch(*Patch, OutChanges);

	const bool bChanged = SelectionChanges != SelectionBefore || Requests.Num() != RequestsBefore
		|| OutChanges.Built.Num() + OutChanges.Removed.Num() != ChangesBefore;
	const int32 SubtreeCoveredEdgeVisits = static_cast<int32>(CoveredEdgeVisits - CoveredEdgeVisitsBefore);
	const int32 SubtreeStandIns = StandInCount - StandInsBefore;
	if (bMaySkip)
	{
		++SubtreeSkipChecks;
		const uint32 HashAfter = HashSubtree(*Patch);
		if (bChanged || Scan.Pending > 0 || HashAfter != HashBefore || bResult != bReturnKept
			|| SubtreeCoveredEdgeVisits != CoveredEdgeVisitsKept || SubtreeStandIns != StandInsKept)
		{
			++SubtreeSkipDifferences;
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.FarFieldCheck: the settled subtree of %s the walk would have skipped changed: %d selection changes, %d requests, %d pending, selection %s, returned %d (kept %d), covered edge visits %d (kept %d), stand-ins %d (kept %d); the camera moved %.1f uu (margin %.1f), the ground %.1f (margin %.1f)"),
				*Patch->Key.ToString(), SelectionChanges - SelectionBefore, Requests.Num() - RequestsBefore, Scan.Pending,
				HashAfter != HashBefore ? TEXT("changed") : TEXT("the same"), bResult ? 1 : 0, bReturnKept ? 1 : 0,
				SubtreeCoveredEdgeVisits, CoveredEdgeVisitsKept, SubtreeStandIns, StandInsKept,
				FVector::Dist(View.Camera, Patch->SettledCamera), Patch->CameraMargin, GroundMoveSince(Patch->SettledGround), Patch->GroundMargin);
		}
	}

	// Its record: settled when its visit changed nothing and nothing in it waits.
	Patch->bSubtreeSettled = !bChanged && Scan.Pending == 0;
	Patch->SettleEpoch = SettleEpoch;
	Patch->bSettledLazy = Patch->bLazy;
	Patch->bSettledReturn = bResult;
	Patch->SettledCoveredEdgeVisits = SubtreeCoveredEdgeVisits;
	Patch->SettledStandIns = SubtreeStandIns;
	Patch->SettledStandInMinLevel = StandInMinLevel;
	Patch->SettledPatches = Scan.Patches;
	Patch->SettledCamera = View.Camera;
	Patch->SettledGround = Ground;
	Patch->CameraMargin = Scan.CameraMargin;
	Patch->HorizonMargin = Scan.HorizonMargin;
	Patch->GroundMargin = Scan.GroundMargin;
	Patch->SettledHideFrom = PendingHideFrom;
	Patch->bSettledAtVersion = Scan.bAtVersion;
	Patch->SettledVersion = View.ChunkStateVersion;

	StandInMinLevel = StandInMinOuter < 0 ? StandInMinLevel
		: (StandInMinLevel < 0 ? StandInMinOuter : FMath::Min(StandInMinOuter, StandInMinLevel));
	PendingHideFrom = FMath::Min(HideFromOuter, PendingHideFrom);
	const FSubtreeScan Inner = Scan;
	Scan = Outer;
	Scan.CameraMargin = FMath::Min(Scan.CameraMargin, Inner.CameraMargin);
	Scan.HorizonMargin = FMath::Min(Scan.HorizonMargin, Inner.HorizonMargin);
	Scan.GroundMargin = FMath::Min(Scan.GroundMargin, Inner.GroundMargin);
	Scan.Pending += Inner.Pending + (bChanged ? 1 : 0);
	Scan.bAtVersion |= Inner.bAtVersion;
	Scan.Patches += Inner.Patches;
	return bResult;
}

bool FVoxelFarField::CanSkipSubtree(const FPatchState& Patch) const
{
	// Margins kept with a little room for rounding: the decisions compare the same quantities another way round.
	constexpr double DistanceRoom = 0.01;
	constexpr double AngleRoom = 1.0e-9;
	if (!Patch.bSubtreeSettled || Patch.SettleEpoch != SettleEpoch || Patch.bLazy != Patch.bSettledLazy)
	{
		return false;
	}
	if (Patch.bSettledAtVersion && Patch.SettledVersion != View.ChunkStateVersion)
	{
		return false;
	}
	// A hide rule due under it: the walk hides the patch (or lets it stand in without a mesh) in this update.
	if (View.Time - Patch.SettledHideFrom >= View.HideDelay)
	{
		return false;
	}
	const double Move = FVector::Dist(View.Camera, Patch.SettledCamera);
	if (Move + DistanceRoom >= Patch.CameraMargin)
	{
		return false;
	}
	if (Patch.HorizonMargin < UE_DOUBLE_BIG_NUMBER && Frame.HorizonDrift(Patch.SettledCamera, Move) + AngleRoom >= Patch.HorizonMargin)
	{
		return false;
	}
	if (Patch.GroundMargin < UE_DOUBLE_BIG_NUMBER && GroundMoveSince(Patch.SettledGround) + (Settings.bHeightmap ? DistanceRoom : AngleRoom) >= Patch.GroundMargin)
	{
		return false;
	}
	return true;
}

bool FVoxelFarField::SkipSubtree(const FPatchState& Patch)
{
	// What its visit would add, as it left it; its margins, less what the camera and the ground moved since, bound the
	// enclosing visit's (its decisions lie at least that far from changing at this update's camera and ground).
	const double Move = FVector::Dist(View.Camera, Patch.SettledCamera);
	CoveredEdgeVisits += Patch.SettledCoveredEdgeVisits;
	StandInCount += Patch.SettledStandIns;
	if (Patch.SettledStandInMinLevel >= 0)
	{
		StandInMinLevel = StandInMinLevel < 0 ? Patch.SettledStandInMinLevel : FMath::Min(StandInMinLevel, Patch.SettledStandInMinLevel);
	}
	PendingHideFrom = FMath::Min(PendingHideFrom, Patch.SettledHideFrom);
	Scan.CameraMargin = FMath::Min(Scan.CameraMargin, Patch.CameraMargin - Move);
	if (Patch.HorizonMargin < UE_DOUBLE_BIG_NUMBER)
	{
		Scan.HorizonMargin = FMath::Min(Scan.HorizonMargin, Patch.HorizonMargin - Frame.HorizonDrift(Patch.SettledCamera, Move));
	}
	if (Patch.GroundMargin < UE_DOUBLE_BIG_NUMBER)
	{
		Scan.GroundMargin = FMath::Min(Scan.GroundMargin, Patch.GroundMargin - GroundMoveSince(Patch.SettledGround));
	}
	Scan.bAtVersion |= Patch.bSettledAtVersion;
	Scan.Patches += Patch.SettledPatches;
	++SubtreesSkipped;
	PatchesSkipped += Patch.SettledPatches;
	return Patch.bSettledReturn;
}

void FVoxelFarField::Unsettle(FVoxelFarFieldPatchKey Key)
{
	// A settled patch's ancestors are settled (each records after its children, settled only when they are), so the climb
	// stops at the first one that is not.
	for (;;)
	{
		FPatchState* Patch = FindPatchMutable(Key.Pack());
		if (!Patch || !Patch->bSubtreeSettled || Patch->SettleEpoch != SettleEpoch)
		{
			return;
		}
		Patch->bSubtreeSettled = false;
		if (Key.Level == 0)
		{
			return;
		}
		Key = Key.GetParent();
	}
}

void FVoxelFarField::NoteCameraMargin(double Margin)
{
	Scan.CameraMargin = FMath::Min(Scan.CameraMargin, Margin);
}

void FVoxelFarField::NoteGroundMargin(double Distance, double Threshold)
{
	Scan.GroundMargin = FMath::Min(Scan.GroundMargin, Frame.GroundMargin(Ground, Distance, Threshold));
}

double FVoxelFarField::GroundMoveSince(const FVoxelFarFieldFrame::FGround& From) const
{
	return Frame.GroundMove(From, Ground, FMath::Max(1.1 * View.EdgeRadius, View.PrebuildRadius));
}

void FVoxelFarField::ScanCull(const FPatchState& Patch)
{
	bool bAngle = false;
	const double Margin = Frame.CullMargin(View.Camera, Patch, Patch.bBuilt ? Patch.MaxAltitude : Settings.MaxAltitude, bAngle);
	if (bAngle)
	{
		Scan.HorizonMargin = FMath::Min(Scan.HorizonMargin, Margin);
	}
	else
	{
		NoteCameraMargin(Margin);
	}
}

void FVoxelFarField::ScanSplit(const FPatchState& Patch)
{
	// WantsSplit's two tests: the edge radius along the ground, and the error's reach from the camera (it splits nearer).
	if (Patch.Key.Level >= Settings.EdgeLevel)
	{
		return;
	}
	if (View.EdgeRadius > 0.0)
	{
		NoteGroundMargin(GetGroundDistanceMin(Patch), View.EdgeRadius * (Patch.bHasChildren ? 1.1 : 1.0));
	}
	double Error = Patch.Error;
	if (Settings.bSea && Patch.bHasSea)
	{
		Error = FMath::Max(Error, Patch.SeaSag);
	}
	const double Threshold = View.MaxScreenError * (Patch.bHasChildren ? 0.7 : 1.0);
	if (Error > 0.0 && Threshold > 0.0)
	{
		const double Reach = Error * View.PixelsPerRadian / Threshold;
		const double Distance = FMath::Max(FVector::Dist(View.Camera, Patch.BoundsCenter) - Patch.BoundsRadius, 1.0);
		NoteCameraMargin(FMath::Abs(Distance - Reach));
	}
}

void FVoxelFarField::ScanEdgeRadii(const FPatchState& Patch)
{
	// IsKeptBuilt's radii for an edge patch (a root is always kept).
	if (Patch.Key.Level == 0 || Patch.Key.Level < Settings.EdgeLevel)
	{
		return;
	}
	NoteGroundMargin(GetGroundDistanceMin(Patch), View.EdgeRadius);
	NoteGroundMargin(GetGroundDistanceMax(Patch), View.PrebuildRadius);
}

uint32 FVoxelFarField::HashSubtree(const FPatchState& Patch) const
{
	const uint32 Flags = (Patch.bDrawTerrain ? 1u : 0u) | (Patch.bDrawSea ? 2u : 0u) | (Patch.bLazy ? 4u : 0u) | (Patch.bCulled ? 8u : 0u)
		| (Patch.bHasChildren ? 16u : 0u) | (Patch.bResident ? 32u : 0u) | (Patch.bCovered ? 64u : 0u);
	uint32 Hash = HashCombineFast(GetTypeHash(Patch.Key.Pack()), HashCombineFast(Flags, GetTypeHash(Patch.CoveredSince)));
	if (Patch.bHasChildren)
	{
		for (int32 Index = 0; Index < 4; ++Index)
		{
			const FPatchState* Child = FindPatch(Patch.Key.GetChild(Index).Pack());
			Hash = HashCombineFast(Hash, Child ? HashSubtree(*Child) : 0x9e3779b9u);
		}
	}
	return Hash;
}

void FVoxelFarField::UpdateRoots(FVoxelFarFieldChanges& OutChanges)
{
	TArray<FVoxelFarFieldPatchKey> Keys;
	if (!Frame.GetRootKeys(View.Camera, Keys))
	{
		return;
	}
	TSet<uint64> Wanted;
	for (const FVoxelFarFieldPatchKey& Root : Keys)
	{
		Wanted.Add(Root.Pack());
		FPatchState& RootPatch = GetOrAddPatch(Root);
		SelectionChanges += RootPatch.bLazy ? 1 : 0;
		RootPatch.bLazy = false;
		Visit(Root.Pack(), OutChanges);
	}
	// Roots out of reach go with their trees (a planet's six roots are always wanted, so they are kept for ever).
	for (const uint64 Old : Roots)
	{
		if (Wanted.Contains(Old))
		{
			continue;
		}
		if (FPatchState* Root = FindPatchMutable(Old))
		{
			PruneChildren(*Root, OutChanges);
			ReleasePatch(*Root, OutChanges);
			RemovePatch(Old);
		}
	}
	Roots = MoveTemp(Wanted);
}

void FVoxelFarField::NoteUnready(FPatchState& Patch)
{
	// Waiting for a build: its subtree is not settled (G304).
	++Scan.Pending;
	if (Patch.Key.Level < Settings.EdgeLevel)
	{
		return;
	}
	if (UpdateCovered(Patch))
	{
		++UnreadyCoveredEdge;
		++CoveredEdgeVisits;
		return;
	}
	++UnreadyUncoveredEdge;
	if (bHasUndrawnChunk || !ChunkDrawn)
	{
		return;
	}
	for (const FIntVector& Chunk : Patch.bBuilt ? Patch.SurfaceChunks : Patch.SampleChunks)
	{
		if (!(*ChunkDrawn)(Chunk))
		{
			UndrawnChunk = Chunk;
			bHasUndrawnChunk = true;
			return;
		}
	}
}

void FVoxelFarField::ApplyBuild(FPatchState& Patch, const TSharedPtr<FVoxelFarFieldPatchMesh>& Mesh, FVoxelFarFieldChanges& OutChanges)
{
	if (Patch.Mesh.IsValid())
	{
		MeshMemoryBytes -= static_cast<int64>(Patch.Mesh->GetAllocatedSize());
	}
	Patch.Mesh = Mesh;
	MeshMemoryBytes += static_cast<int64>(Mesh->GetAllocatedSize());
	Patch.bBuilt = true;
	Patch.bResident = true;
	Patch.bBuilding = false;
	Patch.LastDrawnTime = View.Time;
	Patch.Origin = Mesh->Origin;
	Patch.Error = Mesh->Error;
	Patch.SeaSag = Mesh->SeaSag;
	Patch.SkirtDepth = Mesh->SkirtDepth;
	Patch.MinAltitude = Mesh->MinAltitude;
	Patch.MaxAltitude = Mesh->MaxAltitude;
	Patch.bHasSea = Mesh->bHasSea;
	Patch.bHasLand = Mesh->bHasLand;
	Patch.BoundsCenter = Mesh->BoundsCenter;
	Patch.BoundsRadius = Mesh->BoundsRadius;
	Patch.SurfaceChunks = Mesh->SurfaceChunks;
	Patch.CoveredVersion = -2; // the precise chunk set replaces the samples'
	// A new component starts with its sections as drawn now; the visibility pass reports it either way.
	Patch.bAppliedTerrain = false;
	Patch.bAppliedSea = false;
	OutChanges.Built.AddUnique(Patch.Key.Pack());
	BuiltThisUpdate.Add(Patch.Key.Pack());
	Unsettle(Patch.Key);
	++BuiltSinceRead;
	++TotalBuilt;
	TotalBuildMs += Mesh->BuildMs;
}

void FVoxelFarField::DrainBuilds(FVoxelFarFieldChanges& OutChanges)
{
	TArray<FBuildResult> Done;
	{
		FScopeLock Lock(&Sink->Lock);
		Done = MoveTemp(Sink->Done);
		Sink->Done.Reset();
	}
	for (FBuildResult& Result : Done)
	{
		BuildsInFlight = FMath::Max(BuildsInFlight - 1, 0);
		FPatchState* Patch = FindPatchMutable(Result.Key);
		if (!Patch || Patch->BuildSerial != Result.Serial || !Result.Mesh.IsValid())
		{
			continue; // pruned, or rebuilt since
		}
		// A zone change while it built leaves bDirty set: the next update builds it again.
		ApplyBuild(*Patch, Result.Mesh, OutChanges);
	}
}

void FVoxelFarField::LaunchBuilds()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_LaunchBuilds);
	Requests.Sort([](const FBuildRequest& A, const FBuildRequest& B) { return A.Priority < B.Priority; });
	int32 Slots = MaxBuildsInFlight - BuildsInFlight;
	int32 Waiting = 0;
	int32 Launched = 0;
	LaunchesHeld = 0;
	TSharedPtr<const FVoxelFarFieldSurface> SharedSurface = Surface;
	for (const FBuildRequest& Request : Requests)
	{
		FPatchState* Patch = FindPatchMutable(Request.Key);
		if (!Patch || Patch->bBuilding)
		{
			continue;
		}
		if (Slots <= 0)
		{
			++Waiting;
			continue;
		}
		// Each launch gathers the patch's conditioning and water here, on the game thread (1 to 2 ms a patch on VoxelDemo):
		// within the tick budget, nearest first, the first always (G282).
		if (View.Budget && !View.Budget->MayContinue(Launched))
		{
			++Waiting;
			++LaunchesHeld;
			continue;
		}
		// The water over the patch, where a lake or a river reach lies there: with what is at hand, as the conditioning
		// (a patch's region is too wide to wait for a body; it is rebuilt when one arrives). The sea alone needs no
		// snapshot of its own: the surface's serves.
		// Where the far field reads the 3D relief (D224 (a), D435) a vertex's column amplitude weighs every water body within the
		// relief's water margin of it, as the chunk's generation request does (FVoxelRelief3D::GrowWaterGatherBox): the
		// water is gathered over the patch grown by that margin, and the conditioning a voxel further (the slope weight
		// reads the heights a voxel either way of an edge vertex). Elsewhere the gathers are as before.
		const FVoxelRelief3DParams* Relief = SharedSurface.IsValid() ? SharedSurface->GetFarFieldRelief() : nullptr;
		TSharedPtr<const FVoxelWaterLevels> PatchWater;
		if (WaterGatherer && Frame.TakesZones(*Patch))
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_GatherWater);
			FVoxelFarFieldRegion WaterRegion = Frame.RegionOf(*Patch);
			if (Relief && !WaterRegion.bCap && WaterRegion.Box.bIsValid)
			{
				const FBox Grown = FVoxelRelief3D::GrowWaterGatherBox(
					FBox(FVector(WaterRegion.Box.Min, 0.0), FVector(WaterRegion.Box.Max, 0.0)), Relief);
				WaterRegion.Box = FBox2D(FVector2D(Grown.Min), FVector2D(Grown.Max));
			}
			FVoxelWaterLevels Gathered = WaterGatherer(WaterRegion);
			if (!Gathered.IsSeaAlone())
			{
				PatchWater = MakeShared<const FVoxelWaterLevels>(MoveTemp(Gathered));
			}
		}
		FVoxelConditioning Conditioning;
		if (ConditioningGatherer && Frame.TakesZones(*Patch))
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_GatherConditioning);
			// The patch samples the surface every vertex spacing: it takes every line as at least 0.71 of that wide, for
			// the height and for the band, and gathers over its footprint grown by as much, so a line just outside it
			// whose widened band reaches in is not missed.
			const double Least = Frame.LeastLineHalfWidth(Patch->Key.Level);
			ConditioningGatherer(Frame.GrownBy(Frame.RegionOf(*Patch), Relief ? Least + Settings.VoxelSize : Least), Conditioning);
			Conditioning.LeastHalfWidth = static_cast<float>(Least);
		}
		Patch->bBuilding = true;
		Patch->bDirty = false;
		const uint32 Serial = ++Patch->BuildSerial;
		++BuildsInFlight;
		--Slots;
		++Launched;
		const FVoxelFarFieldPatchKey Key = Patch->Key;
		TSharedPtr<FBuildSink, ESPMode::ThreadSafe> TaskSink = Sink;
		auto Build = [TaskSink, BuildSettings = Settings, SharedSurface, Conditioning = MoveTemp(Conditioning), PatchWater, Key, Serial]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWorker_FarFieldBuild);
			TSharedPtr<FVoxelFarFieldPatchMesh> Mesh = MakeShared<FVoxelFarFieldPatchMesh>();
			BuildPatch(BuildSettings, *SharedSurface, Conditioning, Key, *Mesh, PatchWater.Get());
			FScopeLock Lock(&TaskSink->Lock);
			TaskSink->Done.Add({ Key.Pack(), Serial, MoveTemp(Mesh) });
		};
		if (bSynchronousBuilds)
		{
			Build();
		}
		else
		{
			Async(EAsyncExecution::ThreadPool, MoveTemp(Build));
		}
	}
	PendingBuildCount = Waiting;
}

bool FVoxelFarField::CanSkip(const FVoxelFarFieldView& InView) const
{
	if (!InView.bSkipUnchanged || !bSettled || bInvalidated || InView.ChunkStateVersion < 0)
	{
		return false;
	}
	// The inputs of the last update, exactly: the selection is a function of them, the patches' states and the time.
	const FVoxelFarFieldView& Last = SettledView;
	if (InView.ChunkStateVersion != Last.ChunkStateVersion || InView.Camera != Last.Camera || InView.Viewer != Last.Viewer
		|| InView.GroundRadius != Last.GroundRadius || InView.PixelsPerRadian != Last.PixelsPerRadian
		|| InView.MaxScreenError != Last.MaxScreenError || InView.EdgeRadius != Last.EdgeRadius
		|| InView.PrebuildRadius != Last.PrebuildRadius || InView.HideDelay != Last.HideDelay || InView.ReleaseDelay != Last.ReleaseDelay)
	{
		return false;
	}
	// A time rule due: a covered edge patch hides (or stands in) once its chunks have been drawn HideDelay, a hidden patch is
	// released once hidden ReleaseDelay. The same comparisons as the walk's, on the earliest time each rule waits for.
	if (InView.Time - SettledHideFrom >= InView.HideDelay)
	{
		return false;
	}
	if (InView.ReleaseDelay >= 0.0 && InView.Time - SettledReleaseFrom > InView.ReleaseDelay)
	{
		return false;
	}
	// A build that finished is applied by the walk.
	FScopeLock Lock(&Sink->Lock);
	return Sink->Done.Num() == 0;
}

void FVoxelFarField::SkipUpdate(const FVoxelFarFieldView& InView)
{
	// What the walk would do with nothing to change: the patches it draws are drawn at this time (the release rule measures
	// from it), it tests no covered answer, launches nothing and stands in nothing; its other figures are the last update's.
	for (FPatchState* Patch : DrawnPatches)
	{
		Patch->LastDrawnTime = InView.Time;
	}
	BuiltThisUpdate.Reset();
	CoveredTests = 0;
	CoveredChunkLookups = 0;
	CoveredKept = 0;
	LaunchesHeld = 0;
	TotalStandIns += StandInCount;
	StandInUpdates += StandInCount > 0 ? 1 : 0;
	++SkippedUpdates;
	bLastUpdateSkipped = true;
	SubtreesSkipped = 0;
	PatchesSkipped = 0;
}

void FVoxelFarField::Update(const FVoxelFarFieldView& InView, TFunctionRef<bool(const FIntVector&)> IsChunkDrawn, FVoxelFarFieldChanges& OutChanges)
{
	OutChanges.Reset();
	if (!Surface.IsValid())
	{
		return;
	}
	// An update that would change nothing is skipped (G293): at rest the walk visited every patch of the trees each frame to
	// select what it had selected. The checking mode walks anyway and counts a walk that changed something.
	const bool bMaySkip = CanSkip(InView);
	if (bMaySkip && !InView.bCheck)
	{
		SkipUpdate(InView);
		return;
	}
	bLastUpdateSkipped = false;
	View = InView;
	if (View.GroundRadius <= 0.0)
	{
		View.GroundRadius = Settings.Radius;
	}
	Ground = Frame.GroundOf(View.Viewer, View.GroundRadius);
	ChunkDrawn = &IsChunkDrawn;
	BuiltThisUpdate.Reset();
	// More than a chunk since the last update is a cut, not motion (VP4's horizon rule holds for motion only).
	bCameraCut = !bHasLastCamera || FVector::DistSquared(View.Camera, LastCamera) > FMath::Square(Settings.ChunkWorldSize);
	LastCamera = View.Camera;
	bHasLastCamera = true;
	// G304: this walk keeps settled subtrees and skips them while the camera moves, the chunks that changed known. Their
	// records are void after a walk that keeps none (a cut, the changes not known, the switch off), a change of the view's
	// parameters (their margins were worked out for the last ones) or an invalidation.
	bSubtreeRecord = InView.bSkipUnchanged && InView.bSkipSettledSubtrees && InView.ChangedChunks != nullptr
		&& InView.ChunkStateVersion >= 0 && !bCameraCut;
	// (The ground radius, which moves as the viewer walks on a planet, is in the ground margins: GroundMove.)
	const bool bParametersKept = InView.PixelsPerRadian == SettledView.PixelsPerRadian
		&& InView.MaxScreenError == SettledView.MaxScreenError && InView.EdgeRadius == SettledView.EdgeRadius
		&& InView.PrebuildRadius == SettledView.PrebuildRadius && InView.HideDelay == SettledView.HideDelay
		&& InView.ReleaseDelay == SettledView.ReleaseDelay;
	if (!bSubtreeRecord || !bParametersKept || bInvalidated)
	{
		++SettleEpoch;
	}
	Scan = FSubtreeScan();
	SubtreesSkipped = 0;
	PatchesSkipped = 0;
	StandInCount = 0;
	StandInMinLevel = -1;
	UnreadyCoveredEdge = 0;
	UnreadyUncoveredEdge = 0;
	bHasUndrawnChunk = false;
	CoveredTests = 0;
	CoveredChunkLookups = 0;
	CoveredKept = 0;
	SelectionChanges = 0;
	PendingHideFrom = TNumericLimits<double>::Max();
	PendingReleaseFrom = TNumericLimits<double>::Max();
	bInvalidated = false;
	MarkChangedChunks();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_DrainBuilds);
		DrainBuilds(OutChanges);
	}

	Requests.Reset();
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_Select);
		UpdateRoots(OutChanges);
	}

	// Release the components of patches hidden a while (a parent under drawn children, a covered edge patch inside the
	// window): they build again when they are needed. Roots and edge patches near the window's edge stay.
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelFarField_ReleaseAndVisibility);
	if (View.ReleaseDelay >= 0.0)
	{
		for (TPair<uint64, TUniquePtr<FPatchState>>& Pair : Patches)
		{
			FPatchState& Patch = *Pair.Value;
			if (Patch.bResident && !Patch.bDrawTerrain && !Patch.bDrawSea && !Patch.bBuilding)
			{
				if (View.Time - Patch.LastDrawnTime > View.ReleaseDelay)
				{
					if (!IsKeptBuilt(Patch))
					{
						ReleasePatch(Patch, OutChanges);
					}
				}
				else
				{
					// Released at a later update, unless drawn again first (the skip's time rule).
					PendingReleaseFrom = FMath::Min(PendingReleaseFrom, Patch.LastDrawnTime);
				}
			}
		}
	}

	// What the owner must show or hide (and every patch built this update, whose component is new); the figures.
	DrawnPatchCount = 0;
	DrawnTerrainCount = 0;
	DrawnSeaCount = 0;
	HiddenEdgeCount = 0;
	DrawnPatches.Reset();
	for (TPair<uint64, TUniquePtr<FPatchState>>& Pair : Patches)
	{
		FPatchState& Patch = *Pair.Value;
		if (Patch.bDrawTerrain || Patch.bDrawSea)
		{
			++DrawnPatchCount;
			DrawnPatches.Add(&Patch);
			// Drawn at this time, also in a settled subtree the walk skipped (G304; SetDrawn's, for the patches it visited).
			Patch.LastDrawnTime = View.Time;
		}
		DrawnTerrainCount += Patch.bDrawTerrain ? 1 : 0;
		DrawnSeaCount += Patch.bDrawSea ? 1 : 0;
		HiddenEdgeCount += (Patch.Key.Level >= Settings.EdgeLevel && !Patch.bDrawTerrain && Patch.bCovered) ? 1 : 0;
		if (Patch.bResident && (Patch.bDrawTerrain != Patch.bAppliedTerrain || Patch.bDrawSea != Patch.bAppliedSea
			|| BuiltThisUpdate.Contains(Pair.Key)))
		{
			OutChanges.Visibility.Add(Pair.Key);
			Patch.bAppliedTerrain = Patch.bDrawTerrain;
			Patch.bAppliedSea = Patch.bDrawSea;
		}
	}

	TotalStandIns += StandInCount;
	StandInUpdates += StandInCount > 0 ? 1 : 0;

	LaunchBuilds();
	ChunkDrawn = nullptr;

	// A fixed point (G293): nothing changed, nothing is wanted, and this was motion, not a cut (whose next update reads the
	// horizon rule another way). The next update with these inputs selects the same, until a time rule is due.
	bSettled = View.ChunkStateVersion >= 0 && !bCameraCut && SelectionChanges == 0 && Requests.Num() == 0 && OutChanges.IsEmpty();
	SettledView = InView;
	SettledView.Budget = nullptr;
	SettledView.ChangedChunks = nullptr;
	SettledHideFrom = PendingHideFrom;
	SettledReleaseFrom = PendingReleaseFrom;
	SkipChecks += bMaySkip ? 1 : 0;
	if (bMaySkip && !bSettled)
	{
		// The checking mode: the skip would have kept a selection this walk changed.
		++SkipDifferences;
		UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.FarFieldCheck: an update the skip would have skipped changed the selection: %d built, %d removed, %d visibility, %d requests, %d other changes, cut %d"),
			OutChanges.Built.Num(), OutChanges.Removed.Num(), OutChanges.Visibility.Num(), Requests.Num(), SelectionChanges, bCameraCut ? 1 : 0);
	}
}
