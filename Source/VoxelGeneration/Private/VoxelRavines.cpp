// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelValleyNetwork.h"
#include "VoxelChunkValleySegments.h"

// The ravines: the valley network's second layer (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5; D226, D237).
// A ravine is a pure function of its seed node, the settings and the natural ground: it reads the valley layer only
// through GetNode (its path's nodes) and GatherSegments (the valleys' carve under its samples), never a reach and never
// another ravine tile, so the same ravine comes out from any tile size, thread or order of asking.

// A ravine piece's predecessor (RavinePreviousX and Y) sits in the tail a segment's alignment leaves: a valley segment
// is no larger for it
static_assert(sizeof(FVoxelValleySegment) == 104, "FVoxelValleySegment grew: a ravine piece's predecessor must not cost the valleys' segments memory");

namespace VoxelValleyNetworkPrivate
{
	/** The network's hash of a cell and a seed (VoxelValleyNetwork.cpp): where a node lies, and here a ravine's values */
	uint32 HashCell(int32 X, int32 Y, int32 Seed);
}

namespace VoxelRavinesPrivate
{
	/** The salts of a seed node's hashes: whether it seeds a ravine, its depth, its floor half width, its run: the hashes the ravine spike's seeds and sizes were drawn by, on which D237's defaults were chosen */
	constexpr uint32 SeedSalt = 0x52415649u;
	constexpr uint32 DepthSalt = 0x44455054u;
	constexpr uint32 WidthSalt = 0x57494454u;
	constexpr uint32 RunSalt = 0x52554E30u;

	/** The salt of the line's wander: its noise's lattice values */
	constexpr uint32 WanderSalt = 0x57414E44u;

	/** How many straight steps each piece of the centre line is measured in, to place the samples along it by arc length */
	constexpr int32 MeasureSteps = 64;

	/** @return A cell's hash with a salt, as a fraction in [0, 1) */
	double Fraction(const FIntPoint& Cell, int32 Seed, uint32 Salt)
	{
		return (VoxelValleyNetworkPrivate::HashCell(Cell.X, Cell.Y, Seed ^ static_cast<int32>(Salt)) & 0xffffff) / 16777216.0;
	}

	/**
	 * Leaves out each sample that lies within a least chord in XY of the last one kept, the first (the seed's) and the
	 * last (the last node's) always kept: a kept sample that close to the last is left out instead, while one is left
	 * that is not the first. Each kept sample keeps its own arc.
	 * @param LeastChord The least chord between two kept samples (L / 192)
	 * @param InOutPoints The samples
	 * @param InOutArcs Their arc lengths
	 * @param InOutDrops Incremented by the samples left out
	 */
	void ThinSamples(double LeastChord, TArray<FVector>& InOutPoints, TArray<double>& InOutArcs, int32& InOutDrops)
	{
		auto Chord = [](const FVector& A, const FVector& B) { return FVector2D::Distance(FVector2D(A.X, A.Y), FVector2D(B.X, B.Y)); };
		TArray<FVector> Points;
		TArray<double> Arcs;
		Points.Reserve(InOutPoints.Num());
		Arcs.Reserve(InOutPoints.Num());
		const int32 Last = InOutPoints.Num() - 1;
		for (int32 K = 0; K <= Last; ++K)
		{
			if (K > 0 && K < Last && Chord(InOutPoints[K], Points.Last()) < LeastChord)
			{
				++InOutDrops;
				continue;
			}
			if (K == Last)
			{
				while (Points.Num() > 1 && Chord(InOutPoints[K], Points.Last()) < LeastChord)
				{
					Points.Pop();
					Arcs.Pop();
					++InOutDrops;
				}
			}
			Points.Add(InOutPoints[K]);
			Arcs.Add(InOutArcs[K]);
		}
		InOutPoints = MoveTemp(Points);
		InOutArcs = MoveTemp(Arcs);
	}

	/** One piece of a ravine's centre line: straight from A to B, or a quadratic Bezier from A to B with C its control point */
	struct FLinePiece
	{
		FVector A = FVector::ZeroVector;
		FVector C = FVector::ZeroVector;
		FVector B = FVector::ZeroVector;
		bool bCurve = false;

		/** @return The point at a parameter in [0, 1]: A at 0 and B at 1 exactly */
		FVector At(double T) const
		{
			return bCurve ? (1.0 - T) * (1.0 - T) * A + 2.0 * T * (1.0 - T) * C + T * T * B : (1.0 - T) * A + T * B;
		}

		/** @return The derivative at a parameter: the line's direction there */
		FVector Tangent(double T) const
		{
			return bCurve ? 2.0 * (1.0 - T) * (C - A) + 2.0 * T * (B - C) : B - A;
		}
	};

	/** A straight step of a piece, as the line is measured: the piece, its parameters and its arc lengths at both ends */
	struct FMeasure
	{
		int32 Piece = 0;
		double T0 = 0.0;
		double T1 = 0.0;
		double Arc0 = 0.0;
		double Arc1 = 0.0;
	};

	/**
	 * The wander's 1D value noise at an arc length: values at the lattice of the period from a hash of the lattice index
	 * and the seed's cell, a smoothstep between.
	 * @return A value in [-1, 1]
	 */
	double WanderNoise(double S, double Period, const FIntPoint& Cell, int32 Seed)
	{
		using VoxelValleyNetworkPrivate::HashCell;
		const int32 Salted = Seed ^ static_cast<int32>(WanderSalt);
		const int32 Key = static_cast<int32>(HashCell(Cell.X, Cell.Y, Salted));
		auto Value = [Key, Salted](int32 Index)
		{
			return (HashCell(Index, Key, Salted) & 0xffffff) / 16777216.0 * 2.0 - 1.0;
		};
		const double X = S / Period;
		const double Floor = FMath::FloorToDouble(X);
		const double F = X - Floor;
		const int32 Index = static_cast<int32>(Floor);
		const double U = F * F * (3.0 - 2.0 * F);
		const double V0 = Value(Index);
		return V0 + (Value(Index + 1) - V0) * U;
	}
}

/** A seed's ravine as the rule builds it (BuildRavinePath): what its tile keeps of it and what the tests read */
struct FVoxelValleyNetwork::FRavinePath
{
	/** Why the ravine is not kept, if it is not */
	enum class EDrop : uint8 { None, Sink, Short, Shallow };
	EDrop Drop = EDrop::None;

	/** Its values from its seed's hashes: the depth it asks for, its floor's half width, its run (uu) */
	double Depth = 0.0;
	float FloorHalfWidth = 0.0f;
	double Run = 0.0;

	/** Its samples up to where they stop: the point (moved by the wander), its arc length along the line through the nodes, the valley-carved ground and the floor there */
	TArray<FVector> Points;
	TArray<double> Arc;
	TArray<double> Ground;
	TArray<double> Floor;

	/** The end's sample (-1 when there is none), its kind, and the greatest cut up to it */
	int32 End = -1;
	EVoxelRavineEnd Kind = EVoxelRavineEnd::Daylight;
	double GreatestCut = 0.0;

	/** How many samples the wander brought within L / 192 of the last kept one, left out */
	int32 ChordDrops = 0;
};

bool FVoxelValleyNetwork::BuildRavinePath(const FIntPoint& SeedCell, FRavinePath& Out) const
{
	using namespace VoxelRavinesPrivate;
	Out = FRavinePath();
	if (!HasRavines())
	{
		return false;
	}

	// ---- Eligible, and seeded: land, with a link, not a valley, its link not a breach step; its hash under the density ----
	const FVoxelValleyNode Seed = GetNode(SeedCell);
	if (Seed.bSea || !Seed.bHasLink || Seed.bValley || Seed.bBreach)
	{
		return false;
	}
	if (Fraction(SeedCell, Ground.Seed, SeedSalt) >= Settings.RavineDensity)
	{
		return false;
	}
	const double L = Lattice.GetCellSize();
	Out.Depth = FMath::Lerp(static_cast<double>(Settings.RavineDepthMin), static_cast<double>(Settings.RavineDepthMax), Fraction(SeedCell, Ground.Seed, DepthSalt));
	Out.FloorHalfWidth = static_cast<float>(FMath::Lerp(static_cast<double>(Settings.RavineFloorHalfWidthMin), static_cast<double>(Settings.RavineFloorHalfWidthMax), Fraction(SeedCell, Ground.Seed, WidthSalt)));
	Out.Run = L * FMath::Lerp(static_cast<double>(Settings.RavineRunMin), static_cast<double>(Settings.RavineRunMax), Fraction(SeedCell, Ground.Seed, RunSalt));

	// ---- The path's nodes: down the links from the seed, at most RavineMaxLinks of them, to the first sea or valley node ----
	// A node reached that has no link (a sink the valleys left) or whose link is a breach step drops the ravine: the
	// ground there is a hollow whose way out climbs (the spike's ruling R2). That holds for the node the links run out at too.
	TArray<FVector> Nodes;
	Nodes.Add(Seed.Position);
	bool bValleyNode = false;
	FVoxelValleyNode Node = Seed;
	for (int32 Link = 0; Link < Settings.RavineMaxLinks; ++Link)
	{
		const FVoxelValleyNode Next = GetNode(Node.Down);
		Nodes.Add(Next.Position);
		if (Next.bSea)
		{
			break;
		}
		if (Next.bValley)
		{
			bValleyNode = true;
			break;
		}
		if (!Next.bHasLink || Next.bBreach)
		{
			Out.Drop = FRavinePath::EDrop::Sink;
			return true;
		}
		Node = Next;
	}

	// ---- The centre line: straight from the seed to its link's middle, a quadratic Bezier about each node between
	// (from the middle of the link in, the node its control point, to the middle of the link out), straight from the
	// last link's middle to the last node ----
	const int32 Links = Nodes.Num() - 1;
	auto Middle = [&Nodes](int32 Link) { return 0.5 * (Nodes[Link - 1] + Nodes[Link]); };
	TArray<FLinePiece> Pieces;
	Pieces.Add({ Nodes[0], FVector::ZeroVector, Middle(1), false });
	for (int32 Index = 1; Index < Links; ++Index)
	{
		Pieces.Add({ Middle(Index), Nodes[Index], Middle(Index + 1), true });
	}
	Pieces.Add({ Middle(Links), FVector::ZeroVector, Nodes[Links], false });

	// Measured in short straight steps, so the samples can be placed by arc length
	TArray<FMeasure> Measures;
	Measures.Reserve(Pieces.Num() * MeasureSteps);
	double Length = 0.0;
	for (int32 Index = 0; Index < Pieces.Num(); ++Index)
	{
		FVector Before = Pieces[Index].At(0.0);
		for (int32 Q = 1; Q <= MeasureSteps; ++Q)
		{
			const double T = static_cast<double>(Q) / MeasureSteps;
			const FVector Next = Pieces[Index].At(T);
			const double Arc = Length + FVector::Distance(Before, Next);
			Measures.Add({ Index, static_cast<double>(Q - 1) / MeasureSteps, T, Length, Arc });
			Length = Arc;
			Before = Next;
		}
	}

	// ---- The samples: every L / 24 of arc and the last node, each moved sideways by the wander, which fades in from the
	// seed and out to the last node over a period, so the line starts at the seed and ends at the last node. A regular
	// sample within a quarter step (L / 96 of arc) of the last node is left out, the last node's kept: a piece of
	// near-zero length divides by its length squared in SegmentAt, which the CPU and the shader would round apart ----
	const double Step = L / 24.0;
	const double Wander = Settings.RavineWander;
	const double Period = Settings.RavineWanderLength;
	int32 At = 0;
	for (int32 K = 0;; ++K)
	{
		const double Regular = K * Step;
		const bool bLast = K > 0 && Length - Regular < 0.25 * Step;
		const double S = bLast ? Length : Regular;
		while (At + 1 < Measures.Num() && Measures[At].Arc1 < S)
		{
			++At;
		}
		const FMeasure& Measure = Measures[At];
		const double F = Measure.Arc1 > Measure.Arc0 ? FMath::Clamp((S - Measure.Arc0) / (Measure.Arc1 - Measure.Arc0), 0.0, 1.0) : 1.0;
		const double T = FMath::Lerp(Measure.T0, Measure.T1, F);
		const FLinePiece& Piece = Pieces[Measure.Piece];
		const FVector Tangent = Piece.Tangent(T);
		const FVector2D Side = FVector2D(-Tangent.Y, Tangent.X).GetSafeNormal();
		const double Amount = Wander * FMath::SmoothStep(0.0, Period, S) * FMath::SmoothStep(0.0, Period, Length - S) * WanderNoise(S, Period, SeedCell, Ground.Seed);
		Out.Points.Add(Piece.At(T) + FVector(Side.X, Side.Y, 0.0) * Amount);
		Out.Arc.Add(S);
		if (bLast)
		{
			break;
		}
	}

	// ---- No two samples closer than L / 192 in XY: where the wander folds the line about a tight corner, a sample that
	// lies that close to the last one kept is left out (a piece of near-zero length divides by its length squared in
	// SegmentAt, which the CPU and the shader round apart). The seed's sample and the last node's are always kept: a kept
	// sample that close to the last node is left out instead. A kept sample keeps its own arc ----
	ThinSamples(L / 192.0, Out.Points, Out.Arc, Out.ChordDrops);

	// ---- The ground at each sample, and the stop: the first sample on a valley's floor (weight 0.5 or more) is the last ----
	TArray<float> Weight;
	SampleRavineGround(Out.Points, Seed.Position, Out.Ground, Weight);
	int32 Count = Out.Points.Num();
	bool bStoppedAtValley = bValleyNode;
	for (int32 K = 0; K < Count; ++K)
	{
		if (Weight[K] >= 0.5f)
		{
			Count = K + 1;
			bStoppedAtValley = true;
			break;
		}
	}
	Out.Points.SetNum(Count);
	Out.Arc.SetNum(Count);
	Out.Ground.SetNum(Count);

	// ---- The floor: the ground less the depth (eased in over half a cell) up to the run, the least so far, held at no
	// less than the path's lowest ground and, with a sea, the sea's level plus MinFloorHeight. It never rises ----
	const bool bHold = Ground.bSea;
	const double Hold = bHold ? Ground.SeaLevel + static_cast<double>(Settings.MinFloorHeight) : -MAX_dbl;
	int32 LowIndex = 0;
	for (int32 K = 1; K < Count; ++K)
	{
		LowIndex = Out.Ground[K] < Out.Ground[LowIndex] ? K : LowIndex;
	}
	const double Low = Out.Ground[LowIndex];
	TArray<double> Least;
	Least.SetNumUninitialized(Count);
	Out.Floor.SetNumUninitialized(Count);
	double M = 0.0;
	for (int32 K = 0; K < Count; ++K)
	{
		if (K == 0 || Out.Arc[K] <= Out.Run)
		{
			const double D = Out.Ground[K] - Out.Depth * FMath::SmoothStep(0.0, 0.5 * L, Out.Arc[K]);
			M = K == 0 ? D : FMath::Min(M, D);
		}
		Least[K] = M;
		Out.Floor[K] = FMath::Max3(M, Low, Hold);
	}

	// ---- The end: the first sample after the seed from which no sample, down to the first sample of the lowest ground,
	// stands over its floor (the lowest's sample itself qualifies: its floor is at least its ground) ----
	int32 End = -1;
	if (LowIndex == 0)
	{
		End = Count > 1 ? 1 : -1;
	}
	else
	{
		End = LowIndex;
		while (End > 1 && Out.Ground[End - 1] <= Out.Floor[End - 1])
		{
			--End;
		}
	}
	Out.End = End;
	if (End < 1 || Out.Arc[End] < 0.5 * L)
	{
		Out.Drop = FRavinePath::EDrop::Short;
		return true;
	}
	for (int32 K = 0; K <= End; ++K)
	{
		Out.GreatestCut = FMath::Max(Out.GreatestCut, Out.Ground[K] - Out.Floor[K]);
	}
	if (Out.GreatestCut < Settings.RavineMinCut)
	{
		Out.Drop = FRavinePath::EDrop::Shallow;
		return true;
	}
	// A shore end where the sea's hold was the greatest of the floor's three terms there; a valley end where the samples
	// stopped on a valley's floor or at a valley node and the end is the last sample; else the ground came down to it
	if (bHold && Hold >= Least[End] && Hold >= Low)
	{
		Out.Kind = EVoxelRavineEnd::Shore;
	}
	else if (bStoppedAtValley && End == Count - 1)
	{
		Out.Kind = EVoxelRavineEnd::Valley;
	}
	else
	{
		Out.Kind = EVoxelRavineEnd::Daylight;
	}
	return true;
}

void FVoxelValleyNetwork::SampleRavineGround(const TArray<FVector>& Points, const FVector& Origin, TArray<double>& OutGround, TArray<float>& OutWeight) const
{
	// The valley segments about the whole path, gathered once, as rows in the seed's frame; each sample folded in float,
	// as the point query folds the valleys' (ApplyValleysToHeight), the sea rule its own
	FBox2D Box(ForceInit);
	for (const FVector& Point : Points)
	{
		Box += FVector2D(Point.X, Point.Y);
	}
	TArray<FVoxelValleySegment> Segments;
	GatherSegments(Box, Segments);
	TArray<FVector4f> Rows;
	Rows.Reserve(Segments.Num() * VoxelValleyCarve::SegmentStride);
	for (const FVoxelValleySegment& Segment : Segments)
	{
		VoxelValleyCarve::AppendRows(Segment, Origin, Rows);
	}
	OutGround.SetNumUninitialized(Points.Num());
	OutWeight.SetNumUninitialized(Points.Num());
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		const FVector& Point = Points[Index];
		const double Natural = Ground.Height(Point.X, Point.Y);
		const FVector3f Local(Point - Origin);
		const float N = static_cast<float>(Natural);
		float Cut = 0.0f, Fill = 0.0f, Best = 0.0f;
		for (int32 Row = 0; Row < Rows.Num(); Row += VoxelValleyCarve::SegmentStride)
		{
			float Weight = 0.0f, Floor = 0.0f;
			VoxelValleyCarve::SegmentAt(Local, Rows[Row], Rows[Row + 1], Rows[Row + 2], Weight, Floor);
			Best = FMath::Max(Best, Weight);
			if (Weight > 0.0f)
			{
				VoxelValleyCarve::Fold(Weight, Floor, N, Cut, Fill);
			}
		}
		OutWeight[Index] = Best;
		const bool bUntouched = (Ground.bSea && Natural < Ground.SeaLevel) || (Cut == 0.0f && Fill == 0.0f);
		OutGround[Index] = bUntouched ? Natural : static_cast<double>(VoxelValleyCarve::Finish(N, Cut, Fill));
	}
}

TSharedRef<FVoxelRavineTile> FVoxelValleyNetwork::BuildRavineTile(const FIntPoint& TileCoord) const
{
	TSharedRef<FVoxelRavineTile> Tile = MakeShared<FVoxelRavineTile>();
	Tile->Tile = TileCoord;
	FIntPoint FirstCell, Size;
	if (!HasRavines() || !Ground.IsValid() || !Lattice.GetTileCells(TileCoord, FirstCell, Size))
	{
		return Tile;
	}
	FRavinePath Path;
	for (int32 J = 0; J < Size.Y; ++J)
	{
		for (int32 I = 0; I < Size.X; ++I)
		{
			const FIntPoint Cell = FirstCell + FIntPoint(I, J);
			if (!BuildRavinePath(Cell, Path))
			{
				continue;
			}
			++Tile->Seeds;
			if (Path.Drop == FRavinePath::EDrop::Sink)
			{
				++Tile->DroppedSink;
				continue;
			}
			if (Path.Drop == FRavinePath::EDrop::Short)
			{
				++Tile->DroppedShort;
				continue;
			}
			if (Path.Drop == FRavinePath::EDrop::Shallow)
			{
				++Tile->DroppedShallow;
				continue;
			}

			// ---- The pieces: one a pair of samples up to the end, the ravine's one floor half width and outer half
			// width, tapering in from 0 at the seed over twice the outer half width (no ledge at the head) ----
			FVoxelRavine& Ravine = Tile->Ravines.AddDefaulted_GetRef();
			Ravine.Seed = Cell;
			Ravine.Depth = static_cast<float>(Path.Depth);
			Ravine.FloorHalfWidth = Path.FloorHalfWidth;
			Ravine.OuterHalfWidth = Path.FloorHalfWidth + Settings.RavineWallWidth;
			Ravine.Length = Path.Arc[Path.End];
			Ravine.GreatestCut = Path.GreatestCut;
			Ravine.End = Path.Kind;
			Ravine.FirstSegment = Tile->Segments.Num();
			Ravine.NumSegments = Path.End;
			const double Outer = Ravine.OuterHalfWidth;
			for (int32 K = 0; K < Path.End; ++K)
			{
				FVoxelValleySegment Piece;
				Piece.A = Path.Points[K];
				Piece.B = Path.Points[K + 1];
				Piece.FloorA = Path.Floor[K];
				Piece.FloorB = Path.Floor[K + 1];
				Piece.FloorHalfWidth = Ravine.FloorHalfWidth;
				Piece.ValleyHalfWidth = Ravine.OuterHalfWidth;
				Piece.RiverHalfWidth = 0.0f;
				Piece.TaperA = static_cast<float>(FMath::SmoothStep(0.0, 2.0 * Outer, Path.Arc[K]));
				Piece.TaperB = static_cast<float>(FMath::SmoothStep(0.0, 2.0 * Outer, Path.Arc[K + 1]));
				Piece.LinkA = static_cast<float>(Path.Arc[K] / Ravine.Length);
				Piece.LinkB = static_cast<float>(Path.Arc[K + 1] / Ravine.Length);
				Piece.Link = Cell;
				// Its predecessor's direction: its cap before its start counts only past that piece's end
				VoxelValleyCarve::SetRavinePrevious(Piece, K > 0 ? &Tile->Segments.Last() : nullptr);
				Tile->Segments.Add(Piece);
				Ravine.Bounds += Piece.A - FVector(Outer);
				Ravine.Bounds += Piece.A + FVector(Outer);
				Ravine.Bounds += Piece.B - FVector(Outer);
				Ravine.Bounds += Piece.B + FVector(Outer);
			}
			Tile->Bounds += Ravine.Bounds;
		}
	}
	return Tile;
}

TSharedRef<const FVoxelRavineTile> FVoxelValleyNetwork::GetRavineTile(const FIntPoint& TileCoord) const
{
	if (!HasRavines())
	{
		TSharedRef<FVoxelRavineTile> Empty = MakeShared<FVoxelRavineTile>();
		Empty->Tile = TileCoord;
		return Empty;
	}
	{
		FReadScopeLock ReadLock(RavineLock);
		if (const TSharedRef<const FVoxelRavineTile>* Found = RavineTiles.Find(TileCoord))
		{
			return *Found;
		}
	}
	// Built outside the lock: a tile asked for twice at once is built twice, the same both times, and the first kept
	const TSharedRef<const FVoxelRavineTile> Built = BuildRavineTile(TileCoord);
	FWriteScopeLock WriteLock(RavineLock);
	return RavineTiles.FindOrAdd(TileCoord, Built);
}

int32 FVoxelValleyNetwork::GetRavineReachCells() const
{
	// A ravine's line lies among the cells of its path's nodes, at most RavineMaxLinks from its seed's; the wander and the
	// outer half width are each at most a quarter of a cell (Sanitize), so half a cell more
	return Settings.RavineMaxLinks + 1;
}

void FVoxelValleyNetwork::GatherRavineSegments(const FBox2D& Bounds, TArray<FVoxelValleySegment>& Out) const
{
	if (!HasRavines() || !Bounds.bIsValid)
	{
		return;
	}
	const double Reach = GetRavineReachCells() * Lattice.GetCellSize();
	const FIntPoint Low = TileOf(CellOf(Bounds.Min - FVector2D(Reach)));
	const FIntPoint High = TileOf(CellOf(Bounds.Max + FVector2D(Reach)));
	for (int32 TY = Low.Y; TY <= High.Y; ++TY)
	{
		for (int32 TX = Low.X; TX <= High.X; ++TX)
		{
			const TSharedRef<const FVoxelRavineTile> Tile = GetRavineTile(FIntPoint(TX, TY));
			if (!Tile->Bounds.IsValid || !FBox2D(FVector2D(Tile->Bounds.Min), FVector2D(Tile->Bounds.Max)).Intersect(Bounds))
			{
				continue;
			}
			for (const FVoxelRavine& Ravine : Tile->Ravines)
			{
				if (!FBox2D(FVector2D(Ravine.Bounds.Min), FVector2D(Ravine.Bounds.Max)).Intersect(Bounds))
				{
					continue;
				}
				for (int32 K = 0; K < Ravine.NumSegments; ++K)
				{
					const FVoxelValleySegment& Piece = Tile->Segments[Ravine.FirstSegment + K];
					FBox2D Box(ForceInit);
					Box += FVector2D(Piece.A);
					Box += FVector2D(Piece.B);
					if (Box.ExpandBy(Piece.ValleyHalfWidth).Intersect(Bounds))
					{
						Out.Add(Piece);
					}
				}
			}
		}
	}
}

namespace VoxelRavinesPrivate
{
	/**
	 * Calls a function on every ravine of the ravine tiles within the ravine reach of a box, with the tile that holds it.
	 * A ravine lies in exactly one tile (its seed's), so none is visited twice.
	 * @param Network The network
	 * @param Bounds The box (world X, Y)
	 * @param Visit Called with the tile and a ravine of it
	 */
	static void ForEachRavineNear(const FVoxelValleyNetwork& Network, const FBox2D& Bounds,
		TFunctionRef<void(const FVoxelRavineTile&, const FVoxelRavine&)> Visit)
	{
		const double Reach = Network.GetRavineReachCells() * Network.GetLattice().GetCellSize();
		const FIntPoint Low = Network.TileOf(Network.CellOf(Bounds.Min - FVector2D(Reach)));
		const FIntPoint High = Network.TileOf(Network.CellOf(Bounds.Max + FVector2D(Reach)));
		for (int32 TY = Low.Y; TY <= High.Y; ++TY)
		{
			for (int32 TX = Low.X; TX <= High.X; ++TX)
			{
				const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(FIntPoint(TX, TY));
				// A tile none of whose ravines reaches the box (or that has none) is passed over whole, as GatherRavineSegments does
				if (!Tile->Bounds.IsValid || !FBox2D(FVector2D(Tile->Bounds.Min), FVector2D(Tile->Bounds.Max)).Intersect(Bounds))
				{
					continue;
				}
				for (const FVoxelRavine& Ravine : Tile->Ravines)
				{
					if (FBox2D(FVector2D(Ravine.Bounds.Min), FVector2D(Ravine.Bounds.Max)).Intersect(Bounds))
					{
						Visit(*Tile, Ravine);
					}
				}
			}
		}
	}

	/** @return Whether a seed's cell comes before another's: Y, then X */
	static bool SeedBefore(const FIntPoint& A, const FIntPoint& B)
	{
		return A.Y != B.Y ? A.Y < B.Y : A.X < B.X;
	}
}

bool FVoxelValleyNetwork::FindRavineAt(const FVector& Point, FVoxelRavineAt& OutAt) const
{
	if (!HasRavines())
	{
		return false;
	}
	using namespace VoxelRavinesPrivate;
	const FVector2D At(Point.X, Point.Y);
	bool bFound = false;
	ForEachRavineNear(*this, FBox2D(At, At), [&](const FVoxelRavineTile& Tile, const FVoxelRavine& Ravine)
	{
		// The nearest place on the ravine's line: the nearest point of its nearest piece, in XY
		double Offset = TNumericLimits<double>::Max();
		double Arc = 0.0, Floor = 0.0;
		for (int32 K = 0; K < Ravine.NumSegments; ++K)
		{
			const FVoxelValleySegment& Piece = Tile.Segments[Ravine.FirstSegment + K];
			const FVector2D A(Piece.A.X, Piece.A.Y), B(Piece.B.X, Piece.B.Y);
			const FVector2D AB = B - A;
			const double Length2 = AB.SizeSquared();
			const double T = Length2 > 0.0 ? FMath::Clamp(FVector2D::DotProduct(At - A, AB) / Length2, 0.0, 1.0) : 0.0;
			const double Distance = FVector2D::Distance(At, A + AB * T);
			if (Distance < Offset)
			{
				Offset = Distance;
				Arc = (Piece.LinkA + (Piece.LinkB - Piece.LinkA) * T) * Ravine.Length;
				Floor = Piece.FloorA + (Piece.FloorB - Piece.FloorA) * T;
			}
		}
		if (Offset >= Ravine.OuterHalfWidth)
		{
			return;
		}
		// Of several the lowest floor there, then the seed's cell
		if (bFound && (Floor > OutAt.Floor || (Floor == OutAt.Floor && !SeedBefore(Ravine.Seed, OutAt.Seed))))
		{
			return;
		}
		bFound = true;
		OutAt.Seed = Ravine.Seed;
		OutAt.Arc = Arc;
		OutAt.Offset = Offset;
		OutAt.Place = Offset <= Ravine.FloorHalfWidth ? EVoxelRavinePlace::Floor : EVoxelRavinePlace::Wall;
		OutAt.Floor = Floor;
		OutAt.Length = Ravine.Length;
		OutAt.FloorHalfWidth = Ravine.FloorHalfWidth;
		OutAt.OuterHalfWidth = Ravine.OuterHalfWidth;
		OutAt.End = Ravine.End;
	});
	return bFound;
}

bool FVoxelValleyNetwork::GetRavineLine(const FIntPoint& Seed, double FromArc, double Spacing, TArray<FVector>& OutPoints, TArray<double>* OutArcs) const
{
	OutPoints.Reset();
	if (OutArcs)
	{
		OutArcs->Reset();
	}
	if (!HasRavines() || Spacing <= 0.0)
	{
		return false;
	}
	const TSharedRef<const FVoxelRavineTile> Tile = GetRavineTile(TileOf(Seed));
	const FVoxelRavine* Found = Tile->Ravines.FindByPredicate([&Seed](const FVoxelRavine& Ravine) { return Ravine.Seed == Seed; });
	if (!Found || Found->NumSegments <= 0)
	{
		return false;
	}
	const FVoxelRavine& Ravine = *Found;
	const FVoxelValleySegment* Pieces = &Tile->Segments[Ravine.FirstSegment];
	auto PointAt = [&Pieces](int32 Piece, double T)
	{
		const FVoxelValleySegment& P = Pieces[Piece];
		return FVector(FMath::Lerp(P.A.X, P.B.X, T), FMath::Lerp(P.A.Y, P.B.Y, T), P.FloorA + (P.FloorB - P.FloorA) * T);
	};
	auto LengthOf = [&Pieces](int32 Piece) { return FVector2D::Distance(FVector2D(Pieces[Piece].A), FVector2D(Pieces[Piece].B)); };
	// A vertex's arc, as FindRavineAt places one on a piece
	auto AddArc = [&Pieces, &Ravine, OutArcs](int32 Piece, double T)
	{
		if (OutArcs)
		{
			OutArcs->Add((Pieces[Piece].LinkA + (Pieces[Piece].LinkB - Pieces[Piece].LinkA) * T) * Ravine.Length);
		}
	};

	// The start: the place of FromArc, on the piece whose arc range holds it, as FindRavineAt places an arc
	const double Start = FMath::Clamp(FromArc, 0.0, Ravine.Length);
	int32 K = 0;
	while (K < Ravine.NumSegments - 1 && Start > Pieces[K].LinkB * Ravine.Length)
	{
		++K;
	}
	const double ArcA = Pieces[K].LinkA * Ravine.Length, ArcB = Pieces[K].LinkB * Ravine.Length;
	double T = ArcB > ArcA ? FMath::Clamp((Start - ArcA) / (ArcB - ArcA), 0.0, 1.0) : 0.0;
	OutPoints.Add(PointAt(K, T));
	AddArc(K, T);

	// Then a vertex every Spacing along the pieces' own XY length (the samples sit off the smooth line by its wander, so
	// a step along the arc could reach further than Spacing in XY), and the end's
	double Left = Spacing;
	while (K < Ravine.NumSegments)
	{
		const double Length = LengthOf(K);
		const double InPiece = (1.0 - T) * Length;
		if (Length <= 0.0 || Left > InPiece)
		{
			Left -= InPiece;
			++K;
			T = 0.0;
			continue;
		}
		T += Left / Length;
		OutPoints.Add(PointAt(K, T));
		AddArc(K, T);
		Left = Spacing;
	}
	const FVector End = PointAt(Ravine.NumSegments - 1, 1.0);
	if (!OutPoints.Last().Equals(End, 1e-6))
	{
		OutPoints.Add(End);
		AddArc(Ravine.NumSegments - 1, 1.0);
	}
	return true;
}

bool FVoxelValleyNetwork::MeetsRavine(const FVector2D& Centre, double Radius) const
{
	if (!HasRavines())
	{
		return false;
	}
	bool bMeets = false;
	VoxelRavinesPrivate::ForEachRavineNear(*this, FBox2D(Centre - FVector2D(Radius), Centre + FVector2D(Radius)),
		[&](const FVoxelRavineTile& Tile, const FVoxelRavine& Ravine)
	{
		const double Reach = Radius + Ravine.OuterHalfWidth;
		for (int32 K = 0; K < Ravine.NumSegments && !bMeets; ++K)
		{
			const FVoxelValleySegment& Piece = Tile.Segments[Ravine.FirstSegment + K];
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(Centre, FVector2D(Piece.A.X, Piece.A.Y), FVector2D(Piece.B.X, Piece.B.Y));
			bMeets = FVector2D::DistSquared(Centre, Closest) < Reach * Reach;
		}
	});
	return bMeets;
}

namespace VoxelRavinesPrivate
{
	/**
	 * A depression fill (a priority flood) of a grid's heights from its border: each point's water level, the least over
	 * the paths out to the border (4-neighbours) of the highest height on the path.
	 * @param NX, NY The grid's points along X and Y
	 * @param Heights The heights, row by row
	 * @return The levels, row by row (at or over the heights)
	 */
	TArray<double> FillDepressions(int32 NX, int32 NY, const TArray<double>& Heights)
	{
		struct FItem
		{
			double Level;
			int32 Index;
		};
		auto Lower = [](const FItem& A, const FItem& B) { return A.Level < B.Level; };
		TArray<double> Level;
		Level.Init(0.0, NX * NY);
		TArray<bool> Done;
		Done.Init(false, NX * NY);
		TArray<FItem> Heap;
		for (int32 J = 0; J < NY; ++J)
		{
			for (int32 I = 0; I < NX; ++I)
			{
				if (I == 0 || J == 0 || I == NX - 1 || J == NY - 1)
				{
					const int32 Index = I + J * NX;
					Level[Index] = Heights[Index];
					Done[Index] = true;
					Heap.HeapPush({ Heights[Index], Index }, Lower);
				}
			}
		}
		while (Heap.Num() > 0)
		{
			FItem Item;
			Heap.HeapPop(Item, Lower, EAllowShrinking::No);
			const int32 I = Item.Index % NX, J = Item.Index / NX;
			const FIntPoint Steps[4] = { FIntPoint(-1, 0), FIntPoint(1, 0), FIntPoint(0, -1), FIntPoint(0, 1) };
			for (const FIntPoint& Step : Steps)
			{
				const int32 NI = I + Step.X, NJ = J + Step.Y;
				if (NI < 0 || NJ < 0 || NI >= NX || NJ >= NY)
				{
					continue;
				}
				const int32 Next = NI + NJ * NX;
				if (Done[Next])
				{
					continue;
				}
				Done[Next] = true;
				Level[Next] = FMath::Max(Heights[Next], Item.Level);
				Heap.HeapPush({ Level[Next], Next }, Lower);
			}
		}
		return Level;
	}

	/**
	 * The deepest standing water a second height adds on a grid where the first left none: both depression-filled from
	 * the grid's border; over the points whose fill of the first lies within 1 uu of the first, the greatest fill less
	 * height of the second. MeasureRavineNewFlood's measure, on any two heights.
	 * @param Box The grid's box: points at its minimum plus multiples of the step, up to its maximum
	 * @param GridStep The step
	 * @param Before, After The two heights at a world (X, Y)
	 * @return The deepest new water, 0 when none
	 */
	double MeasureNewFlood(const FBox2D& Box, double GridStep, TFunctionRef<double(double, double)> Before, TFunctionRef<double(double, double)> After)
	{
		if (!Box.bIsValid || GridStep <= 0.0)
		{
			return 0.0;
		}
		const int32 NX = FMath::FloorToInt32((Box.Max.X - Box.Min.X) / GridStep) + 1;
		const int32 NY = FMath::FloorToInt32((Box.Max.Y - Box.Min.Y) / GridStep) + 1;
		if (NX < 3 || NY < 3)
		{
			return 0.0;
		}
		TArray<double> HeightBefore, HeightAfter;
		HeightBefore.SetNumUninitialized(NX * NY);
		HeightAfter.SetNumUninitialized(NX * NY);
		for (int32 J = 0; J < NY; ++J)
		{
			for (int32 I = 0; I < NX; ++I)
			{
				const double X = Box.Min.X + I * GridStep, Y = Box.Min.Y + J * GridStep;
				HeightBefore[I + J * NX] = Before(X, Y);
				HeightAfter[I + J * NX] = After(X, Y);
			}
		}
		const TArray<double> FillBefore = FillDepressions(NX, NY, HeightBefore);
		const TArray<double> FillAfter = FillDepressions(NX, NY, HeightAfter);
		double Most = 0.0;
		for (int32 Index = 0; Index < NX * NY; ++Index)
		{
			if (FillBefore[Index] - HeightBefore[Index] <= 1.0)
			{
				Most = FMath::Max(Most, FillAfter[Index] - HeightAfter[Index]);
			}
		}
		return Most;
	}
}

double FVoxelValleyNetwork::MeasureRavineNewFlood(const FVoxelRavine& Ravine, double GridStep) const
{
	if (Ground.bRadial || !Ground.Height || !Ravine.Bounds.IsValid)
	{
		return 0.0;
	}
	const FBox2D Box = FBox2D(FVector2D(Ravine.Bounds.Min), FVector2D(Ravine.Bounds.Max)).ExpandBy(5000.0);
	return VoxelRavinesPrivate::MeasureNewFlood(Box, GridStep,
		[this](double X, double Y) { return ApplyValleysToHeight(X, Y, Ground.Height(X, Y)); },
		[this](double X, double Y) { return ApplyToHeight(X, Y, Ground.Height(X, Y)); });
}

#if WITH_DEV_AUTOMATION_TESTS
bool FVoxelValleyNetwork::BuildRavinePathForTests(const FIntPoint& Seed, TArray<FVector>& OutPoints, TArray<double>& OutGround, TArray<double>& OutFloor, int32* OutChordDrops) const
{
	FRavinePath Path;
	const bool bSeeded = BuildRavinePath(Seed, Path);
	if (OutChordDrops)
	{
		*OutChordDrops = Path.ChordDrops;
	}
	OutPoints = MoveTemp(Path.Points);
	OutGround = MoveTemp(Path.Ground);
	OutFloor = MoveTemp(Path.Floor);
	return bSeeded;
}
#endif
