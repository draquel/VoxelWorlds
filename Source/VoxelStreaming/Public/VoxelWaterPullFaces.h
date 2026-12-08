// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelData.h"
#include "VoxelChunkFaceSummary.h"

/**
 * The water pull's seed search across one chunk face (UVoxelChunkManager::PropagateWaterFromNeighbors; world modes review
 * G70, G307): a voxel on the chunk's face seeds the flood where it is dry air (air without the water flag) under the water
 * and the neighbour's voxel across the face holds the flag. Two ways to find them, which give the same seeds in the same
 * order (B outer, A inner, as FVoxelChunkFaceSummary numbers a face's bits):
 *
 * - ScanFace reads the voxels: ours at every voxel of the face's band, the neighbour's where ours is dry air under the
 *   water (before G307 the only way; voxel.Water.FaceSummary 0).
 * - SummaryFace ANDs the two faces' summaries (our dry air, the neighbour's water) and tests the level only at the bits
 *   left: no voxel read.
 *
 * The band is the face's rows B = 0 to MaxB (the pull clamps B, Z on the side faces, to the highest water level over the
 * chunk). IsBelow(X, Y, Z) is the pull's level test at a chunk-local voxel: the sea's, or the level over the voxel's own
 * column where a lake or a river reach may reach the chunk. Header templates, so the test inlines in both.
 */
namespace VoxelWaterPullFaces
{
	/** Seeds in the order found, each once (a voxel on a chunk edge faces two neighbours). */
	struct FSeeds
	{
		TArray<int32> Order;
		TSet<int32> Set;

		FORCEINLINE void Add(int32 Index)
		{
			bool bAlready = false;
			Set.Add(Index, &bAlready);
			if (!bAlready)
			{
				Order.Add(Index);
			}
		}
	};

	/**
	 * A face's voxel (A, B) in chunk-local coordinates (FVoxelChunkFaceSummary's numbering).
	 *
	 * @param Face 0 = +X, 1 = -X, 2 = +Y, 3 = -Y, 4 = +Z, 5 = -Z
	 * @param A The face's first axis
	 * @param B The face's second axis
	 * @param ChunkSize Voxels per chunk axis
	 * @return The voxel's chunk-local coordinates
	 */
	FORCEINLINE FIntVector FaceVoxel(int32 Face, int32 A, int32 B, int32 ChunkSize)
	{
		const int32 Max = ChunkSize - 1;
		switch (Face)
		{
		case 0: return FIntVector(Max, A, B);
		case 1: return FIntVector(0, A, B);
		case 2: return FIntVector(A, Max, B);
		case 3: return FIntVector(A, 0, B);
		case 4: return FIntVector(A, B, Max);
		default: return FIntVector(A, B, 0);
		}
	}

	/**
	 * Find a face's seeds by reading the voxels.
	 *
	 * @param Own Our chunk's ChunkSize^3 voxels
	 * @param Neighbour The neighbour's across Face
	 * @param ChunkSize Voxels per chunk axis
	 * @param Face Our face (the neighbour's is Face ^ 1)
	 * @param MaxB The band's last row
	 * @param bStrided A outer and B inner, the order before G294 (voxel.Water.StridedScans 1): the same seeds in another order
	 * @param IsBelow The level test at a chunk-local voxel of ours
	 * @param Out The seeds, added to
	 * @return The voxels tested against the level
	 */
	template <typename FIsBelow>
	int64 ScanFace(const TArray<FVoxelData>& Own, const TArray<FVoxelData>& Neighbour, int32 ChunkSize, int32 Face, int32 MaxB,
		bool bStrided, const FIsBelow& IsBelow, FSeeds& Out)
	{
		int64 LevelTests = 0;
		const int32 Opposite = FVoxelChunkFaceSummary::OppositeFace(Face);
		auto Visit = [&](int32 A, int32 B)
		{
			const int32 OurIdx = FVoxelChunkFaceSummary::FaceVoxelIndex(Face, A, B, ChunkSize);
			const FVoxelData& OurVoxel = Own[OurIdx];
			// Our voxel must be dry air below the water
			if (OurVoxel.IsSolid() || OurVoxel.HasWaterFlag())
			{
				return;
			}
			++LevelTests;
			const FIntVector Our = FaceVoxel(Face, A, B, ChunkSize);
			if (!IsBelow(Our.X, Our.Y, Our.Z))
			{
				return;
			}
			// Only from a neighbour voxel that already holds the flag. No special case for the +Z face: generation's
			// column scan seeds the chunk holding the level (ApplyWaterFillPass).
			if (!Neighbour[FVoxelChunkFaceSummary::FaceVoxelIndex(Opposite, A, B, ChunkSize)].HasWaterFlag())
			{
				return;
			}
			Out.Add(OurIdx);
		};
		// A, the inner loop, steps a voxel or a row in memory on every face; B, the outer, a row or a slice (G294: B inner
		// stepped a slice, 16 KB on a 64-voxel chunk, per voxel on the four side faces).
		if (bStrided)
		{
			for (int32 A = 0; A < ChunkSize; ++A)
			{
				for (int32 B = 0; B <= MaxB; ++B)
				{
					Visit(A, B);
				}
			}
		}
		else
		{
			for (int32 B = 0; B <= MaxB; ++B)
			{
				for (int32 A = 0; A < ChunkSize; ++A)
				{
					Visit(A, B);
				}
			}
		}
		return LevelTests;
	}

	/** The band's words: the last word's index and the mask of its bits inside the band. */
	FORCEINLINE void BandWords(int32 ChunkSize, int32 MaxB, int32& OutLastWord, uint64& OutLastWordMask)
	{
		const int32 BandBits = (MaxB + 1) * ChunkSize;
		OutLastWord = (BandBits - 1) >> 6;
		OutLastWordMask = (BandBits & 63) ? ((1ull << (BandBits & 63)) - 1) : ~0ull;
	}

	/**
	 * Find a face's seeds from the two chunks' face summaries (G307): our dry air AND the neighbour's water, the level tested
	 * at each bit left. No voxel read.
	 *
	 * @param Own Our chunk's summary
	 * @param Neighbour The neighbour's across Face (the same chunk size)
	 * @param Face Our face (the neighbour's is Face ^ 1)
	 * @param MaxB The band's last row
	 * @param IsBelow The level test at a chunk-local voxel of ours
	 * @param Out The seeds, added to
	 * @return The voxels tested against the level
	 */
	template <typename FIsBelow>
	int64 SummaryFace(const FVoxelChunkFaceSummary& Own, const FVoxelChunkFaceSummary& Neighbour, int32 Face, int32 MaxB,
		const FIsBelow& IsBelow, FSeeds& Out)
	{
		const int32 Opposite = FVoxelChunkFaceSummary::OppositeFace(Face);
		if (Own.GetKind(Face, FVoxelChunkFaceSummary::Dry) == FVoxelChunkFaceSummary::EMaskKind::None
			|| Neighbour.GetKind(Opposite, FVoxelChunkFaceSummary::Water) == FVoxelChunkFaceSummary::EMaskKind::None)
		{
			return 0;
		}
		const int32 ChunkSize = Own.ChunkSize;
		int32 LastWord;
		uint64 LastWordMask;
		BandWords(ChunkSize, MaxB, LastWord, LastWordMask);
		int64 LevelTests = 0;
		for (int32 W = 0; W <= LastWord; ++W)
		{
			uint64 Candidates = Own.GetWord(Face, FVoxelChunkFaceSummary::Dry, W) & Neighbour.GetWord(Opposite, FVoxelChunkFaceSummary::Water, W);
			if (W == LastWord)
			{
				Candidates &= LastWordMask;
			}
			while (Candidates)
			{
				const int32 Bit = W * 64 + static_cast<int32>(FMath::CountTrailingZeros64(Candidates));
				Candidates &= Candidates - 1;
				const int32 A = Bit % ChunkSize;
				const int32 B = Bit / ChunkSize;
				const FIntVector Our = FaceVoxel(Face, A, B, ChunkSize);
				++LevelTests;
				if (IsBelow(Our.X, Our.Y, Our.Z))
				{
					Out.Add(FVoxelChunkFaceSummary::FaceVoxelIndex(Face, A, B, ChunkSize));
				}
			}
		}
		return LevelTests;
	}

	/**
	 * What a face holds for the pull (voxel.Water.PullCensus): dry air under the water on our side (every dry bit of the band
	 * tested against the level, to the first under it), and water across in the band.
	 *
	 * @param Own Our chunk's summary
	 * @param Neighbour The neighbour's across Face
	 * @param Face Our face
	 * @param MaxB The band's last row
	 * @param IsBelow The level test at a chunk-local voxel of ours
	 * @param bOutDryUnder Set if our side holds dry air under the water
	 * @param bOutWaterAcross Set if the neighbour's side holds water
	 */
	template <typename FIsBelow>
	void CensusFace(const FVoxelChunkFaceSummary& Own, const FVoxelChunkFaceSummary& Neighbour, int32 Face, int32 MaxB,
		const FIsBelow& IsBelow, bool& bOutDryUnder, bool& bOutWaterAcross)
	{
		const int32 Opposite = FVoxelChunkFaceSummary::OppositeFace(Face);
		const int32 ChunkSize = Own.ChunkSize;
		int32 LastWord;
		uint64 LastWordMask;
		BandWords(ChunkSize, MaxB, LastWord, LastWordMask);
		bOutDryUnder = false;
		bOutWaterAcross = false;
		for (int32 W = 0; W <= LastWord; ++W)
		{
			const uint64 Band = W == LastWord ? LastWordMask : ~0ull;
			bOutWaterAcross |= (Neighbour.GetWord(Opposite, FVoxelChunkFaceSummary::Water, W) & Band) != 0;
			uint64 Dry = Own.GetWord(Face, FVoxelChunkFaceSummary::Dry, W) & Band;
			while (Dry && !bOutDryUnder)
			{
				const int32 Bit = W * 64 + static_cast<int32>(FMath::CountTrailingZeros64(Dry));
				Dry &= Dry - 1;
				const FIntVector Our = FaceVoxel(Face, Bit % ChunkSize, Bit / ChunkSize, ChunkSize);
				bOutDryUnder = IsBelow(Our.X, Our.Y, Our.Z);
			}
		}
	}
}
