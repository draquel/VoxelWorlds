// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveEntrances.h"
#include "Misc/Crc.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelWorldConfiguration.h"

bool FVoxelCaveEntrances::AppliesToWorld(const UVoxelWorldConfiguration& Config)
{
	// The same test as CollectSettingsWarnings makes from the configuration's own fields (VoxelCore cannot call this)
	return (Config.WorldMode == EWorldMode::InfinitePlane || Config.WorldMode == EWorldMode::IslandBowl)
		&& Config.MeshingMode != EMeshingMode::Cubic
		&& Config.bEnableCaves
		&& Config.CaveConfiguration != nullptr
		&& Config.CaveConfiguration->bEnableCaves
		&& Config.CaveConfiguration->HasEnabledLayers();
}

FString FVoxelCaveEntrances::GetFingerprintTerm(const UVoxelWorldConfiguration& Config)
{
	if (!AppliesToWorld(Config))
	{
		return FString();
	}
	const FString Described = Config.CaveConfiguration->Entrances.Sanitized(Config.VoxelSize).Describe();
	if (Described.IsEmpty())
	{
		return FString();
	}
	return FString::Printf(TEXT("CaveEntrances=%d:%08X"), Version, FCrc::StrCrc32(*Described));
}
