// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Relief.Overhangs: cliffs over a window of a plane or island world, and from their feet (one a tile of
// 6000 uu along each cliff) walks on foot to a place under the cliff's rock (Documentation/TERRAIN_VARIETY_PLAN.md, D229's cliff with an overhang). The
// search is FVoxelOverhangSurvey's; this file gives it the world's own readers: the relief's top for the columns and the
// terrain's field, with no caves and no cave entrances, and the water for the open rule, so an overhang found is the
// relief's and no walk runs through water.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "Diagnostics/VoxelCaveRouteRules.h"
#include "Diagnostics/VoxelOverhangField.h"
#include "IVoxelWorldMode.h"
#include "VoxelCaveRoute.h"
#include "VoxelData.h"
#include "VoxelNoiseTypes.h"
#include "VoxelOverhangSurvey.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "Async/ParallelFor.h"
#include "Containers/Map.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/CString.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelOverhangConsole
{
	/** States the walk's search pops before it gives up */
	constexpr int32 MaxNodes = 8000000;
	/** How far under the foot the walk's box reaches, uu */
	constexpr double BoxDepth = 1000.0;
	/** Half the walk box's side about the foot at most, uu */
	constexpr double BoxHalfMax = 3000.0;
	/** The window's half side at most, uu: 3335 x 3335 columns, about 11 million, their arrays some 200 MB */
	constexpr double HalfMax = 500000.0;

	/** A run's options: the window in uu, the four lengths in metres, the walks' count */
	struct FOptions
	{
		double HalfUU = 200000.0;
		double CliffM = 30.0;
		double RunM = 20.0;
		double RoofM = 15.0;
		double UnderM = 2.0;
		int32 MaxWalks = 200;
		FString Tag = TEXT("survey");
		/** hold=1: the walks search with the hold rule set (FVoxelOverhangParams::bHold, D254); hold=0 the reference line's rules */
		bool bHold = true;
	};

	/**
	 * One key=value applied to the options: half=<uu> (at most HalfMax), cliff=<m>, run=<m>, roof=<m>, under=<m>, max=<count>,
	 * hold=0|1.
	 * @param Key The key, lower case
	 * @param Value Its value: a positive number (max: a positive whole number; hold: exactly 0 or 1)
	 * @param Options The options it is applied to
	 * @param OutWhy Why it was refused, when the call returns false
	 * @return False for a key it does not know, a value that is not a positive number, a half over HalfMax, or a hold other
	 *         than 0 or 1
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options, FString& OutWhy)
	{
		if (Key == TEXT("hold"))
		{
			if (Value != TEXT("0") && Value != TEXT("1"))
			{
				OutWhy = FString::Printf(TEXT("hold=%s is not 0 or 1"), *Value);
				return false;
			}
			Options.bHold = Value == TEXT("1");
			return true;
		}
		const bool bNumber = !Value.IsEmpty() && FCString::IsNumeric(*Value) && FCString::Atod(*Value) > 0.0;
		if (Key == TEXT("max"))
		{
			int32 Count = 0;
			if (!bNumber || Value.Contains(TEXT(".")) || (Count = FCString::Atoi(*Value)) <= 0)
			{
				OutWhy = FString::Printf(TEXT("max=%s is not a positive whole number"), *Value);
				return false;
			}
			Options.MaxWalks = Count;
			return true;
		}
		double* Target = Key == TEXT("half") ? &Options.HalfUU : Key == TEXT("cliff") ? &Options.CliffM : Key == TEXT("run") ? &Options.RunM
			: Key == TEXT("roof") ? &Options.RoofM : Key == TEXT("under") ? &Options.UnderM : nullptr;
		if (!Target)
		{
			OutWhy = FString::Printf(TEXT("the key %s=%s is not known (half, cliff, run, roof, under, max, hold)"), *Key, *Value);
			return false;
		}
		if (!bNumber)
		{
			OutWhy = FString::Printf(TEXT("%s=%s is not a positive number"), *Key, *Value);
			return false;
		}
		if (Target == &Options.HalfUU && FCString::Atod(*Value) > HalfMax)
		{
			OutWhy = FString::Printf(TEXT("half=%s is over %.0f uu (the lattice's arrays)"), *Value, HalfMax);
			return false;
		}
		*Target = FCString::Atod(*Value);
		return true;
	}

	/** @return Whether a tag is letters, digits, underscores and hyphens only, and not empty: it names files and is written in JSON */
	bool IsTagValid(const FString& Tag)
	{
		if (Tag.IsEmpty())
		{
			return false;
		}
		for (const TCHAR Char : Tag)
		{
			if (!FChar::IsAlnum(Char) && Char != TEXT('_') && Char != TEXT('-'))
			{
				return false;
			}
		}
		return true;
	}

	/** @return A string with its JSON specials escaped (the quote, the backslash, the control characters), quotes not added */
	FString JsonEscape(const FString& In)
	{
		FString Out;
		Out.Reserve(In.Len());
		for (const TCHAR Char : In)
		{
			if (Char == TEXT('"') || Char == TEXT('\\'))
			{
				Out.AppendChar(TEXT('\\'));
				Out.AppendChar(Char);
			}
			else if (Char < 0x20)
			{
				Out += FString::Printf(TEXT("\\u%04x"), static_cast<int32>(Char));
			}
			else
			{
				Out.AppendChar(Char);
			}
		}
		return Out;
	}

	/** @return The JSON array of a vector's components */
	FString JsonVector(const FVector& V)
	{
		return FString::Printf(TEXT("[%.1f, %.1f, %.1f]"), V.X, V.Y, V.Z);
	}

	/** One start's walk, as the file records it */
	struct FWalkRecord
	{
		/** found, none, capped or not_tried */
		FString Walk = TEXT("not_tried");
		bool bStartFound = false;
		/** The goal was reached but its path was too large to find: found, with no path and no file */
		bool bPathTooLarge = false;
		/** Cells the walk asked that the rock left open and the water refused, each once */
		int32 WetRefused = 0;
		FVector Goal = FVector::ZeroVector;
		double LengthM = 0.0;
		int32 Cells = 0;
		int32 LongestFallCells = 0;
		int32 Nodes = 0;
		int32 Reached = 0;
		double Seconds = 0.0;
		/** The walk file, a path under Saved/Caves; empty when none was written */
		FString File;
	};

	/** A start in the order the walks are tried: its cliff and its index among the cliff's starts */
	struct FStartRef
	{
		int32 Cliff = 0;
		int32 Start = 0;
	};

	/** The tiles a cliff's starts are picked on, uu, on multiples of it from the world's origin */
	constexpr double StartTile = 6000.0;

	/** The survey on one world: logged, written to Saved/Relief/<configuration>_<tag>_overhangs.json, each walk found to Saved/Caves */
	void Survey(UVoxelChunkManager& Manager, const FVector2D& Centre, const TOptional<FVector>& Pawn, const FOptions& Options)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode* Mode = Manager.GetWorldMode();
		if (!Mode || (Config.WorldMode != EWorldMode::InfinitePlane && Config.WorldMode != EWorldMode::IslandBowl))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs [%s]: not a plane or an island; nothing run"), *Config.GetName());
			return;
		}
		FVoxelOverhangParams Params;
		Params.CliffHeight = 100.0 * Options.CliffM;
		Params.CliffRun = 100.0 * Options.RunM;
		Params.RoofMax = 100.0 * Options.RoofM;
		Params.UnderMin = 100.0 * Options.UnderM;
		Params.StartTile = StartTile;
		Params.bHold = Options.bHold;
		// The route consoles' step height, so the survey's hold stencil and the files' label are theirs
		Params.HoldStepHeight = 100.0 * VoxelCaveRouteConsole::HoldStepM;
		const FVoxelCaveRouteParams Route = FVoxelOverhangSurvey::MakeWalkParams(Params);
		const double T0 = FPlatformTime::Seconds();

		// The lattice: on multiples of the step from the world's origin, so a centre moved by less than a step reads the same columns
		const double Step = Params.ColumnStep;
		const FVector2D First(FMath::CeilToDouble((Centre.X - Options.HalfUU) / Step) * Step, FMath::CeilToDouble((Centre.Y - Options.HalfUU) / Step) * Step);
		const FIntPoint Size(FMath::FloorToInt32((Centre.X + Options.HalfUU - First.X) / Step) + 1, FMath::FloorToInt32((Centre.Y + Options.HalfUU - First.Y) / Step) + 1);
		auto ColumnXY = [&First, Step](const FIntPoint& Column) { return First + FVector2D(Column) * Step; };
		Params.LatticeOrigin = First;

		// The conditioning and the water, gathered once over the window grown by a walk box's reach
		// The box reaches BoxHalfMax about a foot, the roof's columns UnderMin past a goal, the capsule and the hold rule set's
		// edge columns a few cells past a cell (4 cells: the edge columns reach 2 at the hold values; their depth lies in the
		// water's whole column and the conditioning's, which are gathered in X and Y)
		int32 EdgeSide = 0;
		for (const FIntPoint& Column : Route.EdgeColumns)
		{
			EdgeSide = FMath::Max3(EdgeSide, FMath::Abs(Column.X), FMath::Abs(Column.Y));
		}
		const double Margin = BoxHalfMax + Params.UnderMin + FMath::Max(4, EdgeSide + 2) * Params.Grid;
		const FBox2D Region(First - FVector2D(Margin), First + FVector2D(Size - FIntPoint(1, 1)) * Step + FVector2D(Margin));
		FVoxelConditioning Conditioning;
		Manager.GatherConditioning(Region, EVoxelConditioningGather::Complete, Conditioning);
		const FVoxelConditioning* ConditioningOrNull = Conditioning.IsEmpty() ? nullptr : &Conditioning;
		const FVoxelWaterLevels Water = Manager.GatherWaterLevelsForChunkReader(FBox(FVector(Region.Min, -1.0e6), FVector(Region.Max, 1.0e6)));
		const FVoxelNoiseParams Noise = Config.GetNoiseParams();
		const double GatherSeconds = FPlatformTime::Seconds() - T0;

		// The tops, a row a task; a column whose water stands over its top is no foot
		const double T1 = FPlatformTime::Seconds();
		TArray<float> Tops;
		TArray<uint8> Feet;
		Tops.SetNumZeroed(Size.X * Size.Y);
		Feet.SetNumZeroed(Size.X * Size.Y);
		ParallelFor(Size.Y, [&](int32 Y)
		{
			for (int32 X = 0; X < Size.X; ++X)
			{
				const FVector2D At = ColumnXY(FIntPoint(X, Y));
				const float Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, At.X, At.Y, Config.VoxelSize, Noise, ConditioningOrNull, Water, Config.WorldOrigin.Z).Z;
				FVoxelWaterSample Sample;
				const bool bWet = Water.Sample(FVector(At.X, At.Y, Top), Sample) && Sample.bWater && Sample.SurfaceLevel > Top;
				Tops[X + Y * Size.X] = Top;
				Feet[X + Y * Size.X] = bWet ? 0 : 1;
			}
		});
		const double TopsSeconds = FPlatformTime::Seconds() - T1;
		int32 WetColumns = 0;
		for (const uint8 Foot : Feet)
		{
			WetColumns += Foot ? 0 : 1;
		}

		const double T2 = FPlatformTime::Seconds();
		const TArray<FVoxelCliff> Cliffs = FVoxelOverhangSurvey::FindCliffs(Params, Size,
			[&Tops, &Size](const FIntPoint& C) { return Tops[C.X + C.Y * Size.X]; },
			[&Feet, &Size](const FIntPoint& C) { return Feet[C.X + C.Y * Size.X] != 0; });
		const double CliffSeconds = FPlatformTime::Seconds() - T2;

		// The walks: every start of every cliff in one order (the start's drop, then its foot's X, then Y), max of them tried
		const double T3 = FPlatformTime::Seconds();
		const FString CavesFolder = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*CavesFolder, true);
		const FString Stencil = FString::Printf(TEXT("capsule r=%.2f h=%.2f"), Params.CapsuleRadius / 100.0, 2.0 * Params.CapsuleHalfHeight / 100.0);
		const FString WorldName = JsonEscape(Config.GetName());
		const double GridM = Params.Grid / 100.0;
		// The stand that applies (the support without the hold rule set) and the edge rule's margin (null without it)
		const int32 StandCells = Route.StandCells > 0 ? Route.StandCells : Route.SupportCells;
		const FString MarginText = Route.EdgeColumns.Num() > 0 ? FString::Printf(TEXT("%.2f"), Params.HoldMargin / 100.0) : FString(TEXT("null"));
		TArray<FStartRef> Order;
		TArray<TArray<FWalkRecord>> Walks;
		Walks.SetNum(Cliffs.Num());
		for (int32 CliffIndex = 0; CliffIndex < Cliffs.Num(); ++CliffIndex)
		{
			Walks[CliffIndex].SetNum(Cliffs[CliffIndex].Starts.Num());
			for (int32 StartIndex = 0; StartIndex < Cliffs[CliffIndex].Starts.Num(); ++StartIndex)
			{
				Order.Add({ CliffIndex, StartIndex });
			}
		}
		const int32 StartsFound = Order.Num();
		// Stable: equal keys stay in the cliffs' order, then the starts'
		Order.StableSort([&Cliffs](const FStartRef& A, const FStartRef& B)
		{
			const FVoxelCliffStart& SA = Cliffs[A.Cliff].Starts[A.Start];
			const FVoxelCliffStart& SB = Cliffs[B.Cliff].Starts[B.Start];
			if (SA.Drop() != SB.Drop())
			{
				return SA.Drop() > SB.Drop();
			}
			return SA.Low.X != SB.Low.X ? SA.Low.X < SB.Low.X : SA.Low.Y < SB.Low.Y;
		});
		int32 Tried = 0;
		int32 Found = 0;
		int32 WetRefusedTotal = 0;
		for (int32 Rank = 0; Rank < Order.Num() && Rank < Options.MaxWalks; ++Rank)
		{
			const int32 Index = Order[Rank].Cliff;
			const int32 StartIndex = Order[Rank].Start;
			const FVoxelCliff& Cliff = Cliffs[Index];
			const FVoxelCliffStart& Start = Cliff.Starts[StartIndex];
			FWalkRecord& Walk = Walks[Index][StartIndex];
			const double TW = FPlatformTime::Seconds();
			++Tried;
			const FVector2D FootXY = ColumnXY(Start.Low);
			FField Field(*Mode, Config, Noise, ConditioningOrNull, Water);
			Field.Grid = Params.Grid;
			// The start cell's centre half a cell over the foot's top: the capsule stands on the cell's bottom face
			Field.Origin = FVector(FootXY, Start.LowZ + 0.5 * Params.Grid);
			// The box: the cliff's columns grown by the run each way, at most BoxHalfMax about this start's foot; from
			// BoxDepth under the foot to the greater of the cliff's top and this start's
			const double TopZ = FMath::Max(Cliff.HighZ, Start.HighZ);
			const FVector2D BoxLo = FVector2D::Max(ColumnXY(Cliff.Min) - FVector2D(Params.CliffRun), FootXY - FVector2D(BoxHalfMax));
			const FVector2D BoxHi = FVector2D::Min(ColumnXY(Cliff.Max) + FVector2D(Params.CliffRun), FootXY + FVector2D(BoxHalfMax));
			const FIntVector BoxMin(FMath::CeilToInt32((BoxLo.X - FootXY.X) / Params.Grid), FMath::CeilToInt32((BoxLo.Y - FootXY.Y) / Params.Grid),
				-FMath::CeilToInt32(BoxDepth / Params.Grid));
			const FIntVector BoxMax(FMath::FloorToInt32((BoxHi.X - FootXY.X) / Params.Grid), FMath::FloorToInt32((BoxHi.Y - FootXY.Y) / Params.Grid),
				FMath::Max(1, FMath::CeilToInt32((TopZ - Field.Origin.Z) / Params.Grid)));
			// The sky over the start: open to the roof's reach over that top
			const int32 SkyCells = FMath::Max(1, FMath::CeilToInt32((TopZ + Params.RoofMax - Field.Origin.Z) / Params.Grid));
			const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes,
				[&Field](const FIntVector& Cell) { return Field.IsOpen(Cell); }, [&Field](const FIntVector& Cell) { return Field.IsWet(Cell); },
				&Walk.WetRefused);
			WetRefusedTotal += Walk.WetRefused;
			Walk.bStartFound = Result.bStartFound;
			Walk.Nodes = Result.NodesPopped;
			Walk.Reached = Result.Reached;
			// A goal reached is found, whether or not its path could be kept
			Walk.Walk = Result.bGoalReached ? TEXT("found") : Result.bCapped ? TEXT("capped") : TEXT("none");
			if (Result.bGoalReached)
			{
				++Found;
				Walk.Goal = Field.PositionOf(Result.Deepest);
				Walk.bPathTooLarge = Result.Path.Num() == 0;
			}
			if (Result.bGoalReached && Result.Path.Num() > 0)
			{
				Walk.Cells = Result.Path.Num();
				Walk.LengthM = (Result.Path.Num() - 1) * GridM;
				Walk.LongestFallCells = Result.LongestFallCells;
				// The walk file, in the route's shape (vox.WalkRoute): each path cell is the pawn's feet cell. wet_cells: path
				// cells under a water surface, 0 for a found walk (a wet cell is not open to the walk); on_water_cells: path cells
				// over a cell under a water surface, over 0 where water shallower than the support reach (1.5 m) lies under the
				// walk with a floor under it, or under a cell the gap rule lets stand on no floor.
				// wet_refused: the cells the walk asked that the water refused
				FString PathJson;
				PathJson.Reserve(Result.Path.Num() * 80);
				int32 WetCells = 0;
				int32 OnWaterCells = 0;
				for (int32 Cell = 0; Cell < Result.Path.Num(); ++Cell)
				{
					const FIntVector& PathCell = Result.Path[Cell];
					WetCells += Field.IsWet(PathCell) ? 1 : 0;
					OnWaterCells += Field.IsWet(PathCell - FIntVector(0, 0, 1)) ? 1 : 0;
					const FVector At = Field.PositionOf(PathCell);
					PathJson += FString::Printf(TEXT("%s  {\"i\": %d, \"x\": %.1f, \"y\": %.1f, \"z\": %.1f, \"depth\": %.2f}"), Cell ? TEXT(",\n") : TEXT(""),
						Cell, At.X, At.Y, At.Z, (Field.TopOf(PathCell) - At.Z) / 100.0);
				}
				const FString WalkJson = FString::Printf(
					TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"cliff\": %d, \"start_index\": %d, \"start_found\": true, \"goal_reached\": true,\n")
					TEXT(" \"params\": {\"grid\": %.3f, \"clear\": 0, \"support_cells\": %d, \"fall_cells\": %d, \"gap_cells\": %d, \"hold\": %d, \"stand_cells\": %d, \"margin_m\": %s, \"edge_depth_cells\": %d},\n")
					TEXT(" \"stencil\": \"%s\",%s \"fall_since_grounded\": 1,\n")
					TEXT(" \"start\": %s, \"goal\": %s, \"foot\": %s, \"top\": %s, \"drop_m\": %.2f,\n")
					TEXT(" \"path_m\": %.2f, \"cells\": %d, \"longest_fall_m\": %.2f, \"nodes\": %d, \"reached\": %d, \"wet_cells\": %d, \"on_water_cells\": %d, \"wet_refused\": %d, \"exposed_path_cells\": %d,\n")
					TEXT(" \"path\": [\n%s\n ]\n}\n"),
					*WorldName, *Options.Tag, Index, StartIndex, GridM, Route.SupportCells, Route.MaxFallCells, Route.MaxGapCells, Params.bHold ? 1 : 0, StandCells, *MarginText,
						Route.EdgeDepthCells, *Stencil, *VoxelCaveRouteConsole::ChooseStencil(Params.bHold, Params.HoldStepHeight / 100.0).JsonKeys(),
					*JsonVector(Field.PositionOf(Result.Start)), *JsonVector(Walk.Goal), *JsonVector(FVector(FootXY, Start.LowZ)),
					*JsonVector(FVector(ColumnXY(Start.High), Start.HighZ)), Start.Drop() / 100.0,
					Walk.LengthM, Walk.Cells, Result.LongestFallCells * GridM, Result.NodesPopped, Result.Reached, WetCells, OnWaterCells, Walk.WetRefused,
						Result.ExposedPathCells, *PathJson);
				Walk.File = CavesFolder / FString::Printf(TEXT("%s_%s_overhang%d_%d.json"), *Config.GetName(), *Options.Tag, Index, StartIndex);
				if (!FFileHelper::SaveStringToFile(WalkJson, *Walk.File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs [%s] %s: could not write %s"), *Config.GetName(), *Options.Tag, *Walk.File);
					Walk.File.Reset();
				}
			}
			Walk.Seconds = FPlatformTime::Seconds() - TW;
		}
		const double WalkSeconds = FPlatformTime::Seconds() - T3;

		// The survey's file: per cliff its starts in their order, its walk the best of theirs, its walk's start the found one of greatest drop
		auto Quoted = [](const FString& File) { return File.IsEmpty() ? FString(TEXT("null")) : FString::Printf(TEXT("\"%s\""), *FPaths::GetCleanFilename(File)); };
		auto WalkFields = [&](const FWalkRecord& Walk)
		{
			const bool bFound = Walk.Walk == TEXT("found");
			const bool bPath = bFound && !Walk.bPathTooLarge;
			return FString::Printf(TEXT("\"goal\": %s, \"walk_m\": %s, \"walk_cells\": %s, \"longest_fall_m\": %s, \"path_too_large\": %s"),
				bFound ? *JsonVector(Walk.Goal) : TEXT("null"), bPath ? *FString::Printf(TEXT("%.2f"), Walk.LengthM) : TEXT("null"),
				bPath ? *FString::Printf(TEXT("%d"), Walk.Cells) : TEXT("null"), bPath ? *FString::Printf(TEXT("%.2f"), Walk.LongestFallCells * GridM) : TEXT("null"),
				Walk.bPathTooLarge ? TEXT("true") : TEXT("false"));
		};
		int32 Tallest = INDEX_NONE;
		int32 TallestStart = INDEX_NONE;
		float TallestWalkDrop = -1.0f;
		int32 TallestWalkCliff = INDEX_NONE;
		int32 TallestWalkStart = INDEX_NONE;
		FString CliffJson;
		for (int32 Index = 0; Index < Cliffs.Num(); ++Index)
		{
			const FVoxelCliff& Cliff = Cliffs[Index];
			const TArray<FWalkRecord>& Records = Walks[Index];
			bool bAnyFound = false, bAnyCapped = false, bAnyTried = false, bAnyUntried = false, bAnyStart = false;
			int32 Best = INDEX_NONE;
			int32 Nodes = 0, Reached = 0;
			double Seconds = 0.0;
			FString StartsJson;
			for (int32 S = 0; S < Records.Num(); ++S)
			{
				const FWalkRecord& Walk = Records[S];
				const FVoxelCliffStart& Start = Cliff.Starts[S];
				const bool bTried = Walk.Walk != TEXT("not_tried");
				bAnyTried |= bTried;
				bAnyUntried |= !bTried;
				bAnyCapped |= Walk.Walk == TEXT("capped");
				bAnyStart |= Walk.bStartFound;
				Nodes += Walk.Nodes;
				Reached += Walk.Reached;
				Seconds += Walk.Seconds;
				if (Walk.Walk == TEXT("found"))
				{
					bAnyFound = true;
					// The starts are in order of their drop: the first found is the greatest
					if (Best == INDEX_NONE)
					{
						Best = S;
					}
				}
				StartsJson += FString::Printf(
					TEXT("%s    {\"s\": %d, \"foot\": %s, \"top\": %s, \"drop\": %.1f, \"walk\": \"%s\", \"start_found\": %s, %s, \"nodes\": %d, \"reached\": %d, \"wet_refused\": %d, \"seconds\": %.2f, \"file\": %s}"),
					S ? TEXT(",\n") : TEXT(""), S, *JsonVector(FVector(ColumnXY(Start.Low), Start.LowZ)), *JsonVector(FVector(ColumnXY(Start.High), Start.HighZ)),
					Start.Drop(), *Walk.Walk, bTried ? (Walk.bStartFound ? TEXT("true") : TEXT("false")) : TEXT("null"), *WalkFields(Walk),
					Walk.Nodes, Walk.Reached, Walk.WetRefused, Walk.Seconds, *Quoted(Walk.File));
			}
			// found, else capped when a start capped, else untried when a start was not tried, else none: every start tried and none found (G459)
			const TCHAR* CliffWalk = bAnyFound ? TEXT("found") : bAnyCapped ? TEXT("capped") : bAnyUntried ? TEXT("untried") : TEXT("none");
			if (Best != INDEX_NONE)
			{
				if (Tallest == INDEX_NONE)
				{
					// The cliffs are in order of their drop: the first with a walk is the tallest
					Tallest = Index;
					TallestStart = Best;
				}
				if (Cliff.Starts[Best].Drop() > TallestWalkDrop)
				{
					TallestWalkDrop = Cliff.Starts[Best].Drop();
					TallestWalkCliff = Index;
					TallestWalkStart = Best;
				}
			}
			const FVector2D Lo = ColumnXY(Cliff.Min);
			const FVector2D Hi = ColumnXY(Cliff.Max);
			const FWalkRecord NoWalk;
			const FWalkRecord& BestWalk = Best != INDEX_NONE ? Records[Best] : NoWalk;
			CliffJson += FString::Printf(
				TEXT("%s  {\"i\": %d, \"box\": [%.1f, %.1f, %.1f, %.1f], \"columns\": %d, \"drop\": %.1f, \"top\": %s, \"foot\": %s, \"walk\": \"%s\", \"start_found\": %s,\n")
				TEXT("   \"walk_foot\": %s, \"walk_top\": %s, \"walk_drop\": %s, \"walk_start\": %s, %s, \"nodes\": %d, \"reached\": %d, \"seconds\": %.2f, \"file\": %s,\n")
				TEXT("   \"starts\": [\n%s\n   ]}"),
				Index ? TEXT(",\n") : TEXT(""), Index, Lo.X, Lo.Y, Hi.X, Hi.Y, Cliff.Columns, Cliff.Drop(),
				*JsonVector(FVector(ColumnXY(Cliff.High), Cliff.HighZ)), *JsonVector(FVector(ColumnXY(Cliff.Low), Cliff.LowZ)), CliffWalk,
				bAnyTried ? (bAnyStart ? TEXT("true") : TEXT("false")) : TEXT("null"),
				Best != INDEX_NONE ? *JsonVector(FVector(ColumnXY(Cliff.Starts[Best].Low), Cliff.Starts[Best].LowZ)) : TEXT("null"),
				Best != INDEX_NONE ? *JsonVector(FVector(ColumnXY(Cliff.Starts[Best].High), Cliff.Starts[Best].HighZ)) : TEXT("null"),
				Best != INDEX_NONE ? *FString::Printf(TEXT("%.1f"), Cliff.Starts[Best].Drop()) : TEXT("null"),
				Best != INDEX_NONE ? *FString::Printf(TEXT("%d"), Best) : TEXT("null"), *WalkFields(BestWalk),
				Nodes, Reached, Seconds, *Quoted(BestWalk.File), *StartsJson);
		}
		const double TotalSeconds = FPlatformTime::Seconds() - T0;
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"world_mode\": \"%s\", \"centre\": [%.0f, %.0f], \"half\": %.1f, \"pawn\": %s,\n")
			TEXT(" \"params\": {\"column_step\": %.1f, \"cliff_height\": %.1f, \"cliff_run\": %.1f, \"grid\": %.1f, \"roof_max\": %.1f, \"under_min\": %.1f, ")
			TEXT("\"capsule_radius\": %.1f, \"capsule_half_height\": %.1f, \"start_tile\": %.1f, \"max_walks\": %d, \"max_nodes\": %d, \"support_cells\": %d, \"fall_cells\": %d, \"gap_cells\": %d, ")
			TEXT("\"hold\": %d, \"stand_cells\": %d, \"margin_m\": %s, \"edge_depth_cells\": %d, ")
			TEXT("\"box_depth\": %.1f, \"box_half_max\": %.1f},\n")
			TEXT(" \"lattice\": {\"first\": [%.1f, %.1f], \"size\": [%d, %d]}, \"columns\": %d, \"wet_columns\": %d,\n")
			TEXT(" \"cliffs_found\": %d, \"starts_found\": %d, \"walks_tried\": %d, \"walks_found\": %d, \"wet_refused\": %d, \"tallest_with_walk\": %s, \"tallest_walk_drop\": %s,\n")
			TEXT(" \"seconds\": {\"gather\": %.2f, \"tops\": %.2f, \"cliffs\": %.2f, \"walks\": %.2f, \"total\": %.2f},\n")
			TEXT(" \"cliffs\": [\n%s\n ]\n}\n"),
			*WorldName, *Options.Tag, Config.WorldMode == EWorldMode::IslandBowl ? TEXT("island") : TEXT("plane"), Centre.X, Centre.Y, Options.HalfUU,
			Pawn.IsSet() ? *JsonVector(Pawn.GetValue()) : TEXT("null"),
			Params.ColumnStep, Params.CliffHeight, Params.CliffRun, Params.Grid, Params.RoofMax, Params.UnderMin, Params.CapsuleRadius, Params.CapsuleHalfHeight,
			Params.StartTile, Options.MaxWalks, MaxNodes, Route.SupportCells, Route.MaxFallCells, Route.MaxGapCells,
			Params.bHold ? 1 : 0, StandCells, *MarginText, Route.EdgeDepthCells, BoxDepth, BoxHalfMax,
			First.X, First.Y, Size.X, Size.Y, Size.X * Size.Y, WetColumns, Cliffs.Num(), StartsFound, Tried, Found, WetRefusedTotal,
			Tallest != INDEX_NONE ? *FString::Printf(TEXT("%d"), Tallest) : TEXT("null"),
			TallestWalkCliff != INDEX_NONE ? *FString::Printf(TEXT("%.1f"), TallestWalkDrop) : TEXT("null"),
			GatherSeconds, TopsSeconds, CliffSeconds, WalkSeconds, TotalSeconds, *CliffJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Relief");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s_overhangs.json"), *Config.GetName(), *Options.Tag);
		const bool bWritten = FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

		FString TallestText(TEXT("no walk found"));
		if (TallestWalkCliff != INDEX_NONE)
		{
			const FVoxelCliffStart& Start = Cliffs[TallestWalkCliff].Starts[TallestWalkStart];
			const FWalkRecord& Walk = Walks[TallestWalkCliff][TallestWalkStart];
			TallestText = FString::Printf(TEXT("the tallest walk cliff %d start %d, drop %.1f m, foot (%.0f, %.0f, %.0f), %s; the tallest cliff with a walk %d (%.1f m)"),
				TallestWalkCliff, TallestWalkStart, Start.Drop() / 100.0, ColumnXY(Start.Low).X, ColumnXY(Start.Low).Y, Start.LowZ,
				Walk.bPathTooLarge ? TEXT("its path too large to keep") : *FString::Printf(TEXT("walk %.1f m"), Walk.LengthM), Tallest, Cliffs[Tallest].Drop() / 100.0);
		}
		const FString Line = FString::Printf(
			TEXT("voxel.World.Relief.Overhangs [%s] %s: (%.0f, %.0f) +- %.0f uu, %d x %d columns (%d wet); %d cliffs (%.0f m within %.0f m), %d starts, %d walks tried, %d found, %d wet cells refused ")
			TEXT("(roof %.0f m, under %.1f m, hold %d); %s; %.2f s (gather %.2f s, tops %.2f s, cliffs %.2f s, walks %.2f s)"),
			*Config.GetName(), *Options.Tag, Centre.X, Centre.Y, Options.HalfUU, Size.X, Size.Y, WetColumns, Cliffs.Num(), Options.CliffM, Options.RunM, StartsFound, Tried, Found, WetRefusedTotal,
			Options.RoofM, Options.UnderM, Params.bHold ? 1 : 0, *TallestText, TotalSeconds, GatherSeconds, TopsSeconds, CliffSeconds, WalkSeconds);
		if (bWritten)
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("%s -> %s"), *Line, *Path);
		}
		else
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s; the survey file could not be written (%s)"), *Line, *Path);
		}
	}
}

// Console: voxel.World.Relief.Overhangs <x y | pawn> [tag] [half=200000] [cliff=30] [run=20] [roof=15] [under=2] [max=200] [hold=1]
static FAutoConsoleCommandWithWorldAndArgs GVoxelReliefOverhangsCmd(
	TEXT("voxel.World.Relief.Overhangs"),
	TEXT("Cliffs and the places under their rock over a window of a plane or island world: voxel.World.Relief.Overhangs <x y | pawn> [tag] [half=200000] ")
	TEXT("[cliff=30] [run=20] [roof=15] [under=2] [max=200] [hold=1] (half in uu, at most 500000; the four lengths in metres; hold exactly 0 or 1). The centre is required; the tag is letters, ")
	TEXT("digits, underscores and hyphens. Reads the relief's top of every column of a lattice 300 uu apart (on multiples of 300 uu from the origin) over the ")
	TEXT("window centre +- half, in parallel; a column whose water stands over its top is no foot. A cliff is the columns joined by their 8 neighbours each with a top ")
	TEXT("cliff metres or more over a foot within run metres; the list is ordered by the greatest drop. Each cliff has a start in each tile of 60 m (on multiples of ")
	TEXT("60 m from the origin) holding its columns: the pair of greatest drop there. The walks are tried over every start of every cliff by the start's drop, ")
	TEXT("then its foot's X and Y, max of them: a walk on foot from the start's foot under the open sky to a grounded cell under the rock, the pawn's capsule ")
	TEXT("(radius 0.34 m, height 1.76 m) on a lattice of 0.25 m, the route's support (1.5 m), falls of 1 m since the last grounded cell and gaps of 1.5 m, in a box ")
	TEXT("of the cliff's columns grown by run each way (at most 30 m about the foot) from 10 m under the foot to the greater of the cliff's top and the start's, ")
	TEXT("at most 8000000 states (capped when reached). The goal: every column within under metres of the cell has rock within roof metres over the capsule's top. ")
	TEXT("hold=1 (the default) searches with the hold rule set instead, which models the pawn (D254, voxel.World.Caves.Route's hold=1 at fall=1): support 1.25 m, ")
	TEXT("a cell stood on with a floor within 0.5 m and every column within the capsule's radius plus 0.34 m floored within 1.5 m (the stand and the fall), gaps of ")
	TEXT("0.5 m, the goal a cell stood on; a cell whose columns reach past the walk's box is not stood on. hold=0: the reference line's rules above. ")
	TEXT("The open rule: the terrain's field alone (no caves, no cave entrances): a cell is open over its column's ")
	TEXT("relief top, else where the single-voxel reader finds no solid; a cell under a water surface is neither open nor a floor nor a roof to the walk. Logs one line; writes Saved/Relief/<configuration>_<tag>_overhangs.json (the parameters, ")
	TEXT("every cliff with its box, columns, drop, top and foot in uu, its walk: found, else capped when a start capped, else untried when a start was not tried, else none; the start of its found walk of greatest drop, ")
	TEXT("and its starts with their walks) and each walk found as Saved/Caves/<configuration>_<tag>_overhang<i>_<s>.json, i the cliff's index and s the start's, ")
	TEXT("in the shape vox.WalkRoute reads; the survey file and each walk file carry hold, stand_cells, margin_m (null without the edge rule) and edge_depth_cells, ")
	TEXT("each walk file exposed_path_cells (and with hold=1 stencil_cells \"touched\" and stencil_step_m 0.50: the walk searched with every cell the capsule touches except those the touch adds at or under the pawn's step height, a lip it steps over, G456). A value out of its range is refused by name. Blocks the game thread for its run."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: no PIE/Game world found (start PIE first)"));
			return;
		}
		VoxelOverhangConsole::FOptions Options;
		TArray<FString> Positional;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value))
			{
				FString Why;
				if (!VoxelOverhangConsole::ApplyKey(Key.ToLower(), Value, Options, Why))
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: %s; nothing run"), *Why);
					return;
				}
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		TOptional<FVector2D> Centre;
		TOptional<FVector> Pawn;
		const APlayerController* PC = TargetWorld->GetFirstPlayerController();
		if (PC && PC->GetPawn())
		{
			Pawn = PC->GetPawn()->GetActorLocation();
		}
		int32 Next = 0;
		if (Positional.Num() >= 1 && Positional[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			if (!Pawn.IsSet())
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: no pawn"));
				return;
			}
			Centre = FVector2D(Pawn.GetValue());
			Next = 1;
		}
		else if (Positional.Num() >= 2 && FCString::IsNumeric(*Positional[0]) && FCString::IsNumeric(*Positional[1]))
		{
			Centre = FVector2D(FCString::Atod(*Positional[0]), FCString::Atod(*Positional[1]));
			Next = 2;
		}
		if (!Centre.IsSet())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: a centre is required (x y, or pawn); nothing run"));
			return;
		}
		if (Positional.Num() > Next)
		{
			Options.Tag = Positional[Next];
			if (!VoxelOverhangConsole::IsTagValid(Options.Tag))
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: the tag %s is not letters, digits, underscores and hyphens; nothing run"), *Options.Tag);
				return;
			}
		}
		if (Positional.Num() > Next + 1)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs: %s is not read (one tag after the centre); nothing run"), *Positional[Next + 1]);
			return;
		}
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelOverhangConsole::Survey(*CM, Centre.GetValue(), Pawn, Options);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
