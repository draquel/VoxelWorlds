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

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::Build(const TArray<FVoxelData>& Voxels, int32 InChunkSize)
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
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::BuildUniform(const FVoxelData& Value, int32 InChunkSize)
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
	return Out;
}

TSharedPtr<const FVoxelChunkFaceSummary> FVoxelChunkFaceSummary::WithWaterAdded(const TArray<int32>& FlaggedIndices) const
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
