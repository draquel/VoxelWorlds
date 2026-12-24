// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelOverhangSurvey.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Math/UnrealMathUtility.h"

namespace VoxelOverhangSurveyCore
{
	/** @return A length in metres as whole cells of GridM: rounded down, at least one cell */
	int32 CellsOf(double Metres, double GridM)
	{
		return FMath::Max(1, FMath::FloorToInt32(Metres / GridM + 1.0e-6));
	}

	/** @return The capsule's top over its feet cell's centre, uu: the capsule stands on the cell's bottom face */
	double CapsuleTop(const FVoxelOverhangParams& Params)
	{
		return -0.5 * Params.Grid + 2.0 * FMath::Max(Params.CapsuleRadius, Params.CapsuleHalfHeight);
	}

	/** @return The first cell over the capsule's top, relative to its feet cell: the lowest whose centre lies over the top */
	int32 FirstCellOver(const FVoxelOverhangParams& Params)
	{
		return FMath::FloorToInt32(CapsuleTop(Params) / Params.Grid) + 1;
	}

	/** @return The last cell within RoofMax over the capsule's top, relative to its feet cell */
	int32 LastRoofCell(const FVoxelOverhangParams& Params)
	{
		return FMath::FloorToInt32((CapsuleTop(Params) + Params.RoofMax) / Params.Grid);
	}

	/**
	 * @return The start tile a lattice column lies in: its world X and Y over StartTile, rounded down; tile (0,0) for all
	 *         when StartTile is not positive
	 */
	FIntPoint TileOf(const FVoxelOverhangParams& Params, const FIntPoint& Column)
	{
		if (!(Params.StartTile > 0.0))
		{
			return FIntPoint::ZeroValue;
		}
		// A small allowance so a column on a tile's edge falls in the tile it begins, whatever the rounding of its position
		const double X = (Params.LatticeOrigin.X + Column.X * Params.ColumnStep) / Params.StartTile + 1.0e-9;
		const double Y = (Params.LatticeOrigin.Y + Column.Y * Params.ColumnStep) / Params.StartTile + 1.0e-9;
		return FIntPoint(FMath::FloorToInt32(X), FMath::FloorToInt32(Y));
	}

	/**
	 * The roof test with an optional memo of the columns' answers: a column (X, Y) holds a closed cell from Z = Lo to Hi.
	 * @param Memo Where the columns' answers are kept by (X, Y, Lo); null: none kept
	 */
	bool IsUnderRoof(const FVoxelOverhangParams& Params, const FIntVector& Cell, TFunctionRef<bool(const FIntVector&)> IsOpen, TMap<FIntVector, bool>* Memo)
	{
		const int32 Lo = Cell.Z + FirstCellOver(Params);
		const int32 Hi = Cell.Z + LastRoofCell(Params);
		auto Roofed = [&](int32 X, int32 Y)
		{
			const FIntVector Key(X, Y, Lo);
			if (Memo)
			{
				if (const bool* Known = Memo->Find(Key))
				{
					return *Known;
				}
			}
			bool bClosed = false;
			for (int32 Z = Lo; !bClosed && Z <= Hi; ++Z)
			{
				bClosed = !IsOpen(FIntVector(X, Y, Z));
			}
			if (Memo)
			{
				Memo->Add(Key, bClosed);
			}
			return bClosed;
		};
		// The cell's own column first: under the open sky it fails at once
		if (!Roofed(Cell.X, Cell.Y))
		{
			return false;
		}
		const double Reach = Params.UnderMin / Params.Grid;
		const int32 Side = FMath::FloorToInt32(Reach + 1.0e-6);
		const double Reach2 = Reach * Reach + 1.0e-6;
		for (int32 DY = -Side; DY <= Side; ++DY)
		{
			for (int32 DX = -Side; DX <= Side; ++DX)
			{
				if ((DX != 0 || DY != 0) && DX * DX + DY * DY <= Reach2 && !Roofed(Cell.X + DX, Cell.Y + DY))
				{
					return false;
				}
			}
		}
		return true;
	}
}

TArray<FVoxelCliff> FVoxelOverhangSurvey::FindCliffs(const FVoxelOverhangParams& Params, FIntPoint Size,
	TFunctionRef<float(const FIntPoint&)> TopAt, TFunctionRef<bool(const FIntPoint&)> IsFoot)
{
	TArray<FVoxelCliff> Cliffs;
	if (Size.X <= 0 || Size.Y <= 0 || !(Params.ColumnStep > 0.0))
	{
		return Cliffs;
	}
	const int32 Count = Size.X * Size.Y;
	auto IndexOf = [&Size](int32 X, int32 Y) { return X + Y * Size.X; };
	TArray<float> Tops;
	TArray<uint8> Feet;
	Tops.SetNumUninitialized(Count);
	Feet.SetNumUninitialized(Count);
	for (int32 Y = 0; Y < Size.Y; ++Y)
	{
		for (int32 X = 0; X < Size.X; ++X)
		{
			const FIntPoint Column(X, Y);
			Tops[IndexOf(X, Y)] = TopAt(Column);
			Feet[IndexOf(X, Y)] = IsFoot(Column) ? 1 : 0;
		}
	}

	// The offsets within CliffRun, nearest first (then Y, then X): a foot of equal drop is taken nearest the column
	const double Run = Params.CliffRun / Params.ColumnStep;
	const int32 Side = FMath::FloorToInt32(Run + 1.0e-6);
	const double Run2 = Run * Run + 1.0e-6;
	TArray<FIntPoint> Offsets;
	for (int32 DY = -Side; DY <= Side; ++DY)
	{
		for (int32 DX = -Side; DX <= Side; ++DX)
		{
			if ((DX != 0 || DY != 0) && DX * DX + DY * DY <= Run2)
			{
				Offsets.Add(FIntPoint(DX, DY));
			}
		}
	}
	Offsets.StableSort([](const FIntPoint& A, const FIntPoint& B) { return A.X * A.X + A.Y * A.Y < B.X * B.X + B.Y * B.Y; });

	// Each column's greatest drop to a foot within the run (the first foot in the offsets' order, the nearest, on a tie)
	TArray<int32> FootOf;
	FootOf.Init(INDEX_NONE, Count);
	TArray<float> DropOf;
	DropOf.Init(0.0f, Count);
	for (int32 Y = 0; Y < Size.Y; ++Y)
	{
		for (int32 X = 0; X < Size.X; ++X)
		{
			const int32 Index = IndexOf(X, Y);
			for (const FIntPoint& Offset : Offsets)
			{
				const int32 NX = X + Offset.X;
				const int32 NY = Y + Offset.Y;
				if (NX < 0 || NY < 0 || NX >= Size.X || NY >= Size.Y)
				{
					continue;
				}
				const int32 Other = IndexOf(NX, NY);
				const float Drop = Tops[Index] - Tops[Other];
				if (Feet[Other] && Drop >= Params.CliffHeight && (FootOf[Index] == INDEX_NONE || Drop > DropOf[Index]))
				{
					FootOf[Index] = Other;
					DropOf[Index] = Drop;
				}
			}
		}
	}

	// The cliff columns joined by their 8 neighbours, each component met first at its lowest index
	TArray<uint8> Seen;
	Seen.Init(0, Count);
	TArray<int32> Stack;
	for (int32 First = 0; First < Count; ++First)
	{
		if (Seen[First] || FootOf[First] == INDEX_NONE)
		{
			continue;
		}
		FVoxelCliff Cliff;
		Cliff.Min = FIntPoint(MAX_int32, MAX_int32);
		Cliff.Max = FIntPoint(MIN_int32, MIN_int32);
		int32 Best = INDEX_NONE;
		TArray<int32> Members;
		Seen[First] = 1;
		Stack.Reset();
		Stack.Add(First);
		while (Stack.Num() > 0)
		{
			const int32 Index = Stack.Pop(EAllowShrinking::No);
			const int32 X = Index % Size.X;
			const int32 Y = Index / Size.X;
			++Cliff.Columns;
			Members.Add(Index);
			Cliff.Min = FIntPoint(FMath::Min(Cliff.Min.X, X), FMath::Min(Cliff.Min.Y, Y));
			Cliff.Max = FIntPoint(FMath::Max(Cliff.Max.X, X), FMath::Max(Cliff.Max.Y, Y));
			// The greatest drop, the lowest index on a tie, so the pair does not depend on the flood's order
			if (Best == INDEX_NONE || DropOf[Index] > DropOf[Best] || (DropOf[Index] == DropOf[Best] && Index < Best))
			{
				Best = Index;
			}
			for (int32 DY = -1; DY <= 1; ++DY)
			{
				for (int32 DX = -1; DX <= 1; ++DX)
				{
					const int32 NX = X + DX;
					const int32 NY = Y + DY;
					if ((DX == 0 && DY == 0) || NX < 0 || NY < 0 || NX >= Size.X || NY >= Size.Y)
					{
						continue;
					}
					const int32 Next = IndexOf(NX, NY);
					if (!Seen[Next] && FootOf[Next] != INDEX_NONE)
					{
						Seen[Next] = 1;
						Stack.Add(Next);
					}
				}
			}
		}
		Cliff.High = FIntPoint(Best % Size.X, Best / Size.X);
		Cliff.Low = FIntPoint(FootOf[Best] % Size.X, FootOf[Best] / Size.X);
		Cliff.HighZ = Tops[Best];
		Cliff.LowZ = Tops[FootOf[Best]];

		// The starts: the best column of each start tile, the members read in index order so the flood's order counts for nothing
		Members.Sort();
		TMap<FIntPoint, int32> BestOfTile;
		TArray<FIntPoint> TileOrder;
		for (const int32 Index : Members)
		{
			const FIntPoint Tile = VoxelOverhangSurveyCore::TileOf(Params, FIntPoint(Index % Size.X, Index / Size.X));
			int32* Held = BestOfTile.Find(Tile);
			if (!Held)
			{
				BestOfTile.Add(Tile, Index);
				TileOrder.Add(Tile);
			}
			else if (DropOf[Index] > DropOf[*Held])
			{
				*Held = Index;
			}
		}
		for (const FIntPoint& Tile : TileOrder)
		{
			const int32 Index = BestOfTile[Tile];
			FVoxelCliffStart Start;
			Start.High = FIntPoint(Index % Size.X, Index / Size.X);
			Start.Low = FIntPoint(FootOf[Index] % Size.X, FootOf[Index] / Size.X);
			Start.HighZ = Tops[Index];
			Start.LowZ = Tops[FootOf[Index]];
			Cliff.Starts.Add(Start);
		}
		Cliff.Starts.StableSort([](const FVoxelCliffStart& A, const FVoxelCliffStart& B)
		{
			if (A.Drop() != B.Drop())
			{
				return A.Drop() > B.Drop();
			}
			return A.Low.X != B.Low.X ? A.Low.X < B.Low.X : A.Low.Y < B.Low.Y;
		});
		// One start a foot: of starts sharing a foot (tops in two tiles, the same foot nearest each) the first in that order,
		// the greater drop, is kept, so no walk is searched twice
		TSet<FIntPoint> FeetTaken;
		Cliff.Starts.RemoveAll([&FeetTaken](const FVoxelCliffStart& Start)
		{
			bool bTaken = false;
			FeetTaken.Add(Start.Low, &bTaken);
			return bTaken;
		});
		Cliffs.Add(MoveTemp(Cliff));
	}
	Cliffs.StableSort([](const FVoxelCliff& A, const FVoxelCliff& B)
	{
		if (A.Drop() != B.Drop())
		{
			return A.Drop() > B.Drop();
		}
		return A.Low.X != B.Low.X ? A.Low.X < B.Low.X : A.Low.Y < B.Low.Y;
	});
	return Cliffs;
}

bool FVoxelOverhangSurvey::IsUnderRoof(const FVoxelOverhangParams& Params, const FIntVector& Cell, TFunctionRef<bool(const FIntVector&)> IsOpen)
{
	return VoxelOverhangSurveyCore::IsUnderRoof(Params, Cell, IsOpen, nullptr);
}

bool FVoxelOverhangSurvey::IsUnderSky(const FVoxelOverhangParams& Params, const FIntVector& Cell, int32 SkyCells, TFunctionRef<bool(const FIntVector&)> IsOpen)
{
	const int32 Lo = Cell.Z + VoxelOverhangSurveyCore::FirstCellOver(Params);
	for (int32 Z = Lo; Z < Lo + SkyCells; ++Z)
	{
		if (!IsOpen(FIntVector(Cell.X, Cell.Y, Z)))
		{
			return false;
		}
	}
	return true;
}

FVoxelCaveRouteParams FVoxelOverhangSurvey::MakeWalkParams(const FVoxelOverhangParams& Params)
{
	using namespace VoxelOverhangSurveyCore;
	FVoxelCaveRouteParams Route;
	const double GridM = Params.Grid / 100.0;
	Route.Clearance = 0;
	Route.ClearanceCells = FVoxelCaveRoute::CapsuleCells(Params.CapsuleRadius, Params.CapsuleHalfHeight, Params.Grid);
	Route.MaxRiseCells = 0;
	// The reference line's rules (voxel.World.Caves.Route with fall=1): support 1.5 m (2 cells at least: one allows no
	// climb), the fall since the last grounded cell 1 m, the gap 1.5 m, the start's snap 4 cells
	Route.SupportCells = FMath::Max(2, CellsOf(1.5, GridM));
	Route.MaxFallCells = CellsOf(1.0, GridM);
	Route.MaxGapCells = CellsOf(1.5, GridM);
	Route.bFallSinceGrounded = true;
	Route.StartSnapCells = 4;
	if (Params.bHold)
	{
		// The hold rule set (D254), voxel.World.Caves.Route's hold=1 at fall=1: support 1.25 m (a climb of at most 1 m,
		// under the jump's apex), stood on with a floor within 0.5 m (the step height), gaps of 0.5 m (what the capsule
		// bridges), and no cell stood on with a drop deeper than the stand and the fall within the capsule's radius and
		// the margin; the stencil every cell the capsule touches (G456: a wall between the centres' cross closes its way) but
		// the cells the touch adds at or under the step height, a lip the pawn steps over
		Route.ClearanceCells = FVoxelCaveRoute::CapsuleCellsTouched(Params.CapsuleRadius, Params.CapsuleHalfHeight, Params.Grid, Params.HoldStepHeight);
		Route.SupportCells = FMath::Max(2, CellsOf(1.25, GridM));
		Route.StandCells = CellsOf(0.5, GridM);
		Route.MaxGapCells = CellsOf(0.5, GridM);
		Route.EdgeColumns = FVoxelCaveRoute::MakeEdgeColumns(Params.CapsuleRadius + Params.HoldMargin, Params.Grid);
		Route.EdgeDepthCells = Route.StandCells + Route.MaxFallCells;
	}
	return Route;
}

namespace VoxelOverhangSurveyCore
{
	/**
	 * The walk under a roof (FVoxelOverhangSurvey::FindWalkUnder), with water when IsWet is given: the search's open rule
	 * is IsOpen and not IsWet, a wet cell is no floor, the roof and the sky read IsOpen alone.
	 * @param IsWet Null: no water
	 * @param OutWetRefused When not null: the cells asked that IsOpen left open and IsWet refused, each once
	 */
	FVoxelCaveRouteResult WalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
		int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen, const TFunctionRef<bool(const FIntVector&)>* IsWet,
		int32* OutWetRefused);
}

FVoxelCaveRouteResult FVoxelOverhangSurvey::FindWalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
	int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen)
{
	return VoxelOverhangSurveyCore::WalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpen, nullptr, nullptr);
}

FVoxelCaveRouteResult FVoxelOverhangSurvey::FindWalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
	int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen, TFunctionRef<bool(const FIntVector&)> IsWet,
	int32* OutWetRefused)
{
	return VoxelOverhangSurveyCore::WalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes, IsOpen, &IsWet, OutWetRefused);
}

FVoxelCaveRouteResult VoxelOverhangSurveyCore::WalkUnder(const FVoxelOverhangParams& Params, const FIntVector& BoxMin, const FIntVector& BoxMax,
	int32 SkyCells, int32 MaxNodes, TFunctionRef<bool(const FIntVector&)> IsOpen, const TFunctionRef<bool(const FIntVector&)>* IsWet,
	int32* OutWetRefused)
{
	FVoxelCaveRouteResult Result;
	if (OutWetRefused)
	{
		*OutWetRefused = 0;
	}
	if (!(Params.Grid > 0.0))
	{
		return Result;
	}
	FVoxelCaveRouteParams Route = FVoxelOverhangSurvey::MakeWalkParams(Params);

	// Every cell asked once, by the start's choice, the search, the roof and the sky alike: the rock's answer (Open) and,
	// with water, the walk's (Walkable: open and not wet; Wet). A cell is wet only where the rock leaves it open
	TMap<FIntVector, uint8> Cache;
	constexpr uint8 OpenBit = 1;
	constexpr uint8 WetBit = 2;
	auto Ask = [&Cache, &IsOpen, IsWet, OutWetRefused](const FIntVector& Cell)
	{
		if (const uint8* Known = Cache.Find(Cell))
		{
			return *Known;
		}
		uint8 Bits = IsOpen(Cell) ? OpenBit : 0;
		if (Bits && IsWet && (*IsWet)(Cell))
		{
			Bits |= WetBit;
			if (OutWetRefused)
			{
				++*OutWetRefused;
			}
		}
		Cache.Add(Cell, Bits);
		return Bits;
	};
	auto Open = [&Ask](const FIntVector& Cell) { return (Ask(Cell) & OpenBit) != 0; };
	auto Walkable = [&Ask](const FIntVector& Cell) { return Ask(Cell) == OpenBit; };
	auto Wet = [&Ask](const FIntVector& Cell) { return (Ask(Cell) & WetBit) != 0; };
	auto InBox = [&BoxMin, &BoxMax](const FIntVector& C)
	{
		return C.X >= BoxMin.X && C.Y >= BoxMin.Y && C.Z >= BoxMin.Z && C.X <= BoxMax.X && C.Y <= BoxMax.Y && C.Z <= BoxMax.Z;
	};
	// Passable as the search takes it: the stencil's cells open, a cell outside the box closed
	auto Passable = [&](const FIntVector& C)
	{
		for (const FIntVector& Offset : Route.ClearanceCells)
		{
			if (!InBox(C + Offset) || !Walkable(C + Offset))
			{
				return false;
			}
		}
		return true;
	};
	auto Sky = [&](const FIntVector& C) { return FVoxelOverhangSurvey::IsUnderSky(Params, C, SkyCells, Open); };

	// The start: the passable cell under the sky nearest the start cell within the snap, the first in Z, Y, X order on a tie
	FIntVector Start = FIntVector::ZeroValue;
	bool bStart = Passable(Start) && Sky(Start);
	if (!bStart)
	{
		const int32 Snap = Route.StartSnapCells;
		int32 Best = MAX_int32;
		for (int32 Z = -Snap; Z <= Snap; ++Z)
		{
			for (int32 Y = -Snap; Y <= Snap; ++Y)
			{
				for (int32 X = -Snap; X <= Snap; ++X)
				{
					const FIntVector Cell(X, Y, Z);
					const int32 Distance = X * X + Y * Y + Z * Z;
					if (Distance < Best && Passable(Cell) && Sky(Cell))
					{
						Best = Distance;
						Start = Cell;
					}
				}
			}
		}
		bStart = Best != MAX_int32;
	}
	if (!bStart)
	{
		return Result;
	}

	// The search from the start taken, in its frame: the start (0,0,0) is passable, so the search takes it
	TMap<FIntVector, bool> RoofMemo;
	Route.BoxMin = BoxMin - Start;
	Route.BoxMax = BoxMax - Start;
	Route.MaxNodes = MaxNodes;
	TFunction<bool(const FIntVector&)> NoFloor;
	if (IsWet)
	{
		NoFloor = [&Wet, Start](const FIntVector& Cell) { return Wet(Cell + Start); };
	}
	Result = FVoxelCaveRoute::Search(Route, [&Walkable, Start](const FIntVector& Cell) { return Walkable(Cell + Start); },
		[&Params, &Open, &RoofMemo, Start](const FIntVector& Cell)
		{
			return VoxelOverhangSurveyCore::IsUnderRoof(Params, Cell + Start, Open, &RoofMemo);
		}, MoveTemp(NoFloor));
	// Back to the start cell's frame
	Result.Start += Start;
	Result.Deepest += Start;
	for (FIntVector& Cell : Result.Path)
	{
		Cell += Start;
	}
	return Result;
}
