// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelChunkValleySegments.h"
#include "VoxelNoiseTypes.h"
#include "SphericalPlanetWorldMode.h"
#include "VoxelValleyNetwork.h"

void VoxelValleyCarve::AppendRows(const FVoxelValleySegment& Segment, const FVector& Origin, TArray<FVector4f>& Out)
{
	const FVector A = Segment.A - Origin, B = Segment.B - Origin;
	Out.Add(FVector4f(static_cast<float>(A.X), static_cast<float>(A.Y), static_cast<float>(A.Z), static_cast<float>(Segment.FloorA)));
	Out.Add(FVector4f(static_cast<float>(B.X), static_cast<float>(B.Y), static_cast<float>(B.Z), static_cast<float>(Segment.FloorB)));
	Out.Add(FVector4f(Segment.FloorHalfWidth, Segment.ValleyHalfWidth, Segment.TaperA, Segment.TaperB));
}

void FVoxelChunkValleySegments::Build(const FVoxelNoiseGenerationRequest& Request, FVoxelChunkValleySegments& Out)
{
	Out.Data.Reset();
	Out.RavineData.Reset();
	Out.SeaLevel = -MAX_flt;
	Out.Bounds = FBox3f(ForceInit);
	if (!Request.Valleys.IsValid() || Request.Valleys->IsRadial() != (Request.WorldMode == EWorldMode::SphericalPlanet))
	{
		return;
	}
	const double ChunkWorldSize = static_cast<double>(Request.ChunkSize) * Request.VoxelSize;
	if (Request.WorldMode == EWorldMode::SphericalPlanet)
	{
		// The chunk's cap from the planet centre, as a chord radius around the anchor's datum point (as the conditioning
		// lines' list takes it, FVoxelChunkLineSegments::Build): every voxel's direction lies within asin(half diagonal /
		// |anchor|) of the anchor's. A chunk that holds the centre takes all.
		const double PlanetRadius = Request.SphericalPlanetParams.PlanetRadius;
		const FVector AnchorRelative = Request.GetPlanetAnchorRelative();
		const double AnchorDist = AnchorRelative.Size();
		const FVector AnchorDir = FSphericalPlanetWorldMode::GetDirectionFromCenter(AnchorRelative, FVector::ZeroVector);
		const double HalfDiagonal = 0.5 * ChunkWorldSize * UE_DOUBLE_SQRT_3;
		const double CapChord = AnchorDist <= HalfDiagonal
			? -1.0
			: 2.0 * PlanetRadius * FMath::Sin(0.5 * FMath::Asin(HalfDiagonal / AnchorDist));
		BuildOnSphere(*Request.Valleys, AnchorDir, PlanetRadius, CapChord, Out);
		return;
	}
	const FVoxelValleyGround& Ground = Request.Valleys->GetGround();
	Out.SeaLevel = Ground.bSea ? static_cast<float>(Ground.SeaLevel) : -MAX_flt;
	const FVector ChunkOrigin = Request.GetChunkWorldPosition();
	const FVector Origin(ChunkOrigin.X, ChunkOrigin.Y, 0.0);
	TArray<FVoxelValleySegment> Segments;
	FBox2D Box(FVector2D(Origin), FVector2D(Origin) + FVector2D(ChunkWorldSize));
	if (Request.bSlopeCorrectedDensity)
	{
		// The steep-face density reads the height one voxel outside the chunk (FVoxelColumnHeights' margin columns), so
		// the list takes the segments whose valley reaches those columns too. Only with the flag: a world without it keeps
		// the list it had.
		Box = Box.ExpandBy(Request.VoxelSize);
	}
	Request.Valleys->GatherSegments(Box, Segments);
	Out.Data.Reserve(Segments.Num() * VoxelValleyCarve::SegmentStride);
	for (const FVoxelValleySegment& Segment : Segments)
	{
		VoxelValleyCarve::AppendRows(Segment, Origin, Out.Data);
	}
	// The ravine pieces over the same box (D237; none when the world has no ravines), in the same layout and frame
	TArray<FVoxelValleySegment> Pieces;
	Request.Valleys->GatherRavineSegments(Box, Pieces);
	if (Pieces.Num() == 0)
	{
		return;
	}
	Out.RavineData.Reserve(Pieces.Num() * VoxelValleyCarve::SegmentStride);
	for (const FVoxelValleySegment& Piece : Pieces)
	{
		VoxelValleyCarve::AppendRows(Piece, Origin, Out.RavineData);
	}
	// Both lists' bounds in the chunk's frame (MayReach)
	for (const TArray<FVoxelValleySegment>* List : { &Segments, &Pieces })
	{
		for (const FVoxelValleySegment& Segment : *List)
		{
			const FVector3f A(Segment.A - Origin), B(Segment.B - Origin);
			const FVector3f Extent(Segment.ValleyHalfWidth);
			Out.Bounds += A.ComponentMin(B) - Extent;
			Out.Bounds += A.ComponentMax(B) + Extent;
		}
	}
}

void FVoxelChunkValleySegments::BuildOnSphere(const FVoxelValleyNetwork& Network, const FVector& AnchorDirection, double PlanetRadius, double CapChord,
	FVoxelChunkValleySegments& Out)
{
	Out.Data.Reset();
	Out.RavineData.Reset();
	Out.Bounds = FBox3f(ForceInit);
	const FVoxelValleyGround& Ground = Network.GetGround();
	Out.SeaLevel = Ground.bSea ? static_cast<float>(Ground.SeaLevel) : -MAX_flt;
	// The anchor's datum point on the network's sphere (the datum radius is the planet's)
	const FVector AnchorPoint = AnchorDirection * PlanetRadius;
	TArray<FVoxelValleySegment> Segments;
	Network.GatherSegmentsNear(AnchorPoint, CapChord, Segments);
	Out.Data.Reserve(Segments.Num() * VoxelValleyCarve::SegmentStride);
	for (const FVoxelValleySegment& Segment : Segments)
	{
		VoxelValleyCarve::AppendRows(Segment, AnchorPoint, Out.Data);
		// The datum points less the anchor's, in double, then narrowed: the shader measures short chords (WM-BP6)
		const FVector3f A(Segment.A - AnchorPoint), B(Segment.B - AnchorPoint);
		const FVector3f Extent(Segment.ValleyHalfWidth);
		Out.Bounds += A.ComponentMin(B) - Extent;
		Out.Bounds += A.ComponentMax(B) + Extent;
	}
}

float FVoxelChunkValleySegments::Apply(const FVector3f& P, float Natural) const
{
	if (Natural < SeaLevel)
	{
		return Natural;
	}
	float Cut = 0.0f, Fill = 0.0f;
	for (int32 Segment = 0; Segment < Num(); ++Segment)
	{
		float Weight = 0.0f, Floor = 0.0f;
		const FVector4f* Rows = &Data[Segment * VoxelValleyCarve::SegmentStride];
		VoxelValleyCarve::SegmentAt(P, Rows[0], Rows[1], Rows[2], Weight, Floor);
		if (Weight > 0.0f)
		{
			VoxelValleyCarve::Fold(Weight, Floor, Natural, Cut, Fill);
		}
	}
	const float Carved = VoxelValleyCarve::Finish(Natural, Cut, Fill);
	if (RavineData.Num() == 0)
	{
		return Carved;
	}
	// The ravines (D237): their cut folded into the valleys' height, only ever a lowering
	float RavineCut = 0.0f;
	for (int32 Segment = 0; Segment < NumRavines(); ++Segment)
	{
		float Weight = 0.0f, Floor = 0.0f;
		const FVector4f* Rows = &RavineData[Segment * VoxelValleyCarve::SegmentStride];
		VoxelValleyCarve::SegmentAt(P, Rows[0], Rows[1], Rows[2], Weight, Floor);
		if (Weight > 0.0f)
		{
			VoxelValleyCarve::FoldRavine(Weight, Floor, Carved, RavineCut);
		}
	}
	return Carved + RavineCut;
}

namespace VoxelChunkValleySegmentsPrivate
{
	/**
	 * Each column's (weight, floor) entries of one list of rows: per column the index of its first entry; both arrays
	 * reset, and First left empty when no column has an entry.
	 */
	void EvaluateRows(const TArray<FVector4f>& Data, int32 ChunkSize, float VoxelSize, TArray<int32>& First, TArray<FVector2f>& Entries)
	{
		First.Reset();
		Entries.Reset();
		const int32 Count = Data.Num() / VoxelValleyCarve::SegmentStride;
		if (Count == 0)
		{
			return;
		}
		First.SetNumUninitialized(ChunkSize * ChunkSize + 1);
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const int32 Column = X + Y * ChunkSize;
				First[Column] = Entries.Num();
				// The column's offset from the origin corner, as the shader forms it (float3(VoxelCoord) x VoxelSize)
				const FVector3f P(static_cast<float>(X) * VoxelSize, static_cast<float>(Y) * VoxelSize, 0.0f);
				for (int32 Segment = 0; Segment < Count; ++Segment)
				{
					float Weight = 0.0f, Floor = 0.0f;
					const FVector4f* Rows = &Data[Segment * VoxelValleyCarve::SegmentStride];
					VoxelValleyCarve::SegmentAt(P, Rows[0], Rows[1], Rows[2], Weight, Floor);
					if (Weight > 0.0f)
					{
						Entries.Add(FVector2f(Weight, Floor));
					}
				}
			}
		}
		First[ChunkSize * ChunkSize] = Entries.Num();
		if (Entries.Num() == 0)
		{
			First.Reset();
		}
	}
}

void FVoxelChunkValleySegments::EvaluateColumns(int32 ChunkSize, float VoxelSize, FVoxelChunkValleyColumns& Out) const
{
	Out.SeaLevel = SeaLevel;
	VoxelChunkValleySegmentsPrivate::EvaluateRows(Data, ChunkSize, VoxelSize, Out.First, Out.Entries);
	VoxelChunkValleySegmentsPrivate::EvaluateRows(RavineData, ChunkSize, VoxelSize, Out.RavineFirst, Out.RavineEntries);
}
