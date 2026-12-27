// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelRelief3D.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelGenerationShared.ush"
#include "VoxelNoise.h"
#include "IVoxelWorldMode.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWaterLevels.h"

float FVoxelRelief3DParams::ReachBelow() const
{
	return Amplitude * (1.0f + FMath::Abs(Bias));
}

float FVoxelRelief3DParams::ReachAbove() const
{
	return ReachBelow() / AboveHeightPull;
}

bool FVoxelRelief3D::UsesRelief3D(const UVoxelWorldConfiguration& Config)
{
	// The relief's own world test: a plane or an island in any meshing mode, a block world included (D435). It is wider
	// than FVoxelTerrainShape::AppliesToWorld, which the steep-face density keeps.
	return Config.TerrainShapeConfiguration != nullptr
		&& Config.TerrainShapeConfiguration->Settings.Relief3D.IsActive()
		&& (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl);
}

FVoxelRelief3DParams FVoxelRelief3D::MakeParams(const UVoxelWorldConfiguration& Config, bool* bOutAmplitudeClamped)
{
	if (bOutAmplitudeClamped)
	{
		*bOutAmplitudeClamped = false;
	}
	FVoxelRelief3DParams Params;
	if (!UsesRelief3D(Config))
	{
		return Params;
	}
	const FVoxelRelief3DSettings& S = Config.TerrainShapeConfiguration->Settings.Relief3D;

	Params.bEnabled = true;
	Params.Bias = FMath::Clamp(S.Bias, -1.0f, 1.0f);
	Params.AboveHeightPull = FMath::Clamp(S.AboveHeightPull, 1.0f, 4.0f);
	Params.VerticalScale = FMath::Clamp(S.VerticalScale, 0.25f, 4.0f);
	Params.Octaves = FMath::Clamp(S.Octaves, 1, 5);
	Params.Frequency = 1.0f / FMath::Max(S.Wavelength, 100.0f);
	Params.Seed = Config.GetNoiseParams().Seed + S.SeedOffset;
	Params.MaskSeed = Params.Seed + 1;

	// The relief's band is a bounded number of voxels around the height: a larger amplitude is cut to it
	const float MaxReach = VOXELGEN_RELIEF_MAX_REACH_VOXELS * Config.VoxelSize;
	Params.Amplitude = S.Amplitude;
	if (Params.ReachBelow() > MaxReach)
	{
		Params.Amplitude = MaxReach / (1.0f + FMath::Abs(Params.Bias));
		if (bOutAmplitudeClamped)
		{
			*bOutAmplitudeClamped = true;
		}
	}

	Params.bRegionMask = S.bRegionMask;
	Params.MaskFrequency = 1.0f / FMath::Max(S.MaskWavelength, 1000.0f);
	Params.MaskThreshold = FMath::Clamp(S.MaskThreshold, 0.0f, 1.0f);
	Params.MaskFade = FMath::Clamp(S.MaskFade, 0.01f, 0.5f);
	Params.bSlopeWeight = S.bSlopeWeight;
	Params.SlopeWeightStart = S.SlopeWeightStart;
	// Over the start, so the weight's smoothstep never divides by zero
	Params.SlopeWeightFull = FMath::Max(S.SlopeWeightFull, S.SlopeWeightStart + 0.01f);
	Params.MinSlopeWeight = FMath::Clamp(S.MinSlopeWeight, 0.0f, 1.0f);
	Params.WaterMargin = FMath::Max(S.WaterMargin, 0.0f);
	Params.bSuppressUnderSea = S.bSuppressUnderSea;
	Params.FarFieldRockShare = FMath::Clamp(S.FarFieldRockShare, 0.0f, 1.0f);
	return Params;
}

FVoxelRelief3D::FNoiseAbout::FNoiseAbout(const FVoxelRelief3DParams& Relief, const FVector& Origin)
	: VerticalScale(Relief.VerticalScale)
{
	Params.NoiseType = EVoxelNoiseType::Simplex;
	Params.Seed = Relief.Seed;
	Params.Frequency = Relief.Frequency;
	Params.Octaves = Relief.Octaves;
	Params.Lacunarity = VOXELGEN_RELIEF_LACUNARITY;
	Params.Persistence = VOXELGEN_RELIEF_PERSISTENCE;
	// The vertical scale multiplies the height of the origin and of the offset, as the cave layers' does
	FVoxelNoise::MakeFBMOrigin(FVector(Origin.X, Origin.Y, Origin.Z * VerticalScale), Params, Split);
}

float FVoxelRelief3D::FNoiseAbout::At(const FVector3f& Offset) const
{
	const FVector3f ScaledOffset(Offset.X, Offset.Y, Offset.Z * VerticalScale);
	return FMath::Clamp(FVoxelNoise::FBM3DAt(Split, ScaledOffset, Params), -1.0f, 1.0f);
}

float FVoxelRelief3D::Noise(const FVoxelRelief3DParams& Relief, const FVector& Origin, const FVector3f& Offset)
{
	return FNoiseAbout(Relief, Origin).At(Offset);
}

float FVoxelRelief3D::RegionMask(const FVoxelRelief3DParams& Relief, const FVector& Origin, const FVector3f& Offset)
{
	if (!Relief.bRegionMask)
	{
		return 1.0f;
	}
	FVoxelNoiseParams Params;
	Params.NoiseType = EVoxelNoiseType::Simplex;
	Params.Seed = Relief.MaskSeed;
	Params.Frequency = Relief.MaskFrequency;
	Params.Octaves = VOXELGEN_RELIEF_MASK_OCTAVES;
	Params.Lacunarity = VOXELGEN_RELIEF_LACUNARITY;
	Params.Persistence = VOXELGEN_RELIEF_PERSISTENCE;
	// Sampled at z = 0 (the column's), whatever the origin's and the offset's heights
	const float M = 0.5f + 0.5f * FVoxelNoise::FBM3D(FVector(Origin.X, Origin.Y, 0.0), FVector3f(Offset.X, Offset.Y, 0.0f), Params);
	const float Low = Relief.MaskThreshold - Relief.MaskFade;
	const float High = Relief.MaskThreshold + Relief.MaskFade;
	if (High <= Low)
	{
		return M >= Relief.MaskThreshold ? 1.0f : 0.0f;
	}
	const float T = FMath::Clamp((M - Low) / (High - Low), 0.0f, 1.0f);
	return T * T * (3.0f - 2.0f * T);
}

float FVoxelRelief3D::SlopeWeight(const FVoxelRelief3DParams& Relief, float Slope)
{
	if (!Relief.bSlopeWeight)
	{
		return 1.0f;
	}
	const float Range = FMath::Max(Relief.SlopeWeightFull - Relief.SlopeWeightStart, UE_SMALL_NUMBER);
	const float T = FMath::Clamp((Slope - Relief.SlopeWeightStart) / Range, 0.0f, 1.0f);
	return FMath::Lerp(Relief.MinSlopeWeight, 1.0f, T * T * (3.0f - 2.0f * T));
}

float FVoxelRelief3D::SeaKeep(const FVoxelRelief3DParams& Relief, float Height, bool bWaterLevel, float WaterLevel)
{
	if (!Relief.bSuppressUnderSea || !bWaterLevel)
	{
		return 1.0f;
	}
	return FMath::Clamp((Height - WaterLevel) / FMath::Max(Relief.WaterMargin, UE_SMALL_NUMBER), 0.0f, 1.0f);
}

namespace VoxelRelief3DPrivate
{
	/** smoothstep(Low, High, Value), the shaders' */
	FORCEINLINE float SmoothStep(float Low, float High, float Value)
	{
		const float T = FMath::Clamp((Value - Low) / (High - Low), 0.0f, 1.0f);
		return T * T * (3.0f - 2.0f * T);
	}
}

float FVoxelRelief3D::KeepFromTerms(const FVoxelRelief3DParams& Relief, float ZoneKeep, float LineProfile, float ValleyWeight, float WaterDistance)
{
	using namespace VoxelRelief3DPrivate;
	float Keep = ZoneKeep;
	Keep *= 1.0f - LineProfile;
	Keep *= 1.0f - SmoothStep(VOXELGEN_RELIEF_VALLEY_FLOOR_WEIGHT, 1.0f, ValleyWeight);
	// A margin of 0: no return, the relief is off inside a body only
	Keep *= Relief.WaterMargin > 0.0f ? SmoothStep(0.0f, Relief.WaterMargin, WaterDistance) : (WaterDistance > 0.0f ? 1.0f : 0.0f);
	return Keep;
}

float FVoxelRelief3D::KeepAt(const IVoxelWorldMode& WorldMode, double X, double Y, const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water)
{
	const FVoxelRelief3DParams* Relief = WorldMode.GetRelief3D();
	if (!Relief)
	{
		return 1.0f;
	}
	float ZoneKeep = 1.0f;
	float LineProfile = 0.0f;
	if (Conditioning)
	{
		for (const FVoxelConditioningZone& Zone : Conditioning->Zones)
		{
			ZoneKeep *= 1.0f - Zone.GetProfileAt(X, Y);
		}
		if (Conditioning->Lines.Num() > 0)
		{
			LineProfile = Conditioning->GetLineProfileAt(X, Y);
		}
	}
	const TSharedPtr<const FVoxelValleyNetwork> Valleys = WorldMode.GetValleyNetwork();
	const float ValleyWeight = Valleys.IsValid() ? Valleys->GetCarveWeightAt(X, Y) : 0.0f;
	const float WaterDistance = Water.GetDistanceToBodies(FVector(X, Y, 0.0), WaterMaxDistance(*Relief));
	return KeepFromTerms(*Relief, ZoneKeep, LineProfile, ValleyWeight, WaterDistance);
}

float FVoxelRelief3D::AmplitudeBoundAt(const IVoxelWorldMode& WorldMode, double X, double Y,
	const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water)
{
	const FVoxelRelief3DParams* Relief = WorldMode.GetRelief3D();
	if (!Relief)
	{
		return 0.0f;
	}
	// The column's mask at (X, Y): the column's position as the origin, no offset
	const float Mask = RegionMask(*Relief, FVector(X, Y, 0.0), FVector3f::ZeroVector);
	if (Mask <= 0.0f)
	{
		return 0.0f;
	}
	return Relief->Amplitude * Mask * KeepAt(WorldMode, X, Y, Conditioning, Water);
}

bool FVoxelRelief3D::InBand(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude)
{
	if (Amplitude <= 0.0f)
	{
		return false;
	}
	const float ColumnReach = Reach(Relief, Amplitude);
	return Height - Z <= ColumnReach && (Z - Height) * Relief.AboveHeightPull <= ColumnReach;
}

float FVoxelRelief3D::Field(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude, float NoiseValue)
{
	float Vertical = Height - Z;
	if (Vertical < 0.0f)
	{
		Vertical *= Relief.AboveHeightPull;
	}
	return Vertical + Amplitude * (NoiseValue + Relief.Bias);
}

float FVoxelRelief3D::MeanSurfaceZ(const FVoxelRelief3DParams& Relief, float Height, float Amplitude)
{
	if (Relief.Bias == 0.0f)
	{
		return Height;
	}
	if (Relief.Bias < 0.0f)
	{
		// Under the height, where Field takes no pull: Height - Z + Amplitude * Bias = 0
		return Height + Amplitude * Relief.Bias;
	}
	// Over the height: (Height - Z) * Pull + Amplitude * Bias = 0
	const float Pull = Relief.AboveHeightPull > 0.0f ? Relief.AboveHeightPull : 1.0f;
	return Height + Amplitude * Relief.Bias / Pull;
}

FVector3f FVoxelRelief3D::FieldGradient(const FVoxelRelief3DParams& Relief, float Height, float Z, float Amplitude,
	const FVector2f& HeightGradient, const FVector3f& NoiseGradient)
{
	// The factor on the vertical distance, as Field takes it: over the height it scales the height's slope too
	const float Pull = Z > Height ? Relief.AboveHeightPull : 1.0f;
	return FVector3f(
		Pull * HeightGradient.X + Amplitude * NoiseGradient.X,
		Pull * HeightGradient.Y + Amplitude * NoiseGradient.Y,
		-Pull + Amplitude * NoiseGradient.Z);
}

float FVoxelRelief3D::GradientDivisor(const FVector3f& Gradient)
{
	return FMath::Clamp(Gradient.Size(), VOXELGEN_RELIEF_MIN_GRADIENT,
		FMath::Sqrt(1.0f + VOXELGEN_MAX_DENSITY_SLOPE * VOXELGEN_MAX_DENSITY_SLOPE));
}

float FVoxelRelief3D::MaterialDepthVoxels(float Field, const FVector3f* Gradient, float VoxelSize)
{
	if (!Gradient)
	{
		return Field / VoxelSize;
	}
	const float Depth = Field / (GradientDivisor(*Gradient) * VoxelSize);
	// The field rises downward, so a surface facing up has a gradient pointing down; one facing down is an underside
	return Gradient->Z < 0.0f ? Depth : FMath::Max(Depth, VOXELGEN_RELIEF_UNDERSIDE_DEPTH_VOXELS);
}

float FVoxelRelief3D::CaveDepthVoxels(const FVoxelRelief3DParams& Relief, float DepthUnderHeightVoxels, float Amplitude, float VoxelSize)
{
	return DepthUnderHeightVoxels - Amplitude * (1.0f - Relief.Bias) / VoxelSize;
}

int32 FVoxelRelief3D::CountFloatingComponents(TConstArrayView<uint8> Solid, const FIntVector& Size, TArray<int32>& OutSizes)
{
	TArray<TArray<int32>> Components;
	FindFloatingComponents(Solid, Size, TConstArrayView<uint8>(), Components);
	OutSizes.Reset();
	for (const TArray<int32>& Component : Components)
	{
		OutSizes.Add(Component.Num());
	}
	return OutSizes.Num();
}

int32 FVoxelRelief3D::FindFloatingComponents(TConstArrayView<uint8> Solid, const FIntVector& Size, TConstArrayView<uint8> Anchored,
	TArray<TArray<int32>>& OutComponents)
{
	OutComponents.Reset();
	const int64 Total = static_cast<int64>(Size.X) * Size.Y * Size.Z;
	if (Size.X <= 0 || Size.Y <= 0 || Size.Z <= 0 || static_cast<int64>(Solid.Num()) != Total
		|| (Anchored.Num() != 0 && static_cast<int64>(Anchored.Num()) != Total))
	{
		return 0;
	}
	const bool bAnchors = Anchored.Num() != 0;
	const int32 LayerSize = Size.X * Size.Y;
	TBitArray<> Seen(false, static_cast<int32>(Total));
	TArray<int32> Stack;
	TArray<int32> Members;
	for (int32 Start = 0; Start < Total; ++Start)
	{
		if (!Solid[Start] || Seen[Start])
		{
			continue;
		}
		// Flood the component from its first voxel, noting whether it reaches the bottom layer, a side face or an anchor
		bool bHeld = false;
		Members.Reset();
		Seen[Start] = true;
		Stack.Reset();
		Stack.Add(Start);
		while (!Stack.IsEmpty())
		{
			const int32 Index = Stack.Pop(EAllowShrinking::No);
			Members.Add(Index);
			const int32 Z = Index / LayerSize;
			const int32 X = (Index % LayerSize) % Size.X;
			const int32 Y = (Index % LayerSize) / Size.X;
			bHeld |= Z == 0 || X == 0 || X == Size.X - 1 || Y == 0 || Y == Size.Y - 1 || (bAnchors && Anchored[Index]);
			const auto Visit = [&](int32 Neighbour)
			{
				if (Solid[Neighbour] && !Seen[Neighbour])
				{
					Seen[Neighbour] = true;
					Stack.Add(Neighbour);
				}
			};
			if (X > 0) { Visit(Index - 1); }
			if (X < Size.X - 1) { Visit(Index + 1); }
			if (Y > 0) { Visit(Index - Size.X); }
			if (Y < Size.Y - 1) { Visit(Index + Size.X); }
			if (Z > 0) { Visit(Index - LayerSize); }
			if (Z < Size.Z - 1) { Visit(Index + LayerSize); }
		}
		if (!bHeld)
		{
			OutComponents.Add(Members);
		}
	}
	return OutComponents.Num();
}
