// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.CaveEntrances.Survey: the cave entrance cells over a window of every play world they could apply to
// (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6): how many cells have a site, how steep the sites stand, why the
// candidates drop, what a cell costs, and the sites checked against the chunks the CPU generator makes.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWorldConfiguration.h"
#include "IVoxelWorldMode.h"
#include "Async/ParallelFor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelCaveEntranceConsole
{
	using EReject = EVoxelCaveEntranceReject;

	/** The rejects' names in the JSON, in the enum's order */
	const TCHAR* const RejectKeys[] = { TEXT("none"), TEXT("probability"), TEXT("under_water"), TEXT("water_body"), TEXT("conditioning"),
		TEXT("slope"), TEXT("surfaced"), TEXT("too_long"), TEXT("floor"), TEXT("shallow_step"), TEXT("no_floor"), TEXT("pocket") };
	constexpr int32 NumRejects = UE_ARRAY_COUNT(RejectKeys);
	static_assert(NumRejects == static_cast<int32>(EVoxelCaveEntranceReject::Pocket) + 1,
		"RejectKeys names every EVoxelCaveEntranceReject in order: a new reject needs its key here");

	/**
	 * The survey's "refusals": the floor's refusals of a heading by kind, in EVoxelCaveEntranceFloorRefusal's order past
	 * None, then the headings that arrived and those another reject ended
	 */
	const TCHAR* const RefusalKeys[] = { TEXT("cave_drop"), TEXT("open_drop"), TEXT("cave_floor_high"), TEXT("no_cave_floor"), TEXT("first_half_step"),
		TEXT("arrived"), TEXT("other") };
	constexpr int32 NumRefusalKeys = UE_ARRAY_COUNT(RefusalKeys);
	constexpr int32 RefusalArrived = NumRefusalKeys - 2;
	constexpr int32 RefusalOther = NumRefusalKeys - 1;
	static_assert(RefusalArrived == static_cast<int32>(EVoxelCaveEntranceFloorRefusal::FirstHalfStep),
		"RefusalKeys names every EVoxelCaveEntranceFloorRefusal past None in order: a new refusal needs its key here");

	/**
	 * A run's options: the settings the keys leave, how many sites the check reads, whether each site is written, whether
	 * the walk probes the tube's floor to either side, whether the rule refuses a heading that arrives in a pocket
	 */
	struct FOptions
	{
		FVoxelCaveEntranceSettings Settings;
		int32 Check = 0;
		bool bSites = false;
		bool bProbeTubeSides = VoxelCaveEntranceRules::bProbeTubeSides;
		/** pockets=0|1: the survey's cells computed with the context's bRefusePockets set to this (D247) */
		bool bRefusePockets = VoxelCaveEntranceRules::bRefusePockets;
	};

	/**
	 * One key=value applied to the options: candidates=<n>, cell=<m>, angle=<degrees>, len=<m>, width=<m>, prob=<0..1>,
	 * slope=<min>-<max> (degrees), into=<degrees>, drop=<m>, headings=<n>, sides=0|1, pockets=0|1, check=<sites>.
	 * @return False for a key it does not know, a slope range it cannot read or a pockets= other than 0 or 1
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options)
	{
		FVoxelCaveEntranceSettings& S = Options.Settings;
		const float F = FCString::Atof(*Value);
		if (Key == TEXT("candidates")) { S.Candidates = FCString::Atoi(*Value); }
		else if (Key == TEXT("cell")) { S.CellSize = 100.0f * F; }
		else if (Key == TEXT("angle")) { S.DescentAngle = F; }
		else if (Key == TEXT("len")) { S.MaxLength = 100.0f * F; }
		else if (Key == TEXT("width")) { S.Width = 100.0f * F; }
		else if (Key == TEXT("prob")) { S.Probability = F; }
		else if (Key == TEXT("into")) { S.IntoSlopeMinAngle = F; }
		else if (Key == TEXT("drop")) { S.ArrivalDrop = 100.0f * F; }
		else if (Key == TEXT("headings")) { S.Headings = FCString::Atoi(*Value); }
		else if (Key == TEXT("sides")) { Options.bProbeTubeSides = FCString::Atoi(*Value) != 0; }
		else if (Key == TEXT("pockets"))
		{
			// Exactly 0 or 1, as dry= takes exactly 0, 1 or 2: anything else is refused with the key and its value
			if (Value != TEXT("0") && Value != TEXT("1"))
			{
				return false;
			}
			Options.bRefusePockets = Value == TEXT("1");
		}
		else if (Key == TEXT("check")) { Options.Check = FMath::Max(0, FCString::Atoi(*Value)); }
		else if (Key == TEXT("slope"))
		{
			FString Min, Max;
			if (!Value.Split(TEXT("-"), &Min, &Max))
			{
				return false;
			}
			S.SlopeMin = FCString::Atof(*Min);
			S.SlopeMax = FCString::Atof(*Max);
		}
		else
		{
			return false;
		}
		return true;
	}

	/** @return A number with two decimals, or four where bFine (a time in ms) */
	FString Number(double Value, bool bFine)
	{
		return bFine ? FString::Printf(TEXT("%.4f"), Value) : FString::Printf(TEXT("%.2f"), Value);
	}

	/** @return The JSON object {"median", "p90", "max"} of some values, each scaled (sorted here; zeros when there are none) */
	FString Spread(TArray<double> Values, double Scale, bool bFine = false)
	{
		double Median = 0.0, P90 = 0.0, Most = 0.0;
		if (Values.Num() > 0)
		{
			Values.Sort();
			const auto At = [&Values](double Share) { return Values[FMath::Min(Values.Num() - 1, FMath::FloorToInt32(Share * Values.Num()))]; };
			Median = At(0.5) * Scale;
			P90 = At(0.9) * Scale;
			Most = Values.Last() * Scale;
		}
		return FString::Printf(TEXT("{\"median\": %s, \"p90\": %s, \"max\": %s}"), *Number(Median, bFine), *Number(P90, bFine), *Number(Most, bFine));
	}

	/** @return The JSON array of a vector's components */
	FString JsonVector(const FVector& V)
	{
		return FString::Printf(TEXT("[%.1f, %.1f, %.1f]"), V.X, V.Y, V.Z);
	}

	/**
	 * Whether water stands over a column's generated ground (the relief's top where the column has relief), read from a
	 * cell's context: the arrival's "wet" in the Survey.
	 * @param Context The context of the cell whose site it is (its water gathered over the cell's gather bounds)
	 * @param At A position on the column
	 * @return True when a water body's surface stands over the column's ground
	 */
	bool IsColumnWet(const FVoxelCaveEntranceContext& Context, const FVector& At)
	{
		const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
		float Height = 0.0f;
		const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Context.WorldMode, At.X, At.Y, Context.VoxelSize, Context.Noise, Conditioning,
			Context.Water, &Height);
		const double Ground = Amplitude > 0.0f
			? FVoxelSurfaceQuery::GetReliefTop(*Context.WorldMode, At.X, At.Y, Context.VoxelSize, Context.Noise, Conditioning, Context.Water, Context.GridOrigin.Z).Z
			: Height;
		FVoxelWaterSample Sample;
		return Context.Water.Sample(FVector(At.X, At.Y, Ground), Sample) && Sample.bWater && Sample.SurfaceLevel > Ground;
	}

	/**
	 * The request the check generates a chunk from: the streaming's request for the chunk with its store of cave entrance
	 * cells taken off, so the ground has its caves and no tunnel. The check compares the walk with the terrain before any
	 * tunnel: the walk found its arrival in the caves alone, and a carved tunnel would open the step before it.
	 */
	void MakeCheckRequest(UVoxelChunkManager& Manager, const FIntVector& Chunk, FVoxelNoiseGenerationRequest& OutRequest)
	{
		Manager.GetGenerationRequestForChunk(Chunk, OutRequest);
		OutRequest.CaveEntrances.Reset();
	}

	/** The voxels of the chunks the check reads, each generated once by the CPU generator */
	struct FCheckChunks
	{
		UVoxelChunkManager& Manager;
		const UVoxelWorldConfiguration& Config;
		FVoxelCPUNoiseGenerator Generator;
		TMap<FIntVector, TArray<FVoxelData>> Chunks;

		FCheckChunks(UVoxelChunkManager& InManager, const UVoxelWorldConfiguration& InConfig)
			: Manager(InManager), Config(InConfig)
		{
			Generator.Initialize();
		}

		~FCheckChunks()
		{
			Generator.Shutdown();
		}

		/** @return Whether the voxel at a grid index (from the world's origin, in voxels) is solid in its generated chunk */
		bool IsSolidAt(const FIntVector& Grid)
		{
			const int32 N = Config.ChunkSize;
			const FIntVector Chunk(FMath::FloorToInt32(Grid.X / static_cast<double>(N)), FMath::FloorToInt32(Grid.Y / static_cast<double>(N)),
				FMath::FloorToInt32(Grid.Z / static_cast<double>(N)));
			TArray<FVoxelData>* Data = Chunks.Find(Chunk);
			if (!Data)
			{
				FVoxelNoiseGenerationRequest Request;
				MakeCheckRequest(Manager, Chunk, Request);
				Data = &Chunks.Add(Chunk);
				Generator.GenerateChunkCPU(Request, *Data);
			}
			const FIntVector Local = Grid - Chunk * N;
			const int32 Index = Local.X + Local.Y * N + Local.Z * N * N;
			return Data->IsValidIndex(Index) && (*Data)[Index].IsSolid();
		}

		/** @return The grid index of the voxel nearest a world position (VoxelCaveEntranceLattice) */
		FIntVector Nearest(const FVector& Position) const
		{
			return VoxelCaveEntranceLattice::Nearest(Config.WorldOrigin, Config.VoxelSize, Position);
		}

		/** @return The grid index of the lower corner of the grid cell holding a world position */
		FIntVector Lower(const FVector& Position) const
		{
			return VoxelCaveEntranceLattice::Lower(Config.WorldOrigin, Config.VoxelSize, Position);
		}

		/** @return The world position of a grid index's voxel */
		FVector PositionOf(const FIntVector& Grid) const
		{
			return VoxelCaveEntranceLattice::PositionOf(Config.WorldOrigin, Config.VoxelSize, Grid);
		}

		/** @return Whether the voxel nearest a position, or one of the 8 voxels of the grid cell holding it, is solid (bSolid) or air */
		bool AnyAbout(const FVector& Position, bool bSolid)
		{
			if (IsSolidAt(Nearest(Position)) == bSolid)
			{
				return true;
			}
			const FIntVector Corner0 = Lower(Position);
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				if (IsSolidAt(Corner0 + FIntVector(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1)) == bSolid)
				{
					return true;
				}
			}
			return false;
		}
	};

	/**
	 * A site's tube's floor read in the generated chunks (D245): at the middle of each segment of the axis and at each point
	 * after the lifted mouth, under the centre line and half the radius to either side (the round tube's floor there), the
	 * first voxel under the floor (the voxel nearest the point half a voxel under it, or where the site's own tube carves
	 * that one, VoxelCaveEntranceCarve::CarvesToAir, the first down its column the tube leaves) is an opening where it is
	 * air in the chunk; under an opening the column is read down a voxel at a time, as a chunk with the site's tunnel holds
	 * it, and no solid voxel within the settings' drop and one voxel under the floor (the grid's rounding) fails the site.
	 * @param Chunks The chunks generated without the tunnels
	 * @param Context The context of the site's cell
	 * @param Site The site
	 * @return Empty when every opening is within the drop and a voxel, else a line for the first that is not
	 */
	FString CheckTubeFloor(FCheckChunks& Chunks, const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site)
	{
		const double Radius = 0.5 * Context.Settings.Width;
		const double Half = 0.5 * Context.VoxelSize;
		const double Limit = static_cast<double>(Context.Settings.ArrivalDrop) + Context.VoxelSize;
		const double SideDepth = Radius * FMath::Sqrt(0.75);
		const auto Carved = [&](const FIntVector& Grid)
		{
			// At the voxel's floor fade, as the chunk carves it (G426)
			const FVector At = Chunks.PositionOf(Grid);
			return VoxelCaveEntranceCarve::CarvesToAir(Site.Points, static_cast<float>(Radius), Context.VoxelSize, At,
				FVoxelCaveEntrances::GetFloorFadeAt(Context.WorldMode.Get(), Context.VoxelSize, At.Z));
		};
		const auto Air = [&](const FIntVector& Grid) { return !Chunks.IsSolidAt(Grid) || Carved(Grid); };
		const int32 MostSkipped = FMath::CeilToInt32(2.0 * Radius / Context.VoxelSize) + 2;
		for (int32 Index = 1; Index < Site.Points.Num(); ++Index)
		{
			const FVector& A = Site.Points[Index - 1];
			const FVector& B = Site.Points[Index];
			const FVector Left = FVector(-(B - A).Y, (B - A).X, 0.0).GetSafeNormal();
			for (const FVector& Axis : { (A + B) * 0.5, B })
			{
				for (int32 Column = 0; Column < 3; ++Column)
				{
					const double Side = Column == 0 ? 0.0 : (Column == 1 ? 1.0 : -1.0);
					const FVector Floor = Column == 0 ? FVector(Axis.X, Axis.Y, Axis.Z - Radius) : Axis + Left * (Side * 0.5 * Radius) - FVector(0.0, 0.0, SideDepth);
					FIntVector Under = Chunks.Nearest(FVector(Floor.X, Floor.Y, Floor.Z - Half));
					for (int32 Skipped = 0; Skipped < MostSkipped && Carved(Under); ++Skipped)
					{
						--Under.Z;
					}
					if (!Air(Under))
					{
						continue;
					}
					bool bFloor = false;
					for (FIntVector Below = Under - FIntVector(0, 0, 1); Floor.Z - Chunks.PositionOf(Below).Z <= Limit; --Below.Z)
					{
						if (!Air(Below))
						{
							bFloor = true;
							break;
						}
					}
					if (!bFloor)
					{
						return FString::Printf(TEXT("an opening in the tube's floor at %s (step %d, %s) over a drop of more than %.0f"), *JsonVector(Floor), Index,
							Column == 0 ? TEXT("centre") : (Column == 1 ? TEXT("left") : TEXT("right")), Limit);
					}
				}
			}
		}
		return FString();
	}

	/** The survey's counts of the full-width read of the tube's floor (FVoxelCaveEntrances::ProbeFloorWidth, G433) */
	struct FFloorWidthTally
	{
		/** The sites read */
		int32 Sites = 0;
		/** The stations and columns read over every site */
		int32 Stations = 0;
		int32 Columns = 0;
		/** Sites with a cut, by measure (0 from the round floor, 1 from the centre floor): any, at the join, before it, centre arrivals, through the floor */
		int32 Cut[2] = {};
		int32 AtJoin[2] = {};
		int32 BeforeJoin[2] = {};
		int32 CentreArrivals[2] = {};
		int32 ThroughFloor[2] = {};
		/** Sites with an underground cut (a cave's), at the join, before it; and sites with a cut at the surface; by measure */
		int32 Underground[2] = {};
		int32 UndergroundAtJoin[2] = {};
		int32 UndergroundBeforeJoin[2] = {};
		int32 AtSurface[2] = {};
		/** Sites with a column cut on the rule's three lines (0 on a correct rule) */
		int32 OnLines = 0;
		/** Sites, and columns, cut within half the radius on none of the three lines */
		int32 BetweenLines = 0;
		int32 BetweenLinesColumns = 0;
		/**
		 * Of the sites with an underground cut before the join: those cut so from the centre floor, and those cut so from the
		 * round floor only (the split a fix's choice of measure reads)
		 */
		int32 UndergroundBeforeCentre = 0;
		int32 UndergroundBeforeRoundOnly = 0;
		/** The columns beside the tube, not read */
		int32 OutsideTube = 0;
		/** The through-floor sites whose opening matched none of the rule's floor points, and those it matched at both axis points */
		int32 ArrivalUnmatched = 0;
		int32 ArrivalAmbiguous = 0;
		/** The columns under more than one station, read once */
		int32 SharedColumns = 0;
		/** The chunks the read generated past those the rest of the check did, and its time */
		int32 ChunksAdded = 0;
		double Ms = 0.0;

		/**
		 * Counts one site's read
		 * @param Width The site's read
		 * @param bThroughFloor Whether the site arrived through its floor
		 */
		void Add(const FVoxelCaveEntranceFloorWidth& Width, bool bThroughFloor)
		{
			++Sites;
			Stations += Width.Stations;
			Columns += Width.Columns;
			const FVoxelCaveEntranceFloorCuts* Measures[2] = { &Width.Round, &Width.Centre };
			for (int32 M = 0; M < 2; ++M)
			{
				if (Measures[M]->Columns > 0)
				{
					++Cut[M];
					AtJoin[M] += Measures[M]->AtJoin > 0 ? 1 : 0;
					BeforeJoin[M] += Measures[M]->BeforeJoin > 0 ? 1 : 0;
					(bThroughFloor ? ThroughFloor[M] : CentreArrivals[M]) += 1;
				}
				Underground[M] += Measures[M]->Underground > 0 ? 1 : 0;
				UndergroundAtJoin[M] += Measures[M]->UndergroundAtJoin > 0 ? 1 : 0;
				UndergroundBeforeJoin[M] += Measures[M]->UndergroundBeforeJoin > 0 ? 1 : 0;
				AtSurface[M] += Measures[M]->AtSurface > 0 ? 1 : 0;
			}
			UndergroundBeforeCentre += Width.Centre.UndergroundBeforeJoin > 0 ? 1 : 0;
			UndergroundBeforeRoundOnly += Width.Round.UndergroundBeforeJoin > 0 && Width.Centre.UndergroundBeforeJoin == 0 ? 1 : 0;
			OutsideTube += Width.OutsideTube;
			ArrivalUnmatched += Width.bArrivalUnmatched ? 1 : 0;
			ArrivalAmbiguous += Width.bArrivalAmbiguous ? 1 : 0;
			SharedColumns += Width.SharedColumns;
			OnLines += Width.OnLines > 0 ? 1 : 0;
			BetweenLines += Width.BetweenLines > 0 ? 1 : 0;
			BetweenLinesColumns += Width.BetweenLines;
		}

		/**
		 * @param M The measure: 0 from the round floor, 1 from the centre floor
		 * @return One measure's site counts as a JSON object
		 */
		FString MeasureJson(int32 M) const
		{
			return FString::Printf(TEXT("{\"sites\": %d, \"at_join\": %d, \"before_join\": %d, \"centre_arrivals\": %d, \"through_floor\": %d, \"underground\": %d, \"underground_at_join\": %d, \"underground_before_join\": %d, \"at_surface\": %d}"),
				Cut[M], AtJoin[M], BeforeJoin[M], CentreArrivals[M], ThroughFloor[M], Underground[M], UndergroundAtJoin[M], UndergroundBeforeJoin[M], AtSurface[M]);
		}

		/**
		 * @param M The measure: 0 from the round floor, 1 from the centre floor
		 * @return One measure's site counts for the log line
		 */
		FString MeasureLine(int32 M) const
		{
			return FString::Printf(TEXT("%d (at the join %d, before it %d; centre arrivals %d, through the floor %d; underground %d: at the join %d, before it %d; at the surface %d)"),
				Cut[M], AtJoin[M], BeforeJoin[M], CentreArrivals[M], ThroughFloor[M], Underground[M], UndergroundAtJoin[M], UndergroundBeforeJoin[M], AtSurface[M]);
		}
	};

	/**
	 * @param Width One site's full-width read
	 * @return It as the JSON object "floor_width" of the site's entry (drops, distances and offsets in m)
	 */
	FString FloorWidthJson(const FVoxelCaveEntranceFloorWidth& Width)
	{
		const auto Measure = [](const FVoxelCaveEntranceFloorCuts& Cuts)
		{
			return FString::Printf(TEXT("{\"cut\": %d, \"columns\": %d, \"at_join\": %d, \"before_join\": %d, \"underground\": %d, \"underground_at_join\": %d, \"underground_before_join\": %d, \"at_surface\": %d, \"deepest_m\": %.2f, \"back_m\": %.2f, \"offset_m\": %.2f}"),
				Cuts.Columns > 0 ? 1 : 0, Cuts.Columns, Cuts.AtJoin, Cuts.BeforeJoin, Cuts.Underground, Cuts.UndergroundAtJoin, Cuts.UndergroundBeforeJoin, Cuts.AtSurface,
				Cuts.DeepestDrop / 100.0f, Cuts.DeepestBack / 100.0f, Cuts.DeepestOffset / 100.0f);
		};
		return FString::Printf(TEXT("{\"round\": %s, \"centre\": %s, \"on_probed_lines\": %d, \"between_lines\": %d, \"columns_read\": %d, \"outside_tube\": %d, \"shared_columns\": %d, \"arrival_at_middle\": %s, \"arrival_ambiguous\": %s, \"arrival_unmatched\": %s}"),
			*Measure(Width.Round), *Measure(Width.Centre), Width.OnLines, Width.BetweenLines, Width.Columns, Width.OutsideTube, Width.SharedColumns,
			Width.bArrivalAtMiddle ? TEXT("true") : TEXT("false"), Width.bArrivalAmbiguous ? TEXT("true") : TEXT("false"), Width.bArrivalUnmatched ? TEXT("true") : TEXT("false"));
	}

	/**
	 * The first sites checked against the generated chunks. The tube's floor is read in the chunks (CheckTubeFloor). Two
	 * halves check the walk's answer against the chunk: the
	 * arrival's nearest voxel or one of the 8 voxels of the grid cell holding it is air; and the step before the arrival,
	 * where the walk found it solid without caves (a step in the open is skipped), has its nearest voxel or one of those 8
	 * solid. The tolerance of the 8 is there because the walk guarantees only the step's exact point is solid, 150 uu short
	 * of a point inside a cave, so its nearest voxel can lie across the cave's wall; a step that passes only by it (nearest
	 * voxel air, another of the 8 solid) is counted as a note. The third part is a parity check between the two generators,
	 * not of the walk: where the step's nearest voxel is air in the chunk, the single-voxel reader must find that grid voxel
	 * air too. A tunnel that arrived through its floor is accepted by its arrival: the step before is not asked. A site
	 * counts at most one failure.
	 * @param OutChecked The sites checked
	 * @param OutNotes The steps that passed only by the tolerance of the 8
	 * @param OutLines A line for each failure
	 * @param OutNoteLines A line for each step before an arrival whose nearest voxel is air in the chunk
	 * @param OutSiteChecks Set to one entry a cell: empty for a cell the check did not read, "ok" for a site that passed,
	 *        else the site's failure reasons
	 * @param OutWidths Set to one entry a cell: each checked site's floor read across its full width in the same chunks
	 *        (FVoxelCaveEntrances::ProbeFloorWidth, a voxel of tolerance as CheckTubeFloor's); not a failure
	 * @param OutWidthRead Set to one entry a cell: whether OutWidths holds its read
	 * @param OutWidthTally The full-width read's counts over the checked sites
	 * @return The sites that failed
	 */
	int32 Check(UVoxelChunkManager& Manager, const UVoxelWorldConfiguration& Config, const TArray<FVoxelCaveEntranceContext>& Contexts,
		const TArray<TSharedPtr<const FVoxelCaveEntranceCell>>& Cells, int32 Count, int32& OutChecked, int32& OutNotes, TArray<FString>& OutLines,
		TArray<FString>& OutNoteLines, TArray<FString>& OutSiteChecks, TArray<FVoxelCaveEntranceFloorWidth>& OutWidths, TArray<bool>& OutWidthRead,
		FFloorWidthTally& OutWidthTally)
	{
		FCheckChunks Chunks(Manager, Config);
		int32 Failures = 0;
		OutChecked = 0;
		OutNotes = 0;
		OutSiteChecks.Init(FString(), Cells.Num());
		OutWidths.SetNum(Cells.Num());
		OutWidthRead.Init(false, Cells.Num());
		OutWidthTally = FFloorWidthTally();
		for (int32 Index = 0; Index < Cells.Num() && OutChecked < Count; ++Index)
		{
			const FVoxelCaveEntranceCell& Cell = *Cells[Index];
			if (!Cell.bHasSite)
			{
				continue;
			}
			++OutChecked;
			const FVoxelCaveEntranceSite& Site = Cell.Site;
			TArray<FString, TInlineAllocator<3>> Reasons;
			if (!Chunks.AnyAbout(Site.Arrival, false))
			{
				Reasons.Add(FString::Printf(TEXT("no voxel about the arrival %s is air"), *JsonVector(Site.Arrival)));
			}
			const FString Opening = CheckTubeFloor(Chunks, Contexts[Index], Site);
			if (!Opening.IsEmpty())
			{
				Reasons.Add(Opening);
			}
			// The step before the arrival (Points[0] is the lifted mouth, not a step). A tunnel that arrived through its floor
			// is accepted by its arrival alone: its last step stands over the opening, not before a step in the cave
			if (!Site.bThroughFloor && Site.Points.Num() >= 3)
			{
				const FVector& Before = Site.Points[Site.Points.Num() - 2];
				const FVoxelCaveEntranceContext& Context = Contexts[Index];
				const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
				const bool bBaseSolid = FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, Before, Context.VoxelSize, Context.Noise,
					Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
				if (bBaseSolid)
				{
					const FIntVector Nearest = Chunks.Nearest(Before);
					const bool bNearestSolid = Chunks.IsSolidAt(Nearest);
					if (!Chunks.AnyAbout(Before, true))
					{
						Reasons.Add(FString::Printf(TEXT("no voxel about the step before the arrival %s is solid"), *JsonVector(Before)));
					}
					else if (!bNearestSolid)
					{
						++OutNotes;
					}
					if (!bNearestSolid)
					{
						// Parity of the two generators at one grid voxel, not a check of the walk
						const FVector At = Chunks.PositionOf(Nearest);
						const bool bReaderSolid = FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, At, Context.VoxelSize, Context.Noise,
							Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid();
						OutNoteLines.Add(FString::Printf(TEXT("cell (%d, %d): the step before the arrival %s has its nearest voxel %s air in the chunk, %s to the single-voxel reader"),
							Cell.Cell.X, Cell.Cell.Y, *JsonVector(Before), *JsonVector(At), bReaderSolid ? TEXT("solid") : TEXT("air")));
						if (bReaderSolid)
						{
							Reasons.Add(FString::Printf(TEXT("the chunk and the single-voxel reader disagree at %s"), *JsonVector(At)));
						}
					}
				}
			}
			// The tube's floor across its full width, in the same chunks (a diagnostic: it fails nothing); its chunks and time apart
			{
				const int32 ChunksBefore = Chunks.Chunks.Num();
				const double T0 = FPlatformTime::Seconds();
				// A cut's class by the single-voxel reader without the caves at its opening's voxel (read only at a cut column)
				const FVoxelCaveEntranceContext& Context = Contexts[Index];
				const TFunction<bool(const FIntVector&)> WithoutCaves = [&Context](const FIntVector& Grid)
				{
					const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
					return FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize, Grid),
						Context.VoxelSize, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
				};
				OutWidths[Index] = FVoxelCaveEntrances::ProbeFloorWidth(Context, Site, [&Chunks](const FIntVector& Grid) { return Chunks.IsSolidAt(Grid); },
					Context.VoxelSize, false, WithoutCaves);
				OutWidthTally.Ms += (FPlatformTime::Seconds() - T0) * 1.0e3;
				OutWidthTally.ChunksAdded += Chunks.Chunks.Num() - ChunksBefore;
				OutWidthRead[Index] = true;
				OutWidthTally.Add(OutWidths[Index], Site.bThroughFloor);
			}
			if (Reasons.Num() > 0)
			{
				++Failures;
				OutSiteChecks[Index] = FString::Join(Reasons, TEXT("; "));
				OutLines.Add(FString::Printf(TEXT("cell (%d, %d): %s"), Cell.Cell.X, Cell.Cell.Y, *OutSiteChecks[Index]));
			}
			else
			{
				OutSiteChecks[Index] = TEXT("ok");
			}
		}
		return Failures;
	}

	/**
	 * The cells over a window: their contexts made on the game thread, the cells computed on the workers, the sites'
	 * numbers; logged and written to Saved/Caves/<configuration>_<tag>.json.
	 */
	void Survey(UVoxelChunkManager& Manager, const FVector2D& Centre, double Half, const FString& Tag, const FOptions& Options)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		if (!FVoxelCaveEntrances::AppliesToWorld(Config) || !Manager.GetWorldMode())
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.CaveEntrances.Survey [%s]: cave entrances do not apply (not a plane or an island meshed smooth, or no caves with an enabled layer)"),
				*Config.GetName());
			return;
		}
		const FVoxelCaveEntranceSettings S = Options.Settings.Sanitized(Config.VoxelSize);
		const int32 Seed = Config.GetNoiseParams().Seed;

		// The window's cells: those whose first candidate stands in the window
		TArray<FIntPoint> CellCoords;
		const FIntPoint Low = FVoxelCaveEntrances::CellAt(S, Centre.X - Half, Centre.Y - Half);
		const FIntPoint High = FVoxelCaveEntrances::CellAt(S, Centre.X + Half, Centre.Y + Half);
		for (int32 CY = Low.Y; CY <= High.Y; ++CY)
		{
			for (int32 CX = Low.X; CX <= High.X; ++CX)
			{
				const FVector2D First = FVoxelCaveEntrances::CandidatePoint(S, Seed, FIntPoint(CX, CY), 0);
				if (FMath::Abs(First.X - Centre.X) <= Half && FMath::Abs(First.Y - Centre.Y) <= Half)
				{
					CellCoords.Add(FIntPoint(CX, CY));
				}
			}
		}
		if (CellCoords.Num() == 0)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.CaveEntrances.Survey [%s]: no cell in the window"), *Config.GetName());
			return;
		}

		// Each cell's context on the game thread, timed; then the cells on the workers, each timed
		TArray<FVoxelCaveEntranceContext> Contexts;
		Contexts.SetNum(CellCoords.Num());
		TArray<double> GatherMs;
		GatherMs.SetNum(CellCoords.Num());
		for (int32 Index = 0; Index < CellCoords.Num(); ++Index)
		{
			const double T0 = FPlatformTime::Seconds();
			Manager.MakeCaveEntranceContext(CellCoords[Index], S, Contexts[Index]);
			Contexts[Index].bProbeTubeSides = Options.bProbeTubeSides;
			// The survey computes its own cells from these contexts (not the world's store), so pockets=0 changes no stored cell
			Contexts[Index].bRefusePockets = Options.bRefusePockets;
			GatherMs[Index] = (FPlatformTime::Seconds() - T0) * 1.0e3;
		}
		TArray<TSharedPtr<const FVoxelCaveEntranceCell>> Cells;
		Cells.SetNum(CellCoords.Num());
		TArray<double> CellMs;
		CellMs.SetNum(CellCoords.Num());
		const double ComputeStart = FPlatformTime::Seconds();
		ParallelFor(CellCoords.Num(), [&](int32 Index)
		{
			const double T0 = FPlatformTime::Seconds();
			Cells[Index] = FVoxelCaveEntrances::ComputeCell(Contexts[Index], CellCoords[Index]);
			CellMs[Index] = (FPlatformTime::Seconds() - T0) * 1.0e3;
		}, EParallelForFlags::Unbalanced);
		const double ComputeMs = (FPlatformTime::Seconds() - ComputeStart) * 1.0e3;

		// The shallow-step probe and the floor probe (a voxel of tolerance) on every site, on the workers
		TArray<FVoxelCaveEntranceShallowProbe> Probes;
		Probes.SetNum(Cells.Num());
		TArray<FVoxelCaveEntranceFloorProbe> Floors;
		Floors.SetNum(Cells.Num());
		TArray<EVoxelCaveEntrancePocket> Pockets;
		Pockets.Init(EVoxelCaveEntrancePocket::Open, Cells.Num());
		ParallelFor(Cells.Num(), [&](int32 Index)
		{
			if (Cells[Index]->bHasSite)
			{
				Probes[Index] = FVoxelCaveEntrances::ProbeShallowSteps(Contexts[Index], Cells[Index]->Site);
				Floors[Index] = FVoxelCaveEntrances::ProbeFloor(Contexts[Index], Cells[Index]->Site, Contexts[Index].VoxelSize);
				Pockets[Index] = FVoxelCaveEntrances::IsPocket(Contexts[Index], Cells[Index]->Site);
			}
		}, EParallelForFlags::Unbalanced);

		// The check against the generated chunks, before the site list that carries each checked site's answer
		int32 Checked = 0;
		int32 CheckNoteCount = 0;
		TArray<FString> CheckLines, CheckNotes, SiteChecks;
		TArray<FVoxelCaveEntranceFloorWidth> Widths;
		TArray<bool> WidthRead;
		FFloorWidthTally WidthTally;
		const int32 CheckFailures = Options.Check > 0
			? Check(Manager, Config, Contexts, Cells, Options.Check, Checked, CheckNoteCount, CheckLines, CheckNotes, SiteChecks, Widths, WidthRead, WidthTally) : 0;

		// Every heading of every candidate the cells walked (the valid ones, from the steepest down to the site's), walked
		// again for why the floor refused it; on the workers
		TArray<TArray<int32>> CellRefusals;
		CellRefusals.SetNum(Cells.Num());
		ParallelFor(Cells.Num(), [&](int32 Index)
		{
			const FVoxelCaveEntranceCell& Cell = *Cells[Index];
			TArray<int32>& Counts = CellRefusals[Index];
			Counts.Init(0, NumRefusalKeys);
			for (int32 K = 0; K < Cell.CandidateRejects.Num(); ++K)
			{
				const EReject Reject = Cell.CandidateRejects[K];
				const bool bWalked = (Cell.bHasSite && K == Cell.Site.Candidate) || Reject == EReject::Surfaced || Reject == EReject::TooLong
					|| Reject == EReject::Floor || Reject == EReject::ShallowStep || Reject == EReject::NoFloor || Reject == EReject::Pocket;
				if (!bWalked)
				{
					continue;
				}
				for (int32 Heading = 0; Heading < FMath::Max(S.Headings, 1); ++Heading)
				{
					FVoxelCaveEntranceSite Tried;
					EVoxelCaveEntranceFloorRefusal Refusal = EVoxelCaveEntranceFloorRefusal::None;
					const EReject Walked = FVoxelCaveEntrances::WalkCandidate(Contexts[Index], Cell.Cell, K, Heading, Tried, &Refusal);
					const int32 Key = Walked == EReject::None ? RefusalArrived
						: Refusal != EVoxelCaveEntranceFloorRefusal::None ? static_cast<int32>(Refusal) - 1
						: RefusalOther;
					++Counts[Key];
				}
			}
		}, EParallelForFlags::Unbalanced);
		int32 Refusals[NumRefusalKeys] = {};
		for (const TArray<int32>& Counts : CellRefusals)
		{
			for (int32 Key = 0; Key < NumRefusalKeys; ++Key)
			{
				Refusals[Key] += Counts[Key];
			}
		}

		// The numbers
		int32 MouthlessSteep = 0;
		int32 Sites = 0, Steep = 0, ShallowSteps = 0, ShallowViolations = 0, Evaluated = 0, UnderWater = 0, ThroughFloor = 0, FloorViolations = 0, PocketCount = 0, PocketThroughFloor = 0,
			PocketCapped = 0, PocketNotCave = 0;
		TArray<int32> ByHeading;
		ByHeading.Init(0, S.Headings);
		int32 Rejects[NumRejects] = {};
		int32 SlopeClasses[4] = {};
		TArray<int32> KeptRank;
		KeptRank.Init(0, S.Candidates);
		int32 NotSteepest[4] = {};
		int32 NotSteepestLost15 = 0;
		TArray<double> Lengths, Depths;
		TArray<FString> ShallowLines;
		FString SiteList;
		for (int32 Index = 0; Index < Cells.Num(); ++Index)
		{
			const FVoxelCaveEntranceCell& Cell = *Cells[Index];
			for (const EReject Reject : Cell.CandidateRejects)
			{
				++Rejects[FMath::Min(static_cast<int32>(Reject), NumRejects - 1)];
				Evaluated += Reject != EReject::Probability ? 1 : 0;
				UnderWater += Reject == EReject::UnderWater ? 1 : 0;
			}
			ShallowSteps += Probes[Index].Shallow;
			ShallowViolations += Probes[Index].Violations.Num();
			for (const FString& Line : Probes[Index].Violations)
			{
				ShallowLines.Add(FString::Printf(TEXT("cell (%d, %d) %s"), Cell.Cell.X, Cell.Cell.Y, *Line));
			}
			if (!Cell.bHasSite)
			{
				// A cell with no site whose steepest valid candidate (one the walk read) stands on 15 degrees or more
				float Steepest = -1.0f;
				for (int32 K = 0; K < Cell.CandidateRejects.Num(); ++K)
				{
					const EReject Reject = Cell.CandidateRejects[K];
					if (Reject == EReject::Surfaced || Reject == EReject::TooLong || Reject == EReject::Floor || Reject == EReject::ShallowStep || Reject == EReject::NoFloor
						|| Reject == EReject::Pocket)
					{
						Steepest = FMath::Max(Steepest, Cell.CandidateSlopes[K]);
					}
				}
				MouthlessSteep += Steepest >= 15.0f ? 1 : 0;
				continue;
			}
			const FVoxelCaveEntranceSite& Site = Cell.Site;
			++Sites;
			ThroughFloor += Site.bThroughFloor ? 1 : 0;
			// The pockets count the pocket state alone; a fill that hit its cap or did not start in cave air is counted apart
			const bool bPocket = Pockets[Index] == EVoxelCaveEntrancePocket::Pocket;
			PocketCount += bPocket ? 1 : 0;
			PocketThroughFloor += bPocket && Site.bThroughFloor ? 1 : 0;
			PocketCapped += Pockets[Index] == EVoxelCaveEntrancePocket::Capped ? 1 : 0;
			PocketNotCave += Pockets[Index] == EVoxelCaveEntrancePocket::NotCaveAir ? 1 : 0;
			FloorViolations += Floors[Index].Violations.Num() > 0 ? 1 : 0;
			++ByHeading[FMath::Clamp(Site.Heading, 0, ByHeading.Num() - 1)];
			Steep += Site.SlopeDegrees >= 15.0f ? 1 : 0;
			++SlopeClasses[Site.SlopeDegrees < 15.0f ? 0 : Site.SlopeDegrees < 30.0f ? 1 : Site.SlopeDegrees < 45.0f ? 2 : 3];
			// The site's rank among its cell's valid candidates (no column, probability or slope reject), the steepest first; a
			// site not on its steepest valid candidate counted by that candidate's slope class, and apart where it fell under 15 degrees from 15 or more (G431)
			float SteepestValid = -1.0f;
			const int32 Rank = FVoxelCaveEntrances::GetKeptRank(Cell, SteepestValid);
			++KeptRank[FMath::Clamp(Rank, 0, KeptRank.Num() - 1)];
			if (Rank > 0)
			{
				++NotSteepest[SteepestValid < 15.0f ? 0 : SteepestValid < 30.0f ? 1 : SteepestValid < 45.0f ? 2 : 3];
				NotSteepestLost15 += Site.SlopeDegrees < 15.0f && SteepestValid >= 15.0f ? 1 : 0;
			}
			Lengths.Add(Site.Length);
			Depths.Add(Site.ArrivalDepth);
			if (Options.bSites)
			{
				// "heading" stays the heading's degrees, as the scripts read it; "heading_index" is which of the candidate's headings
				SiteList += FString::Printf(TEXT("%s  {\"cell\": [%d, %d], \"candidate\": %d, \"mouth\": %s, \"slope\": %.2f, \"heading\": %.2f, \"heading_index\": %d, \"through_floor\": %d, \"arrival\": %s, \"depth\": %.2f, \"length\": %.1f, \"arrival_wet\": %d, \"floor_drop\": %.2f, \"arrival_rise\": %.2f, \"pocket\": %s, \"pocket_state\": \"%s\"%s%s}"),
					SiteList.IsEmpty() ? TEXT("") : TEXT(",\n"), Cell.Cell.X, Cell.Cell.Y, Site.Candidate, *JsonVector(Site.Mouth), Site.SlopeDegrees, Site.HeadingDegrees,
					Site.Heading, Site.bThroughFloor ? 1 : 0, *JsonVector(Site.Arrival), Site.ArrivalDepth / 100.0f, Site.Length / 100.0f,
					IsColumnWet(Contexts[Index], Site.Arrival) ? 1 : 0, Floors[Index].DeepestDrop / 100.0f, Floors[Index].ArrivalRise / 100.0f, bPocket ? TEXT("true") : TEXT("false"), LexToString(Pockets[Index]),
					WidthRead.IsValidIndex(Index) && WidthRead[Index] ? *FString::Printf(TEXT(", \"floor_width\": %s"), *FloorWidthJson(Widths[Index])) : TEXT(""),
					SiteChecks.IsValidIndex(Index) && !SiteChecks[Index].IsEmpty() ? *FString::Printf(TEXT(", \"check\": \"%s\""), *SiteChecks[Index].ReplaceCharWithEscapedChar()) : TEXT(""));
			}
		}

		// Land: the share of the evaluated candidates' columns over the water plus the margin, which sample the window
		// uniformly; the sites a km2 of it
		const double AreaKm2 = CellCoords.Num() * FMath::Square(static_cast<double>(S.CellSize) / 1.0e5);
		const double LandShare = Evaluated > 0 ? 1.0 - static_cast<double>(UnderWater) / Evaluated : 0.0;
		const double PerKm2Land = LandShare > 0.0 ? Sites / (AreaKm2 * LandShare) : 0.0;
		const double ShareSlope15 = Sites > 0 ? static_cast<double>(Steep) / Sites : 0.0;

		FString RejectJson, RankJson, HeadingJson, RefusalJson;
		for (int32 Index = 0; Index < NumRefusalKeys; ++Index)
		{
			RefusalJson += FString::Printf(TEXT("%s\"%s\": %d"), Index ? TEXT(", ") : TEXT(""), RefusalKeys[Index], Refusals[Index]);
		}
		for (int32 Index = 0; Index < NumRejects; ++Index)
		{
			RejectJson += FString::Printf(TEXT("%s\"%s\": %d"), Index ? TEXT(", ") : TEXT(""), RejectKeys[Index], Rejects[Index]);
		}
		for (int32 Index = 0; Index < KeptRank.Num(); ++Index)
		{
			RankJson += FString::Printf(TEXT("%s%d"), Index ? TEXT(", ") : TEXT(""), KeptRank[Index]);
		}
		for (int32 Index = 0; Index < ByHeading.Num(); ++Index)
		{
			HeadingJson += FString::Printf(TEXT("%s%d"), Index ? TEXT(", ") : TEXT(""), ByHeading[Index]);
		}
		const FVector Origin = Config.WorldOrigin;
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"version\": %d, \"centre\": [%.0f, %.0f], \"half\": %.0f, \"world_origin\": [%.1f, %.1f, %.1f], \"floor_z\": %.0f,\n")
			TEXT(" \"settings\": {\"candidates\": %d, \"cell\": %.0f, \"probability\": %.3f, \"angle\": %.2f, \"len\": %.0f, \"width\": %.0f, \"slope\": [%.2f, %.2f], \"into\": %.2f, \"drop\": %.2f, \"headings\": %d, \"sides\": %d, \"pockets\": %d},\n")
			TEXT(" \"cells\": %d, \"sites\": %d, \"no_site\": %d, \"through_floor\": %d, \"by_heading\": [%s], \"floor_violations\": %d, \"pockets\": %d, \"pockets_through_floor\": %d, \"pockets_capped\": %d, \"pockets_not_cave\": %d,\n \"rejects\": {%s},\n \"refusals\": {%s}, \"mouthless_steep\": %d,\n \"kept_rank\": [%s],\n")
			TEXT(" \"not_steepest\": {\"under_15\": %d, \"15_to_30\": %d, \"30_to_45\": %d, \"45_up\": %d}, \"not_steepest_lost_15\": %d,\n")
			TEXT(" \"share_slope_15\": %.4f, \"slope_classes\": {\"under_15\": %d, \"15_to_30\": %d, \"30_to_45\": %d, \"45_up\": %d},\n")
			TEXT(" \"land_share\": %.4f, \"per_km2_land\": %.3f,\n \"length_m\": %s, \"arrival_depth_m\": %s,\n \"gather_ms\": %s, \"cell_ms\": %s, \"compute_ms\": %.1f,\n")
			TEXT(" \"checked\": %d, \"check_failures\": %d, \"check_notes\": %d, \"shallow_steps\": %d, \"shallow_violations\": %d,\n")
			TEXT(" \"floor_width\": {\"sites\": %d, \"stations\": %d, \"columns\": %d, \"tolerance_m\": %.2f, \"round\": %s, \"centre\": %s, \"on_probed_lines\": %d, \"between_lines\": %d, \"between_lines_columns\": %d, \"underground_before_join_centre\": %d, \"underground_before_join_round_only\": %d, \"outside_tube\": %d, \"shared_columns\": %d, \"arrival_ambiguous\": %d, \"arrival_unmatched\": %d, \"chunks_added\": %d, \"ms\": %.1f}%s\n}\n"),
			*Config.GetName(), *Tag, FVoxelCaveEntrances::Version, Centre.X, Centre.Y, Half, Origin.X, Origin.Y, Origin.Z, Contexts[0].FloorZ,
			S.Candidates, S.CellSize, S.Probability, S.DescentAngle, S.MaxLength, S.Width, S.SlopeMin, S.SlopeMax, S.IntoSlopeMinAngle,
			S.ArrivalDrop / 100.0f, S.Headings, Options.bProbeTubeSides ? 1 : 0, Options.bRefusePockets ? 1 : 0,
			CellCoords.Num(), Sites, CellCoords.Num() - Sites, ThroughFloor, *HeadingJson, FloorViolations, PocketCount, PocketThroughFloor, PocketCapped, PocketNotCave, *RejectJson, *RefusalJson, MouthlessSteep, *RankJson,
			NotSteepest[0], NotSteepest[1], NotSteepest[2], NotSteepest[3], NotSteepestLost15,
			ShareSlope15, SlopeClasses[0], SlopeClasses[1], SlopeClasses[2], SlopeClasses[3],
			LandShare, PerKm2Land, *Spread(Lengths, 0.01), *Spread(Depths, 0.01), *Spread(GatherMs, 1.0, true), *Spread(CellMs, 1.0, true), ComputeMs,
			Checked, CheckFailures, CheckNoteCount, ShallowSteps, ShallowViolations,
			WidthTally.Sites, WidthTally.Stations, WidthTally.Columns, Config.VoxelSize / 100.0f, *WidthTally.MeasureJson(0), *WidthTally.MeasureJson(1), WidthTally.OnLines,
			WidthTally.BetweenLines, WidthTally.BetweenLinesColumns, WidthTally.UndergroundBeforeCentre, WidthTally.UndergroundBeforeRoundOnly, WidthTally.OutsideTube,
			WidthTally.SharedColumns, WidthTally.ArrivalAmbiguous, WidthTally.ArrivalUnmatched,
			WidthTally.ChunksAdded, WidthTally.Ms,
			Options.bSites ? *FString::Printf(TEXT(",\n \"site_list\": [\n%s\n ]"), *SiteList) : TEXT(""));
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Tag);
		FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.CaveEntrances.Survey [%s]: (%.0f, %.0f) +- %.0f uu, %d candidates a cell, %d headings, drop %.0f uu, sides %d, pockets %d: %d cells, %d sites (%.1f %% at 15 degrees or more, %.2f a km2 of land; %d through the floor; %d into a pocket, %d of them through the floor, %d whose pocket fill hit its cap, %d whose arrival is not cave air; %d with a floor probe violation); ")
			TEXT("rejects %s; headings walked %s, %d cells with no site on a valid candidate of 15 degrees or more; a cell's context %s ms, a cell %s ms; checked %d, %d failing, %d passing only by the tolerance of the 8; the floor across its full width on %d checked sites: cut from the round floor %s, from the centre floor %s, %d on the rule's three lines, %d between them (%d columns); underground before the join from the centre floor %d, from the round floor only %d; %d columns beside the tube not read; %d columns under two stations read once; openings matched at both axis points %d, at neither %d; %d chunks added, %.0f ms; %d shallow steps, %d violating -> %s"),
			*Config.GetName(), Centre.X, Centre.Y, Half, S.Candidates, S.Headings, S.ArrivalDrop, Options.bProbeTubeSides ? 1 : 0, Options.bRefusePockets ? 1 : 0, CellCoords.Num(), Sites,
			100.0 * ShareSlope15, PerKm2Land, ThroughFloor, PocketCount, PocketThroughFloor, PocketCapped, PocketNotCave, FloorViolations, *RejectJson, *RefusalJson, MouthlessSteep,
			*Spread(GatherMs, 1.0, true), *Spread(CellMs, 1.0, true), Checked, CheckFailures, CheckNoteCount, WidthTally.Sites, *WidthTally.MeasureLine(0), *WidthTally.MeasureLine(1),
			WidthTally.OnLines, WidthTally.BetweenLines, WidthTally.BetweenLinesColumns, WidthTally.UndergroundBeforeCentre,
			WidthTally.UndergroundBeforeRoundOnly, WidthTally.OutsideTube, WidthTally.SharedColumns, WidthTally.ArrivalAmbiguous,
			WidthTally.ArrivalUnmatched, WidthTally.ChunksAdded, WidthTally.Ms, ShallowSteps, ShallowViolations, *Path);
		for (int32 Index = 0; Index < FMath::Min(CheckLines.Num(), 20); ++Index)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.Survey [%s]: check: %s"), *Config.GetName(), *CheckLines[Index]);
		}
		for (const FString& Note : CheckNotes)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.CaveEntrances.Survey [%s]: check note: %s"), *Config.GetName(), *Note);
		}
		for (int32 Index = 0; Index < FMath::Min(ShallowLines.Num(), 20); ++Index)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.Survey [%s]: shallow step: %s"), *Config.GetName(), *ShallowLines[Index]);
		}
	}
}

namespace VoxelCaveEntranceConsole
{
	/**
	 * The sites within a radius of a centre on one world, nearest first (ListCaveEntrances: the cells there computed where
	 * they are not stored), then the store's cell count and size and the manager's counts.
	 */
	void List(UVoxelChunkManager& Manager, const FVector2D& Centre, double Radius)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const TSharedPtr<const FVoxelCaveEntrances> Store = Manager.GetCaveEntrances();
		if (!Store.IsValid())
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.CaveEntrances.List [%s]: no cave entrances on this world"), *Config.GetName());
			return;
		}
		// The square's missing cells are computed here on the game thread: at most about 400 of them (a side of 19 cells
		// meets at most 20 a row), so a large radius cannot hitch the game for long
		const double MaxRadius = 9.5 * Store->GetSettings().CellSize;
		if (Radius > MaxRadius)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.List [%s]: radius %.0f uu capped to %.0f uu (about 400 cells of %.0f uu)"),
				*Config.GetName(), Radius, MaxRadius, Store->GetSettings().CellSize);
			Radius = MaxRadius;
		}
		TArray<FVoxelCaveEntranceSite> Sites;
		Manager.ListCaveEntrances(FBox2D(Centre - FVector2D(Radius), Centre + FVector2D(Radius)), Sites);
		Sites.RemoveAll([&Centre, Radius](const FVoxelCaveEntranceSite& Site) { return FVector2D::Distance(FVector2D(Site.Mouth), Centre) > Radius; });
		Sites.StableSort([&Centre](const FVoxelCaveEntranceSite& A, const FVoxelCaveEntranceSite& B)
		{
			return FVector2D::DistSquared(FVector2D(A.Mouth), Centre) < FVector2D::DistSquared(FVector2D(B.Mouth), Centre);
		});
		UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.CaveEntrances.List [%s]: %d sites within %.0f uu of (%.0f, %.0f), nearest first"),
			*Config.GetName(), Sites.Num(), Radius, Centre.X, Centre.Y);
		for (const FVoxelCaveEntranceSite& Site : Sites)
		{
			// The arrival's column under water: a water body's surface over its generated ground (the relief's top)
			const double Ground = Manager.GetGeneratedSurfacePoint(Site.Arrival).Z;
			FVoxelWaterSample Water;
			const bool bWet = Manager.SampleWater(FVector(Site.Arrival.X, Site.Arrival.Y, Ground), Water) && Water.bWater && Water.SurfaceLevel > Ground;
			UE_LOG(LogVoxelStreaming, Log,
				TEXT("  cell (%d, %d) at %.0f uu: mouth (%.0f, %.0f, %.0f), slope %.1f deg, heading %.1f deg, arrival (%.0f, %.0f, %.0f) %.1f m deep, %.1f m long, wet=%d"),
				Site.Cell.X, Site.Cell.Y, FVector2D::Distance(FVector2D(Site.Mouth), Centre), Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z, Site.SlopeDegrees,
				Site.HeadingDegrees, Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z, Site.ArrivalDepth / 100.0f, Site.Length / 100.0f, bWet ? 1 : 0);
		}
		const FVoxelCaveEntranceStats Stats = Manager.GetCaveEntranceStats();
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.CaveEntrances.List [%s]: the store holds %d cells, %.1f KB; requests put back %lld, cell jobs started %lld, cells stored by jobs %lld, ")
			TEXT("cells computed here %lld, jobs in flight %d (most %d), context ms max %.3f total %.1f"),
			*Config.GetName(), Store->NumCells(), Store->GetAllocatedSize() / 1024.0, Stats.RequestsHeld, Stats.CellJobsStarted, Stats.CellsStored,
			Stats.CellsComputedHere, Stats.CellJobsInFlight, Stats.MaxCellJobsInFlight, Stats.ContextMsMax, Stats.ContextMsTotal);
	}
}

// Console: voxel.World.CaveEntrances.List [x y | pawn] [radius=80000]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveEntranceListCmd(
	TEXT("voxel.World.CaveEntrances.List"),
	TEXT("The cave entrances' sites within a radius of a point, nearest first (the cells there computed on the game thread where they are not stored): ")
	TEXT("voxel.World.CaveEntrances.List [x y | pawn] [radius=80000]. Without a point, the pawn (else the origin). The radius is capped at 9.5 cells (about 400 cells computed at most; a Warning says so). ")
	TEXT("Logs each site's mouth, slope, heading, arrival, its depth, the tunnel's length and wet=1 where water stands over the arrival's column, then the store's cell count and size and the chunk manager's counts ")
	TEXT("(requests put back for their cells, cell jobs, cells stored, the game thread's context time)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.List: no PIE/Game world found (start PIE first)"));
			return;
		}
		TArray<FString> Positional;
		double Radius = 80000.0;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value) && Key.Equals(TEXT("radius"), ESearchCase::IgnoreCase))
			{
				Radius = FMath::Max(100.0, FCString::Atod(*Value));
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		FVector2D Centre = FVector2D::ZeroVector;
		const APlayerController* PC = TargetWorld->GetFirstPlayerController();
		if (Positional.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Positional[0]), FCString::Atod(*Positional[1]));
		}
		else if (PC && PC->GetPawn())
		{
			Centre = FVector2D(PC->GetPawn()->GetActorLocation());
		}
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelCaveEntranceConsole::List(*CM, Centre, Radius);
			}
		}
	}));

// Console: voxel.World.CaveEntrances.Survey [x y | pawn] [half=400000] [tag] [sites] [key=value ...]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveEntranceSurveyCmd(
	TEXT("voxel.World.CaveEntrances.Survey"),
	TEXT("The cave entrance cells over a window of every play world they could apply to (the terrain variety plan, section 6.6): ")
	TEXT("voxel.World.CaveEntrances.Survey [x y | pawn] [half=400000] [tag] [sites] [key=value ...]. ")
	TEXT("The keys override the world's entrance settings for the run (so it runs on a world whose entrances are off): candidates=<n> cell=<m> angle=<degrees> ")
	TEXT("len=<m> width=<m> prob=<0..1> slope=<min>-<max> into=<degrees> drop=<m> headings=<n>, sides=0|1 (the walk and the floor probe read the tube's floor to either side too), ")
	TEXT("pockets=0|1 (exactly 0 or 1; default 1: a heading that arrives in a pocket is refused, D247; 0 computes the window's cells without the refusal, echoed as pockets in the line and the settings), ")
	TEXT("and check=<n> checks the first n sites against the chunks the CPU generator makes (the arrival, the step before it, and the tube's floor at the centre and half the radius either side), ")
		TEXT("and reads each checked site's floor across its full width in the same chunks (G433: a column at every voxel across, cut where no solid voxel lies within the drop and a voxel under the floor, ")
		TEXT("measured from the tube's floor in the column read (the lowest point the carve removes there) and from the tube's floor under the axis; columns beside the tube not read (outside_tube); a column under two stations read once, at the nearer (shared_columns); ")
		TEXT("the arrival's own station not read; at the join under 1.5 m back from the arrival (through the floor, from the axis point over the opening), else before it; ")
		TEXT("underground where the opening's voxel is rock without the caves, a cave's, else at the surface; a diagnostic, it fails nothing). ")
	TEXT("A cell is in the window when its first candidate is. Logs the cells, the sites, how steep they stand, those through the floor, the rejects and a cell's cost; ")
	TEXT("the numbers go to Saved/Caves/<configuration>_<tag>.json (sites: each site listed, with arrival_wet: water over the arrival's column, heading_index, through_floor, ")
	TEXT("floor_drop: the deepest drop under an opening in the tube's floor and arrival_rise, in m; pocket: a tunnel of either kind, through the floor or at its centre, whose cave reaches no further than R + 2V from its axis; pocket_state: open, pocket, capped (the fill hit its cap before it could tell) or not_cave (the arrival's nearest voxel is not cave air); pockets counts both kinds, pockets_through_floor the first, pockets_capped and pockets_not_cave the other two states; floor_width on a checked site: round and centre, each cut, columns, at_join, before_join, underground (with underground_at_join, underground_before_join), at_surface and the deepest cut's deepest_m, back_m from the arrival and offset_m from the axis, left positive, ")
		TEXT("on_probed_lines, the columns cut on the rule's three lines, and between_lines, those cut within half the radius on none of them; the summary's floor_width counts the sites with a cut by measure, at the join, before it, centre arrivals, through the floor, underground (at the join, before it) and at the surface, ")
		TEXT("the sites cut on the lines and between them (and those columns), of the sites with an underground cut before the join those cut from the centre floor and those from the round floor only, the columns beside the tube, the columns under two stations, the openings matched to the rule's floor points at both axis points and at neither (arrival_ambiguous, arrival_unmatched), the chunks the read added and its time)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.Survey: no PIE/Game world found (start PIE first)"));
			return;
		}
		// The keys and the sites flag wherever they stand; the rest positional
		TArray<FString> Positional;
		TArray<TPair<FString, FString>> Keys;
		bool bSites = false;
		FString HalfKey;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value))
			{
				if (Key.Equals(TEXT("half"), ESearchCase::IgnoreCase))
				{
					HalfKey = Value;
				}
				else
				{
					Keys.Add(TPair<FString, FString>(Key.ToLower(), Value));
				}
			}
			else if (Arg.Equals(TEXT("sites"), ESearchCase::IgnoreCase))
			{
				bSites = true;
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		FVector2D Centre = FVector2D::ZeroVector;
		int32 Next = 0;
		if (Positional.Num() >= 1 && Positional[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (PC && PC->GetPawn())
			{
				Centre = FVector2D(PC->GetPawn()->GetActorLocation());
			}
			Next = 1;
		}
		else if (Positional.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Positional[0]), FCString::Atod(*Positional[1]));
			Next = 2;
		}
		// half=<uu> as a key, or the positional after the centre (then the tag follows it)
		double Half = 400000.0;
		if (!HalfKey.IsEmpty())
		{
			Half = FMath::Max(1000.0, FCString::Atod(*HalfKey));
		}
		else if (Positional.Num() > Next)
		{
			Half = FMath::Max(1000.0, FCString::Atod(*Positional[Next]));
			++Next;
		}
		const FString Tag = Positional.Num() > Next ? Positional[Next] : TEXT("survey");

		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (!CM || !CM->GetConfiguration())
			{
				continue;
			}
			// The world's own settings (the defaults where it has no cave configuration), then the keys
			const UVoxelWorldConfiguration& Config = *CM->GetConfiguration();
			VoxelCaveEntranceConsole::FOptions Options;
			Options.Settings = Config.CaveConfiguration ? Config.CaveConfiguration->Entrances : FVoxelCaveEntranceSettings();
			Options.bSites = bSites;
			bool bKeysRead = true;
			for (const TPair<FString, FString>& Key : Keys)
			{
				if (!VoxelCaveEntranceConsole::ApplyKey(Key.Key, Key.Value, Options))
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.CaveEntrances.Survey: the key %s=%s is not known (candidates, cell, angle, len, width, prob, slope=<min>-<max>, into, drop, headings, sides, pockets=0|1, check)"),
						*Key.Key, *Key.Value);
					bKeysRead = false;
				}
			}
			if (bKeysRead)
			{
				VoxelCaveEntranceConsole::Survey(*CM, Centre, Half, Tag, Options);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
