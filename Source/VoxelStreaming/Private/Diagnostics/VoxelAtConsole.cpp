// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.VoxelAt: one voxel of every play world's resident chunks, its density, material, biome and flags, so the
// route's open rule (voxel.World.Caves.Route, FReader::WetOf) can be compared with what the game holds (G440, G443).
// It reads the chunk the streaming holds and generates nothing.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelAtLine.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelWorldConfiguration.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"

#if !UE_BUILD_SHIPPING

namespace VoxelAtConsole
{
	/**
	 * The line of the voxel nearest a position (the route's reader's rule: the lattice point from the world's origin, a
	 * voxel apart) as one world's chunk manager holds it: the chunk's voxel with its edits (UVoxelChunkManager::GetVoxelAt),
	 * where the chunk holds voxel data. Generates nothing.
	 * @param Manager The world's chunk manager
	 * @param Position The position asked, world units
	 * @return The line (BuildLine)
	 */
	FString ReadLine(const UVoxelChunkManager& Manager, const FVector& Position)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const double VoxelSize = Config.VoxelSize;
		const FVector Grid = (Position - Config.WorldOrigin) / VoxelSize;
		const FVector Nearest(FMath::RoundToDouble(Grid.X), FMath::RoundToDouble(Grid.Y), FMath::RoundToDouble(Grid.Z));
		// A quarter voxel into the nearest voxel's cell: the chunk's reads floor a position to the voxel at its cell's lower corner
		const FVector ReadAt = Config.WorldOrigin + (Nearest + FVector(0.25)) * VoxelSize;
		const FIntVector Chunk = Manager.WorldToChunkCoord(ReadAt);
		const bool bResident = Manager.HasChunkVoxelData(Chunk);
		return BuildLine(Position, Chunk, bResident, bResident ? Manager.GetChunkLODLevel(Chunk) : INDEX_NONE,
			bResident ? Manager.GetVoxelAt(ReadAt) : FVoxelData::Air());
	}
}

// Console: voxel.World.VoxelAt <x> <y> <z>
static FAutoConsoleCommandWithWorldAndArgs GVoxelWorldVoxelAtCmd(
	TEXT("voxel.World.VoxelAt"),
	TEXT("voxel.World.VoxelAt <x> <y> <z> (uu): for every chunk manager of the play world, one line [VoxelAt] pos=(x,y,z) chunk=(cx,cy,cz) lod=<n> resident=1 ")
	TEXT("density=<0..255> material=<n> biome=<n> water=0|1 cave=0|1 underground=0|1, the voxel nearest the position (the lattice from the world's origin, a ")
	TEXT("voxel apart, as voxel.World.Caves.Route reads it) as its chunk holds it, with the chunk's edits; resident=0 and nothing else where the chunk holds no ")
	TEXT("voxel data. Reads the resident chunk only: generates nothing."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: no PIE/Game world found (start PIE first)"));
			return;
		}
		if (Args.Num() < 3 || !Args[0].IsNumeric() || !Args[1].IsNumeric() || !Args[2].IsNumeric())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: give <x> <y> <z> in world units"));
			return;
		}
		const FVector Position(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]), FCString::Atod(*Args[2]));
		bool bAny = false;
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				bAny = true;
				UE_LOG(LogVoxelStreaming, Log, TEXT("%s"), *VoxelAtConsole::ReadLine(*CM, Position));
			}
		}
		if (!bAny)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.VoxelAt: the play world has no voxel world"));
		}
	}));

#endif // !UE_BUILD_SHIPPING
