// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelFieldTypes.h"

#include "VoxelWorldConfiguration.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelMaterialDefinition.h"

#include "IVoxelWorldMode.h"
#include "InfinitePlaneWorldMode.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelWorldModeFactory.h"

#include "VoxelSurfaceQuery.h"
#include "VoxelCaveQuery.h"
#include "VoxelRelief3D.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoise.h"

#define LOCTEXT_NAMESPACE "VoxelEditorFields"

// ============================================================================
// FVoxelFieldSampleContext
// ============================================================================

FVoxelFieldSampleContext FVoxelFieldSampleContext::FromConfiguration(const UVoxelWorldConfiguration* Config)
{
	FVoxelFieldSampleContext Ctx;
	if (!Config)
	{
		return Ctx;
	}

	Ctx.NoiseParams = Config->GetNoiseParams();
	Ctx.VoxelSize = Config->VoxelSize;
	Ctx.WorldOrigin = Config->WorldOrigin;
	Ctx.bEnableBiomes = Config->bEnableBiomes;
	Ctx.BiomeConfig = Config->bEnableBiomes ? Config->BiomeConfiguration : nullptr;
	Ctx.bEnableCaves = Config->bEnableCaves;
	Ctx.CaveConfig = Config->bEnableCaves ? Config->CaveConfiguration : nullptr;
	Ctx.Water = FVoxelWaterLevels::FromConfig(*Config);
	Ctx.bPlanet = Config->WorldMode == EWorldMode::SphericalPlanet;
	Ctx.PlanetRadius = Config->WorldRadius;

	// The analytic world mode, from the factory generation and the chunk manager use (WM-A1), so sampled
	// height/material/biome match generation. The factory sets the biome context the way generation applies
	// continentalness: whenever the config has a biome configuration, whatever bEnableBiomes says.
	Ctx.WorldMode = FVoxelWorldModeFactory::Create(*Config);

	// Value snapshot for the material/biome surface queries (same data the world mode captured).
	Ctx.BiomeSnapshot = FVoxelBiomeSnapshot::FromConfig(Ctx.BiomeConfig);

	// Derive the biome-climate noise params — mirrors FVoxelCPUNoiseGenerator / UVoxelMapSubsystem.
	auto InitClimate = [](FVoxelNoiseParams& P)
	{
		P.NoiseType = EVoxelNoiseType::Simplex;
		P.Octaves = 2;
		P.Persistence = 0.5f;
		P.Lacunarity = 2.0f;
	};
	InitClimate(Ctx.TempNoiseParams);
	InitClimate(Ctx.MoistureNoiseParams);
	InitClimate(Ctx.ContinentalnessNoiseParams);

	const int32 Seed = Ctx.NoiseParams.Seed;
	if (Ctx.bEnableBiomes && Ctx.BiomeConfig)
	{
		Ctx.TempNoiseParams.Seed = Seed + Ctx.BiomeConfig->TemperatureSeedOffset;
		Ctx.TempNoiseParams.Frequency = Ctx.BiomeConfig->TemperatureNoiseFrequency;
		Ctx.MoistureNoiseParams.Seed = Seed + Ctx.BiomeConfig->MoistureSeedOffset;
		Ctx.MoistureNoiseParams.Frequency = Ctx.BiomeConfig->MoistureNoiseFrequency;

		if (Ctx.BiomeConfig->bEnableContinentalness)
		{
			Ctx.bUseContinentalness = true;
			Ctx.ContinentalnessNoiseParams.Seed = Seed + Ctx.BiomeConfig->ContinentalnessSeedOffset;
			Ctx.ContinentalnessNoiseParams.Frequency = Ctx.BiomeConfig->ContinentalnessNoiseFrequency;
		}
	}
	else
	{
		// Fallback defaults matching VoxelCPUNoiseGenerator when biomes are on but no config is set.
		Ctx.TempNoiseParams.Seed = Seed + 1234;
		Ctx.TempNoiseParams.Frequency = 0.00005f;
		Ctx.MoistureNoiseParams.Seed = Seed + 5678;
		Ctx.MoistureNoiseParams.Frequency = 0.00007f;
	}

	Ctx.bValid = true;
	return Ctx;
}

FVector FVoxelFieldSampleContext::PlanetDirectionAbove(double X, double Y) const
{
	const double DX = X - WorldOrigin.X;
	const double DY = Y - WorldOrigin.Y;
	const double R = PlanetRadius;
	const FVector Direction = FVector(DX, DY, FMath::Sqrt(FMath::Max(0.0, R * R - DX * DX - DY * DY))).GetSafeNormal();
	return Direction.IsNearlyZero() ? FVector::UpVector : Direction;
}

FVoxelSurfaceSample FVoxelFieldSampleContext::PlanetSurfaceAbove(double X, double Y) const
{
	return FVoxelSurfaceQuery::SampleSurfacePoint(*WorldMode, WorldOrigin + PlanetDirectionAbove(X, Y) * PlanetRadius, VoxelSize,
		NoiseParams, BiomeSnapshot, Water);
}

FVoxelSurfaceSample FVoxelFieldSampleContext::SurfaceAbove(double X, double Y) const
{
	if (bPlanet)
	{
		return PlanetSurfaceAbove(X, Y);
	}
	// A heightmap world: the sample at (X, Y) (SampleSurface at the float position, with the water over that column).
	return FVoxelSurfaceQuery::SampleSurfacePoint(*WorldMode, FVector(X, Y, 0.0), VoxelSize, NoiseParams, BiomeSnapshot, Water);
}

FVector FVoxelFieldSampleContext::ClimateSamplePoint(double X, double Y) const
{
	// A planet's climate is the planet noise at the direction's point on the datum sphere (WM-BP5), as generation samples it.
	return bPlanet ? FSphericalPlanetWorldMode::GetNoiseSamplePoint(PlanetDirectionAbove(X, Y), PlanetRadius) : FVector(X, Y, 0.0);
}

// ============================================================================
// FVoxelEditorField color mapping
// ============================================================================

FColor FVoxelEditorField::MapScalarToColor(float Value, float RangeMin, float RangeMax) const
{
	const float T = (RangeMax > RangeMin)
		? FMath::Clamp((Value - RangeMin) / (RangeMax - RangeMin), 0.0f, 1.0f)
		: 0.0f;
	// Explicit lerp using FLinearColor's member operators (avoids relying on float * FLinearColor).
	const FLinearColor Mixed = RampLow + (RampHigh - RampLow) * T;
	return Mixed.ToFColor(/*bSRGB=*/true);
}

FColor FVoxelEditorField::MapCategoricalToColor(float Value) const
{
	const int32 CategoryId = FMath::Clamp(FMath::RoundToInt(Value), 0, 255);

	if (ColorMode == EVoxelFieldColor::MaterialPalette)
	{
		return FVoxelMaterialRegistry::GetMaterialColor(static_cast<uint8>(CategoryId));
	}

	// BiomePalette (and default): distinct hashed hue per id via golden-ratio spacing.
	const float Hue01 = FMath::Fmod(static_cast<float>(CategoryId) * 0.61803398875f, 1.0f);
	const uint8 H = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Hue01 * 255.0f), 0, 255));
	return FLinearColor::MakeFromHSV8(H, /*S=*/190, /*V=*/220).ToFColor(/*bSRGB=*/true);
}

FText FVoxelEditorField::GetCategoryLabel(const FVoxelFieldSampleContext& Ctx, int32 CategoryId) const
{
	const int32 ClampedId = FMath::Clamp(CategoryId, 0, 255);

	if (ColorMode == EVoxelFieldColor::MaterialPalette)
	{
		if (const FVoxelMaterialDefinition* Mat = FVoxelMaterialRegistry::GetMaterial(static_cast<uint8>(ClampedId)))
		{
			if (!Mat->Name.IsEmpty())
			{
				return FText::Format(LOCTEXT("MatLabel", "{0}  (#{1})"), FText::FromString(Mat->Name), FText::AsNumber(ClampedId));
			}
		}
		return FText::Format(LOCTEXT("MatIdLabel", "Material #{0}"), FText::AsNumber(ClampedId));
	}

	if (ColorMode == EVoxelFieldColor::BiomePalette)
	{
		if (Ctx.BiomeConfig)
		{
			if (const FBiomeDefinition* Biome = Ctx.BiomeConfig->GetBiome(static_cast<uint8>(ClampedId)))
			{
				if (!Biome->Name.IsEmpty())
				{
					return FText::Format(LOCTEXT("BiomeLabel", "{0}  (#{1})"), FText::FromString(Biome->Name), FText::AsNumber(ClampedId));
				}
			}
		}
		return FText::Format(LOCTEXT("BiomeIdLabel", "Biome #{0}"), FText::AsNumber(ClampedId));
	}

	return FText::AsNumber(ClampedId);
}

// ============================================================================
// FVoxelFieldRegistry
// ============================================================================

namespace
{
	TArray<FVoxelEditorField>& GetMutableFields()
	{
		static TArray<FVoxelEditorField> Fields;
		return Fields;
	}

	bool GBuiltinsRegistered = false;
}

void FVoxelFieldRegistry::RegisterField(const FVoxelEditorField& Field)
{
	TArray<FVoxelEditorField>& Fields = GetMutableFields();
	for (FVoxelEditorField& Existing : Fields)
	{
		if (Existing.Id == Field.Id)
		{
			Existing = Field;
			return;
		}
	}
	Fields.Add(Field);
}

const FVoxelEditorField* FVoxelFieldRegistry::FindField(FName Id)
{
	for (const FVoxelEditorField& Field : GetMutableFields())
	{
		if (Field.Id == Id)
		{
			return &Field;
		}
	}
	return nullptr;
}

const TArray<FVoxelEditorField>& FVoxelFieldRegistry::GetFields()
{
	return GetMutableFields();
}

TArray<FName> FVoxelFieldRegistry::GetFieldIds()
{
	TArray<FName> Ids;
	for (const FVoxelEditorField& Field : GetMutableFields())
	{
		Ids.Add(Field.Id);
	}
	return Ids;
}

void FVoxelFieldRegistry::EnsureBuiltinsRegistered()
{
	if (GBuiltinsRegistered)
	{
		return;
	}
	GBuiltinsRegistered = true;

	// --- Terrain height (auto-ranged for contrast) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Height");
		F.DisplayName = LOCTEXT("FieldHeight", "Terrain Height");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.bAutoRange = true;
		F.Units = LOCTEXT("UnitCm", "cm");
		F.RampLow = FLinearColor(0.02f, 0.05f, 0.25f);
		F.RampHigh = FLinearColor(1.0f, 0.98f, 0.85f);
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			return C.SurfaceHeightOf(C.SurfaceAbove(X, Y));
		};
		RegisterField(F);
	}

	// --- Slope (degrees, 0..90) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Slope");
		F.DisplayName = LOCTEXT("FieldSlope", "Slope");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.DisplayMin = 0.0f;
		F.DisplayMax = 90.0f;
		F.Units = LOCTEXT("UnitDeg", "deg");
		F.RampLow = FLinearColor(0.05f, 0.25f, 0.05f);
		F.RampHigh = FLinearColor(0.90f, 0.10f, 0.05f);
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			return C.SurfaceAbove(X, Y).SlopeDegrees;
		};
		RegisterField(F);
	}

	// --- Surface material (categorical) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("SurfaceMaterial");
		F.DisplayName = LOCTEXT("FieldMaterial", "Surface Material");
		F.Kind = EVoxelFieldKind::Categorical;
		F.ColorMode = EVoxelFieldColor::MaterialPalette;
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			return static_cast<float>(C.SurfaceAbove(X, Y).MaterialID);
		};
		RegisterField(F);
	}

	// --- Biome (categorical) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Biome");
		F.DisplayName = LOCTEXT("FieldBiome", "Biome");
		F.Kind = EVoxelFieldKind::Categorical;
		F.ColorMode = EVoxelFieldColor::BiomePalette;
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			return static_cast<float>(C.SurfaceAbove(X, Y).BiomeID);
		};
		RegisterField(F);
	}

	// --- Temperature ([-1,1] climate noise) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Temperature");
		F.DisplayName = LOCTEXT("FieldTemperature", "Temperature");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.DisplayMin = -1.0f;
		F.DisplayMax = 1.0f;
		F.RampLow = FLinearColor(0.10f, 0.35f, 0.95f);   // cold -> blue
		F.RampHigh = FLinearColor(0.95f, 0.25f, 0.10f);  // hot  -> red
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			// One noise for every world mode (MP4): the climate at the frame's sample point, shaped as generation shapes
			// it (equalised, toward latitude on a planet, the lapse over the surface: a surface sample only with a lapse).
			const float Raw = FVoxelCPUNoiseGenerator::FBM3D(C.ClimateSamplePoint(X, Y), C.TempNoiseParams);
			if (!C.BiomeSnapshot.bIsValid)
			{
				return Raw;
			}
			float SurfaceAltitude = 0.0f;
			if (C.BiomeSnapshot.TemperatureLapseRate > 0.0f)
			{
				const FVoxelSurfaceSample Surface = C.SurfaceAbove(X, Y);
				SurfaceAltitude = C.bPlanet ? Surface.Altitude : static_cast<float>(Surface.Position.Z);
			}
			const float SinLatitude = C.bPlanet ? static_cast<float>(C.PlanetDirectionAbove(X, Y).Z) : 0.0f;
			return C.BiomeSnapshot.ShapeTemperature(Raw, SurfaceAltitude, SinLatitude, C.bPlanet);
		};
		RegisterField(F);
	}

	// --- Moisture ([-1,1] climate noise) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Moisture");
		F.DisplayName = LOCTEXT("FieldMoisture", "Moisture");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.DisplayMin = -1.0f;
		F.DisplayMax = 1.0f;
		F.RampLow = FLinearColor(0.85f, 0.75f, 0.45f);   // dry   -> tan
		F.RampHigh = FLinearColor(0.05f, 0.45f, 0.35f);  // humid -> teal
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			const float Raw = FVoxelCPUNoiseGenerator::FBM3D(C.ClimateSamplePoint(X, Y), C.MoistureNoiseParams);
			return C.BiomeSnapshot.bIsValid ? C.BiomeSnapshot.ShapeMoisture(Raw) : Raw;
		};
		RegisterField(F);
	}

	// --- Continentalness ([-1,1]; flat 0 when disabled on the biome config) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Continentalness");
		F.DisplayName = LOCTEXT("FieldContinentalness", "Continentalness");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.DisplayMin = -1.0f;
		F.DisplayMax = 1.0f;
		F.RampLow = FLinearColor(0.05f, 0.10f, 0.45f);   // ocean
		F.RampHigh = FLinearColor(0.55f, 0.45f, 0.25f);  // inland
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			return C.bUseContinentalness
				? C.BiomeSnapshot.ShapeContinentalness(FVoxelCPUNoiseGenerator::FBM3D(C.ClimateSamplePoint(X, Y), C.ContinentalnessNoiseParams))
				: 0.0f;
		};
		RegisterField(F);
	}

	// --- Erosion ([-1,1]; flat 0 when the biome config has no erosion field, and on a planet, which has none) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("Erosion");
		F.DisplayName = LOCTEXT("FieldErosion", "Erosion");
		F.Kind = EVoxelFieldKind::Scalar2D;
		F.DisplayMin = -1.0f;
		F.DisplayMax = 1.0f;
		F.RampLow = FLinearColor(0.35f, 0.55f, 0.30f);   // low erosion -> green
		F.RampHigh = FLinearColor(0.60f, 0.40f, 0.30f);  // high erosion -> rust
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double /*Z*/)
		{
			// The value generation reads (FInfinitePlaneWorldMode::SampleErosion; 0 with the field off). A planet generates no erosion.
			return C.bPlanet ? 0.0f
				: FInfinitePlaneWorldMode::SampleErosion(static_cast<float>(X), static_cast<float>(Y), C.GetSeed(), C.BiomeSnapshot);
		};
		RegisterField(F);
	}

	// --- Cave presence (3D carve density [0,1] at SampleZ) ---
	{
		FVoxelEditorField F;
		F.Id = TEXT("CavePresence");
		F.DisplayName = LOCTEXT("FieldCavePresence", "Cave Presence");
		F.Kind = EVoxelFieldKind::Scalar3D;
		F.DisplayMin = 0.0f;
		F.DisplayMax = 1.0f;
		F.RampLow = FLinearColor(0.02f, 0.02f, 0.02f);   // solid
		F.RampHigh = FLinearColor(0.20f, 0.90f, 1.00f);  // open cavity
		F.Sample = [](const FVoxelFieldSampleContext& C, double X, double Y, double Z)
		{
			// A heightmap preview (the cave query takes a Z height); planets show none.
			if (!C.bEnableCaves || !C.CaveConfig || C.bPlanet)
			{
				return 0.0f;
			}
			const float H = FVoxelSurfaceQuery::GetSurfaceHeight(*C.WorldMode, static_cast<float>(X), static_cast<float>(Y), C.NoiseParams);
			uint8 Mat = 0, Biome = 0;
			// The water over the column (a heightmap preview: its level is a world Z).
			FVoxelWaterSample Over;
			const bool bWater = C.Water.Sample(FVector(X, Y, H), Over);
			const float WaterLevelZ = static_cast<float>(Over.SurfaceLevel);
			FVoxelSurfaceQuery::QuerySurfaceConditions(static_cast<float>(X), static_cast<float>(Y), H, C.VoxelSize,
				C.BiomeSnapshot, C.GetSeed(), bWater, WaterLevelZ, Mat, Biome);
			const bool bUnderwater = bWater && H < WaterLevelZ;
			// The column's 3D relief amplitude where generation would have the relief (the world mode's GetRelief3D is null on a
			// planet and a world with no relief): the one formula of generation, with what the preview has, which is no conditioning (no
			// placed zones or lines) and the configuration's sea alone (no lakes or rivers), so a column near a pad, a road or a
			// lake can show a deeper cave than the generator there carves (G368).
			const FVoxelRelief3DParams* Relief = C.WorldMode->GetRelief3D();
			const float ReliefAmplitude = Relief
				? FVoxelSurfaceQuery::GetReliefColumnAmplitude(*C.WorldMode, X, Y, C.VoxelSize, C.NoiseParams, nullptr, C.Water)
				: 0.0f;
			// The world's floor where it has an underground depth (D228): the caves fade out above it as generation fades them
			const bool bFloor = C.WorldMode->GetUndergroundDepth() > 0.0;
			const double FloorZ = bFloor ? static_cast<double>(C.WorldMode->GetWorldBounds().MinZ) : 0.0;
			return FVoxelCaveQuery::SampleCaveDensityAt(FVector(X, Y, Z), H, C.VoxelSize, Biome, C.CaveConfig, C.GetSeed(), bUnderwater, ReliefAmplitude, Relief,
				bFloor ? &FloorZ : nullptr);
		};
		RegisterField(F);
	}
}

#undef LOCTEXT_NAMESPACE
