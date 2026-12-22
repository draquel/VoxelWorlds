// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelData.h"

/**
 * What a chunk's six faces hold for the water pull (G307): per face, a bit a voxel of its dry air (air without the water
 * flag) and of its water-flagged voxels. The water pull (UVoxelChunkManager::PropagateWaterFromNeighbors) seeds a voxel
 * on a chunk's face where it is dry air under the water and the neighbour's voxel across the face holds the flag; with
 * this summary of both chunks it ANDs the two faces' bits and tests the water's level only at the voxels left, instead of
 * reading every voxel of the six faces (a cache line a voxel on the X faces) at every pull.
 *
 * It describes the chunk's generated voxels (FChunkDescriptor's array), never the edit layer, and never the water's level:
 * whether a voxel is under the water is the pull's test, at the pull, by the level over the voxel's column. The descriptor
 * holds it beside its voxels and drops it at every write of them (FChunkDescriptor::GetVoxelDataMutable, SetVoxel,
 * SetVoxelByIndex, SetResidentVoxelData, AllocateVoxelData, ClearVoxelData); the residency changes keep it (a compressed
 * or collapsed chunk holds the same voxels). Immutable once built, shared like the snapshots.
 *
 * Faces are numbered as the pull's FaceOffsets: 0 = +X, 1 = -X, 2 = +Y, 3 = -Y, 4 = +Z, 5 = -Z. A face's voxel (A, B) is
 * (X, Y, Z) = (high or low X, A, B) on an X face, (A, high or low Y, B) on a Y face and (A, B, high or low Z) on a Z face,
 * bit A + B * ChunkSize of the face's mask: the pull's own order, B outer and A inner. Each mask is stored as None (no
 * bit set), All (every bit set) or its bits, so a face of solid rock, of open air or of open sea costs no bits.
 */
struct VOXELCORE_API FVoxelChunkFaceSummary
{
	/** How one face's mask is held. */
	enum class EMaskKind : uint8
	{
		None,
		All,
		Bits,
	};

	/** The two masks of a face. */
	enum EMask : int32
	{
		Dry = 0,
		Water = 1,
	};

	static constexpr int32 NumFaces = 6;

	/** Voxels per chunk axis (a face holds ChunkSize^2 voxels, a multiple of 64 for ChunkSize 8, 16, 32, 64, ...). */
	int32 ChunkSize = 0;

	/** 64-bit words in one face's mask. */
	int32 WordsPerFace = 0;

	/** Per face and mask (Face * 2 + Mask), how the mask is held. */
	EMaskKind Kinds[NumFaces * 2] = {};

	/** Per face and mask, the first of its WordsPerFace words in Words when its kind is Bits (else INDEX_NONE). */
	int32 Offsets[NumFaces * 2] = {};

	/** The masks held as bits. */
	TArray<uint64> Words;

	/**
	 * The water tile's column mask (F3): bit X + Y * ChunkSize set when the voxel column (X, Y) holds a voxel of the sea's
	 * water (BuildWetColumns' predicate), ChunkSize^2 / 64 words. Empty when the summary was built without it (Build's
	 * bWithWetColumns false, or a summary brought up to date by the one-argument WithWaterAdded): then the tile scans.
	 */
	TArray<uint64> WetColumns;

	/** Whether any bit of WetColumns is set (false when it is empty). */
	bool bAnyWetColumn = false;

	/** Whether a chunk of this size can be summarised (a face's voxels fill whole 64-bit words). */
	static bool SupportsChunkSize(int32 InChunkSize)
	{
		return InChunkSize >= 8 && (InChunkSize * InChunkSize) % 64 == 0;
	}

	/**
	 * The chunk-local voxel index of a face's voxel (A, B).
	 *
	 * @param Face The face (0 = +X, 1 = -X, 2 = +Y, 3 = -Y, 4 = +Z, 5 = -Z)
	 * @param A The face's first axis (Y on an X face, X on the others)
	 * @param B The face's second axis (Z on the X and Y faces, Y on a Z face)
	 * @param InChunkSize Voxels per chunk axis
	 * @return The voxel's index in the chunk's array (X + Y * ChunkSize + Z * ChunkSize^2)
	 */
	static FORCEINLINE int32 FaceVoxelIndex(int32 Face, int32 A, int32 B, int32 InChunkSize)
	{
		const int32 Max = InChunkSize - 1;
		const int32 Slice = InChunkSize * InChunkSize;
		switch (Face)
		{
		case 0: return Max + A * InChunkSize + B * Slice;
		case 1: return A * InChunkSize + B * Slice;
		case 2: return A + Max * InChunkSize + B * Slice;
		case 3: return A + B * Slice;
		case 4: return A + B * InChunkSize + Max * Slice;
		default: return A + B * InChunkSize;
		}
	}

	/** The face across from Face (the neighbour's side of it). */
	static FORCEINLINE int32 OppositeFace(int32 Face) { return Face ^ 1; }

	/**
	 * Whether a voxel puts its column in the water tile's mask: air (density under the surface's), the water flag, and
	 * no underground flag (a cave's water is not the sea's). The one copy of the test, read as the voxel's packed word
	 * (FVoxelData's memory layout: the density in bits 8-15, the flags in 28-31) so BuildWetColumns' loop vectorizes.
	 *
	 * @param Word The voxel's four bytes as one word
	 * @return 1 when the voxel is the sea's water, else 0
	 */
	static FORCEINLINE uint32 IsWetColumnVoxelWord(uint32 Word)
	{
		constexpr uint32 WaterBit = static_cast<uint32>(FVoxelData::VOXEL_FLAG_WATER) << 28;
		constexpr uint32 UndergroundBit = static_cast<uint32>(FVoxelData::VOXEL_FLAG_UNDERGROUND) << 28;
		constexpr uint32 Threshold = VOXEL_SURFACE_THRESHOLD;
		return static_cast<uint32>(((Word >> 8) & 0xFFu) < Threshold) & static_cast<uint32>((Word & (WaterBit | UndergroundBit)) == WaterBit);
	}

	/**
	 * IsWetColumnVoxelWord for a voxel.
	 *
	 * @param Voxel The voxel
	 * @return True when the voxel is the sea's water
	 */
	static FORCEINLINE bool IsWetColumnVoxel(const FVoxelData& Voxel)
	{
		static_assert(sizeof(FVoxelData) == sizeof(uint32), "the column mask reads a voxel as its packed word");
		uint32 Word;
		FMemory::Memcpy(&Word, &Voxel, sizeof(uint32));
		return IsWetColumnVoxelWord(Word) != 0;
	}

	/**
	 * The water tile's column mask of a chunk's voxels (G294's array-order scan, FVoxelWaterMesher::BuildColumnMask's
	 * body): OutMask[X + Y * ChunkSize] |= whether any voxel of the column (X, Y) is the sea's water (IsWetColumnVoxelWord).
	 *
	 * @param VoxelData The chunk's voxels (at least InChunkSize^3)
	 * @param InChunkSize Voxels per chunk axis
	 * @param OutMask At least InChunkSize^2 entries; ORed into, never cleared
	 * @return True when any of this chunk's columns is wet (false too when an array is short)
	 */
	static bool BuildWetColumns(const TArray<FVoxelData>& VoxelData, int32 InChunkSize, TArray<bool>& OutMask);

	/**
	 * Summarise a chunk's voxels.
	 *
	 * @param Voxels The chunk's ChunkSize^3 voxels
	 * @param InChunkSize Voxels per chunk axis (SupportsChunkSize)
	 * @param bWithWetColumns Also build the water tile's column mask (WetColumns: a pass over every voxel, for a worker;
	 *        false for a build on the game thread, which must not pay it)
	 * @return The summary, or null when the array or the size does not fit
	 */
	static TSharedPtr<const FVoxelChunkFaceSummary> Build(const TArray<FVoxelData>& Voxels, int32 InChunkSize, bool bWithWetColumns = false);

	/**
	 * The summary of a chunk whose every voxel is Value (a uniform chunk: no voxel read).
	 *
	 * @param Value The chunk's one voxel value
	 * @param InChunkSize Voxels per chunk axis (SupportsChunkSize)
	 * @param bWithWetColumns Also hold the water tile's column mask (every column or none, from the one value)
	 * @return The summary, or null when the size does not fit
	 */
	static TSharedPtr<const FVoxelChunkFaceSummary> BuildUniform(const FVoxelData& Value, int32 InChunkSize, bool bWithWetColumns = false);

	/**
	 * This summary after the water flag was set on some of the chunk's voxels (the pull's flood: a voxel flagged is no
	 * longer dry air, and holds water). The faces only: the new summary holds no column mask.
	 *
	 * @param FlaggedIndices Chunk-local indices of the voxels flagged (any order; voxels off the faces are ignored)
	 * @return The new summary
	 */
	TSharedPtr<const FVoxelChunkFaceSummary> WithWaterAdded(const TArray<int32>& FlaggedIndices) const;

	/**
	 * This summary after the water flag was set on some of the chunk's voxels, its faces as the one-argument overload and,
	 * when it holds the column mask, the mask too: a flood only sets the flag on air, so a column's test can only turn
	 * true, and ORing in the flagged voxels' own test gives the mask of the voxels after.
	 *
	 * @param FlaggedIndices Chunk-local indices of the voxels flagged (any order)
	 * @param VoxelsAfter The chunk's voxels with the flags set (ChunkSize^3; another size drops the column mask)
	 * @return The new summary
	 */
	TSharedPtr<const FVoxelChunkFaceSummary> WithWaterAdded(const TArray<int32>& FlaggedIndices, const TArray<FVoxelData>& VoxelsAfter) const;

	/** @return Whether the summary holds the water tile's column mask (WetColumns) */
	FORCEINLINE bool HasWetColumns() const { return WetColumns.Num() > 0; }

	/**
	 * The water tile's column mask, ORed into OutMask as FVoxelWaterMesher::BuildColumnMask does.
	 *
	 * @param OutMask At least ChunkSize^2 entries; ORed into, never cleared
	 * @return True when any of this chunk's columns is wet (false too when the summary holds no mask or OutMask is short)
	 */
	bool CopyWetColumns(TArray<bool>& OutMask) const;

	/** @return How face Face's mask Mask is held */
	FORCEINLINE EMaskKind GetKind(int32 Face, EMask Mask) const { return Kinds[Face * 2 + Mask]; }

	/**
	 * One word of a face's mask: bits Word * 64 to Word * 64 + 63 of it.
	 *
	 * @param Face The face
	 * @param Mask Dry or Water
	 * @param Word The word (0 to WordsPerFace - 1)
	 * @return The word's bits
	 */
	FORCEINLINE uint64 GetWord(int32 Face, EMask Mask, int32 Word) const
	{
		const int32 Slot = Face * 2 + Mask;
		switch (Kinds[Slot])
		{
		case EMaskKind::All: return ~0ull;
		case EMaskKind::Bits: return Words[Offsets[Slot] + Word];
		default: return 0ull;
		}
	}

	/**
	 * Whether a face's voxel is set in a mask.
	 *
	 * @param Face The face
	 * @param Mask Dry or Water
	 * @param Bit The voxel's bit, A + B * ChunkSize
	 * @return True if set
	 */
	FORCEINLINE bool IsSet(int32 Face, EMask Mask, int32 Bit) const
	{
		return (GetWord(Face, Mask, Bit >> 6) >> (Bit & 63)) & 1ull;
	}

	/** @return The bytes this summary holds (the struct and its words) */
	SIZE_T GetAllocatedSize() const
	{
		return sizeof(FVoxelChunkFaceSummary) + Words.GetAllocatedSize() + WetColumns.GetAllocatedSize();
	}

	/** @return True if both summaries hold the same bits on every face (however each mask is stored) */
	bool SameBits(const FVoxelChunkFaceSummary& Other) const;

private:
	/** Store twelve full masks (NumFaces * 2 * WordsPerFace words, Face * 2 + Mask major), each as None, All or its bits. */
	void Pack(const TArray<uint64>& Full);

	/** WithWaterAdded's faces, as a summary still to be finished. */
	TSharedRef<FVoxelChunkFaceSummary> MakeWithWaterAdded(const TArray<int32>& FlaggedIndices) const;
};
