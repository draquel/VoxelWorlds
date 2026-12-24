// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkFaceSummary.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace VoxelChunkFaceSummaryPrivate
{
	/** A voxel's two bits: dry air (air, no water flag) and water (the flag). The pull's own tests, FVoxelData's. */
	FORCEINLINE void Classify(const FVoxelData& Voxel, bool& bOutDry, bool& bOutWater)
	{
		bOutWater = Voxel.HasWaterFlag();
		bOutDry = !Voxel.IsSolid() && !bOutWater;
	}
}

void FVoxelChunkFaceSummary::Pack(const TArray<uint64>& Full)
{
	Words.Reset();
	for (int32 Slot = 0; Slot < NumFaces * 2; ++Slot)
	{
		const uint64* Mask = Full.GetData() + Slot * WordsPerFace;
		uint64 AnySet = 0;
		uint64 AllSet = ~0ull;
		for (int32 W = 0; W < WordsPerFace; ++W)
		{
			AnySet |= Mask[W];
			AllSet &= Mask[W];
		}
		if (AnySet == 0)
		{
			Kinds[Slot] = EMaskKind::None;
			Offsets[Slot] = INDEX_NONE;
		}
		else if (AllSet == ~0ull)
		{
			Kinds[Slot] = EMaskKind::All;
			Offsets[Slot] = INDEX_NONE;
		}
		else
		{
			Kinds[Slot] = EMaskKind::Bits;
			Offsets[Slot] = Words.Num();
			Words.Append(Mask, WordsPerFace);
		}
	}
	Words.Shrink();
}

bool FVoxelChunkFaceSummary::BuildWetColumns(const TArray<FVoxelData>& VoxelData, int32 InChunkSize, TArray<bool>& OutMask)
{
	const int32 SliceSize = InChunkSize * InChunkSize;
	if (InChunkSize <= 0 || VoxelData.Num() < SliceSize * InChunkSize || OutMask.Num() < SliceSize)
	{
		return false;
	}

	// In the array's own order, a slice at a time (G294). A column's voxels are a slice apart (16 KB on a 64-voxel chunk), so
	// the walk up each column to its first water touched a page a voxel. Each voxel is read as its packed word into a word a
	// column, the same few integer operations on every lane, so the inner loop vectorizes. A column is wet when any of its
	// voxels is (IsWetColumnVoxelWord).
	static_assert(sizeof(FVoxelData) == sizeof(uint32), "the column mask reads a voxel as its packed word");
	TArray<uint32, TInlineAllocator<64 * 64>> Columns;
	Columns.SetNumZeroed(SliceSize);
	uint32* RESTRICT Wet = Columns.GetData();
	const FVoxelData* RESTRICT Voxels = VoxelData.GetData();
	for (int32 Z = 0; Z < InChunkSize; ++Z)
	{
		const FVoxelData* RESTRICT Slice = Voxels + Z * SliceSize;
		for (int32 Index = 0; Index < SliceSize; ++Index)
		{
			uint32 Word;
			FMemory::Memcpy(&Word, &Slice[Index], sizeof(uint32));
			Wet[Index] |= IsWetColumnVoxelWord(Word);
		}
	}

	bool* Mask = OutMask.GetData();
	bool bHasAnyWater = false;
	for (int32 Index = 0; Index < SliceSize; ++Index)
	{
		const bool bWet = Wet[Index] != 0;
		Mask[Index] |= bWet;
		bHasAnyWater |= bWet;
	}
	return bHasAnyWater;
}

namespace VoxelChunkFaceSummaryPrivate
{
	/** A column mask as bools packed into ChunkSize^2 / 64 words (bit X + Y * ChunkSize). */
	void PackColumns(const TArray<bool>& Mask, int32 ChunkSize, TArray<uint64>& OutWords, bool& bOutAny)
	{
		const int32 SliceSize = ChunkSize * ChunkSize;
		OutWords.Init(0ull, SliceSize / 64);
		bOutAny = false;
		for (int32 Index = 0; Index < SliceSize; ++Index)
		{
			if (Mask[Index])
			{
				OutWords[Index >> 6] |= 1ull << (Index & 63);
				bOutAny = true;
			}
		}
	}
}

bool FVoxelChunkFaceSummary::CopyWetColumns(TArray<bool>& OutMask) const
{
	const int32 SliceSize = ChunkSize * ChunkSize;
	if (!HasWetColumns() || OutMask.Num() < SliceSize || WetColumns.Num() * 64 != SliceSize)
	{
		return false;
	}
	bool* Mask = OutMask.GetData();
	for (int32 Index = 0; Index < SliceSize; ++Index)
	{
		Mask[Index] |= ((WetColumns[Index >> 6] >> (Index & 63)) & 1ull) != 0;
	}
	return bAnyWetColumn;
}

TSharedRef<FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::MakeWithWaterAdded(const TArray<int32>& FlaggedIndices) const
{
	const TSharedRef<FVoxelChunkFaceSummary> Out = MakeShared<FVoxelChunkFaceSummary>();
	Out->ChunkSize = ChunkSize;
	Out->WordsPerFace = WordsPerFace;
	TArray<uint64> Full;
	Full.SetNumUninitialized(NumFaces * 2 * WordsPerFace);
	for (int32 Face = 0; Face < NumFaces; ++Face)
	{
		for (int32 Mask = 0; Mask < 2; ++Mask)
		{
			for (int32 W = 0; W < WordsPerFace; ++W)
			{
				Full[(Face * 2 + Mask) * WordsPerFace + W] = GetWord(Face, static_cast<EMask>(Mask), W);
			}
		}
	}
	const int32 CS = ChunkSize;
	const int32 Slice = CS * CS;
	auto Flag = [&Full, this](int32 Face, int32 A, int32 B)
	{
		const int32 Bit = A + B * ChunkSize;
		Full[(Face * 2 + EMask::Dry) * WordsPerFace + (Bit >> 6)] &= ~(1ull << (Bit & 63));
		Full[(Face * 2 + EMask::Water) * WordsPerFace + (Bit >> 6)] |= 1ull << (Bit & 63);
	};
	for (const int32 Index : FlaggedIndices)
	{
		if (Index < 0 || Index >= Slice * CS)
		{
			continue;
		}
		const int32 Z = Index / Slice;
		const int32 Y = (Index - Z * Slice) / CS;
		const int32 X = Index - Z * Slice - Y * CS;
		if (X == CS - 1) { Flag(0, Y, Z); }
		if (X == 0)      { Flag(1, Y, Z); }
		if (Y == CS - 1) { Flag(2, X, Z); }
		if (Y == 0)      { Flag(3, X, Z); }
		if (Z == CS - 1) { Flag(4, X, Y); }
		if (Z == 0)      { Flag(5, X, Y); }
	}
	Out->Pack(Full);
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::WithWaterAdded(const TArray<int32>& FlaggedIndices, const TArray<FVoxelData>& VoxelsAfter) const
{
	const TSharedRef<FVoxelChunkFaceSummary> Out = MakeWithWaterAdded(FlaggedIndices);
	const int32 Slice = ChunkSize * ChunkSize;
	// Without the voxels after (another size), the mask is left out: the tile then scans, never reads a stale mask.
	if (!HasWetColumns() || VoxelsAfter.Num() != Slice * ChunkSize)
	{
		return Out;
	}
	// The flood sets the flag on air only, so each column's test can only turn true: ORing in the flagged voxels' own test
	// (the same predicate as the scan's) gives the mask of the voxels after.
	Out->WetColumns = WetColumns;
	Out->bAnyWetColumn = bAnyWetColumn;
	for (const int32 Index : FlaggedIndices)
	{
		if (Index >= 0 && Index < VoxelsAfter.Num() && IsWetColumnVoxel(VoxelsAfter[Index]))
		{
			const int32 Column = Index % Slice;
			Out->WetColumns[Column >> 6] |= 1ull << (Column & 63);
			Out->bAnyWetColumn = true;
		}
	}
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::Build(const TArray<FVoxelData>& Voxels, int32 InChunkSize, bool bWithWetColumns)
{
	if (!SupportsChunkSize(InChunkSize) || Voxels.Num() != InChunkSize * InChunkSize * InChunkSize)
	{
		return nullptr;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_BuildFaceSummary);
	const TSharedRef<FVoxelChunkFaceSummary> Out = MakeShared<FVoxelChunkFaceSummary>();
	Out->ChunkSize = InChunkSize;
	Out->WordsPerFace = InChunkSize * InChunkSize / 64;
	TArray<uint64> Full;
	Full.SetNumZeroed(NumFaces * 2 * Out->WordsPerFace);
	const FVoxelData* Data = Voxels.GetData();
	const int32 CS = InChunkSize;
	for (int32 Face = 0; Face < NumFaces; ++Face)
	{
		uint64* DryBits = Full.GetData() + (Face * 2 + EMask::Dry) * Out->WordsPerFace;
		uint64* WetBits = Full.GetData() + (Face * 2 + EMask::Water) * Out->WordsPerFace;
		// The face's voxel (A, B) is Data[Base + A * StepA + B * StepB] (FaceVoxelIndex without its switch a voxel). B
		// outer and A inner: the face's bit order, a row in memory on the Y and Z faces, a row apart a step on the X faces.
		const int32 Base = FaceVoxelIndex(Face, 0, 0, CS);
		const int32 StepA = FaceVoxelIndex(Face, 1, 0, CS) - Base;
		const int32 StepB = FaceVoxelIndex(Face, 0, 1, CS) - Base;
		uint64 Dry = 0;
		uint64 Wet = 0;
		int32 Bit = 0;
		for (int32 B = 0; B < CS; ++B)
		{
			const FVoxelData* Row = Data + Base + B * StepB;
			for (int32 A = 0; A < CS; ++A, ++Bit)
			{
				bool bDry, bWater;
				VoxelChunkFaceSummaryPrivate::Classify(Row[A * StepA], bDry, bWater);
				Dry |= static_cast<uint64>(bDry) << (Bit & 63);
				Wet |= static_cast<uint64>(bWater) << (Bit & 63);
				if ((Bit & 63) == 63)
				{
					DryBits[Bit >> 6] = Dry;
					WetBits[Bit >> 6] = Wet;
					Dry = 0;
					Wet = 0;
				}
			}
		}
	}
	Out->Pack(Full);
	if (bWithWetColumns)
	{
		// The water tile's column mask (F3): the scan the submit would run, here on the worker that built the voxels.
		TRACE_CPUPROFILER_EVENT_SCOPE(VoxelWater_BuildWetColumns);
		TArray<bool> Mask;
		Mask.SetNumZeroed(InChunkSize * InChunkSize);
		BuildWetColumns(Voxels, InChunkSize, Mask);
		VoxelChunkFaceSummaryPrivate::PackColumns(Mask, InChunkSize, Out->WetColumns, Out->bAnyWetColumn);
	}
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::BuildUniform(const FVoxelData& Value, int32 InChunkSize, bool bWithWetColumns)
{
	if (!SupportsChunkSize(InChunkSize))
	{
		return nullptr;
	}
	const TSharedRef<FVoxelChunkFaceSummary> Out = MakeShared<FVoxelChunkFaceSummary>();
	Out->ChunkSize = InChunkSize;
	Out->WordsPerFace = InChunkSize * InChunkSize / 64;
	bool bDry, bWater;
	VoxelChunkFaceSummaryPrivate::Classify(Value, bDry, bWater);
	for (int32 Face = 0; Face < NumFaces; ++Face)
	{
		Out->Kinds[Face * 2 + EMask::Dry] = bDry ? EMaskKind::All : EMaskKind::None;
		Out->Kinds[Face * 2 + EMask::Water] = bWater ? EMaskKind::All : EMaskKind::None;
		Out->Offsets[Face * 2 + EMask::Dry] = INDEX_NONE;
		Out->Offsets[Face * 2 + EMask::Water] = INDEX_NONE;
	}
	if (bWithWetColumns)
	{
		// Every column or none, by the one value's test.
		const bool bWet = IsWetColumnVoxel(Value);
		Out->WetColumns.Init(bWet ? ~0ull : 0ull, InChunkSize * InChunkSize / 64);
		Out->bAnyWetColumn = bWet;
	}
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::WithWaterAdded(const TArray<int32>& FlaggedIndices) const
{
	return MakeWithWaterAdded(FlaggedIndices);
}

bool FVoxelChunkFaceSummary::SameBits(const FVoxelChunkFaceSummary& Other) const
{
	if (ChunkSize != Other.ChunkSize || WordsPerFace != Other.WordsPerFace)
	{
		return false;
	}
	for (int32 Face = 0; Face < NumFaces; ++Face)
	{
		for (int32 Mask = 0; Mask < 2; ++Mask)
		{
			for (int32 W = 0; W < WordsPerFace; ++W)
			{
				if (GetWord(Face, static_cast<EMask>(Mask), W) != Other.GetWord(Face, static_cast<EMask>(Mask), W))
				{
					return false;
				}
			}
		}
	}
	return true;
}
