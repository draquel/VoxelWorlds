// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Caves.Route: a route through the generated air under the ground of every play world with caves, from a
// point or from a cave entrance's tunnel down into the caves (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7): the
// deepest cell a player's clearance reaches, the path there and how narrow it gets, checked against the chunks the CPU
// generator makes. The search is FVoxelCaveRoute's; this file gives it the world's open rule.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelCaveRoute.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "IVoxelWorldMode.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if !UE_BUILD_SHIPPING

namespace VoxelCaveRouteConsole
{
	/** A run's options, in the units the keys take (metres, cells, counts) */
	struct FOptions
	{
		/** The cell's side, m */
		double GridM = 0.75;
		/** The clearance, cells each way */
		int32 Clear = 1;
		/** The box: half its side in X and Y, how far down and up from the start, m */
		double HalfM = 300.0;
		double DownM = 250.0;
		double UpM = 50.0;
		/** Cells popped before the search gives up */
		int32 Max = 4000000;
		/** The longest climb a path may hold, m (rounded down to cells); 0: no limit */
		double RiseM = 0.0;
		/** Whether a column under water is closed */
		bool bDry = true;
		/** The depth under the ground that ends the search, m; 0: the deepest cell */
		double TargetM = 0.0;
		/** How many path cells the check compares with the generated chunks */
		int32 Check = 0;
		/** The output file's tag */
		FString Tag = TEXT("route");
		/** mouth=<x>,<y>: start in the tunnel of the site whose mouth is nearest this point */
		bool bMouth = false;
		FVector2D MouthPoint = FVector2D::ZeroVector;
	};

	/**
	 * One key=value applied to the options: grid=<m>, clear=<cells>, half=<m>, down=<m>, up=<m>, max=<cells>, rise=<m>,
	 * dry=0|1, target=<m>, check=<cells>, tag=<name>, mouth=<x>,<y> (uu).
	 * @return False for a key it does not know or a mouth point it cannot read
	 */
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options)
	{
		const double F = FCString::Atod(*Value);
		if (Key == TEXT("grid")) { Options.GridM = FMath::Max(0.25, F); }
		else if (Key == TEXT("clear")) { Options.Clear = FMath::Clamp(FCString::Atoi(*Value), 0, 4); }
		else if (Key == TEXT("half")) { Options.HalfM = FMath::Max(1.0, F); }
		else if (Key == TEXT("down")) { Options.DownM = FMath::Max(0.0, F); }
		else if (Key == TEXT("up")) { Options.UpM = FMath::Max(0.0, F); }
		else if (Key == TEXT("max")) { Options.Max = FMath::Max(1, FCString::Atoi(*Value)); }
		else if (Key == TEXT("rise")) { Options.RiseM = FMath::Max(0.0, F); }
		else if (Key == TEXT("dry")) { Options.bDry = FCString::Atoi(*Value) != 0; }
		else if (Key == TEXT("target")) { Options.TargetM = FMath::Max(0.0, F); }
		else if (Key == TEXT("check")) { Options.Check = FMath::Max(0, FCString::Atoi(*Value)); }
		else if (Key == TEXT("tag")) { Options.Tag = Value; }
		else if (Key == TEXT("mouth"))
		{
			FString X, Y;
			if (!Value.Split(TEXT(","), &X, &Y))
			{
				return false;
			}
			Options.bMouth = true;
			Options.MouthPoint = FVector2D(FCString::Atod(*X), FCString::Atod(*Y));
		}
		else
		{
			return false;
		}
		return true;
	}

	/** @return The JSON array of a vector's components */
	FString JsonVector(const FVector& V)
	{
		return FString::Printf(TEXT("[%.1f, %.1f, %.1f]"), V.X, V.Y, V.Z);
	}

	/** A column of the lattice: its generated ground and whether water stands over it */
	struct FColumn
	{
		/** World Z of the generated ground: the relief's top on a column with relief, else the generated height */
		double Ground = 0.0;
		/** A water body's surface stands over the ground */
		bool bWet = false;
	};

	/**
	 * The world's open rule over the route's lattice, with every piece the single-voxel reader takes gathered once for
	 * the search's box: a cell is open when the reader's voxel at its centre is not solid, the centre lies more than one
	 * voxel under its column's generated ground, at or above the world's floor (a world with an underground depth), and,
	 * dry, its column has no water over the ground. Cells are lattice indices from the world's origin, Grid apart; each
	 * cell's answer and each column are cached.
	 */
	struct FReader
	{
		const IVoxelWorldMode& WorldMode;
		FVoxelNoiseParams Noise;
		float VoxelSize = 100.0f;
		bool bEnableBiomes = false;
		const UVoxelCaveConfiguration* Caves = nullptr;
		TSharedPtr<const FVoxelCaveEntrances> Entrances;
		FVoxelConditioning Conditioning;
		FVoxelWaterLevels Water;
		FVector Origin = FVector::ZeroVector;
		double Grid = 75.0;
		double FloorZ = -TNumericLimits<double>::Max();
		bool bDry = true;
		TMap<FIntPoint, FColumn> Columns;
		TMap<FIntVector, bool> Open;

		explicit FReader(const IVoxelWorldMode& InWorldMode) : WorldMode(InWorldMode) {}

		/** @return The world position of a cell's centre */
		FVector PositionOf(const FIntVector& Cell) const
		{
			return Origin + FVector(Cell) * Grid;
		}

		/** @return The cell whose centre is nearest a world position */
		FIntVector CellOf(const FVector& Position) const
		{
			const FVector G = (Position - Origin) / Grid;
			return FIntVector(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
		}

		/** @return The gathered conditioning, or null when there is none */
		const FVoxelConditioning* ConditioningOrNull() const
		{
			return Conditioning.IsEmpty() ? nullptr : &Conditioning;
		}

		/** @return The column a cell stands in, computed once */
		const FColumn& ColumnOf(const FIntVector& Cell)
		{
			const FIntPoint Key(Cell.X, Cell.Y);
			if (const FColumn* Known = Columns.Find(Key))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			FColumn Column;
			float Height = 0.0f;
			const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(WorldMode, At.X, At.Y, VoxelSize, Noise, ConditioningOrNull(), Water, &Height);
			Column.Ground = Amplitude > 0.0f
				? FVoxelSurfaceQuery::GetReliefTop(WorldMode, At.X, At.Y, VoxelSize, Noise, ConditioningOrNull(), Water, Origin.Z).Z
				: Height;
			FVoxelWaterSample Sample;
			Column.bWet = Water.Sample(FVector(At.X, At.Y, Column.Ground), Sample) && Sample.bWater && Sample.SurfaceLevel > Column.Ground;
			return Columns.Add(Key, Column);
		}

		/** @return A cell's depth under its column's generated ground, m */
		double DepthOf(const FIntVector& Cell)
		{
			return (ColumnOf(Cell).Ground - PositionOf(Cell).Z) / 100.0;
		}

		/** @return Whether a cell is open by the rule, computed once */
		bool IsOpen(const FIntVector& Cell)
		{
			if (const bool* Known = Open.Find(Cell))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			const FColumn& Column = ColumnOf(Cell);
			bool bOpen = At.Z < Column.Ground - VoxelSize && At.Z >= FloorZ && !(bDry && Column.bWet);
			if (bOpen)
			{
				bOpen = !FVoxelSurfaceQuery::GenerateVoxelAt(WorldMode, At, VoxelSize, Noise, ConditioningOrNull(), Caves, Water, bEnableBiomes, -1,
					nullptr, 0.0f, Entrances.Get()).IsSolid();
			}
			Open.Add(Cell, bOpen);
			return bOpen;
		}
	};

	/** The voxels of the chunks the check reads, each generated once by the CPU generator from the streaming's own request */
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

		/** @return Whether the voxel nearest a world position is solid in its generated chunk (the tunnels' cells included) */
		bool IsSolidNear(const FVector& Position)
		{
			const FVector G = (Position - Config.WorldOrigin) / Config.VoxelSize;
			const FIntVector Grid(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
			const int32 N = Config.ChunkSize;
			const FIntVector Chunk(FMath::FloorToInt32(Grid.X / static_cast<double>(N)), FMath::FloorToInt32(Grid.Y / static_cast<double>(N)),
				FMath::FloorToInt32(Grid.Z / static_cast<double>(N)));
			TArray<FVoxelData>* Data = Chunks.Find(Chunk);
			if (!Data)
			{
				FVoxelNoiseGenerationRequest Request;
				Manager.GetGenerationRequestForChunk(Chunk, Request);
				Data = &Chunks.Add(Chunk);
				Generator.GenerateChunkCPU(Request, *Data);
			}
			const FIntVector Local = Grid - Chunk * N;
			const int32 Index = Local.X + Local.Y * N + Local.Z * N * N;
			return Data->IsValidIndex(Index) && (*Data)[Index].IsSolid();
		}
	};

	/**
	 * The route on one world: the start (a point, or the first passable point of a site's tunnel from its mouth on), the
	 * pieces gathered once over the box, the search, the path's cells measured, the check; logged and written to
	 * Saved/Caves/<configuration>_<tag>.json. Runs on the game thread and blocks it for the run.
	 */
	void Route(UVoxelChunkManager& Manager, const FVector& Point, const FOptions& Options)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode* WorldMode = Manager.GetWorldMode();
		if (!WorldMode || !FVoxelCaveEntrances::AppliesToWorld(Config))
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("voxel.World.Caves.Route [%s]: not a plane or an island meshed smooth with caves on"), *Config.GetName());
			return;
		}
		const double Grid = 100.0 * Options.GridM;

		// The starts to try, in order: the point, or the site's tube points from the mouth on
		TArray<FVector> Starts;
		bool bSite = false;
		FVoxelCaveEntranceSite Site;
		if (Options.bMouth)
		{
			const TSharedPtr<const FVoxelCaveEntrances> Store = Manager.GetCaveEntrances();
			if (!Store.IsValid())
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s]: mouth= needs cave entrances, and this world has none"), *Config.GetName());
				return;
			}
			const double Reach = 2.0 * Store->GetSettings().CellSize;
			TArray<FVoxelCaveEntranceSite> Sites;
			Manager.ListCaveEntrances(FBox2D(Options.MouthPoint - FVector2D(Reach), Options.MouthPoint + FVector2D(Reach)), Sites);
			double Best = TNumericLimits<double>::Max();
			for (const FVoxelCaveEntranceSite& Candidate : Sites)
			{
				const double D = FVector2D::DistSquared(FVector2D(Candidate.Mouth), Options.MouthPoint);
				if (D < Best && Candidate.Points.Num() > 0)
				{
					Best = D;
					Site = Candidate;
					bSite = true;
				}
			}
			if (!bSite)
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s]: no site within %.0f uu of (%.0f, %.0f)"),
					*Config.GetName(), Reach, Options.MouthPoint.X, Options.MouthPoint.Y);
				return;
			}
			Starts = Site.Points;
		}
		else
		{
			Starts.Add(Point);
		}

		// The pieces the reader takes, gathered once over every start's box grown by the clearance's cube
		const double T0 = FPlatformTime::Seconds();
		const double Pad = Grid * (Options.Clear + 2) + 2.0 * Config.VoxelSize;
		FBox Box(ForceInit);
		for (const FVector& Start : Starts)
		{
			Box += FBox(Start - FVector(100.0 * Options.HalfM + Pad, 100.0 * Options.HalfM + Pad, 100.0 * Options.DownM + Pad),
				Start + FVector(100.0 * Options.HalfM + Pad, 100.0 * Options.HalfM + Pad, 100.0 * Options.UpM + Pad));
		}
		Manager.EnsureCaveEntranceCells(Box);
		FReader Reader(*WorldMode);
		Reader.Noise = Config.GetNoiseParams();
		Reader.VoxelSize = Config.VoxelSize;
		Reader.bEnableBiomes = Config.bEnableBiomes;
		Reader.Caves = Config.bEnableCaves ? Config.CaveConfiguration.Get() : nullptr;
		Reader.Entrances = Manager.GetCaveEntrances();
		Manager.GatherConditioning(FBox2D(FVector2D(Box.Min), FVector2D(Box.Max)), EVoxelConditioningGather::Complete, Reader.Conditioning);
		Reader.Water = Manager.GatherWaterLevelsForChunkReader(Box);
		Reader.Origin = Config.WorldOrigin;
		Reader.Grid = Grid;
		Reader.FloorZ = WorldMode->GetUndergroundDepth() > 0.0 ? WorldMode->GetFloorZ() : -TNumericLimits<double>::Max();
		Reader.bDry = Options.bDry;
		const double GatherSeconds = FPlatformTime::Seconds() - T0;

		// The search from each start in turn until one is passable
		FVoxelCaveRouteParams Params;
		Params.Clearance = Options.Clear;
		const int32 HalfCells = FMath::CeilToInt32(Options.HalfM / Options.GridM);
		Params.BoxMin = FIntVector(-HalfCells, -HalfCells, -FMath::CeilToInt32(Options.DownM / Options.GridM));
		Params.BoxMax = FIntVector(HalfCells, HalfCells, FMath::CeilToInt32(Options.UpM / Options.GridM));
		Params.MaxNodes = Options.Max;
		Params.MaxRiseCells = FMath::FloorToInt32(Options.RiseM / Options.GridM + 1.0e-6);
		const double T1 = FPlatformTime::Seconds();
		FVoxelCaveRouteResult Result;
		FIntVector StartCell = FIntVector::ZeroValue;
		int32 StartIndex = INDEX_NONE;
		int32 NodesAll = 0;
		for (int32 Index = 0; Index < Starts.Num(); ++Index)
		{
			StartCell = Reader.CellOf(Starts[Index]);
			auto IsOpen = [&Reader, StartCell](const FIntVector& Cell) { return Reader.IsOpen(StartCell + Cell); };
			TFunction<bool(const FIntVector&)> IsGoal;
			if (Options.TargetM > 0.0)
			{
				IsGoal = [&Reader, StartCell, Target = Options.TargetM](const FIntVector& Cell) { return Reader.DepthOf(StartCell + Cell) >= Target; };
			}
			Result = FVoxelCaveRoute::Search(Params, IsOpen, IsGoal);
			NodesAll += Result.NodesPopped;
			if (Result.bStartFound)
			{
				StartIndex = Index;
				break;
			}
		}
		const double Seconds = FPlatformTime::Seconds() - T1;

		// The path's cells: world position, depth, distance along, the open cube about each, the column's water
		auto IsOpenAbsolute = [&Reader](const FIntVector& Cell) { return Reader.IsOpen(Cell); };
		const int32 N = Result.Path.Num();
		TArray<int32> Cubes;
		Cubes.SetNum(N);
		int32 Narrowest = INDEX_NONE;
		for (int32 Index = 0; Index < N; ++Index)
		{
			Cubes[Index] = FVoxelCaveRoute::OpenCube(StartCell + Result.Path[Index], 4, IsOpenAbsolute);
			if (Narrowest == INDEX_NONE || Cubes[Index] < Cubes[Narrowest])
			{
				Narrowest = Index;
			}
		}

		// The check: path cells spread evenly, each compared with the voxel nearest its centre in the generated chunk
		int32 Checked = 0;
		int32 Differing = 0;
		TArray<FString> DifferingLines;
		double CheckSeconds = 0.0;
		if (Options.Check > 0 && N > 0)
		{
			const double T2 = FPlatformTime::Seconds();
			FCheckChunks Chunks(Manager, Config);
			TSet<int32> Picked;
			const int32 Count = FMath::Min(Options.Check, N);
			for (int32 K = 0; K < Count; ++K)
			{
				Picked.Add(Count > 1 ? FMath::RoundToInt32(static_cast<double>(K) * (N - 1) / (Count - 1)) : 0);
			}
			for (const int32 Index : Picked)
			{
				++Checked;
				const FVector At = Reader.PositionOf(StartCell + Result.Path[Index]);
				if (Chunks.IsSolidNear(At))
				{
					++Differing;
					DifferingLines.Add(FString::Printf(TEXT("path cell %d at %s (%.1f m deep) is solid in its chunk"), Index, *JsonVector(At),
						Reader.DepthOf(StartCell + Result.Path[Index])));
				}
			}
			CheckSeconds = FPlatformTime::Seconds() - T2;
		}

		// The JSON
		auto CellJson = [&Reader, StartCell](const FIntVector& Cell)
		{
			const FIntVector Abs = StartCell + Cell;
			return FString::Printf(TEXT("{\"position\": %s, \"depth\": %.2f, \"wet\": %d}"), *JsonVector(Reader.PositionOf(Abs)), Reader.DepthOf(Abs),
				Reader.ColumnOf(Abs).bWet ? 1 : 0);
		};
		FString PathJson;
		PathJson.Reserve(N * 96);
		for (int32 Index = 0; Index < N; ++Index)
		{
			const FIntVector Abs = StartCell + Result.Path[Index];
			const FVector At = Reader.PositionOf(Abs);
			PathJson += FString::Printf(TEXT("%s  {\"i\": %d, \"x\": %.1f, \"y\": %.1f, \"z\": %.1f, \"depth\": %.2f, \"along\": %.2f, \"cube\": %d, \"wet\": %d}"),
				Index ? TEXT(",\n") : TEXT(""), Index, At.X, At.Y, At.Z, Reader.DepthOf(Abs), Index * Options.GridM, Cubes[Index], Reader.ColumnOf(Abs).bWet ? 1 : 0);
		}
		FString DifferingJson;
		for (const FString& Line : DifferingLines)
		{
			DifferingJson += FString::Printf(TEXT("%s\"%s\""), DifferingJson.IsEmpty() ? TEXT("") : TEXT(", "), *Line);
		}
		const FString SiteJson = bSite
			? FString::Printf(TEXT(" \"site\": {\"cell\": [%d, %d], \"mouth\": %s, \"arrival\": %s, \"arrival_depth\": %.2f, \"length\": %.1f, \"points\": %d, \"start_point\": %d},\n"),
				Site.Cell.X, Site.Cell.Y, *JsonVector(Site.Mouth), *JsonVector(Site.Arrival), Site.ArrivalDepth / 100.0f, Site.Length / 100.0f, Site.Points.Num(), StartIndex)
			: FString();
		const double PathM = N > 0 ? (N - 1) * Options.GridM : 0.0;
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"world_origin\": %s, \"voxel_size\": %.1f, \"floor_z\": %.1f,\n")
			TEXT(" \"params\": {\"grid\": %.3f, \"clear\": %d, \"half\": %.1f, \"down\": %.1f, \"up\": %.1f, \"max\": %d, \"rise\": %.2f, \"rise_cells\": %d, \"dry\": %d, \"target\": %.1f, \"check\": %d},\n")
			TEXT(" \"asked\": %s,\n%s")
			TEXT(" \"start_found\": %s, \"goal_reached\": %s, \"capped\": %s, \"nodes\": %d, \"nodes_all_starts\": %d, \"reached\": %d,\n")
			TEXT(" \"seconds\": %.2f, \"gather_seconds\": %.2f, \"check_seconds\": %.2f,\n")
			TEXT(" \"start\": %s,\n \"deepest\": %s,\n \"path_m\": %.2f, \"cells\": %d,\n")
			TEXT(" \"narrowest\": %s,\n \"checked\": %d, \"check_differing\": %d, \"differing\": [%s],\n \"path\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Options.Tag, *JsonVector(Config.WorldOrigin), Config.VoxelSize, Reader.FloorZ > -1.0e300 ? Reader.FloorZ : 0.0,
			Options.GridM, Options.Clear, Options.HalfM, Options.DownM, Options.UpM, Options.Max, Options.RiseM, Params.MaxRiseCells, Options.bDry ? 1 : 0,
			Options.TargetM, Options.Check,
			*JsonVector(Options.bMouth ? FVector(Options.MouthPoint, 0.0) : Point), *SiteJson,
			Result.bStartFound ? TEXT("true") : TEXT("false"), Result.bGoalReached ? TEXT("true") : TEXT("false"), Result.bCapped ? TEXT("true") : TEXT("false"),
			Result.NodesPopped, NodesAll, Result.Reached, Seconds, GatherSeconds, CheckSeconds,
			Result.bStartFound ? *CellJson(Result.Start) : TEXT("null"), Result.bStartFound ? *CellJson(Result.Deepest) : TEXT("null"), PathM, N,
			Narrowest != INDEX_NONE ? *FString::Printf(TEXT("{\"i\": %d, \"cube\": %d, \"cell\": %s}"), Narrowest, Cubes[Narrowest], *CellJson(Result.Path[Narrowest])) : TEXT("null"),
			Checked, Differing, *DifferingJson, *PathJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Options.Tag);
		FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

		const FVector StartAt = Reader.PositionOf(StartCell + Result.Start);
		const FVector DeepestAt = Reader.PositionOf(StartCell + Result.Deepest);
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Caves.Route [%s] %s: grid %.2f m clear %d dry %d rise %d cells target %.0f m; start found %d%s at (%.0f, %.0f, %.0f) %.1f m deep; ")
			TEXT("goal reached %d, capped %d, %d nodes, %d reached; deepest (%.0f, %.0f, %.0f) %.1f m deep; path %.1f m (%d cells), narrowest cube %d at cell %d %.1f m deep; ")
			TEXT("checked %d, %d differing; %.2f s (gather %.2f s, check %.2f s) -> %s"),
			*Config.GetName(), *Options.Tag, Options.GridM, Options.Clear, Options.bDry ? 1 : 0, Params.MaxRiseCells, Options.TargetM, Result.bStartFound ? 1 : 0,
			bSite ? *FString::Printf(TEXT(" (tube point %d of %d)"), StartIndex, Starts.Num()) : TEXT(""),
			StartAt.X, StartAt.Y, StartAt.Z, Result.bStartFound ? Reader.DepthOf(StartCell + Result.Start) : 0.0,
			Result.bGoalReached ? 1 : 0, Result.bCapped ? 1 : 0, Result.NodesPopped, Result.Reached,
			DeepestAt.X, DeepestAt.Y, DeepestAt.Z, Result.bStartFound ? Reader.DepthOf(StartCell + Result.Deepest) : 0.0,
			PathM, N, Narrowest != INDEX_NONE ? Cubes[Narrowest] : -1, Narrowest, Narrowest != INDEX_NONE ? Reader.DepthOf(StartCell + Result.Path[Narrowest]) : 0.0,
			Checked, Differing, Seconds, GatherSeconds, CheckSeconds, *Path);
		for (int32 Index = 0; Index < FMath::Min(DifferingLines.Num(), 20); ++Index)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s] %s: check: %s"), *Config.GetName(), *Options.Tag, *DifferingLines[Index]);
		}
	}
}

// Console: voxel.World.Caves.Route <x> <y> <z> | pawn | mouth=<x>,<y> [grid=0.75] [clear=1] [half=300] [down=250] [up=50]
// [max=4000000] [rise=0] [dry=1] [target=0] [check=0] [tag=route]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveRouteCmd(
	TEXT("voxel.World.Caves.Route"),
	TEXT("A route through the generated air under the ground of every play world that is a plane or an island meshed smooth with caves on: ")
	TEXT("voxel.World.Caves.Route <x> <y> <z> | pawn | mouth=<x>,<y> [grid=0.75] [clear=1] [half=300] [down=250] [up=50] [max=4000000] [rise=0] [dry=1] [target=0] [check=0] [tag=route]. ")
	TEXT("The start: a point (uu), the pawn, or mouth=<x>,<y> (uu): the site whose mouth is nearest, starting at the first of its tunnel's points, from the mouth on, that is passable. ")
	TEXT("The start is snapped to the lattice of grid=<m> cells from the world's origin (the voxels' own when grid is the voxel size), then to a passable cell within 4. ")
	TEXT("A cell is open when the single-voxel reader (with the cave entrances' tunnels) finds air at its centre, more than one voxel under its column's generated ground ")
	TEXT("(the relief's top), at or above the world's floor and, with dry=1, under no water; passable when the cube of clear=<cells> each way about it is open. ")
	TEXT("The search floods the box (half=<m> in X and Y, down=<m> and up=<m>) lowest first to the deepest passable cell, or with target=<m> to the first that far under ")
	TEXT("its ground, and takes a shortest path; rise=<m> limits the climb above the last level step (0: none); max=<cells> caps the cells popped. ")
	TEXT("check=<n> compares n path cells, spread evenly, with the voxel nearest each in its chunk generated on the CPU from the streaming's request (the tunnels in it) ")
	TEXT("and counts the cells the chunk holds solid: at the voxel size's grid and clear=1 it must be 0. Blocks the game thread for its run. ")
	TEXT("Logs the numbers; the path (each cell's position, depth, distance along, open cube to 4 and water) goes to Saved/Caves/<configuration>_<tag>.json."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route: no PIE/Game world found (start PIE first)"));
			return;
		}
		VoxelCaveRouteConsole::FOptions Options;
		TArray<FString> Positional;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value))
			{
				if (!VoxelCaveRouteConsole::ApplyKey(Key.ToLower(), Value, Options))
				{
					UE_LOG(LogVoxelStreaming, Warning,
						TEXT("voxel.World.Caves.Route: the key %s=%s is not known (grid, clear, half, down, up, max, rise, dry, target, check, tag, mouth=<x>,<y>); nothing run"),
						*Key, *Value);
					return;
				}
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		FVector Point = FVector::ZeroVector;
		if (!Options.bMouth)
		{
			if (Positional.Num() >= 1 && Positional[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
			{
				const APlayerController* PC = TargetWorld->GetFirstPlayerController();
				if (!PC || !PC->GetPawn())
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route: no pawn"));
					return;
				}
				Point = PC->GetPawn()->GetActorLocation();
			}
			else if (Positional.Num() >= 3)
			{
				Point = FVector(FCString::Atod(*Positional[0]), FCString::Atod(*Positional[1]), FCString::Atod(*Positional[2]));
			}
			else
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route: give <x> <y> <z>, pawn or mouth=<x>,<y>"));
				return;
			}
		}
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelCaveRouteConsole::Route(*CM, Point, Options);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
