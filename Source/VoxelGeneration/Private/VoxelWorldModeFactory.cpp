// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelWorldModeFactory.h"
#include "VoxelHydrology.h"
#include "VoxelValleyNetwork.h"
#include "VoxelTerrainShape.h"
#include "VoxelCaveEntrances.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelRelief3D.h"
#include "VoxelGeneration.h"
#include "VoxelGenerationShared.ush"
#include "InfinitePlaneWorldMode.h"
#include "VoxelNoiseTypes.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelCaveConfiguration.h"

FWorldModeTerrainParams FVoxelWorldModeFactory::MakeTerrainParams(const UVoxelWorldConfiguration& Config)
{
	return FWorldModeTerrainParams(Config.SeaLevel, Config.HeightScale, Config.BaseHeight);
}

FWorldModeTerrainParams FVoxelWorldModeFactory::MakePlanetTerrainParams(const UVoxelWorldConfiguration& Config)
{
	return FWorldModeTerrainParams(0.0f, Config.PlanetHeightScale, Config.BaseHeight);
}

FIslandBowlParams FVoxelWorldModeFactory::MakeIslandParams(const UVoxelWorldConfiguration& Config)
{
	FIslandBowlParams Params;
	Params.Shape = static_cast<EIslandShape>(Config.IslandShape);
	Params.IslandRadius = Config.IslandRadius;
	Params.SizeY = Config.IslandSizeY;
	Params.FalloffWidth = Config.IslandFalloffWidth;
	Params.FalloffType = static_cast<EIslandFalloffType>(Config.IslandFalloffType);
	// The config's centre is an offset from WorldOrigin. Resolve it once here, so generation (which tests absolute
	// voxel positions) and the LOD cull put the island in the same place (KI3).
	Params.CenterX = Config.WorldOrigin.X + Config.IslandCenterX;
	Params.CenterY = Config.WorldOrigin.Y + Config.IslandCenterY;
	Params.EdgeHeight = Config.IslandEdgeHeight;
	Params.SeabedDepth = Config.IslandSeabedDepth;
	Params.SeabedSlopeWidth = Config.IslandSeabedSlopeWidth;
	return Params;
}

FSphericalPlanetParams FVoxelWorldModeFactory::MakePlanetParams(const UVoxelWorldConfiguration& Config)
{
	FSphericalPlanetParams Params;
	Params.PlanetRadius = Config.WorldRadius;
	Params.MaxTerrainHeight = Config.PlanetMaxTerrainHeight;
	Params.MaxTerrainDepth = Config.PlanetMaxTerrainDepth;
	Params.PlanetCenter = Config.WorldOrigin;
	Params.OrbitCeiling = Config.PlanetOrbitCeiling;
	return Params;
}

/**
 * The world mode of a configuration (FVoxelWorldModeFactory::Create's body). For the bounds alone (bForBounds) the valley
 * network, which the bounds do not read, is not made and a clamped relief is not warned of: FillGenerationRequest asks
 * such a mode for the floor of a request built without a world mode.
 * @param Config World configuration
 * @param bForBounds Whether only the mode's bounds are read
 * @return A new world mode of the config's WorldMode (InfinitePlane for an unknown mode)
 */
static TSharedRef<IVoxelWorldMode> MakeFactoryWorldMode(const UVoxelWorldConfiguration& Config, bool bForBounds)
{
	TSharedPtr<IVoxelWorldMode> Mode;
	switch (Config.WorldMode)
	{
	case EWorldMode::IslandBowl:
		Mode = MakeShared<FIslandBowlWorldMode>(FVoxelWorldModeFactory::MakeTerrainParams(Config), FVoxelWorldModeFactory::MakeIslandParams(Config));
		break;
	case EWorldMode::SphericalPlanet:
		Mode = MakeShared<FSphericalPlanetWorldMode>(FVoxelWorldModeFactory::MakePlanetTerrainParams(Config), FVoxelWorldModeFactory::MakePlanetParams(Config));
		break;
	case EWorldMode::InfinitePlane:
	default:
		Mode = MakeShared<FInfinitePlaneWorldMode>(FVoxelWorldModeFactory::MakeTerrainParams(Config));
		break;
	}

	// Generation applies continentalness whenever the config has a biome configuration (bEnableBiomes only gates the
	// biome materials), so the analytic height takes the same context. The mode snapshots it by value: no UObject
	// reference is kept, and the instance stays safe for tasks that outlive the world.
	Mode->SetBiomeContext(Config.BiomeConfiguration);
	// The world's valleys (the valleys plan, D176): a network of its own per mode, a pure function of the
	// configuration, so every mode made from one configuration carves the same valleys
	if (!bForBounds)
	{
		Mode->SetValleyNetwork(FVoxelValleyNetwork::Create(Config));
	}
	// The terrain shape (the terrain variety plan, D220): the steep-face density, on the plane and the island with
	// smooth meshing only
	Mode->SetSlopeCorrectedDensity(FVoxelTerrainShape::UsesSlopeCorrectedDensity(Config));
	// The 3D relief, on the plane and the island in any meshing mode, block worlds included (D435); not on when the asset
	// has none. The one place that warns of a clamped amplitude:
	// FillGenerationRequest resolves the same parameters for every chunk and stays silent.
	bool bAmplitudeClamped = false;
	Mode->SetRelief3D(FVoxelRelief3D::MakeParams(Config, &bAmplitudeClamped));
	if (bAmplitudeClamped && !bForBounds)
	{
		UE_LOG(LogVoxelGeneration, Warning, TEXT("The 3D relief's reach (amplitude %.0f, bias %.2f) is over %.0f voxels: the amplitude is clamped to %.0f uu"),
			Config.TerrainShapeConfiguration->Settings.Relief3D.Amplitude, Config.TerrainShapeConfiguration->Settings.Relief3D.Bias,
			VOXELGEN_RELIEF_MAX_REACH_VOXELS, FVoxelRelief3D::MakeParams(Config).Amplitude);
	}
	// The underground depth (D228): the plane and the island, smooth or block, lower their bounds by it; a planet ignores it
	Mode->SetUndergroundDepth(FVoxelWorldModeFactory::GetUndergroundDepth(Config));
	return Mode.ToSharedRef();
}

TSharedRef<IVoxelWorldMode> FVoxelWorldModeFactory::Create(const UVoxelWorldConfiguration& Config)
{
	return MakeFactoryWorldMode(Config, false);
}

namespace VoxelWorldModeFactoryPrivate
{
	/** The configuration's underground depth in metres, clamped to 0 .. 1000 (not finite: 0); 0 on a planet, which ignores it */
	double GetSanitizedUndergroundMetres(const UVoxelWorldConfiguration& Config)
	{
		if (Config.WorldMode == EWorldMode::SphericalPlanet || !FMath::IsFinite(Config.UndergroundDepth))
		{
			return 0.0;
		}
		return FMath::Clamp(static_cast<double>(Config.UndergroundDepth), 0.0, 1000.0);
	}
}

double FVoxelWorldModeFactory::GetUndergroundDepth(const UVoxelWorldConfiguration& Config)
{
	return VoxelWorldModeFactoryPrivate::GetSanitizedUndergroundMetres(Config) * 100.0;
}

TArray<FString> FVoxelWorldModeFactory::CollectCaveBoundWarnings(const UVoxelWorldConfiguration& Config,
	const IVoxelWorldMode* WorldMode)
{
	TArray<FString> Warnings;
	const UVoxelCaveConfiguration* Caves = Config.CaveConfiguration;
	if (Config.WorldMode == EWorldMode::SphericalPlanet || !Config.bEnableCaves || !Caves || !Caves->bEnableCaves)
	{
		return Warnings;
	}
	TSharedPtr<IVoxelWorldMode> Made;
	if (!WorldMode)
	{
		Made = MakeFactoryWorldMode(Config, true);
		WorldMode = Made.Get();
	}
	// A world with a depth has a floor its caves end above (D228)
	if (WorldMode->GetUndergroundDepth() > 0.0)
	{
		return Warnings;
	}

	// The ground the rule stands on: the water's level, or the middle of the terrain's height on a dry world
	const double ReferenceZ = Config.bEnableWaterLevel ? static_cast<double>(Config.WaterLevel)
		: static_cast<double>(Config.SeaLevel) + Config.BaseHeight;
	const double BoundZ = WorldMode->GetWorldBounds().MinZ;

	TArray<int32, TInlineAllocator<4>> Generated;
	Caves->GetGeneratedLayers(Generated);
	for (const int32 LayerIndex : Generated)
	{
		const FCaveLayerConfig& Layer = Caves->CaveLayers[LayerIndex];
		// The layer's fade carves on under its greatest depth, down to their sum (CalculateCaveDensity's depth test)
		const double ReachVoxels = static_cast<double>(Layer.MaxDepth) + Layer.DepthFadeWidth;
		if (Layer.MaxDepth > 0.0f && ReferenceZ - ReachVoxels * Config.VoxelSize < BoundZ)
		{
			Warnings.Add(FString::Printf(
				TEXT("cave layer %d of %s reaches %s voxels under the ground with its fade and the world has no underground depth: under ground at Z %.0f it carves below the world's bound (Z %.0f), where a cave can open onto the space under it"),
				LayerIndex, *Caves->GetName(), *FString::SanitizeFloat(ReachVoxels, 0), ReferenceZ, BoundZ));
		}
	}
	return Warnings;
}

namespace VoxelWorldModeFactoryPrivate
{
	FString Num(double Value)
	{
		return FString::SanitizeFloat(Value);
	}

	FString Vec2(double X, double Y)
	{
		return FString::Printf(TEXT("(%s,%s)"), *Num(X), *Num(Y));
	}

	FString Vec3(const FVector& V)
	{
		return FString::Printf(TEXT("(%s,%s,%s)"), *Num(V.X), *Num(V.Y), *Num(V.Z));
	}

	const TCHAR* FalloffName(EIslandFalloffType Type)
	{
		switch (Type)
		{
		case EIslandFalloffType::Linear: return TEXT("Linear");
		case EIslandFalloffType::Smooth: return TEXT("Smooth");
		case EIslandFalloffType::Squared: return TEXT("Squared");
		case EIslandFalloffType::Exponential: return TEXT("Exponential");
		default: return TEXT("Unknown");
		}
	}
}

bool FVoxelWorldModeFactory::ReachesRidgedNoise(const UVoxelWorldConfiguration& Config)
{
	if (Config.WorldMode == EWorldMode::SphericalPlanet)
	{
		return false;
	}
	const FVoxelNoiseParams Noise = Config.GetNoiseParams();
	if (Noise.NoiseType != EVoxelNoiseType::Simplex)
	{
		return false;
	}
	return Noise.bRidged || (Config.BiomeConfiguration && Config.BiomeConfiguration->ErosionReachesRidgedForm());
}

FVoxelWorldFingerprint FVoxelWorldModeFactory::MakeFingerprint(const UVoxelWorldConfiguration& Config)
{
	using namespace VoxelWorldModeFactoryPrivate;

	TArray<FString> Params;
	if (Config.WorldMode == EWorldMode::IslandBowl)
	{
		const FIslandBowlParams Island = MakeIslandParams(Config);
		const bool bRectangle = Island.Shape == EIslandShape::Rectangle;
		Params.Add(FString::Printf(TEXT("IslandShape=%s"), bRectangle ? TEXT("Rectangle") : TEXT("Circular")));
		Params.Add(TEXT("IslandRadius=") + Num(Island.IslandRadius));
		if (bRectangle)
		{
			Params.Add(TEXT("IslandSizeY=") + Num(Island.SizeY)); // unread by a circular island
		}
		Params.Add(TEXT("IslandFalloffWidth=") + Num(Island.FalloffWidth));
		Params.Add(FString::Printf(TEXT("IslandFalloff=%s"), FalloffName(Island.FalloffType)));
		Params.Add(TEXT("IslandCenter=") + Vec2(Island.CenterX, Island.CenterY));
		Params.Add(TEXT("IslandEdgeHeight=") + Num(Island.EdgeHeight));
		// The seabed (SeabedDepth, SeabedSlopeWidth; WM-E1) is left out on purpose: it shapes only the terrain past
		// R + F, where a save holds nothing (POIs, map tiles and edits stay inside the walls), so a seabed change
		// must not refuse a save. GenerationVersion did not move for it either (WORLD_MODES_REVIEW_PLAN.md §14.10).
	}
	else if (Config.WorldMode == EWorldMode::SphericalPlanet)
	{
		const FSphericalPlanetParams Planet = MakePlanetParams(Config);
		Params.Add(TEXT("PlanetRadius=") + Num(Planet.PlanetRadius));
		Params.Add(TEXT("PlanetMaxTerrainHeight=") + Num(Planet.MaxTerrainHeight));
		Params.Add(TEXT("PlanetMaxTerrainDepth=") + Num(Planet.MaxTerrainDepth));
		Params.Add(TEXT("PlanetCenter=") + Vec3(Planet.PlanetCenter));
		Params.Add(FString::Printf(TEXT("PlanetGeneration=%d"), PlanetGenerationVersion));
	}
	Params.Add(TEXT("VoxelSize=") + Num(Config.VoxelSize));
	Params.Add(FString::Printf(TEXT("ChunkSize=%d"), Config.ChunkSize));
	Params.Add(TEXT("WorldOrigin=") + Vec3(Config.WorldOrigin));
	// The meshing mode (a cubic and a smooth configuration of one map and seed shared a save key) and the noise seed in use
	// (WorldSeed when the noise seed is 0; code review CR2, D-CR19 / D-CR20).
	Params.Add(TEXT("MeshingMode=") + StaticEnum<EMeshingMode>()->GetNameStringByValue(static_cast<int64>(Config.MeshingMode)));
	Params.Add(FString::Printf(TEXT("NoiseSeed=%d"), Config.GetNoiseParams().Seed));
	// Generated hydrology (the hydrology plan's D146): a world that names a hydrology configuration has beds in its
	// terrain and other POIs and roads, so a save made without it, or with other settings, is refused. A world that
	// names none has no term: its fingerprint is what it was.
	if (const FString Hydrology = FVoxelHydrology::GetFingerprintTerm(Config); !Hydrology.IsEmpty())
	{
		Params.Add(Hydrology);
	}
	// Valleys (the valleys plan's D176): a world that has a valley network carved into its natural height has other
	// terrain, so a save made without it, or with other settings, is refused. A world that has none has no term.
	if (const FString Valleys = FVoxelValleyNetwork::GetFingerprintTerm(Config); !Valleys.IsEmpty())
	{
		Params.Add(Valleys);
	}
	// Ravines (the terrain variety plan's D226, D237): a world whose valley network is cut by ravines has other terrain,
	// so a save made without them, or with other settings, is refused. A world with ravines off has no term, and a planet
	// ignores them.
	if (const FString Ravines = FVoxelValleyNetwork::GetRavineFingerprintTerm(Config); !Ravines.IsEmpty())
	{
		Params.Add(Ravines);
	}
	// Terrain shape (the terrain variety plan's D220): a world whose density ramps across a steep face, or that has the
	// 3D relief (a block world has it without the ramp, D435), has other voxels, so a save made without it, or with other
	// settings, is refused. A world that has neither has no term.
	if (const FString TerrainShape = FVoxelTerrainShape::GetFingerprintTerm(Config); !TerrainShape.IsEmpty())
	{
		Params.Add(TerrainShape);
	}
	// Terrain regions (the terrain variety plan's relief per region): a world whose biome configuration reshapes the
	// terrain beyond the continentalness curves' 32-sample bake (UVoxelBiomeConfiguration::DescribeTerrainRegions) has
	// other voxels, so a save made without it, or with other settings, is refused. A world that has none has no term.
	// A planet ignores the erosion field and the noise shape, so they add nothing for it.
	if (Config.BiomeConfiguration)
	{
		if (const FString Regions = Config.BiomeConfiguration->DescribeTerrainRegions(Config.WorldMode != EWorldMode::SphericalPlanet); !Regions.IsEmpty())
		{
			Params.Add(FString::Printf(TEXT("TerrainRegions=1:%08X"), FCrc::StrCrc32(*Regions)));
		}
	}
	// The ridged sum's gradients (the terrain variety plan's D235, G378): a heightmap world whose Simplex terrain noise is
	// ridged, or whose erosion field blends it toward the ridged form, reads the turned gradient table and has other
	// voxels, so a save made on the classic table is refused. Any other world, a planet among them, has no term.
	if (ReachesRidgedNoise(Config))
	{
		Params.Add(FString::Printf(TEXT("RidgedNoise=%d"), RidgedNoiseVersion));
	}
	// Cave entrances (the terrain variety plan's D227, D241): a world whose caves have tunnels from the surface has other
	// voxels, so a save made without them, or with other settings, is refused. A world with them off and a planet have no
	// term; a block world's carries its raise too (":L<voxels>", D435). The cave layers are not in the fingerprint.
	if (const FString Entrances = FVoxelCaveEntrances::GetFingerprintTerm(Config); !Entrances.IsEmpty())
	{
		Params.Add(Entrances);
	}
	// Overrides that only deepen a cave layer (the terrain variety plan's D244): a world whose caves are on and whose cave
	// configuration has the flag opens its caves deeper under a shallow override, so a save made without it is refused.
	// A world with the flag off, or with caves off, has no term.
	if (Config.bEnableCaves && Config.CaveConfiguration && Config.CaveConfiguration->bEnableCaves
		&& Config.CaveConfiguration->bOverridesOnlyDeepen)
	{
		Params.Add(TEXT("CaveOverridesDeepen=1"));
	}
	// The underground depth (D228): a world whose bounds and caves go deeper under the ground has other voxels and
	// another floor for its edits, so a save made without it, or with another depth, is refused. A world at a depth of
	// 0 and a planet have no term; a block world has it as a smooth one does.
	if (GetUndergroundDepth(Config) > 0.0)
	{
		Params.Add(TEXT("UndergroundDepth=") + Num(GetSanitizedUndergroundMetres(Config)));
	}

	FVoxelWorldFingerprint Fingerprint;
	Fingerprint.WorldMode = Config.WorldMode;
	Fingerprint.Shape = FString::Join(Params, TEXT(";"));
	Fingerprint.GenerationVersion = GenerationVersion;
	return Fingerprint;
}

void FVoxelWorldModeFactory::FillGenerationRequest(const UVoxelWorldConfiguration& Config, FVoxelNoiseGenerationRequest& Request,
	const IVoxelWorldMode* WorldMode)
{
	Request.WorldMode = Config.WorldMode;
	Request.WorldOrigin = Config.WorldOrigin;

	const bool bPlanet = Config.WorldMode == EWorldMode::SphericalPlanet;
	const FWorldModeTerrainParams TerrainParams = bPlanet ? MakePlanetTerrainParams(Config) : MakeTerrainParams(Config);
	Request.SeaLevel = TerrainParams.SeaLevel;
	Request.HeightScale = TerrainParams.HeightScale;
	Request.BaseHeight = TerrainParams.BaseHeight;
	Request.bSlopeCorrectedDensity = FVoxelTerrainShape::UsesSlopeCorrectedDensity(Config);
	Request.Relief3D = FVoxelRelief3D::MakeParams(Config);

	if (Config.WorldMode == EWorldMode::IslandBowl)
	{
		Request.IslandParams = MakeIslandParams(Config);
	}
	if (bPlanet)
	{
		Request.SphericalPlanetParams = MakePlanetParams(Config);
	}

	// The floor (D228): where the world goes an underground depth under its lowest ground, the caves end above its world
	// mode's GetWorldBounds().MinZ. The caller's world mode when it has one (the chunk manager's): whether there is a floor
	// and where both come from that mode, so a request never mixes the live configuration with the mode's snapshot. Without
	// one, the configuration says whether there is a floor and a mode made for its bounds alone says where.
	Request.bCaveFloor = WorldMode ? WorldMode->GetUndergroundDepth() > 0.0 : GetUndergroundDepth(Config) > 0.0;
	Request.CaveFloorZ = 0.0;
	if (Request.bCaveFloor)
	{
		Request.CaveFloorZ = WorldMode ? WorldMode->GetFloorZ() : MakeFactoryWorldMode(Config, true)->GetFloorZ();
	}
}
