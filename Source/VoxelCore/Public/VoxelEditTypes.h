// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelCoreTypes.h"
#include "VoxelData.h"
#include "VoxelEditTypes.generated.h"

/**
 * Source of an edit operation - determines how scatter and other systems respond.
 */
UENUM(BlueprintType)
enum class EEditSource : uint8
{
	/** Player-initiated edit (in-game). Scatter is permanently removed from edited area. */
	Player,

	/** System/game edit (POIs, procedural structures). Scatter regenerates with new terrain. */
	System,

	/** Editor/tool edit. Scatter regenerates with new terrain. */
	Editor
};

/**
 * Whether an edit operation is sent to network clients (G273, D189).
 */
UENUM(BlueprintType)
enum class EVoxelEditReplication : uint8
{
	/**
	 * Made on the server alone and sent to every client: a player's dig or placement, a felled voxel tree, water
	 * propagation's flood, an undo or redo of one. The voxels it changes are marked in their chunk's layer.
	 */
	Replicated,

	/**
	 * Made by every machine for itself from the seed (a dungeon's stamp and entrance stitch): never sent, and never
	 * written over a marked voxel, so a dig into a dungeon wall survives the stamp a machine makes after it.
	 */
	Local
};

/**
 * Brush shape for voxel editing operations.
 */
UENUM(BlueprintType)
enum class EVoxelBrushShape : uint8
{
	/** Spherical brush - affects voxels within a radius */
	Sphere,

	/** Cubic brush - affects voxels within a box */
	Cube,

	/** Cylindrical brush - circular in XY, extends in Z */
	Cylinder
};

/**
 * Falloff type for brush edges.
 */
UENUM(BlueprintType)
enum class EVoxelBrushFalloff : uint8
{
	/** Linear falloff - constant slope */
	Linear,

	/** Smooth (hermite) falloff - gradual edges */
	Smooth,

	/** Sharp falloff - minimal transition */
	Sharp
};

/**
 * Parameters for voxel brush operations.
 *
 * Controls the shape, size, and behavior of editing brushes.
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelBrushParams
{
	GENERATED_BODY()

	/** Shape of the brush */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush")
	EVoxelBrushShape Shape = EVoxelBrushShape::Sphere;

	/** Radius of the brush in world units */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush", meta = (ClampMin = "1.0", ClampMax = "10000.0"))
	float Radius = 200.0f;

	/** Strength of the edit operation (0-1) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Strength = 1.0f;

	/** Falloff type for brush edges */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush")
	EVoxelBrushFalloff FalloffType = EVoxelBrushFalloff::Smooth;

	/** Material ID to use for Paint mode */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush")
	uint8 MaterialID = 1;

	/** Density change amount for Add/Subtract modes (0-255) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush", meta = (ClampMin = "1", ClampMax = "255"))
	uint8 DensityDelta = 50;

	/**
	 * The Cylinder shape's axis (any length). Zero = the world's local up at the brush centre: +Z on a plane, the radial
	 * direction on a planet (spherical Phase 4, SP-F8). Exactly +Z keeps the old arithmetic.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Brush")
	FVector Axis = FVector::ZeroVector;

	FVoxelBrushParams() = default;

	/**
	 * Calculate falloff factor for a given normalized distance (0=center, 1=edge).
	 * @param NormalizedDistance Distance from center, 0.0 to 1.0+
	 * @return Falloff factor, 1.0 at center, 0.0 at edge and beyond
	 */
	float GetFalloff(float NormalizedDistance) const
	{
		if (NormalizedDistance >= 1.0f)
		{
			return 0.0f;
		}
		if (NormalizedDistance <= 0.0f)
		{
			return 1.0f;
		}

		switch (FalloffType)
		{
		case EVoxelBrushFalloff::Linear:
			return 1.0f - NormalizedDistance;

		case EVoxelBrushFalloff::Smooth:
			// Hermite interpolation: 3t^2 - 2t^3
			{
				const float t = NormalizedDistance;
				return 1.0f - (3.0f * t * t - 2.0f * t * t * t);
			}

		case EVoxelBrushFalloff::Sharp:
			// Squared falloff - stays strong until near edge
			{
				const float inv = 1.0f - NormalizedDistance;
				return inv * inv;
			}

		default:
			return 1.0f - NormalizedDistance;
		}
	}
};

/**
 * Single voxel edit record.
 *
 * Stores the before/after state of a single voxel modification.
 * Used for undo/redo and sparse edit storage.
 *
 * Memory: ~20 bytes per edit
 */
USTRUCT(BlueprintType)
struct VOXELCORE_API FVoxelEdit
{
	GENERATED_BODY()

	/** Position within chunk (0 to ChunkSize-1 for each axis) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Edit")
	FIntVector LocalPosition = FIntVector::ZeroValue;

	/** New voxel data after edit */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Edit")
	FVoxelData NewData;

	/** Type of edit operation */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Edit")
	EEditMode EditMode = EEditMode::Set;

	/** Density delta for Add/Subtract modes (applied to procedural data at merge time) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Edit")
	int32 DensityDelta = 0;

	/** Material ID for Set/Add/Paint modes */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Edit")
	uint8 BrushMaterialID = 1;

	FVoxelEdit() = default;

	FVoxelEdit(const FIntVector& InLocalPos, const FVoxelData& InNewData, EEditMode InMode)
		: LocalPosition(InLocalPos)
		, NewData(InNewData)
		, EditMode(InMode)
	{
	}

	FVoxelEdit(const FIntVector& InLocalPos, EEditMode InMode, int32 InDensityDelta, uint8 InMaterialID)
		: LocalPosition(InLocalPos)
		, EditMode(InMode)
		, DensityDelta(InDensityDelta)
		, BrushMaterialID(InMaterialID)
	{
	}

	/**
	 * Apply this edit to procedural voxel data.
	 * Uses EditMode and DensityDelta to compute the merged result.
	 * @param ProceduralData The original procedural voxel data
	 * @return The merged voxel data after applying this edit
	 */
	FVoxelData ApplyToProceduralData(const FVoxelData& ProceduralData) const
	{
		FVoxelData Result = ProceduralData;

		switch (EditMode)
		{
		case EEditMode::Set:
			// Set mode replaces entirely
			Result = NewData;
			break;

		case EEditMode::Add:
			// Add increases density (makes more solid)
			Result.Density = static_cast<uint8>(FMath::Clamp(
				static_cast<int32>(ProceduralData.Density) + DensityDelta, 0, 255));
			// Always apply brush material when adding solid matter.
			// This ensures placing a block in a previously dug area uses
			// the player's selected material, not the original terrain material.
			if (Result.Density >= VOXEL_SURFACE_THRESHOLD && BrushMaterialID != 0)
			{
				Result.MaterialID = BrushMaterialID;
			}
			break;

		case EEditMode::Subtract:
			// Subtract decreases density (makes more air)
			Result.Density = static_cast<uint8>(FMath::Clamp(
				static_cast<int32>(ProceduralData.Density) - DensityDelta, 0, 255));
			break;

		case EEditMode::Paint:
			// Paint only changes material, not density
			if (ProceduralData.Density >= VOXEL_SURFACE_THRESHOLD)
			{
				Result.MaterialID = BrushMaterialID;
			}
			break;
		}

		return Result;
	}

	/**
	 * Convert local position to linear index within chunk.
	 * @param ChunkSize Number of voxels per edge
	 * @return Linear index for array access
	 */
	FORCEINLINE int32 GetVoxelIndex(int32 ChunkSize) const
	{
		return LocalPosition.X + LocalPosition.Y * ChunkSize + LocalPosition.Z * ChunkSize * ChunkSize;
	}

	/**
	 * Check if local position is valid for given chunk size.
	 */
	FORCEINLINE bool IsValidPosition(int32 ChunkSize) const
	{
		return LocalPosition.X >= 0 && LocalPosition.X < ChunkSize
			&& LocalPosition.Y >= 0 && LocalPosition.Y < ChunkSize
			&& LocalPosition.Z >= 0 && LocalPosition.Z < ChunkSize;
	}
};

/**
 * Per-chunk sparse edit storage.
 *
 * Stores edits for a single chunk using a sparse TMap.
 * Only modified voxels consume memory, making this efficient
 * for worlds with few edits.
 *
 * Memory: ~32 bytes base + ~32 bytes per edit
 * Thread Safety: Not thread-safe, use external synchronization
 */
USTRUCT()
struct VOXELCORE_API FChunkEditLayer
{
	GENERATED_BODY()

	/** Chunk coordinate this layer belongs to */
	UPROPERTY()
	FIntVector ChunkCoord = FIntVector::ZeroValue;

	/** Sparse map of linear index to edit record */
	UPROPERTY()
	TMap<int32, FVoxelEdit> Edits;

	/** Chunk size (voxels per edge) for index calculations */
	UPROPERTY()
	int32 ChunkSize = VOXEL_DEFAULT_CHUNK_SIZE;

	/**
	 * The voxels (linear indices) a replicated operation changed, with an edit or without one (G273, D189): what the server
	 * sends a client of this chunk, and what a Local operation leaves as it is. Saved in the edits file (version 4).
	 */
	UPROPERTY()
	TSet<int32> ReplicatedVoxels;

	FChunkEditLayer() = default;

	explicit FChunkEditLayer(const FIntVector& InChunkCoord, int32 InChunkSize = VOXEL_DEFAULT_CHUNK_SIZE)
		: ChunkCoord(InChunkCoord)
		, ChunkSize(InChunkSize)
	{
	}

	/**
	 * Apply an edit to this layer.
	 * Overwrites any existing edit at the same position.
	 */
	void ApplyEdit(const FVoxelEdit& Edit)
	{
		const int32 Index = Edit.GetVoxelIndex(ChunkSize);
		Edits.Add(Index, Edit);
	}

	/**
	 * Remove an edit at a local position.
	 * @return True if an edit was removed
	 */
	bool RemoveEdit(const FIntVector& LocalPos)
	{
		const int32 Index = LocalPos.X + LocalPos.Y * ChunkSize + LocalPos.Z * ChunkSize * ChunkSize;
		return Edits.Remove(Index) > 0;
	}

	/**
	 * Get edit at a local position.
	 * @return Pointer to edit or nullptr if no edit exists
	 */
	const FVoxelEdit* GetEdit(const FIntVector& LocalPos) const
	{
		const int32 Index = LocalPos.X + LocalPos.Y * ChunkSize + LocalPos.Z * ChunkSize * ChunkSize;
		return Edits.Find(Index);
	}

	/**
	 * Get merged voxel data, preferring edited data over procedural.
	 * @param LocalPos Position within chunk
	 * @param ProceduralData Original procedural voxel data
	 * @return Edited data if present, otherwise procedural data
	 */
	FVoxelData GetMergedVoxel(const FIntVector& LocalPos, const FVoxelData& ProceduralData) const
	{
		if (const FVoxelEdit* Edit = GetEdit(LocalPos))
		{
			return Edit->NewData;
		}
		return ProceduralData;
	}

	/**
	 * Check if this layer has any edits.
	 */
	FORCEINLINE bool IsEmpty() const
	{
		return Edits.Num() == 0;
	}

	/**
	 * Get number of edits in this layer.
	 */
	FORCEINLINE int32 GetEditCount() const
	{
		return Edits.Num();
	}

	/**
	 * Clear all edits from this layer, and the replicated voxels' marks.
	 */
	void Clear()
	{
		Edits.Empty();
		ReplicatedVoxels.Empty();
	}

	/**
	 * Was the voxel at a linear index changed by a replicated operation?
	 * @param Index Linear voxel index in the chunk
	 * @return True when it is marked
	 */
	FORCEINLINE bool IsReplicatedVoxel(int32 Index) const
	{
		return ReplicatedVoxels.Contains(Index);
	}

	/**
	 * Does the layer hold any voxel a replicated operation changed?
	 * @return True when at least one voxel is marked
	 */
	FORCEINLINE bool HasReplicatedVoxels() const
	{
		return ReplicatedVoxels.Num() > 0;
	}

	/**
	 * Linear index of a local position in this layer's chunk.
	 * @param LocalPos Position within the chunk
	 * @return The index
	 */
	FORCEINLINE int32 ToIndex(const FIntVector& LocalPos) const
	{
		return LocalPos.X + LocalPos.Y * ChunkSize + LocalPos.Z * ChunkSize * ChunkSize;
	}

	/**
	 * Local position of a linear index in this layer's chunk.
	 * @param Index Linear voxel index
	 * @return The position within the chunk
	 */
	FORCEINLINE FIntVector ToLocalPosition(int32 Index) const
	{
		return FIntVector(Index % ChunkSize, (Index / ChunkSize) % ChunkSize, Index / (ChunkSize * ChunkSize));
	}

	/**
	 * Get approximate memory usage in bytes.
	 */
	SIZE_T GetMemoryUsage() const
	{
		return sizeof(FChunkEditLayer) + Edits.GetAllocatedSize() + ReplicatedVoxels.GetAllocatedSize();
	}
};

/**
 * One voxel's change in an edit operation, for undo and redo: the voxel's chunk and position, and the edit the voxel held
 * in the edit layer before and after the change (none: the generated voxel). Undo puts Before back and redo After, so both
 * restore the edit layer exactly, whatever the change replaced: a relative edit (a dig, which has no previous voxel value
 * of its own), a Set to air, or an edit that cancelling deltas removed (world modes review G60).
 */
USTRUCT()
struct VOXELCORE_API FVoxelEditChange
{
	GENERATED_BODY()

	/** Chunk the voxel is in */
	UPROPERTY()
	FIntVector ChunkCoord = FIntVector::ZeroValue;

	/** Position within the chunk */
	UPROPERTY()
	FIntVector LocalPosition = FIntVector::ZeroValue;

	/** The voxel's edit before the change; meaningful only when bHadBefore */
	UPROPERTY()
	FVoxelEdit Before;

	/** The voxel's edit after the change; meaningful only when bHasAfter (false: the change removed the edit) */
	UPROPERTY()
	FVoxelEdit After;

	/** Whether the voxel had an edit before the change */
	UPROPERTY()
	bool bHadBefore = false;

	/** Whether the voxel has an edit after the change */
	UPROPERTY()
	bool bHasAfter = false;
};

/**
 * Undo/redo operation containing a batch of edits.
 *
 * Represents a single user action that may affect multiple voxels
 * across multiple chunks. All edits in an operation are undone/redone together.
 *
 * Memory: ~64 bytes base + ~130 bytes per voxel change
 */
USTRUCT()
struct VOXELCORE_API FVoxelEditOperation
{
	GENERATED_BODY()

	/** Unique identifier for this operation */
	UPROPERTY()
	uint64 OperationId = 0;

	/** Every voxel change in this operation, in the order made: undo restores them last to first, redo first to last */
	UPROPERTY()
	TArray<FVoxelEditChange> Changes;

	/** Chunk coordinates affected by this operation */
	UPROPERTY()
	TArray<FIntVector> AffectedChunks;

	/** Human-readable description of the operation */
	UPROPERTY()
	FString Description;

	/** Timestamp when operation was created */
	UPROPERTY()
	double Timestamp = 0.0;

	/**
	 * Whether ending the operation adds it to the undo history. False for edits that follow from others rather than being
	 * made (water propagation's flood: undoing the dig puts its voxels back, and a redo of the dig floods again; G60).
	 */
	UPROPERTY()
	bool bAddToUndoHistory = true;

	/** Whether the operation is sent to network clients, and so whether its undo and redo are (G273). */
	UPROPERTY()
	EVoxelEditReplication Replication = EVoxelEditReplication::Replicated;

	/**
	 * The source, brush centre and radius the operation's edits were broadcast with when it ended. A redo broadcasts them
	 * again, so its listeners do what they did for the edit (a player brush clears scatter in its sphere, a system edit
	 * re-extracts the chunks that read it; G60). An undo broadcasts System with no radius: the restored voxels regenerate.
	 */
	UPROPERTY()
	EEditSource Source = EEditSource::Player;

	UPROPERTY()
	FVector EditCenter = FVector::ZeroVector;

	UPROPERTY()
	float EditRadius = 0.0f;

	/**
	 * Voxel changes made without a record (UVoxelEditManager::ApplySetVoxelsInChunk with no change record, G291: an
	 * operation outside the history and Local, a dungeon's stamp): counted, so the operation is not empty, but neither
	 * undone nor cancelled.
	 */
	int32 UnrecordedChanges = 0;

	FVoxelEditOperation() = default;

	explicit FVoxelEditOperation(uint64 InId, const FString& InDescription = TEXT(""))
		: OperationId(InId)
		, Description(InDescription)
		, Timestamp(FPlatformTime::Seconds())
	{
	}

	/**
	 * Record one voxel's change, and track its chunk if not already tracked.
	 *
	 * @param ChunkCoord The voxel's chunk
	 * @param LocalPos The voxel's position within the chunk
	 * @param Before The voxel's edit before the change, or nullptr if it had none
	 * @param After The voxel's edit after the change, or nullptr if the change removed it
	 */
	void RecordChange(const FIntVector& ChunkCoord, const FIntVector& LocalPos, const FVoxelEdit* Before, const FVoxelEdit* After)
	{
		FVoxelEditChange& Change = Changes.AddDefaulted_GetRef();
		Change.ChunkCoord = ChunkCoord;
		Change.LocalPosition = LocalPos;
		if (Before)
		{
			Change.Before = *Before;
			Change.bHadBefore = true;
		}
		if (After)
		{
			Change.After = *After;
			Change.bHasAfter = true;
		}
		AffectedChunks.AddUnique(ChunkCoord);
	}

	/**
	 * Check if operation has any edits.
	 */
	FORCEINLINE bool IsEmpty() const
	{
		return Changes.Num() == 0 && UnrecordedChanges == 0;
	}

	/**
	 * Get number of voxel changes in this operation, those made without a record included.
	 */
	FORCEINLINE int32 GetEditCount() const
	{
		return Changes.Num() + UnrecordedChanges;
	}

	/**
	 * Get approximate memory usage in bytes.
	 */
	SIZE_T GetMemoryUsage() const
	{
		return sizeof(FVoxelEditOperation)
			+ Changes.GetAllocatedSize()
			+ AffectedChunks.GetAllocatedSize()
			+ Description.GetAllocatedSize();
	}
};

/**
 * The chunk-local bounds (inclusive) of the voxels an edit changed in one chunk, which UVoxelEditManager reports while it
 * broadcasts OnChunkEdited (GetBroadcastEditBounds), so a listener can tell which of the chunk's layers the edit reached:
 * whether it reached a layer a neighbour's scatter extraction reads (world modes review G33). Empty until a voxel is added.
 */
struct FVoxelEditedVoxelBounds
{
	FIntVector Min = FIntVector(MAX_int32);
	FIntVector Max = FIntVector(MIN_int32);

	/** Grow the bounds to include a chunk-local voxel coordinate. */
	void Add(const FIntVector& Local)
	{
		Min = FIntVector(FMath::Min(Min.X, Local.X), FMath::Min(Min.Y, Local.Y), FMath::Min(Min.Z, Local.Z));
		Max = FIntVector(FMath::Max(Max.X, Local.X), FMath::Max(Max.Y, Local.Y), FMath::Max(Max.Z, Local.Z));
	}

	/** Whether any voxel was added. */
	bool IsValid() const { return Min.X <= Max.X; }
};

/**
 * A chunk's Set voxels made into the chunk's edit layer map ahead of their write (G317). UVoxelEditManager::PrepareChunkSetVoxels
 * makes it on any thread (a dungeon stamp's plan, on its worker); UVoxelEditManager::ApplyPreparedSetVoxelsInChunk moves the
 * map into the chunk's layer when that layer holds nothing yet, so the game thread does not write the map's memory (about
 * 44 bytes a voxel: 3 MB for VoxelDemo's densest stamp chunk). The map is the one ApplySetVoxelsInChunk builds from the same
 * voxels: the same edits in the same order, reserved for the same count.
 */
struct VOXELCORE_API FVoxelPreparedChunkSet
{
	/** The chunk size the map was made for; 0 = nothing prepared */
	int32 ChunkSize = 0;

	/** The voxels the map was made from, those outside the chunk among them (the write's reserve and its count) */
	int32 Requested = 0;

	/** The voxels outside the chunk, left out of the map (the write refuses them with a warning) */
	int32 Outside = 0;

	/** The layer's map: a voxel's linear index to its Set edit, in the voxels' order */
	TMap<int32, FVoxelEdit> Edits;

	/** The chunk-local bounds of the map's voxels */
	FVoxelEditedVoxelBounds Bounds;

	/** @return True when a map was made (PrepareChunkSetVoxels) and not yet written */
	bool IsPrepared() const { return ChunkSize > 0; }
};
