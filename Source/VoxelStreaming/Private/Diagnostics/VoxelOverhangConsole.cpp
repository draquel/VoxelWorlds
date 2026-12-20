// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Relief.Overhangs: cliffs over a window of a plane or island world, and for the tallest a walk on foot from
// the cliff's foot to a place under its rock (Documentation/TERRAIN_VARIETY_PLAN.md, D229's cliff with an overhang). The
// search is FVoxelOverhangSurvey's; this file gives it the world's own readers: the relief's top for the columns and the
// terrain's field, with no caves and no cave entrances, for the open rule, so an overhang found is the relief's.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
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

	/** A run's options: the window in uu, the four lengths in metres, the walks' count */
	struct FOptions
	{
		double HalfUU = 200000.0;
		double CliffM = 30.0;
		double RunM = 20.0;
		double RoofM = 15.0;
		double UnderM = 2.0;
		int32 MaxWalks = 24;
		FString Tag = TEXT("survey");
	};

	/**
	 * One key=value applied to the options: half=<uu>, cliff=<m>, run=<m>, roof=<m>, under=<m>, max=<count>.
	 * @param Key The key, lower case
	 * @param Value Its value: a positive number (max: a positive whole number)
	 * @param Options The options it is applied to
	 * @param OutWhy Why it was refused, when the call returns false
	 * @return False for a key it does not know or a value that is not a positive number
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options, FString& OutWhy)
	{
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
			OutWhy = FString::Printf(TEXT("the key %s=%s is not known (half, cliff, run, roof, under, max)"), *Key, *Value);
			return false;
		}
		if (!bNumber)
		{
			OutWhy = FString::Printf(TEXT("%s=%s is not a positive number"), *Key, *Value);
			return false;
		}
		*Target = FCString::Atod(*Value);
		return true;
	}

	/** @return The JSON array of a vector's components */
	FString JsonVector(const FVector& V)
	{
		return FString::Printf(TEXT("[%.1f, %.1f, %.1f]"), V.X, V.Y, V.Z);
	}

	/** One cliff's walk, as the file records it */
	struct FWalkRecord
	{
		/** found, none, capped or not_tried */
		FString Walk = TEXT("not_tried");
		bool bStartFound = false;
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

	/**
	 * The terrain's field over one walk's lattice, every answer cached: a cell is open where its centre lies over its
	 * column's relief top (air by the top's definition), else where FVoxelSurfaceQuery::GenerateVoxelAt with no caves and
	 * no cave entrances is not solid. Cells are offsets of Grid from Origin, the start cell's centre. Single-threaded.
	 */
	struct FField
	{
		const IVoxelWorldMode& Mode;
		const UVoxelWorldConfiguration& Config;
		const FVoxelNoiseParams& Noise;
		const FVoxelConditioning* Conditioning = nullptr;
		const FVoxelWaterLevels& Water;
		FVector Origin = FVector::ZeroVector;
		double Grid = 25.0;
		TMap<FIntPoint, float> Tops;

		FField(const IVoxelWorldMode& InMode, const UVoxelWorldConfiguration& InConfig, const FVoxelNoiseParams& InNoise,
			const FVoxelConditioning* InConditioning, const FVoxelWaterLevels& InWater)
			: Mode(InMode), Config(InConfig), Noise(InNoise), Conditioning(InConditioning), Water(InWater) {}

		/** @return A cell's centre, world position */
		FVector PositionOf(const FIntVector& Cell) const
		{
			return Origin + FVector(Cell) * Grid;
		}

		/** @return The relief's top of a cell's column, world Z, computed once */
		float TopOf(const FIntVector& Cell)
		{
			const FIntPoint Key(Cell.X, Cell.Y);
			if (const float* Known = Tops.Find(Key))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			const float Top = FVoxelSurfaceQuery::GetReliefTop(Mode, At.X, At.Y, Config.VoxelSize, Noise, Conditioning, Water, Config.WorldOrigin.Z).Z;
			return Tops.Add(Key, Top);
		}

		/** @return Whether a cell is open by the rule (the walk's search caches the answers) */
		bool IsOpen(const FIntVector& Cell)
		{
			const FVector At = PositionOf(Cell);
			if (At.Z > TopOf(Cell))
			{
				return true;
			}
			return !FVoxelSurfaceQuery::GenerateVoxelAt(Mode, At, Config.VoxelSize, Noise, Conditioning, nullptr, Water, Config.bEnableBiomes, -1,
				nullptr, 0.0f, nullptr).IsSolid();
		}
	};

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
		const FVoxelCaveRouteParams Route = FVoxelOverhangSurvey::MakeWalkParams(Params);
		const double T0 = FPlatformTime::Seconds();

		// The lattice: on multiples of the step from the world's origin, so a centre moved by less than a step reads the same columns
		const double Step = Params.ColumnStep;
		const FVector2D First(FMath::CeilToDouble((Centre.X - Options.HalfUU) / Step) * Step, FMath::CeilToDouble((Centre.Y - Options.HalfUU) / Step) * Step);
		const FIntPoint Size(FMath::FloorToInt32((Centre.X + Options.HalfUU - First.X) / Step) + 1, FMath::FloorToInt32((Centre.Y + Options.HalfUU - First.Y) / Step) + 1);
		auto ColumnXY = [&First, Step](const FIntPoint& Column) { return First + FVector2D(Column) * Step; };

		// The conditioning and the water, gathered once over the window grown by a walk box's reach
		const double Margin = BoxHalfMax + 2.0 * Params.Grid;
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

		// The walks, for the cliffs of the greatest drop
		const double T3 = FPlatformTime::Seconds();
		const FString CavesFolder = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*CavesFolder, true);
		const FString Stencil = FString::Printf(TEXT("capsule r=%.2f h=%.2f"), Params.CapsuleRadius / 100.0, 2.0 * Params.CapsuleHalfHeight / 100.0);
		const double GridM = Params.Grid / 100.0;
		TArray<FWalkRecord> Walks;
		Walks.SetNum(Cliffs.Num());
		int32 Tried = 0;
		int32 Found = 0;
		int32 Tallest = INDEX_NONE;
		for (int32 Index = 0; Index < Cliffs.Num() && Index < Options.MaxWalks; ++Index)
		{
			const FVoxelCliff& Cliff = Cliffs[Index];
			FWalkRecord& Walk = Walks[Index];
			const double TW = FPlatformTime::Seconds();
			++Tried;
			const FVector2D FootXY = ColumnXY(Cliff.Low);
			FField Field(*Mode, Config, Noise, ConditioningOrNull, Water);
			Field.Grid = Params.Grid;
			// The start cell's centre half a cell over the foot's top: the capsule stands on the cell's bottom face
			Field.Origin = FVector(FootXY, Cliff.LowZ + 0.5 * Params.Grid);
			// The box: the cliff's columns grown by the run each way, at most BoxHalfMax about the foot; from BoxDepth under the foot to the top
			const FVector2D BoxLo = FVector2D::Max(ColumnXY(Cliff.Min) - FVector2D(Params.CliffRun), FootXY - FVector2D(BoxHalfMax));
			const FVector2D BoxHi = FVector2D::Min(ColumnXY(Cliff.Max) + FVector2D(Params.CliffRun), FootXY + FVector2D(BoxHalfMax));
			const FIntVector BoxMin(FMath::CeilToInt32((BoxLo.X - FootXY.X) / Params.Grid), FMath::CeilToInt32((BoxLo.Y - FootXY.Y) / Params.Grid),
				-FMath::CeilToInt32(BoxDepth / Params.Grid));
			const FIntVector BoxMax(FMath::FloorToInt32((BoxHi.X - FootXY.X) / Params.Grid), FMath::FloorToInt32((BoxHi.Y - FootXY.Y) / Params.Grid),
				FMath::Max(1, FMath::CeilToInt32((Cliff.HighZ - Field.Origin.Z) / Params.Grid)));
			// The sky over the start: open to the roof's reach over the cliff's top
			const int32 SkyCells = FMath::Max(1, FMath::CeilToInt32((Cliff.HighZ + Params.RoofMax - Field.Origin.Z) / Params.Grid));
			const FVoxelCaveRouteResult Result = FVoxelOverhangSurvey::FindWalkUnder(Params, BoxMin, BoxMax, SkyCells, MaxNodes,
				[&Field](const FIntVector& Cell) { return Field.IsOpen(Cell); });
			Walk.bStartFound = Result.bStartFound;
			Walk.Nodes = Result.NodesPopped;
			Walk.Reached = Result.Reached;
			Walk.Walk = Result.bGoalReached && Result.Path.Num() > 0 ? TEXT("found") : Result.bCapped ? TEXT("capped") : TEXT("none");
			if (Walk.Walk == TEXT("found"))
			{
				++Found;
				Walk.Goal = Field.PositionOf(Result.Deepest);
				Walk.Cells = Result.Path.Num();
				Walk.LengthM = (Result.Path.Num() - 1) * GridM;
				Walk.LongestFallCells = Result.LongestFallCells;
				if (Tallest == INDEX_NONE)
				{
					// The cliffs are in order of their drop: the first with a walk is the tallest
					Tallest = Index;
				}
				// The walk file, in the route's shape (vox.WalkRoute): each path cell is the pawn's feet cell
				FString PathJson;
				PathJson.Reserve(Result.Path.Num() * 80);
				for (int32 Cell = 0; Cell < Result.Path.Num(); ++Cell)
				{
					const FVector At = Field.PositionOf(Result.Path[Cell]);
					PathJson += FString::Printf(TEXT("%s  {\"i\": %d, \"x\": %.1f, \"y\": %.1f, \"z\": %.1f, \"depth\": %.2f}"), Cell ? TEXT(",\n") : TEXT(""),
						Cell, At.X, At.Y, At.Z, (Field.TopOf(Result.Path[Cell]) - At.Z) / 100.0);
				}
				const FString WalkJson = FString::Printf(
					TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"cliff\": %d, \"start_found\": true, \"goal_reached\": true,\n")
					TEXT(" \"params\": {\"grid\": %.3f, \"clear\": 0, \"support_cells\": %d, \"fall_cells\": %d, \"gap_cells\": %d},\n")
					TEXT(" \"stencil\": \"%s\", \"fall_since_grounded\": 1,\n")
					TEXT(" \"start\": %s, \"goal\": %s, \"foot\": %s, \"top\": %s, \"drop_m\": %.2f,\n")
					TEXT(" \"path_m\": %.2f, \"cells\": %d, \"longest_fall_m\": %.2f, \"nodes\": %d, \"reached\": %d,\n \"path\": [\n%s\n ]\n}\n"),
					*Config.GetName(), *Options.Tag, Index, GridM, Route.SupportCells, Route.MaxFallCells, Route.MaxGapCells, *Stencil,
					*JsonVector(Field.PositionOf(Result.Start)), *JsonVector(Walk.Goal), *JsonVector(FVector(FootXY, Cliff.LowZ)),
					*JsonVector(FVector(ColumnXY(Cliff.High), Cliff.HighZ)), Cliff.Drop() / 100.0,
					Walk.LengthM, Walk.Cells, Result.LongestFallCells * GridM, Result.NodesPopped, Result.Reached, *PathJson);
				Walk.File = CavesFolder / FString::Printf(TEXT("%s_%s_overhang%d.json"), *Config.GetName(), *Options.Tag, Index);
				if (!FFileHelper::SaveStringToFile(WalkJson, *Walk.File, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs [%s] %s: could not write %s"), *Config.GetName(), *Options.Tag, *Walk.File);
					Walk.File.Reset();
				}
			}
			Walk.Seconds = FPlatformTime::Seconds() - TW;
		}
		const double WalkSeconds = FPlatformTime::Seconds() - T3;
		const double TotalSeconds = FPlatformTime::Seconds() - T0;

		// The survey's file
		FString CliffJson;
		for (int32 Index = 0; Index < Cliffs.Num(); ++Index)
		{
			const FVoxelCliff& Cliff = Cliffs[Index];
			const FWalkRecord& Walk = Walks[Index];
			const FVector2D Lo = ColumnXY(Cliff.Min);
			const FVector2D Hi = ColumnXY(Cliff.Max);
			const bool bFound = Walk.Walk == TEXT("found");
			CliffJson += FString::Printf(
				TEXT("%s  {\"i\": %d, \"box\": [%.1f, %.1f, %.1f, %.1f], \"columns\": %d, \"drop\": %.1f, \"top\": %s, \"foot\": %s, \"walk\": \"%s\", \"start_found\": %s, ")
				TEXT("\"goal\": %s, \"walk_m\": %.2f, \"walk_cells\": %d, \"longest_fall_m\": %.2f, \"nodes\": %d, \"reached\": %d, \"seconds\": %.2f, \"file\": %s}"),
				Index ? TEXT(",\n") : TEXT(""), Index, Lo.X, Lo.Y, Hi.X, Hi.Y, Cliff.Columns, Cliff.Drop(),
				*JsonVector(FVector(ColumnXY(Cliff.High), Cliff.HighZ)), *JsonVector(FVector(ColumnXY(Cliff.Low), Cliff.LowZ)), *Walk.Walk,
				Walk.Walk == TEXT("not_tried") ? TEXT("null") : Walk.bStartFound ? TEXT("true") : TEXT("false"),
				bFound ? *JsonVector(Walk.Goal) : TEXT("null"), Walk.LengthM, Walk.Cells, Walk.LongestFallCells * GridM, Walk.Nodes, Walk.Reached, Walk.Seconds,
				bFound && !Walk.File.IsEmpty() ? *FString::Printf(TEXT("\"%s\""), *FPaths::GetCleanFilename(Walk.File)) : TEXT("null"));
		}
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"world_mode\": \"%s\", \"centre\": [%.0f, %.0f], \"half\": %.1f, \"pawn\": %s,\n")
			TEXT(" \"params\": {\"column_step\": %.1f, \"cliff_height\": %.1f, \"cliff_run\": %.1f, \"grid\": %.1f, \"roof_max\": %.1f, \"under_min\": %.1f, ")
			TEXT("\"capsule_radius\": %.1f, \"capsule_half_height\": %.1f, \"max_walks\": %d, \"max_nodes\": %d, \"support_cells\": %d, \"fall_cells\": %d, \"gap_cells\": %d, ")
			TEXT("\"box_depth\": %.1f, \"box_half_max\": %.1f},\n")
			TEXT(" \"lattice\": {\"first\": [%.1f, %.1f], \"size\": [%d, %d]}, \"columns\": %d, \"wet_columns\": %d,\n")
			TEXT(" \"cliffs_found\": %d, \"walks_tried\": %d, \"walks_found\": %d, \"tallest_with_walk\": %d,\n")
			TEXT(" \"seconds\": {\"gather\": %.2f, \"tops\": %.2f, \"cliffs\": %.2f, \"walks\": %.2f, \"total\": %.2f},\n")
			TEXT(" \"cliffs\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Options.Tag, Config.WorldMode == EWorldMode::IslandBowl ? TEXT("island") : TEXT("plane"), Centre.X, Centre.Y, Options.HalfUU,
			Pawn.IsSet() ? *JsonVector(Pawn.GetValue()) : TEXT("null"),
			Params.ColumnStep, Params.CliffHeight, Params.CliffRun, Params.Grid, Params.RoofMax, Params.UnderMin, Params.CapsuleRadius, Params.CapsuleHalfHeight,
			Options.MaxWalks, MaxNodes, Route.SupportCells, Route.MaxFallCells, Route.MaxGapCells, BoxDepth, BoxHalfMax,
			First.X, First.Y, Size.X, Size.Y, Size.X * Size.Y, WetColumns, Cliffs.Num(), Tried, Found, Tallest,
			GatherSeconds, TopsSeconds, CliffSeconds, WalkSeconds, TotalSeconds, *CliffJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Relief");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s_overhangs.json"), *Config.GetName(), *Options.Tag);
		if (!FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Relief.Overhangs [%s] %s: could not write %s"), *Config.GetName(), *Options.Tag, *Path);
		}

		const FString TallestText = Tallest != INDEX_NONE
			? FString::Printf(TEXT("the tallest with a walk cliff %d, drop %.1f m, foot (%.0f, %.0f, %.0f), walk %.1f m"), Tallest, Cliffs[Tallest].Drop() / 100.0,
				ColumnXY(Cliffs[Tallest].Low).X, ColumnXY(Cliffs[Tallest].Low).Y, Cliffs[Tallest].LowZ, Walks[Tallest].LengthM)
			: FString(TEXT("no cliff with a walk"));
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Relief.Overhangs [%s] %s: (%.0f, %.0f) +- %.0f uu, %d x %d columns (%d wet); %d cliffs (%.0f m within %.0f m), %d walks tried, %d found (roof %.0f m, under %.1f m); %s; ")
			TEXT("%.2f s (gather %.2f s, tops %.2f s, cliffs %.2f s, walks %.2f s) -> %s"),
			*Config.GetName(), *Options.Tag, Centre.X, Centre.Y, Options.HalfUU, Size.X, Size.Y, WetColumns, Cliffs.Num(), Options.CliffM, Options.RunM, Tried, Found,
			Options.RoofM, Options.UnderM, *TallestText, TotalSeconds, GatherSeconds, TopsSeconds, CliffSeconds, WalkSeconds, *Path);
	}
}

// Console: voxel.World.Relief.Overhangs [x y | pawn] [half=200000] [tag] [cliff=30] [run=20] [roof=15] [under=2] [max=24]
static FAutoConsoleCommandWithWorldAndArgs GVoxelReliefOverhangsCmd(
	TEXT("voxel.World.Relief.Overhangs"),
	TEXT("Cliffs and the places under their rock over a window of a plane or island world: voxel.World.Relief.Overhangs [x y | pawn] [half=200000] [tag] ")
	TEXT("[cliff=30] [run=20] [roof=15] [under=2] [max=24] (half in uu, the four lengths in metres). ")
	TEXT("Reads the relief's top of every column of a lattice 300 uu apart (on multiples of 300 uu from the origin) over the window centre +- half, in parallel; ")
	TEXT("a column whose water stands over its top is no foot. A cliff is the columns joined by their 8 neighbours each with a top cliff metres or more over a foot ")
	TEXT("within run metres; the list is ordered by the greatest drop. For the max cliffs of the greatest drop a walk on foot is searched from the foot under the open sky ")
	TEXT("to a grounded cell under the rock: the pawn's capsule (radius 0.34 m, height 1.76 m) on a lattice of 0.25 m, the route's support (1.5 m), falls of 1 m since ")
	TEXT("the last grounded cell and gaps of 1.5 m, in a box of the cliff's columns grown by run each way (at most 30 m about the foot) from 10 m under the foot to ")
	TEXT("the top, at most 8000000 states (capped when reached). The goal: every column within under metres of the cell has rock within roof metres over the capsule's top. ")
	TEXT("The open rule is the terrain's field alone (no caves, no cave entrances): a cell is open over its column's relief top, else where the single-voxel reader ")
	TEXT("finds no solid. Logs one line; writes Saved/Relief/<configuration>_<tag>_overhangs.json (the parameters, every cliff with its box, columns, drop, top and ")
	TEXT("foot in uu, walk found, none, capped or not_tried, the goal and the walk's file) and each walk found as Saved/Caves/<configuration>_<tag>_overhang<i>.json, ")
	TEXT("i the cliff's index, in the shape vox.WalkRoute reads. A value that is not a positive number is refused by name. Blocks the game thread for its run."),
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
		FVector2D Centre = FVector2D::ZeroVector;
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
		if (Positional.Num() > Next)
		{
			Options.Tag = Positional[Next];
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
				VoxelOverhangConsole::Survey(*CM, Centre, Pawn, Options);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
