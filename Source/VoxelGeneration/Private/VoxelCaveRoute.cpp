// Copyright Daniel Raquel. All Rights Reserved.

#include "VoxelCaveRoute.h"
#include "Algo/Reverse.h"

namespace VoxelCaveRouteSearch
{
	/** The six face steps, in the order the flood tries them */
	const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };

	/**
	 * The most states (reached cells times rise, fall and gap runs) the shortest-path pass takes on. Its states are int32
	 * indices, so the limit fits one; a pass that runs has a cell's state count (its factor per cell) within it too
	 */
	constexpr int64 MaxPathStates = 400000000;
	static_assert(MaxPathStates <= MAX_int32, "the shortest-path pass indexes its states with int32");

	/**
	 * Where a walker stands on a cell: the runs of upward and downward steps that brought it there, and the level steps
	 * over cells that are not grounded since the last grounded cell
	 */
	struct FLabel
	{
		int32 Rise = 0;
		int32 Fall = 0;
		int32 Gap = 0;

		bool operator==(const FLabel& Other) const { return Rise == Other.Rise && Fall == Other.Fall && Gap == Other.Gap; }

		/** @return Whether this label is no worse than another in every run */
		bool Covers(const FLabel& Other) const { return Rise <= Other.Rise && Fall <= Other.Fall && Gap <= Other.Gap; }
	};

	/** A waiting cell of the flood: its Z orders the queue, its push order breaks a tie so a run is the same every time */
	struct FNode
	{
		FIntVector Cell;
		FLabel Label;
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

	/**
	 * The fall rule for one step: the run is the steps down since the last level or upward step.
	 * @param Run The run before the step
	 * @param Step The step
	 * @param MaxFall The longest run allowed; 0: no limit, the run stays 0
	 * @param OutRun The run after the step
	 * @return Whether the step may be taken
	 */
	bool NextFall(int32 Run, const FIntVector& Step, int32 MaxFall, int32& OutRun)
	{
		if (MaxFall <= 0)
		{
			OutRun = 0;
			return true;
		}
		OutRun = Step.Z < 0 ? Run + 1 : 0;
		return OutRun <= MaxFall;
	}

	/**
	 * The fall rule counted since the last grounded cell: a step down adds one, a level step over air keeps the run, and
	 * the step that lands on a grounded cell is counted, then the run goes back to 0.
	 * @param Run The run before the step
	 * @param Step The step
	 * @param MaxFall The longest run allowed; 0: no limit, the run stays 0
	 * @param bNextGrounded Whether the cell stepped onto is grounded
	 * @param OutRun The run after the step
	 * @return Whether the step may be taken
	 */
	bool NextFallSinceGrounded(int32 Run, const FIntVector& Step, int32 MaxFall, bool bNextGrounded, int32& OutRun)
	{
		if (MaxFall <= 0)
		{
			OutRun = 0;
			return true;
		}
		OutRun = Run + (Step.Z < 0 ? 1 : 0);
		if (OutRun > MaxFall)
		{
			return false;
		}
		if (bNextGrounded)
		{
			OutRun = 0;
		}
		return true;
	}

	/** The cells' answers, each asked once: open, passable at the search's clearance or stencil, grounded */
	struct FCells
	{
		const FVoxelCaveRouteParams& Params;
		TFunctionRef<bool(const FIntVector&)> IsOpen;
		/** Whether a closed cell is no floor (Search's IsNoFloor); unset: every closed cell is one */
		const TFunction<bool(const FIntVector&)>* IsNoFloor = nullptr;
		TMap<FIntVector, bool> Open;
		TMap<FIntVector, bool> Passable;
		TMap<FIntVector, bool> Grounded;
		/** How far under a cell the support's cells begin: the clearance cube's half side, or the stencil's lowest cells' depth */
		int32 GroundDepth = 0;

		FCells(const FVoxelCaveRouteParams& InParams, TFunctionRef<bool(const FIntVector&)> InIsOpen)
			: Params(InParams), IsOpen(InIsOpen)
		{
			GroundDepth = FMath::Max(0, Params.Clearance);
			if (Params.ClearanceCells.Num() > 0)
			{
				int32 LeastZ = 0;
				for (const FIntVector& Offset : Params.ClearanceCells)
				{
					LeastZ = FMath::Min(LeastZ, Offset.Z);
				}
				GroundDepth = -LeastZ;
			}
		}

		/** @return Whether the fall is counted since the last grounded cell: the flag with the support rule */
		bool FallSinceGrounded() const
		{
			return Params.bFallSinceGrounded && Params.SupportCells > 0;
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

		/**
		 * @return Whether every cell of the stencil about a cell is open, or without one every cell of the cube of the
		 *         clearance (the cell itself first)
		 */
		bool IsPassable(const FIntVector& C)
		{
			if (const bool* Known = Passable.Find(C))
			{
				return *Known;
			}
			bool bPassable = IsOpenCell(C);
			if (Params.ClearanceCells.Num() > 0)
			{
				for (int32 Index = 0; bPassable && Index < Params.ClearanceCells.Num(); ++Index)
				{
					const FIntVector& Offset = Params.ClearanceCells[Index];
					bPassable = Offset == FIntVector::ZeroValue || IsOpenCell(C + Offset);
				}
				Passable.Add(C, bPassable);
				return bPassable;
			}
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

		/**
		 * @return Whether a cell is grounded (FVoxelCaveRoute::IsGrounded), computed once. A cell under the box is no floor:
		 *         the search does not know it, so a cell over the box's bottom is grounded only by a floor inside the box
		 */
		bool IsGroundedCell(const FIntVector& C)
		{
			if (Params.SupportCells <= 0)
			{
				return false;
			}
			if (const bool* Known = Grounded.Find(C))
			{
				return *Known;
			}
			// A cell is no floor when open, outside the box, or closed but refused as a floor (IsNoFloor)
			const bool bGrounded = FVoxelCaveRoute::IsGrounded(C, GroundDepth, Params.SupportCells,
				[this](const FIntVector& Under) { return !InBox(Under) || IsOpenCell(Under) || (IsNoFloor && *IsNoFloor && (*IsNoFloor)(Under)); });
			Grounded.Add(C, bGrounded);
			return bGrounded;
		}

		/**
		 * The support rule for a step onto a passable cell: onto a grounded cell always (the gap count goes back to 0); onto
		 * one that is not, down always (the count kept), level while the count stays within MaxGap, up never. Always true
		 * without the rule.
		 * @param To The cell stepped onto
		 * @param Step The step
		 * @param Gap The count before the step
		 * @param MaxGap The most level steps over cells that are not grounded
		 * @param OutGap The count after the step
		 * @return Whether the step may be taken
		 */
		bool SupportAllows(const FIntVector& To, const FIntVector& Step, int32 Gap, int32 MaxGap, int32& OutGap)
		{
			OutGap = 0;
			if (Params.SupportCells <= 0 || IsGroundedCell(To))
			{
				return true;
			}
			if (Step.Z > 0)
			{
				return false;
			}
			OutGap = Gap + (Step.Z == 0 ? 1 : 0);
			return OutGap <= MaxGap;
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
	 * A shortest path from the start to a cell through the reached cells that obeys the step rules: a breadth-first search
	 * over (cell, rise run, fall run, gap run), the steps directed as the flood takes them.
	 * @param OutTooLarge Set when the states would pass MaxPathStates (no path is taken then)
	 * @return The path, start first; empty if the cell cannot be reached that way or the states are too many
	 */
	TArray<FIntVector> ShortestPath(FCells& Cells, const TMap<FIntVector, TArray<FLabel, TInlineAllocator<1>>>& Reached, const FIntVector& Start,
		const FLabel& StartLabel, const FIntVector& Goal, int32 MaxRise, int32 MaxFall, int32 MaxGap, bool& OutTooLarge)
	{
		TArray<FIntVector> Path;
		OutTooLarge = false;
		const int64 Rises = MaxRise > 0 ? MaxRise + 1 : 1;
		const int64 Falls = MaxFall > 0 ? MaxFall + 1 : 1;
		const int64 Gaps = Cells.Params.SupportCells > 0 ? MaxGap + 1 : 1;
		const int64 States = static_cast<int64>(Reached.Num()) * Rises * Falls * Gaps;
		if (States > MaxPathStates)
		{
			OutTooLarge = true;
			return Path;
		}
		// Each reached cell an index; a state is ((index x Rises + rise) x Falls + fall) x Gaps + gap
		TMap<FIntVector, int32> IndexOf;
		IndexOf.Reserve(Reached.Num());
		TArray<FIntVector> CellOf;
		CellOf.Reserve(Reached.Num());
		for (const auto& Entry : Reached)
		{
			IndexOf.Add(Entry.Key, CellOf.Num());
			CellOf.Add(Entry.Key);
		}
		const int32* StartIndex = IndexOf.Find(Start);
		if (!StartIndex)
		{
			return Path;
		}
		const int32 PerCell = static_cast<int32>(Rises * Falls * Gaps);
		const int32 FallGaps = static_cast<int32>(Falls * Gaps);
		const int32 GapCount = static_cast<int32>(Gaps);
		const bool bSinceGrounded = Cells.FallSinceGrounded();
		TArray<int32> Parent;
		Parent.Init(INDEX_NONE, static_cast<int32>(States));
		const int32 StartState = *StartIndex * PerCell + StartLabel.Gap;
		Parent[StartState] = StartState;
		TArray<int32> Queue;
		Queue.Add(StartState);
		int32 Found = INDEX_NONE;
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 State = Queue[Head];
			const FIntVector Cell = CellOf[State / PerCell];
			if (Cell == Goal)
			{
				Found = State;
				break;
			}
			const int32 Rise = (State % PerCell) / FallGaps;
			const int32 Fall = (State % FallGaps) / GapCount;
			const int32 Gap = State % GapCount;
			for (const FIntVector& Step : Steps)
			{
				const int32* Next = IndexOf.Find(Cell + Step);
				int32 NextRiseRun = 0;
				int32 NextFallRun = 0;
				int32 NextGap = 0;
				if (!Next || !NextRise(Rise, Step, MaxRise, NextRiseRun) || (!bSinceGrounded && !NextFall(Fall, Step, MaxFall, NextFallRun))
					|| !Cells.SupportAllows(Cell + Step, Step, Gap, MaxGap, NextGap)
					|| (bSinceGrounded && !NextFallSinceGrounded(Fall, Step, MaxFall, Cells.IsGroundedCell(Cell + Step), NextFallRun)))
				{
					continue;
				}
				const int32 NextState = *Next * PerCell + NextRiseRun * FallGaps + NextFallRun * GapCount + NextGap;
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
			Path.Add(CellOf[State / PerCell]);
			if (State == StartState)
			{
				break;
			}
		}
		Algo::Reverse(Path);
		return Path;
	}

	/**
	 * The longest unbroken run of steps down on a path (a level or upward step ends it) that ends on or passes through a
	 * cell that is not grounded; every run counts without the support rule. With the fall counted since the last grounded
	 * cell, the most steps down between two grounded cells of the path (level steps over air between them kept).
	 */
	int32 LongestFall(FCells& Cells, const TArray<FIntVector>& Path)
	{
		const bool bSupport = Cells.Params.SupportCells > 0;
		int32 Longest = 0;
		if (Cells.FallSinceGrounded())
		{
			int32 Since = 0;
			for (int32 Index = 1; Index < Path.Num(); ++Index)
			{
				if (Path[Index].Z < Path[Index - 1].Z)
				{
					Longest = FMath::Max(Longest, ++Since);
				}
				if (Cells.IsGroundedCell(Path[Index]))
				{
					Since = 0;
				}
			}
			return Longest;
		}
		int32 Run = 0;
		bool bLoose = false;
		for (int32 Index = 1; Index < Path.Num(); ++Index)
		{
			if (Path[Index].Z < Path[Index - 1].Z)
			{
				if (Run == 0)
				{
					bLoose = !bSupport || !Cells.IsGroundedCell(Path[Index - 1]);
				}
				++Run;
				bLoose = bLoose || !bSupport || !Cells.IsGroundedCell(Path[Index]);
				if (bLoose)
				{
					Longest = FMath::Max(Longest, Run);
				}
			}
			else
			{
				Run = 0;
				bLoose = false;
			}
		}
		return Longest;
	}
}

FVoxelCaveRouteResult FVoxelCaveRoute::Search(const FVoxelCaveRouteParams& InParams, TFunctionRef<bool(const FIntVector&)> IsOpen,
	TFunction<bool(const FIntVector&)> IsGoal, TFunction<bool(const FIntVector&)> IsNoFloor)
{
	using namespace VoxelCaveRouteSearch;
	// The rise and fall limits no longer than the box is tall
	FVoxelCaveRouteParams Params = InParams;
	const int32 BoxHeight = FMath::Max(1, Params.BoxMax.Z - Params.BoxMin.Z);
	const int32 MaxRise = FMath::Clamp(Params.MaxRiseCells, 0, BoxHeight);
	const int32 MaxFall = FMath::Clamp(Params.MaxFallCells, 0, BoxHeight);
	const int32 MaxGap = FMath::Clamp(Params.MaxGapCells, 1, FMath::Max(1, Params.BoxMax.X - Params.BoxMin.X));
	Params.SupportCells = FMath::Max(0, Params.SupportCells);
	const bool bSupport = Params.SupportCells > 0;

	FVoxelCaveRouteResult Result;
	FCells Cells(Params, IsOpen);
	Cells.IsNoFloor = &IsNoFloor;
	const bool bSinceGrounded = Cells.FallSinceGrounded();
	FIntVector Start;
	if (!FindStart(Cells, FMath::Max(0, Params.StartSnapCells), Start))
	{
		return Result;
	}
	Result.bStartFound = true;
	Result.Start = Start;
	Result.Deepest = Start;
	// Without the rule every reached cell may end the search; with it only a grounded one
	auto MayEnd = [&Cells, bSupport](const FIntVector& Cell) { return !bSupport || Cells.IsGroundedCell(Cell); };
	bool bDeepestFound = MayEnd(Start);

	// The reached cells, each with the labels (rise, fall and gap runs) no other label of the cell covers. A start that is
	// not grounded may only drop until a grounded cell: its gap count starts full
	FLabel StartLabel;
	StartLabel.Gap = bSupport && !Cells.IsGroundedCell(Start) ? MaxGap : 0;
	TMap<FIntVector, TArray<FLabel, TInlineAllocator<1>>> Reached;
	Reached.Add(Start).Add(StartLabel);
	Result.Reached = 1;
	Result.Grounded = bSupport && Cells.IsGroundedCell(Start) ? 1 : 0;
	if (IsGoal && MayEnd(Start) && IsGoal(Start))
	{
		Result.bGoalReached = true;
	}

	TArray<FNode> Queue;
	int64 Order = 0;
	Queue.HeapPush(FNode{ Start, StartLabel, Order++ }, FLower());
	while (!Result.bGoalReached && Queue.Num() > 0)
	{
		if (Result.NodesPopped >= Params.MaxNodes)
		{
			Result.bCapped = true;
			break;
		}
		FNode Node;
		Queue.HeapPop(Node, FLower());
		// A label covered by a later one waits in the queue still: it is passed over
		if (!Reached.FindChecked(Node.Cell).Contains(Node.Label))
		{
			continue;
		}
		++Result.NodesPopped;
		for (const FIntVector& Step : Steps)
		{
			const FIntVector Next = Node.Cell + Step;
			FLabel Label;
			// The consecutive fall is checked before the cell is asked, as it always was; the fall since the ground needs
			// the cell's grounded state, so it is checked after the cell is known passable
			if (!NextRise(Node.Label.Rise, Step, MaxRise, Label.Rise) || (!bSinceGrounded && !NextFall(Node.Label.Fall, Step, MaxFall, Label.Fall)))
			{
				continue;
			}
			TArray<FLabel, TInlineAllocator<1>>* Known = Reached.Find(Next);
			if (!Known && (!Cells.InBox(Next) || !Cells.IsPassable(Next)))
			{
				continue;
			}
			if (!Cells.SupportAllows(Next, Step, Node.Label.Gap, MaxGap, Label.Gap))
			{
				continue;
			}
			if (bSinceGrounded && !NextFallSinceGrounded(Node.Label.Fall, Step, MaxFall, Cells.IsGroundedCell(Next), Label.Fall))
			{
				continue;
			}
			if (Known)
			{
				if (Known->ContainsByPredicate([&Label](const FLabel& Other) { return Other.Covers(Label); }))
				{
					continue;
				}
				Known->RemoveAll([&Label](const FLabel& Other) { return Label.Covers(Other); });
				Known->Add(Label);
			}
			else
			{
				Reached.Add(Next).Add(Label);
				++Result.Reached;
				const bool bEnds = MayEnd(Next);
				Result.Grounded += bSupport && bEnds ? 1 : 0;
				if (bEnds && (!bDeepestFound || Next.Z < Result.Deepest.Z))
				{
					Result.Deepest = Next;
					bDeepestFound = true;
				}
				if (bEnds && IsGoal && IsGoal(Next))
				{
					Result.Deepest = Next;
					Result.bGoalReached = true;
					break;
				}
			}
			Queue.HeapPush(FNode{ Next, Label, Order++ }, FLower());
		}
	}
	if (Result.bGoalReached)
	{
		Result.bCapped = false;
	}
	if (!bDeepestFound)
	{
		Result.Deepest = Result.Start;
	}
	Result.Path = ShortestPath(Cells, Reached, Result.Start, StartLabel, Result.Deepest, MaxRise, MaxFall, MaxGap, Result.bPathTooLarge);
	Result.LongestFallCells = LongestFall(Cells, Result.Path);
	return Result;
}

bool FVoxelCaveRoute::IsGrounded(const FIntVector& Cell, int32 Clearance, int32 SupportCells, TFunctionRef<bool(const FIntVector&)> IsOpen)
{
	for (int32 Below = 1; Below <= SupportCells; ++Below)
	{
		if (!IsOpen(Cell - FIntVector(0, 0, FMath::Max(0, Clearance) + Below)))
		{
			return true;
		}
	}
	return false;
}

FVoxelCaveRouteResult FVoxelCaveRoute::SearchFromStarts(const FVoxelCaveRouteParams& Params, TConstArrayView<FIntVector> Starts, int32 LeaveCells,
	TFunctionRef<bool(const FIntVector&)> IsOpen, TFunctionRef<bool(const FIntVector&)> IsGoal, int32& OutStartIndex)
{
	OutStartIndex = INDEX_NONE;
	FVoxelCaveRouteResult Kept;
	int32 Popped = 0;
	for (int32 Index = 0; Index < Starts.Num(); ++Index)
	{
		const FIntVector Origin = Starts[Index];
		FVoxelCaveRouteResult Result = Search(Params, [&IsOpen, Origin](const FIntVector& Cell) { return IsOpen(Cell + Origin); },
			[&IsGoal, Origin](const FIntVector& Cell) { return IsGoal(Cell + Origin); });
		Popped += Result.NodesPopped;
		// From the start's frame to the starts' frame
		Result.Start += Origin;
		Result.Deepest += Origin;
		for (FIntVector& Cell : Result.Path)
		{
			Cell += Origin;
		}
		const bool bLeaves = Result.bStartFound && (Result.bGoalReached || Result.Start.Z - Result.Deepest.Z >= LeaveCells);
		// Kept when it leaves; else the deepest so far: a start found before none, then the least Z, the first on a tie
		const bool bDeeper = OutStartIndex == INDEX_NONE
			|| (Result.bStartFound && (!Kept.bStartFound || Result.Deepest.Z < Kept.Deepest.Z));
		if (bLeaves || bDeeper)
		{
			Kept = MoveTemp(Result);
			OutStartIndex = Index;
		}
		if (bLeaves)
		{
			break;
		}
	}
	Kept.NodesPopped = Popped;
	return Kept;
}

TArray<FIntVector> FVoxelCaveRoute::CapsuleCells(double RadiusUU, double HalfHeightUU, double GridUU)
{
	TArray<FIntVector> Cells;
	Cells.Add(FIntVector::ZeroValue);
	if (!(GridUU > 0.0))
	{
		return Cells;
	}
	const double Radius = FMath::Max(0.0, RadiusUU);
	const double HalfHeight = FMath::Max(Radius, HalfHeightUU);
	// The capsule stands on the cell's bottom face (Z -Grid/2 from its centre): its caps' centres a radius in from either end
	const double Bottom = -0.5 * GridUU;
	const double LowZ = Bottom + Radius;
	const double HighZ = Bottom + 2.0 * HalfHeight - Radius;
	const int32 Side = FMath::FloorToInt(Radius / GridUU);
	const int32 Lowest = FMath::CeilToInt(Bottom / GridUU);
	const int32 Highest = FMath::FloorToInt((Bottom + 2.0 * HalfHeight) / GridUU);
	for (int32 Z = Lowest; Z <= Highest; ++Z)
	{
		const double CentreZ = Z * GridUU;
		// The distance along the axis from the centre's height to the segment between the caps' centres
		const double DZ = CentreZ < LowZ ? LowZ - CentreZ : CentreZ > HighZ ? CentreZ - HighZ : 0.0;
		for (int32 Y = -Side; Y <= Side; ++Y)
		{
			for (int32 X = -Side; X <= Side; ++X)
			{
				const double DX = X * GridUU;
				const double DY = Y * GridUU;
				if ((X != 0 || Y != 0 || Z != 0) && DX * DX + DY * DY + DZ * DZ <= Radius * Radius)
				{
					Cells.Add(FIntVector(X, Y, Z));
				}
			}
		}
	}
	return Cells;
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
