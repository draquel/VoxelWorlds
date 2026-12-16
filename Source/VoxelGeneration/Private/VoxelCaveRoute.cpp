// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveRoute.h"
#include "Algo/Reverse.h"

namespace VoxelCaveRouteSearch
{
	/** The six face steps, in the order the flood tries them */
	const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };

	/** A waiting cell of the flood: its Z orders the queue, its push order breaks a tie so a run is the same every time */
	struct FNode
	{
		FIntVector Cell;
		int32 Run = 0;
		int64 Order = 0;
	};

	/** The queue's order: the lowest Z first, then the first pushed */
	struct FLower
	{
		bool operator()(const FNode& A, const FNode& B) const
		{
			return A.Cell.Z != B.Cell.Z ? A.Cell.Z < B.Cell.Z : A.Order < B.Order;
		}
	};

	/**
	 * The rise rule for one step: the run is the cells climbed since the last level step. A step up adds one, a level step
	 * ends the run, a step down takes one off (never under 0), so stepping down and up again on a wall does not reset it.
	 * @param Run The run before the step
	 * @param Step The step
	 * @param MaxRise The longest run allowed; 0: no limit, the run stays 0
	 * @param OutRun The run after the step
	 * @return Whether the step may be taken
	 */
	bool NextRise(int32 Run, const FIntVector& Step, int32 MaxRise, int32& OutRun)
	{
		if (MaxRise <= 0)
		{
			OutRun = 0;
			return true;
		}
		OutRun = Step.Z > 0 ? Run + 1 : Step.Z < 0 ? FMath::Max(0, Run - 1) : 0;
		return OutRun <= MaxRise;
	}

	/** The cells' answers, each asked once: open, and passable at the search's clearance */
	struct FCells
	{
		const FVoxelCaveRouteParams& Params;
		TFunctionRef<bool(const FIntVector&)> IsOpen;
		TMap<FIntVector, bool> Open;
		TMap<FIntVector, bool> Passable;

		FCells(const FVoxelCaveRouteParams& InParams, TFunctionRef<bool(const FIntVector&)> InIsOpen)
			: Params(InParams), IsOpen(InIsOpen)
		{
		}

		/** @return Whether a cell lies in the box */
		bool InBox(const FIntVector& C) const
		{
			return C.X >= Params.BoxMin.X && C.Y >= Params.BoxMin.Y && C.Z >= Params.BoxMin.Z
				&& C.X <= Params.BoxMax.X && C.Y <= Params.BoxMax.Y && C.Z <= Params.BoxMax.Z;
		}

		/** @return Whether a cell is open: closed outside the box without asking, else IsOpen's answer, asked once */
		bool IsOpenCell(const FIntVector& C)
		{
			if (!InBox(C))
			{
				return false;
			}
			if (const bool* Known = Open.Find(C))
			{
				return *Known;
			}
			const bool bOpen = IsOpen(C);
			Open.Add(C, bOpen);
			return bOpen;
		}

		/** @return Whether every cell of the cube of the clearance about a cell is open (the cell itself first) */
		bool IsPassable(const FIntVector& C)
		{
			if (const bool* Known = Passable.Find(C))
			{
				return *Known;
			}
			bool bPassable = IsOpenCell(C);
			const int32 K = FMath::Max(0, Params.Clearance);
			for (int32 DZ = -K; bPassable && DZ <= K; ++DZ)
			{
				for (int32 DY = -K; bPassable && DY <= K; ++DY)
				{
					for (int32 DX = -K; bPassable && DX <= K; ++DX)
					{
						bPassable = IsOpenCell(C + FIntVector(DX, DY, DZ));
					}
				}
			}
			Passable.Add(C, bPassable);
			return bPassable;
		}
	};

	/**
	 * The start: the start cell when passable, else the passable cell within StartSnapCells (a cube) nearest it, the first
	 * in Z, Y, X order on a tie.
	 * @return Whether one was found
	 */
	bool FindStart(FCells& Cells, int32 Snap, FIntVector& OutStart)
	{
		if (Cells.IsPassable(FIntVector::ZeroValue))
		{
			OutStart = FIntVector::ZeroValue;
			return true;
		}
		int32 Best = MAX_int32;
		for (int32 Z = -Snap; Z <= Snap; ++Z)
		{
			for (int32 Y = -Snap; Y <= Snap; ++Y)
			{
				for (int32 X = -Snap; X <= Snap; ++X)
				{
					const int32 Distance = X * X + Y * Y + Z * Z;
					if (Distance < Best && Cells.IsPassable(FIntVector(X, Y, Z)))
					{
						Best = Distance;
						OutStart = FIntVector(X, Y, Z);
					}
				}
			}
		}
		return Best != MAX_int32;
	}

	/**
	 * A shortest path from the start to a cell through the reached cells that obeys the rise rule: a breadth-first search
	 * over (cell, current run of upward steps).
	 * @return The path, start first; empty if the cell cannot be reached that way
	 */
	TArray<FIntVector> ShortestPath(const TMap<FIntVector, int32>& Reached, const FIntVector& Start, const FIntVector& Goal, int32 MaxRise)
	{
		TArray<FIntVector> Path;
		// Each reached cell an index; a state is index x Runs + run
		TMap<FIntVector, int32> IndexOf;
		IndexOf.Reserve(Reached.Num());
		TArray<FIntVector> CellOf;
		CellOf.Reserve(Reached.Num());
		for (const TPair<FIntVector, int32>& Entry : Reached)
		{
			IndexOf.Add(Entry.Key, CellOf.Num());
			CellOf.Add(Entry.Key);
		}
		const int32* StartIndex = IndexOf.Find(Start);
		if (!StartIndex)
		{
			return Path;
		}
		const int32 Runs = MaxRise > 0 ? MaxRise + 1 : 1;
		TArray<int32> Parent;
		Parent.Init(INDEX_NONE, CellOf.Num() * Runs);
		const int32 StartState = *StartIndex * Runs;
		Parent[StartState] = StartState;
		TArray<int32> Queue;
		Queue.Add(StartState);
		int32 Found = INDEX_NONE;
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 State = Queue[Head];
			const FIntVector Cell = CellOf[State / Runs];
			if (Cell == Goal)
			{
				Found = State;
				break;
			}
			const int32 Run = State % Runs;
			for (const FIntVector& Step : Steps)
			{
				const int32* Next = IndexOf.Find(Cell + Step);
				if (!Next)
				{
					continue;
				}
				int32 NextRun = 0;
				if (!NextRise(Run, Step, MaxRise, NextRun))
				{
					continue;
				}
				const int32 NextState = *Next * Runs + NextRun;
				if (Parent[NextState] == INDEX_NONE)
				{
					Parent[NextState] = State;
					Queue.Add(NextState);
				}
			}
		}
		if (Found == INDEX_NONE)
		{
			return Path;
		}
		for (int32 State = Found; ; State = Parent[State])
		{
			Path.Add(CellOf[State / Runs]);
			if (State == StartState)
			{
				break;
			}
		}
		Algo::Reverse(Path);
		return Path;
	}
}

FVoxelCaveRouteResult FVoxelCaveRoute::Search(const FVoxelCaveRouteParams& Params, TFunctionRef<bool(const FIntVector&)> IsOpen,
	TFunction<bool(const FIntVector&)> IsGoal)
{
	using namespace VoxelCaveRouteSearch;
	FVoxelCaveRouteResult Result;
	FCells Cells(Params, IsOpen);
	FIntVector Start;
	if (!FindStart(Cells, FMath::Max(0, Params.StartSnapCells), Start))
	{
		return Result;
	}
	Result.bStartFound = true;
	Result.Start = Start;
	Result.Deepest = Start;
	const int32 MaxRise = FMath::Max(0, Params.MaxRiseCells);

	// The reached cells, each with the shortest run of upward steps it was reached by (always 0 without the rise rule)
	TMap<FIntVector, int32> Reached;
	Reached.Add(Start, 0);
	Result.Reached = 1;
	if (IsGoal && IsGoal(Start))
	{
		Result.bGoalReached = true;
	}

	TArray<FNode> Queue;
	int64 Order = 0;
	Queue.HeapPush(FNode{ Start, 0, Order++ }, FLower());
	while (!Result.bGoalReached && Queue.Num() > 0)
	{
		if (Result.NodesPopped >= Params.MaxNodes)
		{
			Result.bCapped = true;
			break;
		}
		FNode Node;
		Queue.HeapPop(Node, FLower());
		// A cell reached again by a shorter run waits twice: its older entry is passed over
		if (Reached.FindChecked(Node.Cell) < Node.Run)
		{
			continue;
		}
		++Result.NodesPopped;
		for (const FIntVector& Step : Steps)
		{
			const FIntVector Next = Node.Cell + Step;
			int32 NextRun = 0;
			if (!NextRise(Node.Run, Step, MaxRise, NextRun))
			{
				continue;
			}
			int32* Known = Reached.Find(Next);
			if (Known)
			{
				if (*Known <= NextRun)
				{
					continue;
				}
				*Known = NextRun;
			}
			else
			{
				if (!Cells.InBox(Next) || !Cells.IsPassable(Next))
				{
					continue;
				}
				Reached.Add(Next, NextRun);
				++Result.Reached;
				if (Next.Z < Result.Deepest.Z)
				{
					Result.Deepest = Next;
				}
				if (IsGoal && IsGoal(Next))
				{
					Result.Deepest = Next;
					Result.bGoalReached = true;
					break;
				}
			}
			Queue.HeapPush(FNode{ Next, NextRun, Order++ }, FLower());
		}
	}
	if (Result.bGoalReached)
	{
		Result.bCapped = false;
	}
	Result.Path = ShortestPath(Reached, Result.Start, Result.Deepest, MaxRise);
	return Result;
}

int32 FVoxelCaveRoute::OpenCube(const FIntVector& Cell, int32 MaxHalf, TFunctionRef<bool(const FIntVector&)> IsOpen)
{
	if (!IsOpen(Cell))
	{
		return -1;
	}
	// Grow the cube a shell at a time: the shell of half-side K is the cells whose largest offset is K
	for (int32 K = 1; K <= MaxHalf; ++K)
	{
		for (int32 DZ = -K; DZ <= K; ++DZ)
		{
			for (int32 DY = -K; DY <= K; ++DY)
			{
				for (int32 DX = -K; DX <= K; ++DX)
				{
					if (FMath::Max3(FMath::Abs(DX), FMath::Abs(DY), FMath::Abs(DZ)) == K && !IsOpen(Cell + FIntVector(DX, DY, DZ)))
					{
						return K - 1;
					}
				}
			}
		}
	}
	return MaxHalf;
}
