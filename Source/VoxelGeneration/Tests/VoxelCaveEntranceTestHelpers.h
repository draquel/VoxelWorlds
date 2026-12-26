// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The cave entrance tests' shared helpers (VoxelCaveEntranceTests.cpp, VoxelCaveEntranceRuleTests.cpp,
// VoxelCaveEntranceFloorTests.cpp): the window of
// cells, the failure collector, the entrance world with its store and a CPU generator, the voxel grid, and the chunks
// generated with the store and without it.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "HAL/PlatformTime.h"
#include "IVoxelWorldMode.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelConditioningLine.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

namespace VoxelCaveEntranceTestUtil
{
	using namespace VoxelGenerationTestRequests;
	using EReject = EVoxelCaveEntranceReject;
	using FCellRef = TSharedPtr<const FVoxelCaveEntranceCell>;

	/** The least sites a window must hold for a test that walks them to mean anything */
	inline constexpr int32 MinSites = 20;

	/** Collects failures and reports the first few, so that a broken rule does not flood the log */
	struct FFailures
	{
		FAutomationTestBase& Test;
		int32 Count = 0;

		explicit FFailures(FAutomationTestBase& InTest) : Test(InTest) {}

		void Add(const FString& Message)
		{
			if (Count++ < 25)
			{
				Test.AddError(Message);
			}
		}

		void Expect(bool bCondition, const FString& Message)
		{
			if (!bCondition)
			{
				Add(Message);
			}
		}
	};

	/** Every cell of a window, computed in parallel (the rule is safe on any thread) */
	inline TArray<FCellRef> ComputeWindow(const FVoxelCaveEntranceContext& Context, const FIntPoint& Min, int32 NX, int32 NY)
	{
		TArray<FCellRef> Cells;
		Cells.SetNum(NX * NY);
		ParallelFor(NX * NY, [&](int32 Index)
		{
			Cells[Index] = FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(Min.X + Index % NX, Min.Y + Index / NX));
		}, EParallelForFlags::Unbalanced);
		return Cells;
	}

	inline int32 CountSites(const TArray<FCellRef>& Cells)
	{
		int32 Sites = 0;
		for (const FCellRef& Cell : Cells)
		{
			Sites += Cell->bHasSite ? 1 : 0;
		}
		return Sites;
	}

	/** The main window: 20 by 20 cells of 300 m about the origin (6 by 6 km) */
	inline const FIntPoint WindowMin(-10, -10);
	inline constexpr int32 WindowCells = 20;

	/** The cells of the main window on MakeEntranceWorld's plane with the default settings, held as pure data */
	struct FMainWindow
	{
		/** The window's cells, WindowCells square from WindowMin, in ComputeWindow's order */
		TArray<FCellRef> Cells;
		/** The Describe of the settings the cells were computed with */
		FString Describe;
		/** The noise seed of the world the cells were computed in */
		int32 Seed = 0;
		/** The seconds the one computation took */
		double Seconds = 0.0;
	};

	/**
	 * The main window computed from a context the function builds itself and frees.
	 * @param bRefusePockets The context's bRefusePockets
	 * @return The window
	 */
	inline FMainWindow ComputeMainWindow(bool bRefusePockets)
	{
		FMainWindow Result;
		const double Start = FPlatformTime::Seconds();
		FHeldWorld World = MakeEntranceWorld();
		FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
		Context.bRefusePockets = bRefusePockets;
		Result.Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
		Result.Describe = Context.Settings.Describe();
		Result.Seed = Context.Noise.Seed;
		Result.Seconds = FPlatformTime::Seconds() - Start;
		return Result;
	}

	/**
	 * The main window (WindowMin, WindowCells square) of MakeEntranceWorld's plane with the default settings and no
	 * conditioning, computed once per process from a context the function builds itself and frees, with the pocket refusal
	 * (the default) or without it. The cache holds the cells (shared, immutable data), the context's settings description
	 * and the seed, no world and no object, so that a test may read it whenever it runs; the automation framework runs the
	 * tests on the game thread, one at a time. A user asserts Describe and Seed against its own context before it reads a cell.
	 * @param bRefusePockets Which of the two windows: the context's bRefusePockets
	 * @return The cached window
	 */
	inline const FMainWindow& MainWindow(bool bRefusePockets = true)
	{
		if (bRefusePockets)
		{
			static const FMainWindow Refused = ComputeMainWindow(true);
			return Refused;
		}
		static const FMainWindow Kept = ComputeMainWindow(false);
		return Kept;
	}

	/**
	 * The cached main window's cells, after checking that the context a test holds is the one they came from: the window
	 * computed with the context's bRefusePockets.
	 * @param Test The test that reports a mismatch
	 * @param Context The test's own context on MakeEntranceWorld with the default settings and no conditioning
	 * @return The window's cells (an empty array when the context differs)
	 */
	inline TArray<FCellRef> MainWindowCells(FAutomationTestBase& Test, const FVoxelCaveEntranceContext& Context)
	{
		const FMainWindow& Window = MainWindow(Context.bRefusePockets);
		const bool bSame = Window.Describe == Context.Settings.Describe() && Window.Seed == Context.Noise.Seed;
		Test.TestTrue(TEXT("the cached main window was computed with this context's settings and seed"), bSame);
		return bSame ? Window.Cells : TArray<FCellRef>();
	}

	// The rule's hash as the plan writes it, kept apart from the implementation's so that each checks the other
	inline uint32 Mix(uint32 H)
	{
		H ^= H >> 16;
		H *= 0x7feb352du;
		H ^= H >> 15;
		H *= 0x846ca68bu;
		H ^= H >> 16;
		return H;
	}

	inline uint32 CellHash(int32 Seed, int32 CX, int32 CY, uint32 Salt)
	{
		return Mix(Mix(Mix(static_cast<uint32>(Seed) ^ (Salt * 0x9E3779B9u)) ^ (static_cast<uint32>(CX) * 0x85EBCA6Bu)) ^ (static_cast<uint32>(CY) * 0xC2B2AE35u));
	}

	inline float U01(uint32 H)
	{
		return static_cast<float>(H >> 8) * (1.0f / 16777216.0f);
	}

	/** A candidate's place in its cell, from the plan's formula */
	inline FVector2D CandidatePoint(int32 Seed, const FIntPoint& Cell, int32 K, double CellSize)
	{
		const uint32 H = CellHash(Seed, Cell.X, Cell.Y, 11u + 101u * static_cast<uint32>(K));
		return FVector2D((Cell.X + 0.1 + 0.8 * U01(Mix(H ^ 0x3C6EF372u))) * CellSize, (Cell.Y + 0.1 + 0.8 * U01(Mix(H ^ 0xA54FF53Au))) * CellSize);
	}

	/** The rejects of a candidate's column or of the cell's probability, given before any walk */
	inline bool IsColumnReject(EReject Reject)
	{
		return Reject == EReject::Probability || Reject == EReject::UnderWater || Reject == EReject::WaterBody
			|| Reject == EReject::Conditioning || Reject == EReject::Slope;
	}

	/** The rejects of a walk (Pocket: the candidate was walked and arrived, every arrival a pocket) */
	inline bool IsWalkReject(EReject Reject)
	{
		return Reject == EReject::Surfaced || Reject == EReject::TooLong || Reject == EReject::Floor || Reject == EReject::ShallowStep
			|| Reject == EReject::NoFloor || Reject == EReject::Pocket;
	}

	/** How many rejects there are */
	inline constexpr int32 NumRejects = static_cast<int32>(EReject::Pocket) + 1;

	inline const TCHAR* RejectName(EReject Reject)
	{
		static const TCHAR* Names[] = { TEXT("None"), TEXT("Probability"), TEXT("UnderWater"), TEXT("WaterBody"), TEXT("Conditioning"),
			TEXT("Slope"), TEXT("Surfaced"), TEXT("TooLong"), TEXT("Floor"), TEXT("ShallowStep"), TEXT("NoFloor"), TEXT("Pocket") };
		static_assert(UE_ARRAY_COUNT(Names) == NumRejects, "a name for every reject");
		const int32 Index = static_cast<int32>(Reject);
		return Index < UE_ARRAY_COUNT(Names) ? Names[Index] : TEXT("?");
	}

	inline const FVoxelConditioning* ConditioningOf(const FVoxelCaveEntranceContext& Context)
	{
		return Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	}

	/** A column's ground as the rule defines it: the relief's top where the world has the relief, the generated height elsewhere */
	inline double GroundAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		const IVoxelWorldMode& Mode = *Context.WorldMode;
		if (Mode.GetRelief3D())
		{
			return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Context.VoxelSize, Context.Noise, ConditioningOf(Context), Context.Water, Context.GridOrigin.Z).Z;
		}
		return FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(X, Y, 0.0), Context.Noise, ConditioningOf(Context)).Position.Z;
	}

	/** The generated height of a column */
	inline double HeightAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		return FVoxelSurfaceQuery::GetGeneratedSurface(*Context.WorldMode, FVector(X, Y, 0.0), Context.Noise, ConditioningOf(Context)).Position.Z;
	}

	/** Whether a position is solid, without the caves or with them */
	inline bool IsSolidAt(const FVoxelCaveEntranceContext& Context, const FVector& Position, bool bCaves)
	{
		return FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, Position, Context.VoxelSize, Context.Noise, ConditioningOf(Context),
			bCaves ? Context.Caves : nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
	}

	/** The ground's slope at a column as the rule takes it: central differences two voxels either way */
	inline float SlopeAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		const double D = 2.0 * Context.VoxelSize;
		const FVector2D Grad((GroundAt(Context, X + D, Y) - GroundAt(Context, X - D, Y)) / (2.0 * D),
			(GroundAt(Context, X, Y + D) - GroundAt(Context, X, Y - D)) / (2.0 * D));
		return FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Grad.Size())));
	}

	/** How many candidates of a window ended with each reject, as a line for the log */
	inline FString DescribeRejects(const TArray<FCellRef>& Cells)
	{
		int32 Counts[NumRejects] = {};
		for (const FCellRef& Cell : Cells)
		{
			for (const EReject Reject : Cell->CandidateRejects)
			{
				++Counts[FMath::Min(static_cast<int32>(Reject), NumRejects - 1)];
			}
		}
		FString Out;
		for (int32 Index = 0; Index < NumRejects; ++Index)
		{
			Out += FString::Printf(TEXT("%s%s %d"), Index ? TEXT(", ") : TEXT(""), RejectName(static_cast<EReject>(Index)), Counts[Index]);
		}
		return Out;
	}

	/** The sites' lengths and arrival depths (median, 90th percentile, most) and their candidates, as a line for the log */
	inline FString DescribeSites(const TArray<FCellRef>& Cells)
	{
		TArray<float> Lengths;
		TArray<float> Depths;
		int32 FirstCandidate = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (Cell->bHasSite)
			{
				Lengths.Add(Cell->Site.Length);
				Depths.Add(Cell->Site.ArrivalDepth);
				FirstCandidate += Cell->Site.Candidate == 0 ? 1 : 0;
			}
		}
		if (Lengths.Num() == 0)
		{
			return TEXT("no site");
		}
		Lengths.Sort();
		Depths.Sort();
		auto At = [](const TArray<float>& Values, double Share) { return Values[FMath::Min(Values.Num() - 1, FMath::FloorToInt32(Share * Values.Num()))]; };
		return FString::Printf(TEXT("length median %.1f, P90 %.1f, most %.1f; arrival depth median %.1f, P90 %.1f, most %.1f; %d sites at candidate 0"),
			At(Lengths, 0.5), At(Lengths, 0.9), Lengths.Last(), At(Depths, 0.5), At(Depths, 0.9), Depths.Last(), FirstCandidate);
	}

	/**
	 * The site is the first in the rule's order whose walk reached: the valid candidates (no column, probability or slope
	 * reject) from the steepest down, ties by the lower k, recomputed from the cell's slopes and rejects. Those before the
	 * site were walked and failed; those after were not walked.
	 */
	inline void CheckOrder(FFailures& Failures, const FVoxelCaveEntranceCell& Cell, int32 Candidates, const FString& Label)
	{
		if (Cell.CandidateRejects.Num() != Candidates || Cell.CandidateSlopes.Num() != Candidates)
		{
			Failures.Add(FString::Printf(TEXT("%s: %d rejects and %d slopes for %d candidates"), *Label, Cell.CandidateRejects.Num(), Cell.CandidateSlopes.Num(), Candidates));
			return;
		}
		TArray<int32> Valid;
		for (int32 K = 0; K < Candidates; ++K)
		{
			if (!IsColumnReject(Cell.CandidateRejects[K]))
			{
				Valid.Add(K);
			}
		}
		Valid.Sort([&Cell](int32 A, int32 B)
		{
			return Cell.CandidateSlopes[A] > Cell.CandidateSlopes[B] || (Cell.CandidateSlopes[A] == Cell.CandidateSlopes[B] && A < B);
		});
		bool bReached = false;
		for (const int32 K : Valid)
		{
			const EReject Reject = Cell.CandidateRejects[K];
			if (bReached)
			{
				Failures.Expect(Reject == EReject::None, FString::Printf(TEXT("%s: candidate %d after the site is %s, not None"), *Label, K, RejectName(Reject)));
			}
			else if (Reject == EReject::None)
			{
				bReached = true;
				Failures.Expect(Cell.bHasSite && Cell.Site.Candidate == K,
					FString::Printf(TEXT("%s: candidate %d is the first in order not dropped, the site is %d (has site %d)"), *Label, K, Cell.Site.Candidate, Cell.bHasSite));
			}
			else
			{
				Failures.Expect(IsWalkReject(Reject), FString::Printf(TEXT("%s: candidate %d before the site is %s"), *Label, K, RejectName(Reject)));
			}
		}
		Failures.Expect(bReached == Cell.bHasSite, FString::Printf(TEXT("%s: a site %d against a candidate in order that reached %d"), *Label, Cell.bHasSite, bReached));
		if (Cell.bHasSite)
		{
			Failures.Expect(Cell.CandidateSlopes.IsValidIndex(Cell.Site.Candidate) && Cell.CandidateSlopes[Cell.Site.Candidate] == Cell.Site.SlopeDegrees,
				FString::Printf(TEXT("%s: the site's slope %.4f is not its candidate's"), *Label, Cell.Site.SlopeDegrees));
		}
	}

	/** The world position of the grid voxel nearest a position (VoxelCaveEntranceLattice) */
	inline FVector LatticePoint(const FVoxelCaveEntranceContext& Context, const FVector& Position)
	{
		return VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize,
			VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Position));
	}

	/** Every invariant of the rule on one cell (its order, and its site's mouth, walk and arrival) */
	inline void CheckCell(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceCell& Cell, const FString& Prefix)
	{
		const FVoxelCaveEntranceSettings& S = Context.Settings;
		const FString Label = FString::Printf(TEXT("%s cell (%d, %d)"), *Prefix, Cell.Cell.X, Cell.Cell.Y);
		CheckOrder(Failures, Cell, S.Candidates, Label);
		if (!Cell.bHasSite)
		{
			return;
		}
		const FVoxelCaveEntranceSite& Site = Cell.Site;
		const double R = 0.5 * S.Width;
		Failures.Expect(Site.Cell == Cell.Cell, FString::Printf(TEXT("%s: the site's cell differs"), *Label));
		Failures.Expect(FVoxelCaveEntrances::CellAt(S, Site.Mouth.X, Site.Mouth.Y) == Cell.Cell, FString::Printf(TEXT("%s: the mouth lies outside the cell"), *Label));

		// The mouth: on the ground, its column passing the rules, its slope in the range
		const double Ground = GroundAt(Context, Site.Mouth.X, Site.Mouth.Y);
		Failures.Expect(FMath::Abs(Ground - Site.Mouth.Z) < 1.0e-3, FString::Printf(TEXT("%s: the mouth's Z %.3f is not the ground %.3f"), *Label, Site.Mouth.Z, Ground));
		const FString Column = FVoxelCaveEntrances::ProbeColumn(Context, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z);
		Failures.Expect(Column.IsEmpty(), FString::Printf(TEXT("%s: the mouth's column fails: %s"), *Label, *Column));
		const float Slope = SlopeAt(Context, Site.Mouth.X, Site.Mouth.Y);
		Failures.Expect(FMath::Abs(Slope - Site.SlopeDegrees) < 1.0e-3f, FString::Printf(TEXT("%s: the slope %.4f is not the ground's %.4f"), *Label, Site.SlopeDegrees, Slope));
		Failures.Expect(Site.SlopeDegrees >= S.SlopeMin && Site.SlopeDegrees <= S.SlopeMax, FString::Printf(TEXT("%s: the slope %.2f is outside the range"), *Label, Site.SlopeDegrees));
		Failures.Expect(Site.HeadingDegrees >= 0.0f && Site.HeadingDegrees < 360.0f, FString::Printf(TEXT("%s: the heading %.2f is outside [0, 360)"), *Label, Site.HeadingDegrees));

		// The walk's geometry: the lifted mouth, then steps of 150 descending at the set angle
		const TArray<FVector>& P = Site.Points;
		if (P.Num() < 2)
		{
			Failures.Add(FString::Printf(TEXT("%s: %d points"), *Label, P.Num()));
			return;
		}
		Failures.Expect(P[0].Equals(Site.Mouth + FVector(0.0, 0.0, R), 1.0e-6), FString::Printf(TEXT("%s: the first point is not the mouth lifted by the radius"), *Label));
		for (int32 Index = 1; Index < P.Num(); ++Index)
		{
			const FVector From = Index == 1 ? Site.Mouth : P[Index - 1];
			const FVector Delta = P[Index] - From;
			const double Length = Delta.Size();
			const double Angle = FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(-Delta.Z / FMath::Max(Length, 1.0e-9), -1.0, 1.0)));
			Failures.Expect(FMath::Abs(Length - VoxelCaveEntranceRules::StepLength) < 0.01,
				FString::Printf(TEXT("%s: step %d is %.4f long"), *Label, Index, Length));
			Failures.Expect(FMath::Abs(Angle - S.DescentAngle) < 0.01, FString::Printf(TEXT("%s: step %d descends at %.4f degrees"), *Label, Index, Angle));
		}
		Failures.Expect(Site.Heading >= 0 && Site.Heading < S.Headings, FString::Printf(TEXT("%s: the heading index %d is outside the settings' %d"), *Label, Site.Heading, S.Headings));
		if (!Site.bThroughFloor)
		{
			Failures.Expect(Site.Arrival == P.Last(), FString::Printf(TEXT("%s: the arrival is not the last point"), *Label));
		}
		else
		{
			// A grid voxel under the tube's floor within half a step past the last point (an opening at the step or at the
			// middle after it), at the centre line or half the radius to a side: the voxel nearest the point half a voxel under
			// the floor, or one under it where the tube carves that one
			const double V = Context.VoxelSize;
			const double Below = P.Last().Z - Site.Arrival.Z;
			const double Away = FVector2D::Distance(FVector2D(P.Last()), FVector2D(Site.Arrival));
			const double HalfStep = 0.5 * VoxelCaveEntranceRules::StepLength;
			Failures.Expect(Site.Arrival.Equals(LatticePoint(Context, Site.Arrival), 1.0e-3),
				FString::Printf(TEXT("%s: the arrival through the floor %s is not a grid voxel"), *Label, *Site.Arrival.ToString()));
			Failures.Expect(Below >= R * FMath::Sqrt(0.75) - 1.0e-3 && Below <= R + 2.0 * V + HalfStep + 1.0e-3,
				FString::Printf(TEXT("%s: the arrival through the floor lies %.2f under the last point"), *Label, Below));
			Failures.Expect(Away <= HalfStep + 0.5 * R + V + 1.0e-3, FString::Printf(TEXT("%s: the arrival through the floor lies %.2f across from the last point"), *Label, Away));
		}
		Failures.Expect(Site.Length <= S.MaxLength + 1.0f, FString::Printf(TEXT("%s: the length %.1f is over the longest %.1f plus 1"), *Label, Site.Length, S.MaxLength));
		Failures.Expect(FMath::IsNearlyEqual(Site.Length, VoxelCaveEntranceRules::StepLength * (P.Num() - 1), 1.0e-3f),
			FString::Printf(TEXT("%s: the length %.1f is not its %d steps"), *Label, Site.Length, P.Num() - 1));
		FBox Bounds(ForceInit);
		for (const FVector& Point : P)
		{
			Bounds += Point;
		}
		Bounds = Bounds.ExpandBy(R);
		Failures.Expect(Bounds.Min.Equals(Site.Bounds.Min, 1.0e-6) && Bounds.Max.Equals(Site.Bounds.Max, 1.0e-6), FString::Printf(TEXT("%s: the bounds are not the points grown by the radius"), *Label));
		const double ArrivalDepth = HeightAt(Context, Site.Arrival.X, Site.Arrival.Y) - Site.Arrival.Z;
		Failures.Expect(FMath::Abs(ArrivalDepth - Site.ArrivalDepth) < 0.01, FString::Printf(TEXT("%s: the arrival depth %.2f is not %.2f"), *Label, Site.ArrivalDepth, ArrivalDepth));

		// The arrival in a cave (at a centre arrival, the last step's grid voxel); every earlier step past the second solid
		// without the caves or among fewer than three in the open running, and no earlier step whose grid voxel is in a cave.
		// Through the floor every point of the axis is an earlier step
		if (Site.bThroughFloor)
		{
			Failures.Expect(IsSolidAt(Context, Site.Arrival, false), FString::Printf(TEXT("%s: the arrival through the floor is air without the caves"), *Label));
			Failures.Expect(!IsSolidAt(Context, Site.Arrival, true), FString::Printf(TEXT("%s: the arrival through the floor is rock with the caves"), *Label));
		}
		int32 Open = 0;
		for (int32 Index = 1; Index < P.Num(); ++Index)
		{
			const bool bBase = IsSolidAt(Context, P[Index], false);
			const FVector Voxel = LatticePoint(Context, P[Index]);
			const bool bVoxelCave = IsSolidAt(Context, Voxel, false) && !IsSolidAt(Context, Voxel, true);
			if (!Site.bThroughFloor && Index == P.Num() - 1)
			{
				Failures.Expect(IsSolidAt(Context, Voxel, false), FString::Printf(TEXT("%s: the arrival's grid voxel is air without the caves"), *Label));
				Failures.Expect(!IsSolidAt(Context, Voxel, true), FString::Printf(TEXT("%s: the arrival's grid voxel is rock with the caves"), *Label));
				break;
			}
			Failures.Expect(!bVoxelCave, FString::Printf(TEXT("%s: step %d's grid voxel is in a cave before the arrival"), *Label, Index));
			if (!bBase)
			{
				if (Index > 2)
				{
					++Open;
					Failures.Expect(Open < VoxelCaveEntranceRules::OpenStepsToSurface, FString::Printf(TEXT("%s: step %d is the third in the open running"), *Label, Index));
				}
				continue;
			}
			Open = 0;
		}
	}

	/**
	 * Every step of every site whose cover is under 500 must pass the column rules by the probe
	 * (FVoxelCaveEntrances::ProbeShallowSteps).
	 * @param OutProbed The steps looked at
	 * @return The steps under 500 of cover
	 */
	inline int32 ProbeShallowSteps(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const TArray<FCellRef>& Cells, const TCHAR* Label, int32& OutProbed)
	{
		int32 Shallow = 0;
		OutProbed = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (!Cell->bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceShallowProbe Probe = FVoxelCaveEntrances::ProbeShallowSteps(Context, Cell->Site);
			OutProbed += Probe.Steps;
			Shallow += Probe.Shallow;
			for (const FString& Violation : Probe.Violations)
			{
				Failures.Add(FString::Printf(TEXT("%s cell (%d, %d) %s"), Label, Cell->Cell.X, Cell->Cell.Y, *Violation));
			}
		}
		return Shallow;
	}

	/** How the test's own walk of a candidate ended: the reject, the step (1 the first) and why a shallow step failed */
	struct FWalkTrace
	{
		EReject Reject = EReject::None;
		int32 Step = 0;
		double Cover = 0.0;
		FString Why;
	};

	/**
	 * A candidate's walk recomputed by the test from the rule as written (the hash, the heading, the wander, the steps), with
	 * the ground asked at every step and the conditioning probed on the 100 uu grid.
	 */
	inline FWalkTrace TraceWalk(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell, int32 K)
	{
		const FVoxelCaveEntranceSettings& S = Context.Settings;
		const uint32 H = CellHash(Context.Noise.Seed, Cell.X, Cell.Y, 11u + 101u * static_cast<uint32>(K));
		const FVector2D XY = CandidatePoint(Context.Noise.Seed, Cell, K, S.CellSize);
		const double D = 2.0 * Context.VoxelSize;
		const FVector2D Grad((GroundAt(Context, XY.X + D, XY.Y) - GroundAt(Context, XY.X - D, XY.Y)) / (2.0 * D),
			(GroundAt(Context, XY.X, XY.Y + D) - GroundAt(Context, XY.X, XY.Y - D)) / (2.0 * D));
		const float Slope = FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Grad.Size())));
		float Heading = 360.0f * U01(Mix(H ^ 0x2545F491u));
		if (Slope >= S.IntoSlopeMinAngle && Grad.SizeSquared() > 0.0)
		{
			Heading = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Grad.Y), static_cast<float>(Grad.X))) + 30.0f * (U01(Mix(H ^ 0x68E31DA4u)) - 0.5f);
		}
		const float Phase = 1000.0f * U01(Mix(H ^ 0x1B56C4E9u));
		const float Pitch = FMath::DegreesToRadians(S.DescentAngle);
		const double R = 0.5 * S.Width;
		FVector Position(XY.X, XY.Y, GroundAt(Context, XY.X, XY.Y));
		FWalkTrace Out;
		int32 Open = 0;
		for (double T = 150.0; T <= static_cast<double>(S.MaxLength) + 1.0; T += 150.0)
		{
			++Out.Step;
			const float Hd = FMath::DegreesToRadians(Heading + 20.0f * FMath::PerlinNoise1D(Phase + static_cast<float>(T / 4000.0)));
			Position += 150.0 * FVector(FMath::Cos(Pitch) * FMath::Cos(Hd), FMath::Cos(Pitch) * FMath::Sin(Hd), -FMath::Sin(Pitch));
			if (Position.Z < Context.FloorZ)
			{
				Out.Reject = EReject::Floor;
				return Out;
			}
			const bool bBase = IsSolidAt(Context, Position, false);
			if (!bBase)
			{
				if (T > 300.0 && ++Open >= 3)
				{
					Out.Reject = EReject::Surfaced;
					return Out;
				}
			}
			else
			{
				Open = 0;
			}
			const double Ground = GroundAt(Context, Position.X, Position.Y);
			Out.Cover = Ground - (Position.Z + R);
			if (Out.Cover < 500.0)
			{
				Out.Why = FVoxelCaveEntrances::ProbeColumn(Context, Position.X, Position.Y, Ground);
				if (!Out.Why.IsEmpty())
				{
					Out.Reject = EReject::ShallowStep;
					return Out;
				}
			}
			if (bBase && Context.Caves && !IsSolidAt(Context, Position, true))
			{
				return Out;
			}
		}
		Out.Reject = EReject::TooLong;
		return Out;
	}

	/** A lake's record over a rectangle of whole cells, its level given */
	inline FVoxelWaterBody MakeTestLake(uint32 Id, const FVector2D& Min, double CellSize, const FIntPoint& Size, double Level)
	{
		return FVoxelWaterBody::MakeLake(Id, Level, FVoxelWaterLake::Make(Min, CellSize, Size, TBitArray<>(true, Size.X * Size.Y)), FVoxelWaterFrame(), 3000.0);
	}

	/** The world's water levels with these bodies added, holding everywhere */
	inline FVoxelWaterLevels WithBodies(const UVoxelWorldConfiguration& World, TArray<FVoxelWaterBody> Bodies)
	{
		const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(World);
		return FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), FVoxelWaterLevels::WholeWorld(), MoveTemp(Bodies));
	}

	/** A straight heightmap line between two points, a vertex every 3000 with the natural height as its target */
	inline FVoxelConditioningLineRef MakeTestLine(const FVoxelCaveEntranceContext& Natural, const FVector2D& A, const FVector2D& B, float HalfWidth, float Falloff,
		float ClearHalfWidth, int64 Id)
	{
		FVoxelConditioningLineParams Params;
		Params.FalloffWidth = Falloff;
		Params.Blend = EVoxelConditioningLineBlend::Level;
		Params.Id = Id;
		Params.Surface.ClearHalfWidth = ClearHalfWidth;
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32((B - A).Size() / 3000.0));
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const FVector2D Point = FMath::Lerp(A, B, static_cast<double>(Step) / Steps);
			const float Target = static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(*Natural.WorldMode, FVector(Point.X, Point.Y, 0.0), Natural.Noise, nullptr).Position.Z);
			Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(Point.X, Point.Y, 0.0), Target, HalfWidth));
		}
		return FVoxelConditioningLine::Make(Params);
	}

	/** The distance from a point to a segment in XY */
	inline double DistanceToSegment2D(const FVector2D& P, const FVector2D& A, const FVector2D& B)
	{
		const FVector2D AB = B - A;
		const double T = FMath::Clamp(FVector2D::DotProduct(P - A, AB) / FMath::Max(AB.SizeSquared(), 1.0e-9), 0.0, 1.0);
		return FVector2D::Distance(P, A + AB * T);
	}

	/**
	 * The ShallowSteps and Regions fixture: a road-like line across the window (half width 300, falloff 600, cleared 400
	 * either way, levelled to the natural height) and a lake 3 km by 500 m north of the origin whose level lies 300 under
	 * the lowest ground of its footprint (a footprint with no water on it is still a water body to the rule).
	 */
	struct FRoadAndLake
	{
		FVoxelConditioning Conditioning;
		TArray<FVoxelWaterBody> Bodies;
	};

	inline FRoadAndLake MakeRoadAndLake(const UVoxelWorldConfiguration& World)
	{
		const FVoxelCaveEntranceContext Natural = MakeEntranceContext(World, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(World));
		FRoadAndLake Out;
		Out.Conditioning.Lines.Add(MakeTestLine(Natural, FVector2D(-310000.0, -260000.0), FVector2D(310000.0, 250000.0), 300.0f, 600.0f, 400.0f, 1));
		const FVector2D LakeMin(-150000.0, 60000.0);
		const FIntPoint LakeSize(300, 50);
		double Lowest = TNumericLimits<double>::Max();
		for (int32 Y = 0; Y < LakeSize.Y; ++Y)
		{
			for (int32 X = 0; X < LakeSize.X; ++X)
			{
				Lowest = FMath::Min(Lowest, HeightAt(Natural, LakeMin.X + 1000.0 * (X + 0.5), LakeMin.Y + 1000.0 * (Y + 0.5)));
			}
		}
		Out.Bodies.Add(MakeTestLake(7, LakeMin, 1000.0, LakeSize, Lowest - 300.0));
		return Out;
	}

	/** The conditioning and water of the fixture as a gather for some bounds takes them: what reaches the bounds */
	inline FVoxelCaveEntranceContext GatherFor(const UVoxelWorldConfiguration& World, const FRoadAndLake& Fixture, const FBox2D& Bounds)
	{
		FVoxelConditioning Conditioning;
		for (const FVoxelConditioningLineRef& Line : Fixture.Conditioning.Lines)
		{
			if (Line->MeetsRegion(Bounds))
			{
				Conditioning.Lines.Add(Line);
			}
		}
		for (const FVoxelConditioningZone& Zone : Fixture.Conditioning.Zones)
		{
			const FBox2D Reach(Zone.Center - FVector2D(Zone.InnerRadius + Zone.FalloffWidth), Zone.Center + FVector2D(Zone.InnerRadius + Zone.FalloffWidth));
			if (Reach.Intersect(Bounds))
			{
				Conditioning.Zones.Add(Zone);
			}
		}
		TArray<FVoxelWaterBody> Bodies;
		for (const FVoxelWaterBody& Body : Fixture.Bodies)
		{
			if (FBox2D(FVector2D(Body.Bounds.Min), FVector2D(Body.Bounds.Max)).Intersect(Bounds))
			{
				Bodies.Add(Body);
			}
		}
		const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(World);
		const FBox Box(FVector(Bounds.Min.X, Bounds.Min.Y, -1.0e7), FVector(Bounds.Max.X, Bounds.Max.Y, 1.0e7));
		return MakeEntranceContext(World, MoveTemp(Conditioning), FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), Box, MoveTemp(Bodies)));
	}

	/** Whether two cells' results are the same bit for bit (points compared as doubles) */
	inline bool SameCell(const FVoxelCaveEntranceCell& A, const FVoxelCaveEntranceCell& B, FString& OutWhy)
	{
		if (A.Cell != B.Cell || A.bHasSite != B.bHasSite)
		{
			OutWhy = TEXT("the cell or whether it has a site");
			return false;
		}
		if (A.CandidateRejects != B.CandidateRejects)
		{
			OutWhy = TEXT("the candidates' rejects");
			return false;
		}
		if (A.CandidateSlopes != B.CandidateSlopes)
		{
			OutWhy = TEXT("the candidates' slopes");
			return false;
		}
		if (!A.bHasSite)
		{
			return true;
		}
		const FVoxelCaveEntranceSite& X = A.Site;
		const FVoxelCaveEntranceSite& Y = B.Site;
		if (X.Cell != Y.Cell || X.Candidate != Y.Candidate || X.Mouth != Y.Mouth || X.SlopeDegrees != Y.SlopeDegrees || X.HeadingDegrees != Y.HeadingDegrees
			|| X.Heading != Y.Heading || X.bThroughFloor != Y.bThroughFloor || X.Arrival != Y.Arrival || X.ArrivalDepth != Y.ArrivalDepth || X.Length != Y.Length || X.Bounds.Min != Y.Bounds.Min || X.Bounds.Max != Y.Bounds.Max)
		{
			OutWhy = TEXT("the site's values");
			return false;
		}
		if (X.Points.Num() != Y.Points.Num())
		{
			OutWhy = TEXT("the number of points");
			return false;
		}
		for (int32 Index = 0; Index < X.Points.Num(); ++Index)
		{
			if (X.Points[Index].X != Y.Points[Index].X || X.Points[Index].Y != Y.Points[Index].Y || X.Points[Index].Z != Y.Points[Index].Z)
			{
				OutWhy = FString::Printf(TEXT("point %d"), Index);
				return false;
			}
		}
		return true;
	}
}

namespace VoxelCaveEntranceCarveTestUtil
{
	using namespace VoxelCaveEntranceTestUtil;
	using FChunks = TMap<FIntVector, TArray<FVoxelData>>;
	using FSiteList = TArray<const FVoxelCaveEntranceSite*>;

	/** The entrance world with its store, the context its cells are computed from and a CPU generator */
	struct FStoreWorld
	{
		FHeldWorld World;
		FVoxelCaveEntranceContext Context;
		TSharedPtr<FVoxelCaveEntrances> Store;
		FVoxelCPUNoiseGenerator Generator;

		explicit FStoreWorld(FHeldWorld&& InWorld)
			: World(MoveTemp(InWorld))
		{
			Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
			Store = FVoxelCaveEntrances::Create(*World.Config);
			Generator.Initialize();
		}

		~FStoreWorld()
		{
			Generator.Shutdown();
		}

		const UVoxelWorldConfiguration& Config() const { return *World.Config; }
		/** The voxel size */
		float V() const { return World.Config->VoxelSize; }
		/** The tunnel's radius */
		double R() const { return 0.5 * Context.Settings.Width; }
	};

	/** The meshing modes a test runs the entrance world with: its own, and its block world twin (D435) */
	inline constexpr EMeshingMode BothMeshings[] = { EMeshingMode::DualContouring, EMeshingMode::Cubic };

	/** The mode's name in a test's messages */
	inline const TCHAR* MeshingName(EMeshingMode Meshing)
	{
		return Meshing == EMeshingMode::Cubic ? TEXT("Blocks") : TEXT("Smooth");
	}

	/**
	 * MakeEntranceWorld() meshed in a given way
	 * @param Meshing The world's meshing mode; EMeshingMode::Cubic makes the block world twin
	 * @param VoxelSize The world's voxel size (the fixture's own by default)
	 * @return The world and its biomes and caves, rooted
	 */
	inline FHeldWorld MakeMeshedEntranceWorld(EMeshingMode Meshing, float VoxelSize = 75.0f)
	{
		FHeldWorld Held = MakeEntranceWorld();
		Held.Config->MeshingMode = Meshing;
		Held.Config->VoxelSize = VoxelSize;
		return Held;
	}

	/** The world's voxel grid: chunks from the grid's origin, voxels at the chunk's origin plus the index times the voxel size */
	struct FGrid
	{
		FVector Origin;
		int32 ChunkSize;
		float VoxelSize;

		explicit FGrid(const UVoxelWorldConfiguration& Config)
			: Origin(Config.WorldOrigin), ChunkSize(Config.ChunkSize), VoxelSize(Config.VoxelSize)
		{
		}

		static int32 FloorDiv(int32 A, int32 B)
		{
			return A >= 0 ? A / B : -((-A + B - 1) / B);
		}

		/** A chunk's span in world units, as the request forms it */
		double ChunkWorldSize() const
		{
			const float Size = ChunkSize * VoxelSize;
			return Size;
		}

		/** The global index of the voxel nearest a position, as the rule's lattice rounds it (VoxelCaveEntranceLattice::Nearest) */
		FIntVector Nearest(const FVector& P) const
		{
			return VoxelCaveEntranceLattice::Nearest(Origin, VoxelSize, P);
		}

		/** The global index of the voxel at or under a position on each axis */
		FIntVector Floor(const FVector& P) const
		{
			const FVector G = (P - Origin) / VoxelSize;
			return FIntVector(FMath::FloorToInt32(G.X), FMath::FloorToInt32(G.Y), FMath::FloorToInt32(G.Z));
		}

		FIntVector ChunkOfVoxel(const FIntVector& G) const
		{
			return FIntVector(FloorDiv(G.X, ChunkSize), FloorDiv(G.Y, ChunkSize), FloorDiv(G.Z, ChunkSize));
		}

		FIntVector ChunkOfPosition(const FVector& P) const
		{
			const FVector C = (P - Origin) / ChunkWorldSize();
			return FIntVector(FMath::FloorToInt32(C.X), FMath::FloorToInt32(C.Y), FMath::FloorToInt32(C.Z));
		}

		int32 Index(const FIntVector& Local) const
		{
			return Local.X + Local.Y * ChunkSize + Local.Z * ChunkSize * ChunkSize;
		}

		/** A chunk's origin, as FVoxelNoiseGenerationRequest::GetChunkWorldPosition forms it */
		FVector ChunkOrigin(const FIntVector& Chunk) const
		{
			const float Size = ChunkSize * VoxelSize;
			return Origin + FVector(Chunk) * Size;
		}

		/** A voxel's position, as the CPU generator forms it */
		FVector Position(const FIntVector& Chunk, const FIntVector& Local) const
		{
			return ChunkOrigin(Chunk) + FVector(Local.X * VoxelSize, Local.Y * VoxelSize, Local.Z * VoxelSize);
		}

		FBox ChunkBox(const FIntVector& Chunk) const
		{
			const FVector O = ChunkOrigin(Chunk);
			return FBox(O, O + FVector(ChunkWorldSize()));
		}
	};

	/** Stores every cell of a list, in its order */
	inline void StoreAll(const FVoxelCaveEntrances& Store, const TArray<FCellRef>& Cells)
	{
		for (const FCellRef& Cell : Cells)
		{
			Store.StoreCell(Cell.ToSharedRef());
		}
	}

	/** Computes and stores every cell in a box's reach the store does not hold yet */
	inline void EnsureCells(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntrances& Store, const FBox& Box)
	{
		TArray<FIntPoint> Cells;
		Store.GetCellsInReach(Box, Cells);
		TArray<FIntPoint> Missing;
		for (const FIntPoint& Cell : Cells)
		{
			if (!Store.FindCell(Cell).IsValid())
			{
				Missing.Add(Cell);
			}
		}
		ParallelFor(Missing.Num(), [&](int32 Index)
		{
			Store.StoreCell(FVoxelCaveEntrances::ComputeCell(Context, Missing[Index]));
		}, EParallelForFlags::Unbalanced);
	}

	/** The first sites of a window in its order */
	inline FSiteList FirstSites(const TArray<FCellRef>& Cells, int32 Count, int32 MinPoints = 2)
	{
		FSiteList Out;
		for (const FCellRef& Cell : Cells)
		{
			if (Out.Num() >= Count)
			{
				break;
			}
			if (Cell->bHasSite && Cell->Site.Points.Num() >= MinPoints)
			{
				Out.Add(&Cell->Site);
			}
		}
		return Out;
	}

	/** The chunks a site's tube, grown by a margin, reaches: the axis sampled every half voxel, a box of the margin about each sample */
	inline void AddChunksAlong(const FVoxelCaveEntranceSite& Site, const FGrid& Grid, double Margin, TSet<FIntVector>& Out)
	{
		auto AddAround = [&](const FVector& Q)
		{
			const FIntVector Low = Grid.ChunkOfPosition(Q - FVector(Margin));
			const FIntVector High = Grid.ChunkOfPosition(Q + FVector(Margin));
			for (int32 Z = Low.Z; Z <= High.Z; ++Z)
			{
				for (int32 Y = Low.Y; Y <= High.Y; ++Y)
				{
					for (int32 X = Low.X; X <= High.X; ++X)
					{
						Out.Add(FIntVector(X, Y, Z));
					}
				}
			}
		};
		for (int32 Index = 0; Index + 1 < Site.Points.Num(); ++Index)
		{
			const FVector A = Site.Points[Index];
			const FVector B = Site.Points[Index + 1];
			const int32 Steps = FMath::Max(1, FMath::CeilToInt32((B - A).Size() / (0.5 * Grid.VoxelSize)));
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				AddAround(FMath::Lerp(A, B, static_cast<double>(Step) / Steps));
			}
		}
	}

	/**
	 * Generates chunks with a store on the request and without one, in parallel, the store's cells in each chunk's reach
	 * computed first from a context.
	 * @param Modify Applied to each request after it is made (both of a pair), or unbound
	 * @param bWithout Whether the chunks without the store are made too
	 */
	inline void GeneratePairs(FStoreWorld& S, const TSharedPtr<FVoxelCaveEntrances>& Store, const FVoxelCaveEntranceContext& CellContext,
		const TArray<FIntVector>& Coords, FChunks& OutWith, FChunks& OutWithout,
		const TFunction<void(FVoxelNoiseGenerationRequest&)>& Modify = TFunction<void(FVoxelNoiseGenerationRequest&)>(), bool bWithout = true)
	{
		const FGrid Grid(S.Config());
		for (const FIntVector& Coord : Coords)
		{
			EnsureCells(CellContext, *Store, Grid.ChunkBox(Coord));
		}
		const int32 Count = Coords.Num();
		TArray<TArray<FVoxelData>> Results;
		Results.SetNum(2 * Count);
		ParallelFor(bWithout ? 2 * Count : Count, [&](int32 Index)
		{
			FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coords[Index % Count]);
			if (Index < Count)
			{
				Request.CaveEntrances = Store;
			}
			if (Modify)
			{
				Modify(Request);
			}
			S.Generator.GenerateChunkCPU(Request, Results[Index]);
		}, EParallelForFlags::Unbalanced);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			OutWith.Add(Coords[Index], MoveTemp(Results[Index]));
			if (bWithout)
			{
				OutWithout.Add(Coords[Index], MoveTemp(Results[Count + Index]));
			}
		}
	}

	/** A voxel of the generated chunks by its global index, or null when its chunk was not made */
	inline const FVoxelData* VoxelAt(const FChunks& Chunks, const FGrid& Grid, const FIntVector& Global)
	{
		const FIntVector Chunk = Grid.ChunkOfVoxel(Global);
		const TArray<FVoxelData>* Voxels = Chunks.Find(Chunk);
		return Voxels ? &(*Voxels)[Grid.Index(Global - Chunk * Grid.ChunkSize)] : nullptr;
	}

	/** The chunk of a global voxel index and of each of its 8 corners' cell about a position, added to a set */
	inline void AddCornerChunks(const FGrid& Grid, const FVector& P, TSet<FIntVector>& Out)
	{
		const FIntVector Base = Grid.Floor(P);
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			Out.Add(Grid.ChunkOfVoxel(Base + FIntVector(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1)));
		}
		Out.Add(Grid.ChunkOfVoxel(Grid.Nearest(P)));
	}

	using namespace VoxelCaveEntranceTestUtil;

	/** Every site the store holds */
	inline TArray<FVoxelCaveEntranceSite> AllSites(const FVoxelCaveEntrances& Store)
	{
		TArray<FVoxelCaveEntranceSite> Sites;
		Store.ListSites(FBox2D(FVector2D(-1.0e12), FVector2D(1.0e12)), Sites);
		return Sites;
	}

	/** The sites whose bounds grown by Grow meet a box */
	inline FSiteList SitesNear(const TArray<FVoxelCaveEntranceSite>& Sites, const FBox& Box, double Grow)
	{
		FSiteList Out;
		for (const FVoxelCaveEntranceSite& Site : Sites)
		{
			if (Site.Bounds.ExpandBy(Grow).Intersect(Box))
			{
				Out.Add(&Site);
			}
		}
		return Out;
	}

	/** The distance from a point to a segment, in double */
	inline double SegmentDistance3D(const FVector& P, const FVector& A, const FVector& B)
	{
		const FVector AB = B - A;
		const double T = FMath::Clamp(FVector::DotProduct(P - A, AB) / FMath::Max(AB.SizeSquared(), 1.0e-9), 0.0, 1.0);
		return FVector::Distance(P, A + AB * T);
	}

	/**
	 * The distance from a point to the nearest tube axis of a list of sites, in double. A site whose bounds grown by Reach
	 * miss the point is skipped: its axis is farther than the radius plus Reach.
	 */
	inline double AxisDistance(const FSiteList& Sites, const FVector& P, double Reach)
	{
		double Best = TNumericLimits<double>::Max();
		for (const FVoxelCaveEntranceSite* Site : Sites)
		{
			if (!Site->Bounds.ExpandBy(Reach).IsInsideOrOn(P))
			{
				continue;
			}
			for (int32 Index = 0; Index + 1 < Site->Points.Num(); ++Index)
			{
				Best = FMath::Min(Best, SegmentDistance3D(P, Site->Points[Index], Site->Points[Index + 1]));
			}
		}
		return Best;
	}

	/**
	 * AxisDistance where a block world's headroom opens each tunnel over its tube (D435): the least distance to the axes
	 * and to their copies raised one voxel at a time.
	 * @param HeadroomVoxels The store's headroom (FVoxelCaveEntrances::GetHeadroomVoxels); 0 gives AxisDistance
	 * @param VoxelSize The voxel size
	 */
	inline double RaisedAxisDistance(const FSiteList& Sites, const FVector& P, double Reach, int32 HeadroomVoxels, double VoxelSize)
	{
		double Best = AxisDistance(Sites, P, Reach);
		for (int32 Raise = 1; Raise <= HeadroomVoxels; ++Raise)
		{
			Best = FMath::Min(Best, AxisDistance(Sites, P - FVector(0.0, 0.0, Raise * VoxelSize), Reach));
		}
		return Best;
	}

	/**
	 * The timing fixture's chunks: chunks a tunnel's axis passes through, spread over the sites (every k-th of their
	 * sorted list), and surface chunks no tunnel reaches (the chunk holding the generated height at the middle of a
	 * lattice of columns over the window, kept where the request with the store builds no row). The store's cells in each
	 * listed chunk's reach are stored.
	 *
	 * @param S The entrance world and its store
	 * @param Sites Every site the store holds (AllSites)
	 * @param CrossedCount How many crossed chunks are wanted
	 * @param UnreachedCount How many unreached chunks are wanted
	 * @param OutCrossed Set to the crossed chunks, at most CrossedCount
	 * @param OutUnreached Set to the unreached chunks, at most UnreachedCount
	 * @return Whether both counts were met
	 */
	inline bool MakeTimingChunks(FStoreWorld& S, const TArray<FVoxelCaveEntranceSite>& Sites, int32 CrossedCount, int32 UnreachedCount,
		TArray<FIntVector>& OutCrossed, TArray<FIntVector>& OutUnreached)
	{
		const FGrid Grid(S.Config());
		OutCrossed.Reset();
		OutUnreached.Reset();
		{
			TSet<FIntVector> Set;
			for (const FVoxelCaveEntranceSite& Site : Sites)
			{
				AddChunksAlong(Site, Grid, 0.0, Set);
			}
			TArray<FIntVector> Sorted = Set.Array();
			Sorted.Sort([](const FIntVector& A, const FIntVector& B)
			{
				return A.Y != B.Y ? A.Y < B.Y : (A.X != B.X ? A.X < B.X : A.Z < B.Z);
			});
			const int32 Stride = FMath::Max(1, Sorted.Num() / CrossedCount);
			for (int32 Index = 0; Index < Sorted.Num() && OutCrossed.Num() < CrossedCount; Index += Stride)
			{
				OutCrossed.Add(Sorted[Index]);
			}
		}
		const double ChunkSize = Grid.ChunkWorldSize();
		for (int32 Y = -56; Y <= 56 && OutUnreached.Num() < UnreachedCount; Y += 7)
		{
			for (int32 X = -56; X <= 56 && OutUnreached.Num() < UnreachedCount; X += 7)
			{
				const FVector Middle = Grid.ChunkOrigin(FIntVector(X, Y, 0)) + FVector(0.5 * ChunkSize, 0.5 * ChunkSize, 0.0);
				const double Height = HeightAt(S.Context, Middle.X, Middle.Y);
				const FIntVector Coord = Grid.ChunkOfPosition(FVector(Middle.X, Middle.Y, Height));
				EnsureCells(S.Context, *S.Store, Grid.ChunkBox(Coord));
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coord);
				Request.CaveEntrances = S.Store;
				FVoxelChunkEntranceSegments Segments;
				FVoxelChunkEntranceSegments::Build(Request, Segments);
				if (Segments.Num() == 0)
				{
					OutUnreached.Add(Coord);
				}
			}
		}
		for (const FIntVector& Coord : OutCrossed)
		{
			EnsureCells(S.Context, *S.Store, Grid.ChunkBox(Coord));
		}
		return OutCrossed.Num() == CrossedCount && OutUnreached.Num() == UnreachedCount;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
