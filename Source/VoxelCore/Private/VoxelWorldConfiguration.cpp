// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelWorldConfiguration.h"
#include "VoxelCore.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelTreeTypes.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelValleyConfiguration.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "UObject/ObjectSaveContext.h"

/** Editor-side half of UVoxelWorldConfiguration::GetOverridePath (the command line wins). */
static TAutoConsoleVariable<FString> CVarVoxelConfigOverride(
	TEXT("voxel.World.ConfigOverride"),
	TEXT(""),
	TEXT("Object path of a UVoxelWorldConfiguration that replaces the voxel world actor's own on the next ")
	TEXT("initialize (e.g. /Game/PluginTesting/Tests/Review/Review_Cubic). Empty = use the actor's config. ")
	TEXT("The -VoxelConfig=<path> command-line switch takes priority."),
	ECVF_Default);

UVoxelWorldConfiguration::UVoxelWorldConfiguration()
{
	// Setup default LOD bands matched to default ViewDistance (10000 units)
	// Default: ChunkSize=32, VoxelSize=100 -> ChunkWorldSize=3200 units
	//
	// Design principles:
	// - Bands should cover up to ViewDistance (not far beyond)
	// - Wider bands at distance for stability (less popping)
	// - Last band extends to ViewDistance
	//
	// When changing ViewDistance, adjust bands proportionally or extend the last band.
	LODBands.Empty();
	LODBands.Add(FLODBand(0.0f, 4000.0f, 0, 1, 32));      // LOD 0: 0-4000, full detail
	LODBands.Add(FLODBand(4000.0f, 7000.0f, 1, 2, 32));   // LOD 1: 4000-7000, half detail
	LODBands.Add(FLODBand(7000.0f, 10000.0f, 2, 4, 32));  // LOD 2: 7000-10000, quarter detail

	// Biome configuration (BiomeConfiguration data asset) contains:
	// - Biome definitions (Plains, Desert, Tundra, etc.)
	// - Biome blending parameters
	// - Height material rules (snow at peaks, rock at altitude)
	// If BiomeConfiguration is null, a default one will be created at runtime

	// Default tree templates
	{
		FVoxelTreeTemplate Oak;
		Oak.TemplateID = 0;
		Oak.Name = TEXT("Oak");
		Oak.TrunkHeight = 5;
		Oak.TrunkHeightVariance = 3;
		Oak.TrunkRadius = 0;
		Oak.TrunkMaterialID = 20; // Wood
		Oak.CanopyShape = ETreeCanopyShape::Sphere;
		Oak.CanopyRadius = 3;
		Oak.CanopyRadiusVariance = 1;
		Oak.LeafMaterialID = 21; // Leaves
		Oak.CanopyVerticalOffset = 0;
		Oak.AllowedMaterials = { 0 }; // Grass only
		Oak.MaxSlopeDegrees = 30.0f;
		TreeTemplates.Add(Oak);

		FVoxelTreeTemplate Birch;
		Birch.TemplateID = 1;
		Birch.Name = TEXT("Birch");
		Birch.TrunkHeight = 7;
		Birch.TrunkHeightVariance = 4;
		Birch.TrunkRadius = 0;
		Birch.TrunkMaterialID = 20;
		Birch.CanopyShape = ETreeCanopyShape::Sphere;
		Birch.CanopyRadius = 2;
		Birch.CanopyRadiusVariance = 1;
		Birch.LeafMaterialID = 21;
		Birch.CanopyVerticalOffset = 0;
		Birch.AllowedMaterials = { 0 }; // Grass only
		Birch.MaxSlopeDegrees = 25.0f;
		TreeTemplates.Add(Birch);

		FVoxelTreeTemplate Bush;
		Bush.TemplateID = 2;
		Bush.Name = TEXT("Bush");
		Bush.TrunkHeight = 1;
		Bush.TrunkHeightVariance = 1;
		Bush.TrunkRadius = 0;
		Bush.TrunkMaterialID = 20;
		Bush.CanopyShape = ETreeCanopyShape::Sphere;
		Bush.CanopyRadius = 2;
		Bush.CanopyRadiusVariance = 1;
		Bush.LeafMaterialID = 21;
		Bush.CanopyVerticalOffset = -1;
		Bush.AllowedMaterials = { 0, 1 }; // Grass and Dirt
		Bush.MaxSlopeDegrees = 40.0f;
		TreeTemplates.Add(Bush);
	}
}

bool UVoxelWorldConfiguration::ValidateConfiguration() const
{
	bool bValid = true;

	// Check voxel size
	if (VoxelSize <= 0.0f)
	{
		UE_LOG(LogVoxelCore, Error, TEXT("VoxelWorldConfiguration: VoxelSize must be positive"));
		bValid = false;
	}

	// Check chunk size
	if (ChunkSize < 8 || ChunkSize > 128)
	{
		UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration: ChunkSize %d is outside recommended range [8, 128]"), ChunkSize);
	}

	// Check if chunk size is power of 2
	if ((ChunkSize & (ChunkSize - 1)) != 0)
	{
		UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration: ChunkSize %d is not a power of 2, may cause issues"), ChunkSize);
	}

	// Check LOD bands
	if (LODBands.Num() == 0)
	{
		UE_LOG(LogVoxelCore, Error, TEXT("VoxelWorldConfiguration: No LOD bands configured"));
		bValid = false;
	}
	else
	{
		// Check for gaps or overlaps in LOD bands
		for (int32 i = 0; i < LODBands.Num(); ++i)
		{
			const FLODBand& Band = LODBands[i];

			if (Band.MinDistance >= Band.MaxDistance)
			{
				UE_LOG(LogVoxelCore, Error, TEXT("VoxelWorldConfiguration: LOD band %d has invalid range [%f, %f]"),
					i, Band.MinDistance, Band.MaxDistance);
				bValid = false;
			}

			if (i > 0)
			{
				const FLODBand& PrevBand = LODBands[i - 1];
				if (FMath::Abs(Band.MinDistance - PrevBand.MaxDistance) > KINDA_SMALL_NUMBER)
				{
					UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration: Gap between LOD bands %d and %d"), i - 1, i);
				}
			}
		}

		// Check first band starts at 0
		if (LODBands[0].MinDistance > KINDA_SMALL_NUMBER)
		{
			UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration: First LOD band doesn't start at 0"));
		}
	}

	// Check view distance
	if (ViewDistance <= 0.0f)
	{
		UE_LOG(LogVoxelCore, Error, TEXT("VoxelWorldConfiguration: ViewDistance must be positive"));
		bValid = false;
	}

	// Check streaming settings
	if (MaxChunksToLoadPerFrame < 1)
	{
		UE_LOG(LogVoxelCore, Error, TEXT("VoxelWorldConfiguration: MaxChunksToLoadPerFrame must be at least 1"));
		bValid = false;
	}

	// Settings that run but give wrong results: warnings, not failures. The trees' materials are the world's to check (G223).
	for (const FString& Warning : GetLoadWarnings())
	{
		UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration %s: %s"), *GetName(), *Warning);
	}

	return bValid;
}

void UVoxelWorldConfiguration::GetPlanetTerrainExtent(float& OutHighest, float& OutDeepest) const
{
	float MinOffset = 0.0f, MaxOffset = 0.0f, MaxScaleMult = 1.0f;
	FVoxelBiomeSnapshot::FromConfig(BiomeConfiguration).GetContinentalnessExtremes(MinOffset, MaxOffset, MaxScaleMult);
	const float Amplitude = 0.5f * PlanetHeightScale * MaxScaleMult;
	OutHighest = BaseHeight + MaxOffset + Amplitude;
	OutDeepest = Amplitude - BaseHeight - MinOffset;
}

TArray<FString> UVoxelWorldConfiguration::GetSettingsWarnings() const
{
	return GetSettingsWarningsAgainst(FVoxelMaterialTable::Defaults());
}

TArray<FString> UVoxelWorldConfiguration::GetSettingsWarningsAgainst(const FVoxelMaterialTable& Materials) const
{
	return CollectSettingsWarnings(&Materials);
}

TArray<FString> UVoxelWorldConfiguration::GetLoadWarnings() const
{
	return CollectSettingsWarnings(nullptr);
}

TArray<FString> UVoxelWorldConfiguration::CollectSettingsWarnings(const FVoxelMaterialTable* Materials) const
{
	TArray<FString> Warnings;

	// Tree templates: an id the registry does not define renders with whatever material slot it lands on
	// and is not treated as leaves (not masked, not non-occluding). DemoSmoothWorldConfig shipped leaves
	// 22 and 23 and a trunk of 21 (Leaves), which showed as clay and brick canopies when meshed cubic (KC10).
	// Checked only against a table: the asset names no atlas, so on its own it cannot tell (G223).
	if (Materials)
	{
		const int32 MaterialCount = Materials->Num();
		auto CheckTreeMaterial = [&Warnings, Materials, MaterialCount](const FVoxelTreeTemplate& Template, const TCHAR* Field, uint8 MaterialID)
		{
			if (!Materials->GetMaterial(MaterialID))
			{
				Warnings.Add(FString::Printf(
					TEXT("tree template %d (%s): %s %d is not a registered voxel material (ids 0-%d; Wood is %d, Leaves %d)"),
					Template.TemplateID, *Template.Name, Field, MaterialID, MaterialCount - 1,
					EVoxelMaterial::Wood, EVoxelMaterial::Leaves));
			}
		};
		for (const FVoxelTreeTemplate& Template : TreeTemplates)
		{
			CheckTreeMaterial(Template, TEXT("TrunkMaterialID"), Template.TrunkMaterialID);
			CheckTreeMaterial(Template, TEXT("LeafMaterialID"), Template.LeafMaterialID);
			for (const uint8 Allowed : Template.AllowedMaterials)
			{
				CheckTreeMaterial(Template, TEXT("AllowedMaterials entry"), Allowed);
			}
		}
	}

	if (WorldMode == EWorldMode::SphericalPlanet)
	{
		// The surface sits at WorldRadius + BaseHeight + offset + noise * PlanetHeightScale * multiplier / 2, noise in
		// [-1, 1], where continentalness gives the offset and the multiplier as in the heightmap modes (SP-B5; none
		// without a biome configuration or with continentalness off). The LOD strategy streams only chunks that meet the
		// shell [WorldRadius - Depth, WorldRadius + Height], and the density query treats points well outside it as air
		// or core, so terrain past the shell is cut off. The bounds are FSphericalPlanetWorldMode::GetDisplacementBounds'.
		float MinOffset = 0.0f, MaxOffset = 0.0f, MaxScaleMult = 1.0f;
		FVoxelBiomeSnapshot::FromConfig(BiomeConfiguration).GetContinentalnessExtremes(MinOffset, MaxOffset, MaxScaleMult);
		float Highest = 0.0f, Deepest = 0.0f;
		GetPlanetTerrainExtent(Highest, Deepest);
		if (Highest > PlanetMaxTerrainHeight)
		{
			Warnings.Add(FString::Printf(
				TEXT("planet terrain reaches %.0f uu above WorldRadius (BaseHeight %.0f + continentalness offset up to %.0f + PlanetHeightScale / 2 x %.2f) but PlanetMaxTerrainHeight is %.0f: peaks above the shell are cut off"),
				Highest, BaseHeight, MaxOffset, MaxScaleMult, PlanetMaxTerrainHeight));
		}
		if (Deepest > PlanetMaxTerrainDepth)
		{
			Warnings.Add(FString::Printf(
				TEXT("planet terrain reaches %.0f uu below WorldRadius (PlanetHeightScale / 2 x %.2f - BaseHeight %.0f - continentalness offset down to %.0f) but PlanetMaxTerrainDepth is %.0f: valleys below the shell are cut off"),
				Deepest, MaxScaleMult, BaseHeight, MinOffset, PlanetMaxTerrainDepth));
		}
		// The erosion field and the noise shape reshape heightmap worlds only (D225, D234): a planet's surface reads
		// neither, so one warning names what is on
		if (BiomeConfiguration && (BiomeConfiguration->bEnableErosion || BiomeConfiguration->bEnableNoiseShape))
		{
			TArray<FString> Ignored;
			if (BiomeConfiguration->bEnableErosion)
			{
				Ignored.Add(TEXT("the erosion field (bEnableErosion)"));
			}
			if (BiomeConfiguration->bEnableNoiseShape)
			{
				Ignored.Add(TEXT("the noise shape (bEnableNoiseShape)"));
			}
			Warnings.Add(FString::Printf(
				TEXT("the biome configuration %s turns on %s, but a planet ignores %s: the terrain generates without %s"),
				*BiomeConfiguration->GetName(), *FString::Join(Ignored, TEXT(" and ")),
				Ignored.Num() > 1 ? TEXT("them") : TEXT("it"), Ignored.Num() > 1 ? TEXT("them") : TEXT("it")));
		}
		// Ravines cut the heightmap worlds' valley network only (D237): a planet's valleys are carved without them
		if (ValleyConfiguration && ValleyConfiguration->Settings.bEnableRavines)
		{
			Warnings.Add(FString::Printf(
				TEXT("the valley configuration %s turns on ravines, but a planet ignores ravines: the terrain generates without them"),
				*ValleyConfiguration->GetName()));
		}
	}

	// The terrain shape (D220, D435): a planet reads none of it, and a block world reads the 3D relief but not the
	// steep-face density (the same tests as FVoxelRelief3D::UsesRelief3D and FVoxelTerrainShape::AppliesToWorld, which
	// VoxelCore cannot call). A warning changes no generation.
	if (TerrainShapeConfiguration)
	{
		const bool bFlag = TerrainShapeConfiguration->Settings.bSlopeCorrectedDensity;
		const bool bRelief = TerrainShapeConfiguration->Settings.Relief3D.IsActive();
		if (WorldMode == EWorldMode::SphericalPlanet && (bFlag || bRelief))
		{
			Warnings.Add(FString::Printf(
				TEXT("the terrain shape configuration %s turns on the steep-face density or the 3D relief, but a planet ignores the terrain shape: the terrain generates without them"),
				*TerrainShapeConfiguration->GetName()));
		}
		else if (WorldMode != EWorldMode::SphericalPlanet && MeshingMode == EMeshingMode::Cubic && bFlag)
		{
			Warnings.Add(FString::Printf(
				TEXT("the terrain shape configuration %s turns on the steep-face density (bSlopeCorrectedDensity), but a block world ignores the steep-face density: the terrain generates without it"),
				*TerrainShapeConfiguration->GetName()));
		}
	}

	// The far ocean (WM-E1) is a flat sea at WaterLevel around an island whose edge lies under it. An edge above the
	// water leaves a dry rim at R + falloff that the far ocean meets with no shore.
	if (WorldMode == EWorldMode::IslandBowl && bEnableWaterLevel && bIslandFarOcean && IslandEdgeHeight >= WaterLevel)
	{
		Warnings.Add(FString::Printf(
			TEXT("the island's edge (IslandEdgeHeight %.0f) is not under the water (WaterLevel %.0f): the far ocean meets a dry rim at the world's edge"),
			IslandEdgeHeight, WaterLevel));
	}

	// Cave entrances (D227, D241) tunnel from the surface of a heightmap world, smooth or block (D435): a planet ignores
	// them (the same test as FVoxelCaveEntrances::AppliesToWorld, which VoxelCore cannot call), and with caves off or no
	// enabled layer no tunnel can reach a cave
	if (CaveConfiguration && CaveConfiguration->Entrances.bEnableEntrances)
	{
		if (WorldMode == EWorldMode::SphericalPlanet)
		{
			Warnings.Add(FString::Printf(
				TEXT("the cave configuration %s turns on cave entrances, but a planet ignores them: the caves generate without entrances"),
				*CaveConfiguration->GetName()));
		}
		else if (!bEnableCaves || !CaveConfiguration->bEnableCaves || !CaveConfiguration->HasEnabledLayers())
		{
			Warnings.Add(FString::Printf(
				TEXT("the cave configuration %s turns on cave entrances, but the world has no enabled cave layer: no tunnel can reach a cave"),
				*CaveConfiguration->GetName()));
		}
	}

	// An underground depth (D228) lowers the bounds of a plane or an island, smooth or block; a planet ignores it. The same
	// test as FVoxelWorldModeFactory::GetUndergroundDepth, which VoxelCore cannot call.
	if (UndergroundDepth > 0.0f && WorldMode == EWorldMode::SphericalPlanet)
	{
		Warnings.Add(FString::Printf(
			TEXT("the world names an underground depth (UndergroundDepth %s m), but a planet ignores it: the world's bounds stay at its lowest ground"),
			*FString::SanitizeFloat(UndergroundDepth)));
	}

	// Caves and the underground depth (G399, G400). Caves are on where the world's flag, the cave configuration's flag and
	// an enabled layer all hold: the three tests the cave entrances' warning above and the generators read. The effective
	// depth is FVoxelWorldModeFactory::GetUndergroundDepth's, which VoxelCore cannot call: finite and over 0, and not on a
	// planet.
	if (bEnableCaves && CaveConfiguration && CaveConfiguration->bEnableCaves && CaveConfiguration->HasEnabledLayers())
	{
		const bool bIgnoresDepth = WorldMode == EWorldMode::SphericalPlanet;
		const bool bHasDepth = !bIgnoresDepth && FMath::IsFinite(UndergroundDepth) && UndergroundDepth > 0.0f;

		// An island's boundary wall keeps the surface's bound while the floor lies deeper, so its caves run under the wall.
		// The depth named is the one the world takes: held to 1000 m, as FVoxelWorldModeFactory::GetUndergroundDepth holds it
		if (bHasDepth && WorldMode == EWorldMode::IslandBowl)
		{
			Warnings.Add(FString::Printf(
				TEXT("the island sets an underground depth (UndergroundDepth %s m): its boundary wall stops a chunk under the lowest ground, and its caves run under the wall"),
				*FString::SanitizeFloat(FMath::Min(UndergroundDepth, 1000.0f), 0)));
		}

		// With no floor a layer with no greatest depth carves to the world's bound; a planet has no such bound to name
		if (!bHasDepth && WorldMode != EWorldMode::SphericalPlanet)
		{
			// Only the layers the world takes (GetGeneratedLayers, D243): a layer left out of the limit carves nothing
			TArray<int32, TInlineAllocator<4>> Generated;
			CaveConfiguration->GetGeneratedLayers(Generated);
			for (const int32 LayerIndex : Generated)
			{
				const FCaveLayerConfig& Layer = CaveConfiguration->CaveLayers[LayerIndex];
				if (Layer.MaxDepth <= 0.0f)
				{
					Warnings.Add(FString::Printf(
						TEXT("cave layer %d of %s has no greatest depth (MaxDepth 0) and the world has no underground depth: the layer carves down to the world's bound, where a cave can open onto the space under it"),
						LayerIndex, *CaveConfiguration->GetName()));
				}
			}
		}
	}

	// A world generates the first VOXELGEN_MAX_GPU_CAVE_LAYERS enabled cave layers on the CPU and the GPU alike: an enabled
	// layer after them is left out (D243). The chunk manager also logs this sentence as an error at the world's start.
	if (CaveConfiguration)
	{
		const FString OverLimit = CaveConfiguration->DescribeLayersOverLimit();
		if (!OverLimit.IsEmpty())
		{
			Warnings.Add(OverLimit);
		}
	}

	return Warnings;
}

void UVoxelWorldConfiguration::PostLoad()
{
	Super::PostLoad();

	if (!HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		// Only what needs no material table: the world that plays the asset checks its trees against its own (G223).
		for (const FString& Warning : GetLoadWarnings())
		{
			UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration %s: %s"), *GetPathName(), *Warning);
		}
	}
}

void UVoxelWorldConfiguration::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	// Only a cook records; an editor save clears what a cook in this process may have left, so no asset on disk holds one
	if (SaveContext.IsCooking())
	{
		RecordNaniteMaterialForCook();
	}
	else
	{
		CookedNaniteMaterial.Reset();
	}
}

bool UVoxelWorldConfiguration::NeedsNaniteMaterialAtCook() const
{
	// Read by name: the cvars are VoxelRendering's and the engine's renderer's, registered in a cooking process too
	IConsoleManager& Console = IConsoleManager::Get();
	const IConsoleVariable* Override = Console.FindConsoleVariable(TEXT("voxel.Render.Nanite"));
	bool bVirtualShadows = false;
	switch (ShadowMethod)
	{
	case EVoxelShadowMethod::VirtualShadowMaps:
		bVirtualShadows = true;
		break;
	case EVoxelShadowMethod::ShadowMaps:
		bVirtualShadows = false;
		break;
	case EVoxelShadowMethod::Project:
	default:
	{
		const IConsoleVariable* VirtualShadows = Console.FindConsoleVariable(TEXT("r.Shadow.Virtual.Enable"));
		bVirtualShadows = VirtualShadows && VirtualShadows->GetInt() != 0;
		break;
	}
	}
	return ResolveVoxelNaniteSetting(NaniteTerrain, Override ? Override->GetInt() : -1, bVirtualShadows);
}

bool UVoxelWorldConfiguration::RecordNaniteMaterialForCook()
{
	CookedNaniteMaterial.Reset();
	if (!NaniteMaterial.IsNull() || !NeedsNaniteMaterialAtCook())
	{
		return false;
	}
	const IConsoleVariable* MaterialVar = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Render.Nanite.Material"));
	const FString Path = MaterialVar ? MaterialVar->GetString().TrimStartAndEnd() : FString();
	if (Path.IsEmpty())
	{
		// The cvar's empty value: the terrain material for both sections, nothing more to cook
		return false;
	}
	const FSoftObjectPath Material(Path);
	if (Material.IsNull() || !FPackageName::DoesPackageExist(Material.GetLongPackageName()))
	{
		UE_LOG(LogVoxelCore, Warning, TEXT("VoxelWorldConfiguration %s: its terrain is on Nanite, and voxel.Render.Nanite.Material's %s is no asset: the cook records none, the cooked world draws Nanite with the terrain material (G349)"),
			*GetPathName(), *Path);
		return false;
	}
	CookedNaniteMaterial = TSoftObjectPtr<UMaterialInterface>(Material);
	UE_LOG(LogVoxelCore, Log, TEXT("VoxelWorldConfiguration %s: the cook records the Nanite material %s (G349)"), *GetPathName(), *Material.ToString());
	return true;
}

FVector UVoxelWorldConfiguration::GetPlanetSpawnPosition() const
{
	// Determine spawn direction based on PlanetSpawnLocation setting
	FVector SpawnDirection;
	switch (PlanetSpawnLocation)
	{
	case 0:  // +X (Equator East)
		SpawnDirection = FVector(1.0f, 0.0f, 0.0f);
		break;
	case 1:  // +Y (Equator North)
		SpawnDirection = FVector(0.0f, 1.0f, 0.0f);
		break;
	case 2:  // +Z (North Pole) - Default
		SpawnDirection = FVector(0.0f, 0.0f, 1.0f);
		break;
	case 3:  // -Z (South Pole)
		SpawnDirection = FVector(0.0f, 0.0f, -1.0f);
		break;
	default:
		SpawnDirection = FVector(0.0f, 0.0f, 1.0f);
		break;
	}

	// Calculate spawn position: center + direction * (radius + altitude)
	const float SpawnRadius = WorldRadius + PlanetSpawnAltitude;
	return WorldOrigin + SpawnDirection * SpawnRadius;
}

FString UVoxelWorldConfiguration::GetOverridePath()
{
	FString Path;
	if (FParse::Value(FCommandLine::Get(), TEXT("VoxelConfig="), Path) && !Path.IsEmpty())
	{
		return Path;
	}
	return CVarVoxelConfigOverride.GetValueOnGameThread().TrimStartAndEnd();
}

#if WITH_EDITOR
void UVoxelWorldConfiguration::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Validate when properties change in editor
	ValidateConfiguration();
}
#endif
