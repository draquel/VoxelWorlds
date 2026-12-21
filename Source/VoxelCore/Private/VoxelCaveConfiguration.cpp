// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveConfiguration.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

// The generated layers' inline allocator is the limit: the shader packs one lane of an int4 / float4 a layer
static_assert(VOXELGEN_MAX_GPU_CAVE_LAYERS == 4, "GetGeneratedLayers holds the generated layers in a TInlineAllocator<4>");

UVoxelCaveConfiguration::UVoxelCaveConfiguration()
{
	InitializeDefaults();
}

void UVoxelCaveConfiguration::InitializeDefaults()
{
	CaveLayers.Empty();

	// Layer 0: Cheese caves — large open caverns deep underground
	{
		FCaveLayerConfig Cheese;
		Cheese.bEnabled = true;
		Cheese.CaveType = ECaveType::Cheese;
		Cheese.SeedOffset = 3001;
		Cheese.Frequency = 0.00025f;
		Cheese.Threshold = 0.33f;
		Cheese.CarveFalloff = 0.2f;
		Cheese.MinDepth = 27.0f;
		Cheese.DepthFadeWidth = 6.0f;
		Cheese.VerticalScale = 0.6f;
		CaveLayers.Add(Cheese);
	}

	// Layer 1: Spaghetti caves — winding traversable tunnels
	{
		FCaveLayerConfig Spaghetti;
		Spaghetti.bEnabled = true;
		Spaghetti.CaveType = ECaveType::Spaghetti;
		Spaghetti.SeedOffset = 4001;
		Spaghetti.Frequency = 0.0002f;
		Spaghetti.MinDepth = 10.0f;
		Spaghetti.MaxDepth = 30.0f;
		CaveLayers.Add(Spaghetti);
	}

	// Layer 2: Noodle caves — narrow passages with occasional surface openings
	{
		FCaveLayerConfig Noodle;
		Noodle.bEnabled = true;
		Noodle.CaveType = ECaveType::Noodle;
		Noodle.SeedOffset = 5001;
		Noodle.Frequency = 0.0003f;
		Noodle.Octaves = 2;
		Noodle.Threshold = 0.16f;
		Noodle.CarveFalloff = 0.06f;
		Noodle.MinDepth = 2.0f;
		Noodle.MaxDepth = 15.0f;
		Noodle.DepthFadeWidth = 3.0f;
		Noodle.VerticalScale = 0.45f;
		Noodle.SecondNoiseSeedOffset = 8888;
		Noodle.SecondNoiseFrequencyScale = 1.5f;
		CaveLayers.Add(Noodle);
	}
}

float UVoxelCaveConfiguration::GetBiomeCaveScale(uint8 BiomeID) const
{
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.BiomeID == BiomeID)
		{
			return Override.CaveScale;
		}
	}
	return 1.0f;
}

float UVoxelCaveConfiguration::GetBiomeMinDepthOverride(uint8 BiomeID) const
{
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.BiomeID == BiomeID)
		{
			return Override.MinDepthOverride;
		}
	}
	return -1.0f;
}

bool UVoxelCaveConfiguration::HasEnabledLayers() const
{
	for (const FCaveLayerConfig& Layer : CaveLayers)
	{
		if (Layer.bEnabled)
		{
			return true;
		}
	}
	return false;
}

float UVoxelCaveConfiguration::GetLowestMinDepth(const FCaveLayerConfig& Layer) const
{
	// With the flag on an override only raises the layer's own minimum, so that is the least (D244)
	if (bOverridesOnlyDeepen)
	{
		return Layer.MinDepth;
	}
	float ShallowestOverride = UnderwaterMinDepth > 0.0f ? UnderwaterMinDepth : TNumericLimits<float>::Max();
	for (const FBiomeCaveOverride& Override : BiomeOverrides)
	{
		if (Override.MinDepthOverride >= 0.0f)
		{
			ShallowestOverride = FMath::Min(ShallowestOverride, Override.MinDepthOverride);
		}
	}
	return FMath::Min(Layer.MinDepth, ShallowestOverride);
}

bool UVoxelCaveConfiguration::AnyLayerReachesDepth(float DepthBelowSurface) const
{
	TArray<int32, TInlineAllocator<4>> Generated;
	GetGeneratedLayers(Generated);
	for (const int32 LayerIndex : Generated)
	{
		const FCaveLayerConfig& Layer = CaveLayers[LayerIndex];
		const float MinDepth = GetLowestMinDepth(Layer);
		if (DepthBelowSurface < MinDepth - Layer.DepthFadeWidth)
		{
			continue;
		}
		if (Layer.MaxDepth > 0.0f && DepthBelowSurface > Layer.MaxDepth + Layer.DepthFadeWidth)
		{
			continue;
		}
		return true;
	}
	return false;
}

void UVoxelCaveConfiguration::GetGeneratedLayers(TArray<int32, TInlineAllocator<4>>& OutGenerated, TArray<int32>* OutLeftOut) const
{
	OutGenerated.Reset();
	if (OutLeftOut)
	{
		OutLeftOut->Reset();
	}
	for (int32 LayerIndex = 0; LayerIndex < CaveLayers.Num(); ++LayerIndex)
	{
		if (!CaveLayers[LayerIndex].bEnabled)
		{
			continue;
		}
		if (OutGenerated.Num() < VOXELGEN_MAX_GPU_CAVE_LAYERS)
		{
			OutGenerated.Add(LayerIndex);
		}
		else if (OutLeftOut)
		{
			OutLeftOut->Add(LayerIndex);
		}
		else
		{
			return;
		}
	}
}

FString UVoxelCaveConfiguration::DescribeLayersOverLimit() const
{
	TArray<int32, TInlineAllocator<4>> Generated;
	TArray<int32> LeftOut;
	GetGeneratedLayers(Generated, &LeftOut);
	if (LeftOut.Num() == 0)
	{
		return FString();
	}
	auto Join = [](const auto& Indices)
	{
		FString Out;
		for (const int32 Index : Indices)
		{
			Out += Out.IsEmpty() ? FString::FromInt(Index) : FString::Printf(TEXT(", %d"), Index);
		}
		return Out;
	};
	return FString::Printf(
		TEXT("the cave configuration %s enables %d cave layers, but a world generates at most %d: it generates layers %s and leaves out %s %s"),
		*GetName(), Generated.Num() + LeftOut.Num(), VOXELGEN_MAX_GPU_CAVE_LAYERS, *Join(Generated),
		LeftOut.Num() > 1 ? TEXT("layers") : TEXT("layer"), *Join(LeftOut));
}

#if WITH_EDITOR
EDataValidationResult UVoxelCaveConfiguration::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = CombineDataValidationResults(Super::IsDataValid(Context), EDataValidationResult::Valid);

	const FString OverLimit = DescribeLayersOverLimit();
	if (!OverLimit.IsEmpty())
	{
		Context.AddError(FText::FromString(OverLimit));
		Result = EDataValidationResult::Invalid;
	}

	return Result;
}
#endif

FVoxelCaveEntranceSettings FVoxelCaveEntranceSettings::Sanitized(float VoxelSize) const
{
	FVoxelCaveEntranceSettings Held = *this;
	Held.CellSize = FMath::Clamp(CellSize, 5000.0f, 400000.0f);
	Held.Candidates = FMath::Clamp(Candidates, 1, 32);
	Held.Probability = FMath::Clamp(Probability, 0.0f, 1.0f);
	Held.DescentAngle = FMath::Clamp(DescentAngle, 10.0f, 60.0f);
	Held.MaxLength = FMath::Clamp(MaxLength, 600.0f, 60000.0f);
	const float LeastWidth = 2.0f * FMath::Max(VoxelSize, 0.0f);
	Held.Width = FMath::Clamp(Width, LeastWidth, FMath::Max(LeastWidth, 1600.0f));
	Held.SlopeMin = FMath::Clamp(SlopeMin, 0.0f, 90.0f);
	Held.SlopeMax = FMath::Clamp(SlopeMax, 0.0f, 90.0f);
	if (Held.SlopeMin > Held.SlopeMax)
	{
		Swap(Held.SlopeMin, Held.SlopeMax);
	}
	Held.IntoSlopeMinAngle = FMath::Clamp(IntoSlopeMinAngle, 0.0f, 90.0f);
	const float LeastDrop = 0.5f * FMath::Max(VoxelSize, 0.0f);
	Held.ArrivalDrop = FMath::Clamp(ArrivalDrop, LeastDrop, FMath::Max(LeastDrop, 400.0f));
	Held.Headings = FMath::Clamp(Headings, 1, 8);
	// The clear capsule reaches its radius past the end of its 800 uu segment (ScatterEntranceClearLength), and a chunk
	// waits only for the store's cells holding every mouth within the longest tunnel of it: the radius is held to the
	// longest tunnel less the segment, and to at least 0 (G441)
	Held.ClearRadius = FMath::Clamp(ClearRadius, 0.0f, FMath::Max(0.0f, FMath::Min(3000.0f, Held.MaxLength - 800.0f)));
	// The feather's band reaches past the radius, so the radius and the band together are held to the same limit (G417)
	Held.ClearFeather = FMath::Clamp(ClearFeather, 0.0f, FMath::Max(0.0f, FMath::Min(3000.0f, Held.MaxLength - 800.0f - Held.ClearRadius)));
	return Held;
}

FString FVoxelCaveEntranceSettings::Describe() const
{
	if (!bEnableEntrances)
	{
		return FString();
	}
	return FString::Printf(
		TEXT("Cell=%.1f;Candidates=%d;Probability=%.4f;Angle=%.2f;Length=%.1f;Width=%.1f;Slope=%.2f-%.2f;Into=%.2f;Drop=%.1f;Headings=%d"),
		CellSize, Candidates, Probability, DescentAngle, MaxLength, Width, SlopeMin, SlopeMax, IntoSlopeMinAngle, ArrivalDrop, Headings);
}
