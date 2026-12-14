// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "VoxelHydrology.h"

/**
 * The hydrology survey's numbers at the ravines (voxel.Water.Hydrology.Survey on a world with ravines; D238): how the
 * descents came onto a ravine's line and how each run on one ended, read from the descents as the generator made them.
 * Nothing here changes what a world generates.
 */
namespace VoxelHydrologyRavineSurvey
{
	/** What the survey reads of a ravine a descent followed */
	struct FRavineFacts
	{
		/** The ravine's length along its line, uu */
		double Length = 0.0;

		/** Its outer half width (the floor's and the wall's), uu */
		double OuterHalfWidth = 0.0;

		/** The hydrology cell of its lower end: the last of the cells a descent walks down its line (VoxelHydrologyRavines::FRavineCells) */
		FIntPoint LastCell = FIntPoint::ZeroValue;
	};

	/** The survey's counts of the descents that came onto a ravine's line, and of their runs on it */
	struct FRavineDescentCounts
	{
		/** The descents with at least one cell on a ravine's line */
		int32 Descents = 0;

		/**
		 * Each run (a descent's cells on one ravine's line) by where it came onto the line, from its first cell's arc: at
		 * the head (the arc under the ravine's outer half width), at the mouth (within the outer half width of its end) or
		 * from the side (the rest)
		 */
		int32 Head = 0;
		int32 Side = 0;
		int32 Mouth = 0;

		/**
		 * Each run by how it ended: at the ravine's end's cell, the descent going on from it; in the sea; in a valley
		 * river; at the longest river or a cell the descent had been on (the descent's end TooLong); onto a lower ravine
		 * across its line; otherwise (none expected; a ravine the survey could not read is counted here too)
		 */
		int32 EndedAtEnd = 0;
		int32 EndedInSea = 0;
		int32 EndedInValleyRiver = 0;
		int32 EndedAtCap = 0;
		int32 EndedOntoRavine = 0;
		int32 EndedOtherwise = 0;

		/**
		 * Adds a descent: nothing when it has no cell on a ravine's line.
		 * @param Trace The descent
		 * @param Facts Reads a ravine by its seed: false when no kept ravine has that seed
		 */
		void Add(const FVoxelHydrologyTrace& Trace, TFunctionRef<bool(const FIntPoint& Seed, FRavineFacts& OutFacts)> Facts)
		{
			const int32 Num = Trace.Cells.Num();
			if (Trace.Ravines.Num() == 0 || Trace.RavineOf.Num() != Num)
			{
				return;
			}
			bool bOnLine = false;
			for (int32 Ravine = 0; Ravine < Trace.Ravines.Num(); ++Ravine)
			{
				// The run: the descent's cells on this ravine's line, from the first to the last
				int32 First = INDEX_NONE, Last = INDEX_NONE;
				for (int32 Index = 0; Index < Num; ++Index)
				{
					if (Trace.RavineOf[Index] == Ravine)
					{
						First = First == INDEX_NONE ? Index : First;
						Last = Index;
					}
				}
				if (First == INDEX_NONE)
				{
					// Followed with no cell kept on its line (its first cell was one the descent had been on): not a run
					continue;
				}
				bOnLine = true;
				FRavineFacts Read;
				if (!Facts(Trace.Ravines[Ravine], Read))
				{
					++EndedOtherwise;
					continue;
				}
				const double Arc = Trace.RavineArc.IsValidIndex(First) ? Trace.RavineArc[First] : 0.0;
				if (Arc < Read.OuterHalfWidth)
				{
					++Head;
				}
				else if (Read.Length - Arc <= Read.OuterHalfWidth)
				{
					++Mouth;
				}
				else
				{
					++Side;
				}

				// How it ended: where the descent itself ended, on the run's last cell; else at the ravine's end (its end's
				// cell is the run's last, or the next cell when a lower ravine's line starts there); else onto a lower
				// ravine whose line starts within two cells of the run's last
				const bool bDescentEnds = Last == Num - 1;
				if (bDescentEnds && Trace.End == EVoxelHydrologyEnd::Sea)
				{
					++EndedInSea;
				}
				else if (bDescentEnds && Trace.End == EVoxelHydrologyEnd::ValleyRiver)
				{
					++EndedInValleyRiver;
				}
				else if (bDescentEnds && Trace.End == EVoxelHydrologyEnd::TooLong)
				{
					++EndedAtCap;
				}
				else if (Trace.Cells[Last] == Read.LastCell || (Last + 1 < Num && Trace.Cells[Last + 1] == Read.LastCell))
				{
					++EndedAtEnd;
				}
				else
				{
					bool bOnto = false;
					for (int32 Index = Last + 1; Index < FMath::Min(Last + 3, Num) && !bOnto; ++Index)
					{
						bOnto = Trace.RavineOf[Index] != INDEX_NONE && Trace.RavineOf[Index] != Ravine;
					}
					++(bOnto ? EndedOntoRavine : EndedOtherwise);
				}
			}
			Descents += bOnLine ? 1 : 0;
		}
	};
}
