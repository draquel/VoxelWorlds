// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelBiomeConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelCore.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelBiomeDefinition.h"
#include "VoxelCurveBake.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

UVoxelBiomeConfiguration::UVoxelBiomeConfiguration()
{
	// Start with default biomes
	InitializeDefaults();
}

void UVoxelBiomeConfiguration::PostLoad()
{
	Super::PostLoad();

	// Rebuild caches after deserialization overwrites UPROPERTY arrays.
	// The constructor calls InitializeDefaults() which builds caches for the
	// default biomes/ores. Serialization then overwrites Biomes, GlobalOreVeins,
	// and HeightMaterialRules with the user's data, but the cached arrays
	// (BiomeIDToIndex, SortedGlobalOres, SortedHeightRules) are NOT UPROPERTYs
	// and still hold the stale constructor values. Rebuild them now.
	RebuildBiomeIndexCache();
	RebuildHeightRulesCache();
	RebuildOreVeinsCache();
	RebuildBakedCurves();
	BuildGpuData();
}

void UVoxelBiomeConfiguration::RebuildCaches()
{
	RebuildBiomeIndexCache();
	RebuildHeightRulesCache();
	RebuildOreVeinsCache();
	RebuildBakedCurves();
	BuildGpuData();
}

void UVoxelBiomeConfiguration::InitializeDefaults()
{
	Biomes.Empty();

	// Plains - Temperate, moderate moisture (default/fallback biome)
	// Wide temperature tolerance, low-to-moderate moisture. Flat grasslands.
	FBiomeDefinition Plains;
	Plains.BiomeID = 0;
	Plains.Name = TEXT("Plains");
	Plains.TemperatureRange = FVector2D(-0.3, 0.7);
	Plains.MoistureRange = FVector2D(-0.5, 0.3);
	Plains.ContinentalnessRange = FVector2D(-0.05, 0.8); // Coastal to mid-inland
	Plains.SelectionPriority = 0; // Fallback biome
	Plains.SurfaceMaterial = EVoxelMaterial::Grass;
	Plains.SubsurfaceMaterial = EVoxelMaterial::Dirt;
	Plains.DeepMaterial = EVoxelMaterial::Stone;
	Plains.SurfaceDepth = 1.0f;
	Plains.SubsurfaceDepth = 4.0f;
	Plains.UnderwaterSurfaceMaterial = EVoxelMaterial::Sand;
	Plains.UnderwaterSubsurfaceMaterial = EVoxelMaterial::Sand;
	Biomes.Add(Plains);

	// Forest - Lush, humid areas with dense vegetation
	// Similar temperature to plains but requires higher moisture.
	FBiomeDefinition Forest;
	Forest.BiomeID = 1;
	Forest.Name = TEXT("Forest");
	Forest.TemperatureRange = FVector2D(-0.4, 0.7);
	Forest.MoistureRange = FVector2D(0.2, 1.0);
	Forest.ContinentalnessRange = FVector2D(-0.05, 1.0); // Near-coast to deep inland
	Forest.SelectionPriority = 3;
	Forest.SurfaceMaterial = EVoxelMaterial::Grass;
	Forest.SubsurfaceMaterial = EVoxelMaterial::Dirt;
	Forest.DeepMaterial = EVoxelMaterial::Stone;
	Forest.SurfaceDepth = 1.0f;
	Forest.SubsurfaceDepth = 5.0f; // Thicker soil layer in forests
	Forest.UnderwaterSurfaceMaterial = EVoxelMaterial::Dirt;
	Forest.UnderwaterSubsurfaceMaterial = EVoxelMaterial::Dirt;
	Biomes.Add(Forest);

	// Mountain - Cold, rocky high-altitude terrain
	// Cold temperatures with high continentalness (deep inland / elevated).
	FBiomeDefinition Mountain;
	Mountain.BiomeID = 2;
	Mountain.Name = TEXT("Mountain");
	Mountain.TemperatureRange = FVector2D(-1.0, -0.1);
	Mountain.MoistureRange = FVector2D(-1.0, 1.0);
	Mountain.ContinentalnessRange = FVector2D(0.3, 1.0); // Deep inland only
	Mountain.SelectionPriority = 5;
	Mountain.SurfaceMaterial = EVoxelMaterial::Stone;
	Mountain.SubsurfaceMaterial = EVoxelMaterial::Stone;
	Mountain.DeepMaterial = EVoxelMaterial::Stone;
	Mountain.SurfaceDepth = 1.0f;
	Mountain.SubsurfaceDepth = 3.0f;
	Mountain.UnderwaterSurfaceMaterial = EVoxelMaterial::Stone;
	Mountain.UnderwaterSubsurfaceMaterial = EVoxelMaterial::Stone;
	Biomes.Add(Mountain);

	// Ocean - Deep ocean to near-coast (all temperatures, all moisture)
	FBiomeDefinition Ocean;
	Ocean.BiomeID = 3;
	Ocean.Name = TEXT("Ocean");
	Ocean.TemperatureRange = FVector2D(-1.0, 1.0);
	Ocean.MoistureRange = FVector2D(-1.0, 1.0);
	Ocean.ContinentalnessRange = FVector2D(-1.0, -0.05); // Deep ocean to near-coast
	Ocean.SelectionPriority = 10;
	Ocean.SurfaceMaterial = EVoxelMaterial::Sand;
	Ocean.SubsurfaceMaterial = EVoxelMaterial::Sand;
	Ocean.DeepMaterial = EVoxelMaterial::Stone;
	Ocean.SurfaceDepth = 2.0f; // Thicker sand layer on ocean floor
	Ocean.SubsurfaceDepth = 5.0f;
	Ocean.UnderwaterSurfaceMaterial = EVoxelMaterial::Sand;
	Ocean.UnderwaterSubsurfaceMaterial = EVoxelMaterial::Sand;
	Biomes.Add(Ocean);

	// Setup default height material rules
	HeightMaterialRules.Empty();

	// Snow above snow line (high altitude peaks) - highest priority
	HeightMaterialRules.Add(FHeightMaterialRule(
		4000.0f,              // MinHeight
		MAX_FLT,              // MaxHeight
		EVoxelMaterial::Snow, // Material
		true,                 // bSurfaceOnly
		1.0f,                 // MaxDepthBelowSurface
		100                   // Priority
	));

	// Exposed rock at high altitude (just below snow line)
	HeightMaterialRules.Add(FHeightMaterialRule(
		3000.0f,               // MinHeight
		4000.0f,               // MaxHeight
		EVoxelMaterial::Stone, // Material
		true,                  // bSurfaceOnly
		2.0f,                  // MaxDepthBelowSurface
		50                     // Priority
	));

	// Setup default ore veins (Coal, Iron, Gold)
	GlobalOreVeins.Empty();

	// Coal - Common, medium depth, blob-shaped
	// MinDepth 12+ ensures ores stay below smooth terrain surface sampling range
	// NOTE: Using Stone (2) as placeholder until Coal textures are added to array index 10
	GlobalOreVeins.Add(FOreVeinConfig(
		TEXT("Coal"),
		EVoxelMaterial::Stone,   // MaterialID - use Stone until Coal textures added
		12.0f,                   // MinDepth (must be > 10 for smooth terrain)
		60.0f,                   // MaxDepth
		EOreVeinShape::Blob,     // Shape
		0.08f,                   // Frequency
		0.82f,                   // Threshold
		100,                     // SeedOffset
		10                       // Priority
	));

	// Iron - Moderate rarity, medium-deep, streak-shaped veins
	// NOTE: Using Stone (2) as placeholder until Iron textures are added to array index 11
	GlobalOreVeins.Add(FOreVeinConfig(
		TEXT("Iron"),
		EVoxelMaterial::Stone,   // MaterialID - use Stone until Iron textures added
		15.0f,                   // MinDepth
		100.0f,                  // MaxDepth
		EOreVeinShape::Streak,   // Shape (elongated veins)
		0.06f,                   // Frequency
		0.87f,                   // Threshold
		200,                     // SeedOffset
		20                       // Priority
	));

	// Gold - Rare, deep only, small blobs
	// NOTE: Using Sand (3) as placeholder until Gold textures are added to array index 12
	GlobalOreVeins.Add(FOreVeinConfig(
		TEXT("Gold"),
		EVoxelMaterial::Sand,    // MaterialID - use Sand until Gold textures added
		30.0f,                   // MinDepth (deep only)
		0.0f,                    // MaxDepth (no limit)
		EOreVeinShape::Blob,     // Shape
		0.04f,                   // Frequency
		0.93f,                   // Threshold (rare)
		300,                     // SeedOffset
		30                       // Priority (highest, checked first)
	));

	// Initialize continentalness curves with default keys matching old 3-point piecewise linear
	{
		FRichCurve* HeightCurvePtr = const_cast<FRichCurve*>(ContinentalnessHeightCurve.GetRichCurveConst());
		HeightCurvePtr->Reset();
		HeightCurvePtr->AddKey(-1.0f, -3000.0f);
		HeightCurvePtr->AddKey(0.0f, 0.0f);
		HeightCurvePtr->AddKey(1.0f, 1000.0f);
		for (auto It = HeightCurvePtr->GetKeyHandleIterator(); It; ++It)
		{
			HeightCurvePtr->SetKeyInterpMode(*It, RCIM_Linear);
		}

		FRichCurve* ScaleCurvePtr = const_cast<FRichCurve*>(ContinentalnessHeightScaleCurve.GetRichCurveConst());
		ScaleCurvePtr->Reset();
		ScaleCurvePtr->AddKey(-1.0f, 0.2f);
		ScaleCurvePtr->AddKey(1.0f, 1.0f);
		for (auto It = ScaleCurvePtr->GetKeyHandleIterator(); It; ++It)
		{
			ScaleCurvePtr->SetKeyInterpMode(*It, RCIM_Linear);
		}
	}

	// The erosion curves' default keys (D225, D234), linear between them
	{
		auto SetLinearKeys = [](FRuntimeFloatCurve& Curve, std::initializer_list<FVector2f> Keys)
		{
			FRichCurve* Rich = Curve.GetRichCurve();
			Rich->Reset();
			for (const FVector2f& Key : Keys)
			{
				Rich->AddKey(Key.X, Key.Y);
			}
			for (auto It = Rich->GetKeyHandleIterator(); It; ++It)
			{
				Rich->SetKeyInterpMode(*It, RCIM_Linear);
			}
		};
		SetLinearKeys(ErosionHeightScaleCurve, { { -1.0f, 0.35f }, { 0.0f, 1.0f }, { 1.0f, 1.6f } });
		SetLinearKeys(ErosionRidgeCurve, { { -1.0f, 0.0f }, { 0.2f, 0.0f }, { 0.7f, 1.0f }, { 1.0f, 1.0f } });
		SetLinearKeys(ErosionShapeWeightCurve, { { -1.0f, 1.0f }, { 1.0f, 1.0f } });
		SetLinearKeys(NoiseShapeCurve, { { -1.0f, -1.0f }, { 1.0f, 1.0f } });
	}

	// Eagerly rebuild caches so they're ready for worker threads (not thread-safe to rebuild lazily)
	RebuildBiomeIndexCache();
	RebuildHeightRulesCache();
	RebuildOreVeinsCache();
	RebuildBakedCurves();
	BuildGpuData();
}

void UVoxelBiomeConfiguration::ScaleContinentalnessHeights(float Factor)
{
	Modify();
	if (FRichCurve* Curve = ContinentalnessHeightCurve.GetRichCurve())
	{
		for (FRichCurveKey& Key : Curve->Keys)
		{
			Key.Value *= Factor;
			Key.ArriveTangent *= Factor;
			Key.LeaveTangent *= Factor;
		}
	}
	RebuildCaches();
}

void UVoxelBiomeConfiguration::RebuildBakedCurves()
{
	const int32 N = bFineContinentalnessCurves ? VOXELGEN_FINE_CURVE_SAMPLES : CONTINENTALNESS_CURVE_SAMPLE_COUNT;

	// A curve with no keys bakes to what its Eval gives at any time (its default value, else 0), as the bake has always
	// done; a missing curve to 0 for the offset and 1 for the multiplier.
	auto MissingValue = [](const FRuntimeFloatCurve& Curve, float NoCurveValue)
	{
		const FRichCurve* Rich = Curve.GetRichCurveConst();
		return Rich ? Rich->Eval(0.0f) : NoCurveValue;
	};
	FVoxelCurveBake::Bake(ContinentalnessHeightCurve, N, MissingValue(ContinentalnessHeightCurve, 0.0f), BakedHeightCurve);
	FVoxelCurveBake::Bake(ContinentalnessHeightScaleCurve, N, MissingValue(ContinentalnessHeightScaleCurve, 1.0f), BakedHeightScaleCurve);

	// The erosion tables: always the fine size; a curve with no keys bakes to its identity, then each sample is clamped to
	// what its reader can take (a scale at least 0, a ridge or a shape weight in [0, 1])
	FVoxelCurveBake::Bake(ErosionHeightScaleCurve, VOXELGEN_FINE_CURVE_SAMPLES, 1.0f, BakedErosionHeightScale);
	FVoxelCurveBake::Bake(ErosionRidgeCurve, VOXELGEN_FINE_CURVE_SAMPLES, 0.0f, BakedErosionRidge);
	FVoxelCurveBake::Bake(ErosionShapeWeightCurve, VOXELGEN_FINE_CURVE_SAMPLES, 1.0f, BakedErosionShapeWeight);
	for (float& Sample : BakedErosionHeightScale)
	{
		Sample = FMath::Max(Sample, 0.0f);
	}
	for (float& Sample : BakedErosionRidge)
	{
		Sample = FMath::Clamp(Sample, 0.0f, 1.0f);
	}
	for (float& Sample : BakedErosionShapeWeight)
	{
		Sample = FMath::Clamp(Sample, 0.0f, 1.0f);
	}

	// The noise shape's table (D234): a curve with no keys is the identity, which is not a constant, so the ramp is
	// written out; the samples are not clamped (a curve may reach beyond [-1, 1], and the bounds account for it)
	FVoxelCurveBake::Bake(NoiseShapeCurve, VOXELGEN_FINE_CURVE_SAMPLES, 0.0f, BakedNoiseShape);
	const FRichCurve* ShapeRich = NoiseShapeCurve.GetRichCurveConst();
	if (!ShapeRich || ShapeRich->GetNumKeys() == 0)
	{
		for (int32 Index = 0; Index < BakedNoiseShape.Num(); ++Index)
		{
			BakedNoiseShape[Index] = -1.0f + 2.0f * static_cast<float>(Index) / static_cast<float>(BakedNoiseShape.Num() - 1);
		}
	}
}

bool UVoxelBiomeConfiguration::ErosionReachesRidgedForm() const
{
	if (!bEnableErosion)
	{
		return false;
	}
	// The lookup interpolates between samples, so the weight is over 0 somewhere exactly where a sample is
	for (const float Sample : BakedErosionRidge)
	{
		if (Sample > 0.0f)
		{
			return true;
		}
	}
	return false;
}

FString UVoxelBiomeConfiguration::DescribeTerrainRegions(bool bHeightmapWorld) const
{
	TArray<FString> Parts;
	if (bEnableContinentalness && bFineContinentalnessCurves)
	{
		Parts.Add(TEXT("FineCont=1"));
	}
	if (bHeightmapWorld && bEnableErosion)
	{
		const uint32 Curves = FVoxelCurveBake::Hash(BakedErosionShapeWeight,
			FVoxelCurveBake::Hash(BakedErosionRidge, FVoxelCurveBake::Hash(BakedErosionHeightScale)));
		Parts.Add(FString::Printf(TEXT("Erosion=1;EroFreq=%.9g;EroSeed=%d;EroEq=%d;EroCurves=%08X"),
			ErosionNoiseFrequency, ErosionSeedOffset, bEqualizeErosion ? 1 : 0, Curves));
	}
	if (bHeightmapWorld && bEnableNoiseShape)
	{
		Parts.Add(FString::Printf(TEXT("NoiseShape=%08X"), FVoxelCurveBake::Hash(BakedNoiseShape)));
	}
	return FString::Join(Parts, TEXT(";"));
}

void UVoxelBiomeConfiguration::BuildGpuData()
{
	BakedGpuBiomes.Reset();
	BakedGpuHeightRules.Reset();
	BakedGpuOreVeins.Reset();

	// Biomes (in Biomes array order — the shader blend visits them in the same order) + per-biome ores
	// flattened into BakedGpuOreVeins. Each biome resolves its applicable ores exactly like the CPU
	// per-voxel path (GetOreVeinsForBiome: biome-specific override or global, priority-sorted).
	for (const FBiomeDefinition& Biome : Biomes)
	{
		TArray<FOreVeinConfig> Ores;
		GetOreVeinsForBiome(Biome.BiomeID, Ores);

		const int32 OreStart = BakedGpuOreVeins.Num() / GPU_OREVEIN_FLOAT4_STRIDE;
		for (const FOreVeinConfig& Ore : Ores)
		{
			BakedGpuOreVeins.Add(FVector4f(static_cast<float>(Ore.MaterialID), Ore.MinDepth, Ore.MaxDepth, static_cast<float>(static_cast<uint8>(Ore.Shape))));
			BakedGpuOreVeins.Add(FVector4f(Ore.Frequency, Ore.Threshold, static_cast<float>(Ore.SeedOffset), Ore.Rarity));
			BakedGpuOreVeins.Add(FVector4f(Ore.StreakStretch, 0.0f, 0.0f, 0.0f));
		}
		const int32 OreCount = Ores.Num();

		BakedGpuBiomes.Add(FVector4f(Biome.TemperatureRange.X, Biome.TemperatureRange.Y, Biome.MoistureRange.X, Biome.MoistureRange.Y));
		BakedGpuBiomes.Add(FVector4f(Biome.ContinentalnessRange.X, Biome.ContinentalnessRange.Y, Biome.SurfaceDepth, Biome.SubsurfaceDepth));
		BakedGpuBiomes.Add(FVector4f(static_cast<float>(Biome.SurfaceMaterial), static_cast<float>(Biome.SubsurfaceMaterial), static_cast<float>(Biome.DeepMaterial), static_cast<float>(Biome.UnderwaterSurfaceMaterial)));
		BakedGpuBiomes.Add(FVector4f(static_cast<float>(Biome.UnderwaterSubsurfaceMaterial), static_cast<float>(Biome.SelectionPriority), static_cast<float>(OreStart), static_cast<float>(OreCount)));
		BakedGpuBiomes.Add(FVector4f(static_cast<float>(Biome.BiomeID), static_cast<float>(Biome.ErosionRange.X), static_cast<float>(Biome.ErosionRange.Y), 0.0f));
	}

	// Height rules — priority-sorted mirror of ApplyHeightMaterialRules (first applicable wins).
	if (bHeightRulesCacheDirty)
	{
		RebuildHeightRulesCache();
	}
	for (const FHeightMaterialRule& Rule : SortedHeightRules)
	{
		BakedGpuHeightRules.Add(FVector4f(Rule.MinHeight, Rule.MaxHeight, Rule.MaxDepthBelowSurface, static_cast<float>(Rule.MaterialID)));
		BakedGpuHeightRules.Add(FVector4f(Rule.bSurfaceOnly ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f));
	}

	// The curve tables, built when the shader reads any of them: with the fine bake, the two continentalness curves in
	// their tables (without it those two stay zero: the shader reads the 32-sample curves from its constant arrays); with
	// the erosion field or the noise shape, the erosion's three tables and the shape's (always baked at the fine size)
	BakedGpuCurveTables.Reset();
	const bool bFineTables = bFineContinentalnessCurves && BakedHeightCurve.Num() == VOXELGEN_FINE_CURVE_SAMPLES
		&& BakedHeightScaleCurve.Num() == VOXELGEN_FINE_CURVE_SAMPLES;
	if (bFineTables || bEnableErosion || bEnableNoiseShape)
	{
		constexpr int32 Float4sPerTable = VOXELGEN_FINE_CURVE_SAMPLES / 4;
		BakedGpuCurveTables.SetNumZeroed(VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable);
		if (bFineTables)
		{
			PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_CONT_OFFSET, BakedHeightCurve);
			PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_CONT_SCALE, BakedHeightScaleCurve);
		}
		PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_ERO_SCALE, BakedErosionHeightScale);
		PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_ERO_RIDGE, BakedErosionRidge);
		PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_ERO_SHAPE_WEIGHT, BakedErosionShapeWeight);
		PackGpuCurveTable(BakedGpuCurveTables, VOXELGEN_CURVE_TABLE_NOISE_SHAPE, BakedNoiseShape);
	}

	BakedGpuBiomeCount = Biomes.Num();
	BakedGpuHeightRuleCount = SortedHeightRules.Num();
	BakedGpuOreVeinCount = BakedGpuOreVeins.Num() / GPU_OREVEIN_FLOAT4_STRIDE;
}

bool UVoxelBiomeConfiguration::PackGpuCurveTable(TArray<FVector4f>& Tables, int32 Table, const TArray<float>& Samples)
{
	constexpr int32 Float4sPerTable = VOXELGEN_FINE_CURVE_SAMPLES / 4;
	if (Table < 0 || Table >= VOXELGEN_CURVE_TABLE_COUNT || Tables.Num() < VOXELGEN_CURVE_TABLE_COUNT * Float4sPerTable)
	{
		UE_LOG(LogVoxelCore, Warning, TEXT("PackGpuCurveTable: table %d does not fit the %d float4s given"), Table, Tables.Num());
		return false;
	}
	const int32 NumSamples = FMath::Min(Samples.Num(), VOXELGEN_FINE_CURVE_SAMPLES);
	for (int32 i = 0; i < NumSamples; ++i)
	{
		Tables[Table * Float4sPerTable + i / 4][i % 4] = Samples[i];
	}
	// The samples a short table lacks: its identity (FVoxelCurveBake::Eval's missing value), the continentalness tables
	// excepted, which keep what the array holds
	if (Table == VOXELGEN_CURVE_TABLE_CONT_OFFSET || Table == VOXELGEN_CURVE_TABLE_CONT_SCALE)
	{
		return true;
	}
	for (int32 i = NumSamples; i < VOXELGEN_FINE_CURVE_SAMPLES; ++i)
	{
		float Identity = 0.0f;
		switch (Table)
		{
		case VOXELGEN_CURVE_TABLE_ERO_SCALE:
		case VOXELGEN_CURVE_TABLE_ERO_SHAPE_WEIGHT:
			Identity = 1.0f;
			break;
		case VOXELGEN_CURVE_TABLE_NOISE_SHAPE:
			Identity = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(VOXELGEN_FINE_CURVE_SAMPLES - 1);
			break;
		default: // VOXELGEN_CURVE_TABLE_ERO_RIDGE
			Identity = 0.0f;
			break;
		}
		Tables[Table * Float4sPerTable + i / 4][i % 4] = Identity;
	}
	return true;
}

void UVoxelBiomeConfiguration::GetContinentalnessTerrainParams(float Continentalness, float& OutHeightOffset, float& OutHeightScaleMultiplier) const
{
	// Shared curve-lerp core (FVoxelBiomeSnapshot uses the same one, so the UObject and snapshot
	// paths cannot drift).
	FVoxelBiomeSnapshot::EvalBakedCurves(
		BakedHeightCurve, BakedHeightScaleCurve, Continentalness, OutHeightOffset, OutHeightScaleMultiplier);
}

void UVoxelBiomeConfiguration::RebuildBiomeIndexCache() const
{
	BiomeIDToIndex.Empty();
	for (int32 i = 0; i < Biomes.Num(); ++i)
	{
		BiomeIDToIndex.Add(Biomes[i].BiomeID, i);
	}
	bBiomeIndexCacheDirty = false;
}

void UVoxelBiomeConfiguration::RebuildHeightRulesCache() const
{
	SortedHeightRules = HeightMaterialRules;
	SortedHeightRules.Sort([](const FHeightMaterialRule& A, const FHeightMaterialRule& B) {
		return A.Priority > B.Priority; // Higher priority first
	});
	bHeightRulesCacheDirty = false;
}

void UVoxelBiomeConfiguration::RebuildOreVeinsCache() const
{
	SortedGlobalOres = GlobalOreVeins;
	SortedGlobalOres.Sort([](const FOreVeinConfig& A, const FOreVeinConfig& B) {
		return A.Priority > B.Priority; // Higher priority first
	});
	bOreVeinsCacheDirty = false;
}

void UVoxelBiomeConfiguration::GetOreVeinsForBiome(uint8 BiomeID, TArray<FOreVeinConfig>& OutOres) const
{
	OutOres.Empty();

	if (!bEnableOreVeins)
	{
		return;
	}

	// Rebuild cache if needed
	if (bOreVeinsCacheDirty)
	{
		RebuildOreVeinsCache();
	}

	// Get the biome definition
	const FBiomeDefinition* Biome = GetBiome(BiomeID);

	if (Biome && Biome->BiomeOreVeins.Num() > 0)
	{
		// Biome has its own ores
		if (Biome->bAddToGlobalOres)
		{
			// Combine biome ores with global ores
			OutOres = SortedGlobalOres;
			OutOres.Append(Biome->BiomeOreVeins);

			// Re-sort by priority
			OutOres.Sort([](const FOreVeinConfig& A, const FOreVeinConfig& B) {
				return A.Priority > B.Priority;
			});
		}
		else
		{
			// Biome ores replace global ores
			OutOres = Biome->BiomeOreVeins;
			OutOres.Sort([](const FOreVeinConfig& A, const FOreVeinConfig& B) {
				return A.Priority > B.Priority;
			});
		}
	}
	else
	{
		// Use global ores
		OutOres = SortedGlobalOres;
	}
}

const FBiomeDefinition* UVoxelBiomeConfiguration::GetBiome(uint8 BiomeID) const
{
	if (bBiomeIndexCacheDirty)
	{
		RebuildBiomeIndexCache();
	}

	const int32* IndexPtr = BiomeIDToIndex.Find(BiomeID);
	if (IndexPtr && *IndexPtr < Biomes.Num())
	{
		return &Biomes[*IndexPtr];
	}

	return nullptr;
}

const FBiomeDefinition* UVoxelBiomeConfiguration::SelectBiome(float Temperature, float Moisture, float Continentalness) const
{
	if (Biomes.Num() == 0)
	{
		return nullptr;
	}

	// Clamp values to valid range
	Temperature = FMath::Clamp(Temperature, -1.0f, 1.0f);
	Moisture = FMath::Clamp(Moisture, -1.0f, 1.0f);
	Continentalness = FMath::Clamp(Continentalness, -1.0f, 1.0f);

	// Data-driven priority selection: filter by containment, return highest SelectionPriority
	const FBiomeDefinition* BestBiome = nullptr;
	int32 BestPriority = INT_MIN;

	for (const FBiomeDefinition& Biome : Biomes)
	{
		if (Biome.Contains(Temperature, Moisture, Continentalness) && Biome.SelectionPriority > BestPriority)
		{
			BestBiome = &Biome;
			BestPriority = Biome.SelectionPriority;
		}
	}

	// Fallback to first biome if no containment match
	return BestBiome ? BestBiome : &Biomes[0];
}

uint8 UVoxelBiomeConfiguration::SelectBiomeID(float Temperature, float Moisture, float Continentalness) const
{
	const FBiomeDefinition* Biome = SelectBiome(Temperature, Moisture, Continentalness);
	return Biome ? Biome->BiomeID : 0;
}

FBiomeBlend UVoxelBiomeConfiguration::GetBiomeBlend(float Temperature, float Moisture, float Continentalness, float Erosion) const
{
	// Shared algorithm core (FVoxelBiomeSnapshot uses the same one, so the UObject and snapshot
	// paths cannot drift). The erosion gate only where the configuration has the field.
	return FVoxelBiomeSnapshot::ComputeBiomeBlend(Biomes, BiomeBlendWidth, Temperature, Moisture, Continentalness, Erosion, bEnableErosion);
}

uint8 UVoxelBiomeConfiguration::GetBlendedMaterial(const FBiomeBlend& Blend, float DepthBelowSurface, const FVoxelBlendDitherKey& Dither) const
{
	// Shared algorithm core — see FVoxelBiomeSnapshot.
	return FVoxelBiomeSnapshot::SelectBlendedMaterial(Biomes, Blend, DepthBelowSurface, Dither);
}

uint8 UVoxelBiomeConfiguration::GetBlendedMaterialWithWater(const FBiomeBlend& Blend, float DepthBelowSurface,
	float TerrainSurfaceHeight, float WaterLevel, const FVoxelBlendDitherKey& Dither) const
{
	// Shared algorithm core — see FVoxelBiomeSnapshot.
	return FVoxelBiomeSnapshot::SelectBlendedMaterialWithWater(Biomes, Blend, DepthBelowSurface,
		TerrainSurfaceHeight, WaterLevel, bEnableUnderwaterMaterials, DefaultUnderwaterMaterial, Dither);
}

uint8 UVoxelBiomeConfiguration::ApplyHeightMaterialRules(uint8 CurrentMaterial, float WorldHeight, float DepthBelowSurface) const
{
	if (!bEnableHeightMaterials || HeightMaterialRules.Num() == 0)
	{
		return CurrentMaterial;
	}

	if (bHeightRulesCacheDirty)
	{
		RebuildHeightRulesCache();
	}

	// Shared algorithm core (priority order guaranteed by the sorted cache) — see FVoxelBiomeSnapshot.
	return FVoxelBiomeSnapshot::ApplyHeightRules(SortedHeightRules, CurrentMaterial, WorldHeight, DepthBelowSurface);
}

bool UVoxelBiomeConfiguration::IsValid() const
{
	return Biomes.Num() > 0;
}

void UVoxelBiomeConfiguration::LogConfiguration() const
{
	UE_LOG(LogVoxelCore, Log, TEXT("========== BiomeConfiguration Dump =========="));
	UE_LOG(LogVoxelCore, Log, TEXT("Asset: %s"), *GetPathName());
	UE_LOG(LogVoxelCore, Log, TEXT("BlendWidth=%.3f, HeightMaterials=%s, OreVeins=%s, UnderwaterMaterials=%s"),
		BiomeBlendWidth, bEnableHeightMaterials ? TEXT("ON") : TEXT("OFF"),
		bEnableOreVeins ? TEXT("ON") : TEXT("OFF"), bEnableUnderwaterMaterials ? TEXT("ON") : TEXT("OFF"));
	UE_LOG(LogVoxelCore, Log, TEXT("TempFreq=%.7f, MoistFreq=%.7f, TempSeed=%d, MoistSeed=%d"),
		TemperatureNoiseFrequency, MoistureNoiseFrequency, TemperatureSeedOffset, MoistureSeedOffset);
	if (bEnableContinentalness)
	{
		const FRichCurve* HC = ContinentalnessHeightCurve.GetRichCurveConst();
		const FRichCurve* SC = ContinentalnessHeightScaleCurve.GetRichCurveConst();
		const int32 HKeys = HC ? HC->GetNumKeys() : 0;
		const int32 SKeys = SC ? SC->GetNumKeys() : 0;
		float HMin = 0.0f, HMax = 0.0f, SMin = 1.0f, SMax = 1.0f;
		if (BakedHeightCurve.Num() > 0)
		{
			HMin = FMath::Min(BakedHeightCurve);
			HMax = FMath::Max(BakedHeightCurve);
		}
		if (BakedHeightScaleCurve.Num() > 0)
		{
			SMin = FMath::Min(BakedHeightScaleCurve);
			SMax = FMath::Max(BakedHeightScaleCurve);
		}
		UE_LOG(LogVoxelCore, Log, TEXT("Continentalness: Freq=%.7f, Seed=%d, HeightCurve(%d keys, range %.0f..%.0f), ScaleCurve(%d keys, range %.2f..%.2f)"),
			ContinentalnessNoiseFrequency, ContinentalnessSeedOffset,
			HKeys, HMin, HMax, SKeys, SMin, SMax);
	}
	if (bEnableErosion)
	{
		auto Range = [](const TArray<float>& Samples, float& OutMin, float& OutMax)
		{
			OutMin = Samples.Num() > 0 ? FMath::Min(Samples) : 0.0f;
			OutMax = Samples.Num() > 0 ? FMath::Max(Samples) : 0.0f;
		};
		float ScaleMin, ScaleMax, RidgeMin, RidgeMax, WeightMin, WeightMax;
		Range(BakedErosionHeightScale, ScaleMin, ScaleMax);
		Range(BakedErosionRidge, RidgeMin, RidgeMax);
		Range(BakedErosionShapeWeight, WeightMin, WeightMax);
		UE_LOG(LogVoxelCore, Log, TEXT("Erosion: Freq=%.7f, Seed=%d, Equalize=%s, HeightScale(%.2f..%.2f), Ridge(%.2f..%.2f), ShapeWeight(%.2f..%.2f)"),
			ErosionNoiseFrequency, ErosionSeedOffset, bEqualizeErosion ? TEXT("ON") : TEXT("OFF"),
			ScaleMin, ScaleMax, RidgeMin, RidgeMax, WeightMin, WeightMax);
	}
	if (bEnableNoiseShape)
	{
		const float ShapeMin = BakedNoiseShape.Num() > 0 ? FMath::Min(BakedNoiseShape) : 0.0f;
		const float ShapeMax = BakedNoiseShape.Num() > 0 ? FMath::Max(BakedNoiseShape) : 0.0f;
		UE_LOG(LogVoxelCore, Log, TEXT("Noise shape: range(%.2f..%.2f)"), ShapeMin, ShapeMax);
	}

	UE_LOG(LogVoxelCore, Log, TEXT("--- Biomes (%d) ---"), Biomes.Num());
	for (const FBiomeDefinition& B : Biomes)
	{
		UE_LOG(LogVoxelCore, Log, TEXT("  [%d] %s (Pri=%d): Temp(%.2f..%.2f) Moist(%.2f..%.2f) Cont(%.2f..%.2f) Erosion(%.2f..%.2f)"),
			B.BiomeID, *B.Name, B.SelectionPriority, B.TemperatureRange.X, B.TemperatureRange.Y,
			B.MoistureRange.X, B.MoistureRange.Y,
			B.ContinentalnessRange.X, B.ContinentalnessRange.Y,
			B.ErosionRange.X, B.ErosionRange.Y);
		UE_LOG(LogVoxelCore, Log, TEXT("       Surface=%d Subsurface=%d Deep=%d  SurfDepth=%.1f SubDepth=%.1f"),
			B.SurfaceMaterial, B.SubsurfaceMaterial, B.DeepMaterial,
			B.SurfaceDepth, B.SubsurfaceDepth);
		UE_LOG(LogVoxelCore, Log, TEXT("       UnderwaterSurf=%d UnderwaterSub=%d  BiomeOres=%d AddToGlobal=%s"),
			B.UnderwaterSurfaceMaterial, B.UnderwaterSubsurfaceMaterial,
			B.BiomeOreVeins.Num(), B.bAddToGlobalOres ? TEXT("Y") : TEXT("N"));
	}

	UE_LOG(LogVoxelCore, Log, TEXT("--- Height Rules (%d) ---"), HeightMaterialRules.Num());
	for (const FHeightMaterialRule& R : HeightMaterialRules)
	{
		UE_LOG(LogVoxelCore, Log, TEXT("  Mat=%d Height(%.0f..%.0f) SurfOnly=%s MaxDepth=%.1f Priority=%d"),
			R.MaterialID, R.MinHeight, R.MaxHeight,
			R.bSurfaceOnly ? TEXT("Y") : TEXT("N"), R.MaxDepthBelowSurface, R.Priority);
	}

	UE_LOG(LogVoxelCore, Log, TEXT("--- Global Ore Veins (%d) ---"), GlobalOreVeins.Num());
	for (const FOreVeinConfig& O : GlobalOreVeins)
	{
		UE_LOG(LogVoxelCore, Log, TEXT("  %s: Mat=%d Depth(%.0f..%.0f) Shape=%s Freq=%.4f Thresh=%.3f Seed=%d Pri=%d"),
			*O.Name, O.MaterialID, O.MinDepth, O.MaxDepth,
			O.Shape == EOreVeinShape::Blob ? TEXT("Blob") : TEXT("Streak"),
			O.Frequency, O.Threshold, O.SeedOffset, O.Priority);
	}

	UE_LOG(LogVoxelCore, Log, TEXT("========== End BiomeConfiguration Dump =========="));
}

#if WITH_EDITOR
EDataValidationResult UVoxelBiomeConfiguration::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);

	if (Biomes.Num() == 0)
	{
		Context.AddError(FText::FromString(TEXT("No biomes defined. Call InitializeDefaults() or add biomes manually.")));
		Result = EDataValidationResult::Invalid;
	}

	// Check for duplicate BiomeIDs
	TSet<uint8> SeenIDs;
	for (const FBiomeDefinition& Biome : Biomes)
	{
		if (SeenIDs.Contains(Biome.BiomeID))
		{
			Context.AddError(FText::FromString(FString::Printf(
				TEXT("Duplicate BiomeID %d found. Each biome must have a unique ID."), Biome.BiomeID)));
			Result = EDataValidationResult::Invalid;
		}
		SeenIDs.Add(Biome.BiomeID);
	}

	// Validate temperature/moisture/continentalness ranges
	for (const FBiomeDefinition& Biome : Biomes)
	{
		if (Biome.TemperatureRange.X > Biome.TemperatureRange.Y)
		{
			Context.AddWarning(FText::FromString(FString::Printf(
				TEXT("Biome '%s' has invalid temperature range (min > max)."), *Biome.Name)));
		}
		if (Biome.MoistureRange.X > Biome.MoistureRange.Y)
		{
			Context.AddWarning(FText::FromString(FString::Printf(
				TEXT("Biome '%s' has invalid moisture range (min > max)."), *Biome.Name)));
		}
		if (Biome.ContinentalnessRange.X > Biome.ContinentalnessRange.Y)
		{
			Context.AddWarning(FText::FromString(FString::Printf(
				TEXT("Biome '%s' has invalid continentalness range (min > max)."), *Biome.Name)));
		}
		// A biome's erosion range is ignored without the erosion field, so it is checked only with bEnableErosion
		if (bEnableErosion)
		{
			if (Biome.ErosionRange.X > Biome.ErosionRange.Y)
			{
				Context.AddWarning(FText::FromString(FString::Printf(
					TEXT("Biome '%s' has invalid erosion range (min > max)."), *Biome.Name)));
			}
			else if (Biome.ErosionRange.X > 1.0 || Biome.ErosionRange.Y < -1.0)
			{
				// The erosion field lies in [-1, 1]: a range wholly outside it holds no column
				Context.AddWarning(FText::FromString(FString::Printf(
					TEXT("Biome '%s' has an erosion range (%.2f..%.2f) outside the field's -1..1: no erosion value reaches it."),
					*Biome.Name, Biome.ErosionRange.X, Biome.ErosionRange.Y)));
			}
		}
	}

	if (bEnableErosion && !(ErosionNoiseFrequency > 0.0f))
	{
		Context.AddError(FText::FromString(FString::Printf(
			TEXT("ErosionNoiseFrequency is %g: the erosion field needs a frequency over 0."), ErosionNoiseFrequency)));
		Result = EDataValidationResult::Invalid;
	}

	// Validate height rules
	for (const FHeightMaterialRule& Rule : HeightMaterialRules)
	{
		if (Rule.MinHeight > Rule.MaxHeight)
		{
			Context.AddWarning(FText::FromString(FString::Printf(
				TEXT("Height rule has invalid range (min %.0f > max %.0f)."), Rule.MinHeight, Rule.MaxHeight)));
		}
	}

	return Result;
}

void UVoxelBiomeConfiguration::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Eagerly rebuild caches so they're ready for worker threads (not thread-safe to rebuild lazily)
	RebuildBiomeIndexCache();
	RebuildHeightRulesCache();
	RebuildOreVeinsCache();
	RebuildBakedCurves();
	BuildGpuData();
}
#endif
