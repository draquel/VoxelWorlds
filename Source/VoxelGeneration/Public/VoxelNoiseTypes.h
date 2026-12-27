// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelCoreTypes.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelRelief3D.h"
#include "IslandBowlWorldMode.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelNoiseTypes.generated.h"

class UVoxelBiomeConfiguration;
class UVoxelCaveConfiguration;
class FVoxelWaterLevels;
class FVoxelValleyNetwork;
class FVoxelCaveEntrances;

// Re-export EVoxelNoiseType and FVoxelNoiseParams from VoxelCoreTypes.h
// These are defined in VoxelCore to avoid circular dependencies with VoxelWorldConfiguration

/**
 * Request for generating voxel data for a chunk.
 */
USTRUCT(BlueprintType)
struct VOXELGENERATION_API FVoxelNoiseGenerationRequest
{
	GENERATED_BODY()

	/** Chunk coordinate in chunk space */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Request")
	FIntVector ChunkCoord = FIntVector::ZeroValue;

	/** LOD level for this chunk (0 = highest detail) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Request")
	int32 LODLevel = 0;

	/** Number of voxels per chunk edge */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Request")
	int32 ChunkSize = 32;

	/** Size of each voxel in world units */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Request")
	float VoxelSize = 100.0f;

	/** Noise parameters for generation */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Request")
	FVoxelNoiseParams NoiseParams;

	// ==================== World Mode Parameters ====================

	/** World generation mode */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Mode")
	EWorldMode WorldMode = EWorldMode::InfinitePlane;

	/** Sea level height for terrain generation (world units) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Mode")
	float SeaLevel = 0.0f;

	/** Scale factor for noise-to-height conversion */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Mode")
	float HeightScale = 5000.0f;

	/** Base height offset from sea level */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Mode")
	float BaseHeight = 0.0f;

	// ==================== Biome Parameters ====================

	/** Whether to enable biome-based material selection */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Biome")
	bool bEnableBiomes = true;

	/**
	 * Biome configuration containing biome definitions, blending parameters,
	 * and height material rules. Set by VoxelChunkManager from the world config.
	 * Not a UPROPERTY - kept alive by VoxelWorldConfiguration.
	 */
	UVoxelBiomeConfiguration* BiomeConfiguration = nullptr;

	// ==================== World Origin ====================

	/** World origin offset - all chunk positions are relative to this */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "World Mode")
	FVector WorldOrigin = FVector::ZeroVector;

	// ==================== Island Mode Parameters ====================

	/**
	 * Island mode configuration (used when WorldMode == IslandBowl). Built by FVoxelWorldModeFactory, so the
	 * centre is absolute (WorldOrigin + the config's offset), the same as every other island consumer.
	 */
	FIslandBowlParams IslandParams;

	// ==================== Spherical Planet Mode Parameters ====================

	/** Spherical planet configuration (used when WorldMode == SphericalPlanet). Built by FVoxelWorldModeFactory */
	FSphericalPlanetParams SphericalPlanetParams;

	// ==================== Cave Parameters ====================

	/** Whether cave generation is enabled for this request */
	bool bEnableCaves = false;

	/**
	 * Cave configuration containing layer definitions and biome overrides.
	 * Set by VoxelChunkManager from the world config.
	 * Not a UPROPERTY - kept alive by VoxelWorldConfiguration.
	 */
	UVoxelCaveConfiguration* CaveConfiguration = nullptr;

	// ==================== Water Level Parameters ====================

	// The water over the chunk, as one level: what the chunk manager copies from the water levels' range over the
	// chunk's bounds (FVoxelWaterLevels::GetRange, UVoxelChunkManager::BuildChunkGenerationRequest; the water plan's
	// W2). A request is for one chunk, so the level it carries holds over that chunk and nowhere else.

	/** Whether water lies over this chunk's columns */
	bool bEnableWaterLevel = false;

	/** The water's level for InfinitePlane/IslandBowl modes (world Z) */
	float WaterLevel = 0.0f;

	/**
	 * The water's level for SphericalPlanet mode (world units from the planet centre). Double (WM-BP4): it meets R-sized
	 * values; generation compares the sea as the altitude WaterRadius - PlanetRadius, formed in double.
	 */
	double WaterRadius = 0.0;

	/**
	 * The water levels gathered over this chunk where a lake or a river reach may reach it (the hydrology plan's
	 * section 5.4; UVoxelChunkManager::GatherWaterLevelsForChunk), so one level does not hold over the chunk: the
	 * generators build the chunk's water columns from it (FVoxelChunkWaterColumns::Build), a level per column or per
	 * down-line, and read those in place of the three fields above. Null for every other chunk, which generates from
	 * the one level as it always did. Shared and immutable: a copy of the request shares it.
	 */
	TSharedPtr<const FVoxelWaterLevels> WaterBodies;

	/**
	 * The world's valley network (Documentation/VALLEYS_PLAN.md, section 6.3), or null for a world with none: the
	 * generators build the chunk's valley segments from it (FVoxelChunkValleySegments::Build) and carve them into the
	 * natural height before the conditioning. Shared, immutable to a reader (its tiles are built on first use, by any
	 * thread); the world mode's own network.
	 */
	TSharedPtr<const FVoxelValleyNetwork> Valleys;

	/**
	 * The world's store of cave entrance cells (D241; FVoxelCaveEntrances::Create), or null for a world without
	 * entrances: the generators build the chunk's tube rows from it (FVoxelChunkEntranceSegments::Build) and carve the
	 * tunnels after the caves. Not a UPROPERTY, like Valleys. Null by default, and a request without it generates what it did.
	 */
	TSharedPtr<const FVoxelCaveEntrances> CaveEntrances;

	/**
	 * The density ramps across a steep face, not straight up (the terrain variety plan, D222): the world mode's flag,
	 * set by FVoxelWorldModeFactory::FillGenerationRequest. Not a UPROPERTY, like Valleys. With it the CPU heightmap
	 * generator divides each voxel's signed distance by its column's slope divisor (FVoxelColumnHeights::SlopeDivisors,
	 * which reads the heights one voxel outside the chunk), the density shader does the same from the four neighbours'
	 * heights (GpuHeightmapHeightAt, SlopeDensityDivisor), and the segment lists of the valleys and the lines are
	 * gathered one voxel wider (FVoxelChunkValleySegments::Build, FVoxelChunkLineSegments::Build, which the GPU
	 * generator's lists come from too; the 3D relief widens them too).
	 */
	bool bSlopeCorrectedDensity = false;

	/**
	 * The 3D relief the world mode resolved (the terrain variety plan): set by FVoxelWorldModeFactory::FillGenerationRequest,
	 * not a UPROPERTY. bEnabled false is no relief. The CPU and GPU generators read it, and the keep table
	 * (FVoxelChunkReliefColumns).
	 */
	FVoxelRelief3DParams Relief3D;

	/**
	 * The world has a floor (D228): its world mode's underground depth is over 0 (FVoxelWorldModeFactory::GetUndergroundDepth:
	 * a plane or an island, smooth or block; a planet ignores it).
	 * Set with CaveFloorZ by FVoxelWorldModeFactory::FillGenerationRequest, not a UPROPERTY. With it the caves and the cave
	 * entrance tubes fade out over the VOXELGEN_CAVE_FLOOR_FADE_VOXELS voxels above CaveFloorZ and carve nothing at or
	 * under it, on the CPU (FVoxelCPUNoiseGenerator::CalculateCaveDensity, GetCaveFloorFade) and the GPU (GpuCaveCarve,
	 * CaveFloorEnabled), and a chunk whose highest voxel is at or under it skips every cave layer. False: no floor, and
	 * the request generates what it did.
	 */
	bool bCaveFloor = false;

	/** The world's floor, world Z (the world mode's GetWorldBounds().MinZ); read only with bCaveFloor */
	double CaveFloorZ = 0.0;

	// ==================== Terrain Conditioning (Phase 6c) ====================

	/**
	 * The terrain conditioning over this chunk (its lines and zones) — gen-time height flattening under POIs /
	 * claims and along roads. Gathered (game thread) by VoxelChunkManager when the request is built; applied by the
	 * generators: the lines from the chunk's segment list (FVoxelChunkLineSegments::Build), then the zones. Empty for
	 * most chunks (no per-chunk cost when there's no conditioning).
	 */
	UPROPERTY()
	FVoxelConditioning Conditioning;

	FVoxelNoiseGenerationRequest() = default;

	/** Get the world position of this chunk's origin (includes WorldOrigin offset) */
	FVector GetChunkWorldPosition() const
	{
		// All chunks cover the same world area regardless of LOD level
		// LOD only affects voxel resolution within the chunk, not chunk position
		float ChunkWorldSize = ChunkSize * VoxelSize;
		return WorldOrigin + FVector(ChunkCoord) * ChunkWorldSize;
	}

	/**
	 * A planet chunk's anchor relative to the planet centre, in double (spherical Phase 6, WM-BP5 / WM-BP6): the chunk's
	 * centre, (ChunkSize / 2) x VoxelSize in on each axis. The planet shaders work in its frame (PlanetFrame.ush), and
	 * the chunk's conditioning (zones and line segments) is stored relative to its point on the datum sphere. A centre,
	 * not a corner, so it is never the planet centre itself (chunk corners lie on the grid through it).
	 */
	FVector GetPlanetAnchorRelative() const
	{
		const float Half = static_cast<float>(ChunkSize / 2) * VoxelSize;
		return (GetChunkWorldPosition() - SphericalPlanetParams.PlanetCenter) + FVector(FVector3f(Half, Half, Half));
	}

	/** Get the effective voxel size at this LOD level */
	float GetEffectiveVoxelSize() const
	{
		return VoxelSize * FMath::Pow(2.0f, static_cast<float>(LODLevel));
	}
};

/**
 * Handle for tracking async generation operations.
 */
struct VOXELGENERATION_API FVoxelGenerationHandle
{
	/** Unique identifier for this generation request */
	uint64 RequestId = 0;

	/** Whether generation has completed */
	bool bIsComplete = false;

	/** Whether generation succeeded */
	bool bWasSuccessful = false;

	/** Error message if generation failed */
	FString ErrorMessage;

	FVoxelGenerationHandle() = default;
	explicit FVoxelGenerationHandle(uint64 InRequestId) : RequestId(InRequestId) {}

	bool IsValid() const { return RequestId != 0; }
	bool IsComplete() const { return bIsComplete; }
	bool WasSuccessful() const { return bIsComplete && bWasSuccessful; }
};

/** Delegate called when async generation completes */
DECLARE_DELEGATE_TwoParams(FOnVoxelGenerationComplete, FVoxelGenerationHandle /*Handle*/, bool /*bSuccess*/);
