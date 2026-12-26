// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Caves.Route: a route through the generated air under the ground of every play world with caves, from a
// point or from a cave entrance's tunnel down into the caves (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7): the
// deepest cell a player's clearance reaches, the path there and how narrow it gets, checked against the chunks the CPU
// generator makes. The search is FVoxelCaveRoute's; this file gives it the world's open rule.

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "Diagnostics/VoxelCaveRouteRules.h"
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
	bool ApplyKey(const FString& Key, const FString& Value, FOptions& Options)
	{
		const double F = FCString::Atod(*Value);
		if (Key == TEXT("grid")) { Options.GridM = FMath::Max(0.25, F); }
		else if (Key == TEXT("clear")) { Options.Clear = FMath::Clamp(FCString::Atoi(*Value), 0, 4); Options.bCube = true; }
		else if (Key == TEXT("radius")) { Options.RadiusM = FMath::Max(0.01, F); Options.bCapsuleKeys = true; }
		else if (Key == TEXT("height")) { Options.HeightM = FMath::Max(0.01, F); Options.bCapsuleKeys = true; }
		else if (Key == TEXT("half")) { Options.HalfM = FMath::Max(1.0, F); }
		else if (Key == TEXT("down")) { Options.DownM = FMath::Max(0.0, F); }
		else if (Key == TEXT("up")) { Options.UpM = FMath::Max(0.0, F); }
		else if (Key == TEXT("max")) { Options.Max = FMath::Max(1, FCString::Atoi(*Value)); }
		else if (Key == TEXT("rise")) { Options.RiseM = FMath::Max(0.0, F); }
		else if (Key == TEXT("support")) { Options.SupportM = FMath::Max(0.0, F); Options.bSupportGiven = true; }
		else if (Key == TEXT("fall")) { Options.FallM = FMath::Max(0.0, F); }
		else if (Key == TEXT("gap")) { Options.GapM = FMath::Max(0.0, F); Options.bGapGiven = true; }
		else if (Key == TEXT("dry"))
		{
			if (!ParseWetRule(Value, Options.WetRule))
			{
				return false;
			}
		}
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
		else if (Key == TEXT("hold"))
		{
			// Exactly 0 or 1
			if (Value != TEXT("0") && Value != TEXT("1"))
			{
				return false;
			}
			Options.bHold = Value == TEXT("1");
		}
		else if (Key == TEXT("stand")) { Options.StandM = FMath::Max(0.0, F); Options.bStandGiven = true; }
		else if (Key == TEXT("margin")) { Options.MarginM = FMath::Max(0.0, F); Options.bMargin = true; Options.bMarginGiven = true; }
		else
		{
			return false;
		}
		return true;
	}

	void ApplyHold(FOptions& Options)
	{
		if (!Options.bHold)
		{
			return;
		}
		if (!Options.bSupportGiven)
		{
			Options.SupportM = HoldSupportM;
		}
		if (!Options.bStandGiven)
		{
			Options.StandM = HoldStandM;
		}
		if (!Options.bGapGiven)
		{
			Options.GapM = HoldGapM;
		}
		if (!Options.bMarginGiven)
		{
			Options.MarginM = HoldMarginM;
			Options.bMargin = true;
		}
	}

	int32 CellsOf(double Metres, double GridM)
	{
		return Metres > 0.0 ? FMath::Max(1, FMath::FloorToInt32(Metres / GridM + 1.0e-6)) : 0;
	}

	FString JsonVector(const FVector& V)
	{
		return FString::Printf(TEXT("[%.1f, %.1f, %.1f]"), V.X, V.Y, V.Z);
	}

	TArray<FIntVector> FStencilChoice::Build(double RadiusUU, double HalfHeightUU, double GridUU) const
	{
		return bTouched ? FVoxelCaveRoute::CapsuleCellsTouched(RadiusUU, HalfHeightUU, GridUU, 100.0 * StepM)
			: FVoxelCaveRoute::CapsuleCells(RadiusUU, HalfHeightUU, GridUU);
	}

	FString FStencilChoice::JsonKeys() const
	{
		if (!bTouched)
		{
			return FString();
		}
		return StepM > 0.0 ? FString::Printf(TEXT(" \"stencil_cells\": \"touched\", \"stencil_step_m\": %.2f,"), StepM)
			: FString(TEXT(" \"stencil_cells\": \"touched\","));
	}

	FString FStencilChoice::LineText() const
	{
		if (!bTouched)
		{
			return FString();
		}
		return StepM > 0.0 ? FString::Printf(TEXT(" stencil_cells=touched stencil_step_m=%.2f"), StepM) : FString(TEXT(" stencil_cells=touched"));
	}

	FStencilChoice ChooseStencil(bool bHold, double StepM)
	{
		FStencilChoice Choice;
		Choice.bTouched = bHold;
		Choice.StepM = bHold ? (StepM < 0.0 ? HoldStepM : StepM) : 0.0;
		return Choice;
	}

	bool MakeRules(FOptions& Options, const TCHAR* Command, const FString& WorldName, FRules& OutRules)
	{
		OutRules = FRules();
		const double Grid = 100.0 * Options.GridM;

		// The clearance: the pawn's capsule standing on the cell (the cell is the pawn's feet), or with clear= the cube about it
		OutRules.bCapsule = !Options.bCube;
		const bool bCapsule = OutRules.bCapsule;
		if (Options.bCube && Options.bCapsuleKeys)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: clear= selects the cube; radius= and height= are not read"), Command, *WorldName);
		}
		// The hold rule set and the edge rule model the pawn's capsule: the cube has no radius to keep clear of a drop
		if (Options.bCube && (Options.bHold || Options.bMargin))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: %s models the pawn's capsule, and clear= selects the cube: give one of them; nothing run"),
				Command, *WorldName, Options.bHold ? TEXT("hold=1") : TEXT("margin="));
			return false;
		}
		TArray<FIntVector> Stencil;
		OutRules.StencilReach = Options.Clear;
		OutRules.GroundDepth = Options.Clear;
		if (bCapsule)
		{
			// The hold rule set takes every cell the capsule touches over the step height; the reference line the cells whose
			// centres it holds (G456)
			OutRules.Stencil = ChooseStencil(Options.bHold, Options.StencilStepM);
			Stencil = OutRules.Stencil.Build(100.0 * Options.RadiusM, 50.0 * Options.HeightM, Grid);
			OutRules.StencilReach = 0;
			int32 LowestZ = 0;
			for (const FIntVector& Offset : Stencil)
			{
				OutRules.StencilReach = FMath::Max(OutRules.StencilReach, FMath::Max3(FMath::Abs(Offset.X), FMath::Abs(Offset.Y), FMath::Abs(Offset.Z)));
				LowestZ = FMath::Min(LowestZ, Offset.Z);
			}
			OutRules.GroundDepth = -LowestZ;
		}
		OutRules.StencilText = bCapsule ? FString::Printf(TEXT("capsule r=%.2f h=%.2f"), Options.RadiusM, Options.HeightM)
			: FString::Printf(TEXT("cube %d"), Options.Clear);

		// One support cell allows no climb at all (a step up stays in its column, whose cell under the source's cube is
		// open): with the rule on the support is at least 2 cells, and support_m in the file is the value used
		int32 SupportCells = CellsOf(Options.SupportM, Options.GridM);
		if (SupportCells == 1)
		{
			const double AskedM = Options.SupportM;
			SupportCells = 2;
			Options.SupportM = SupportCells * Options.GridM;
			UE_LOG(LogVoxelStreaming, Warning,
				TEXT("%s: support=%.2f m is 1 cell at grid %.2f m, which allows no climb; using 2 cells (%.2f m)"),
				Command, AskedM, Options.GridM, Options.SupportM);
		}
		// The capsule's fall counts from the last grounded cell, and only the support rule grounds a cell: without it the
		// search would count a consecutive run instead, so the capsule refuses support=0
		if (bCapsule && SupportCells == 0)
		{
			UE_LOG(LogVoxelStreaming, Warning,
				TEXT("%s [%s]: support=0 with the capsule: fall= counts from the last grounded cell, which needs the support rule. Give support over 0, or clear=<k> for the cube; nothing run"),
				Command, *WorldName);
			return false;
		}
		// A cell stood on but not near a floor would let a step up land where no floor is near: the stand stays within the support
		const int32 StandCells = CellsOf(Options.StandM, Options.GridM);
		if (StandCells > SupportCells)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: stand=%.2f m (%d cells) is over support=%.2f m (%d cells): stand must not be over support; nothing run"),
				Command, *WorldName, Options.StandM, StandCells, Options.SupportM, SupportCells);
			return false;
		}
		OutRules.StandUsedCells = StandCells > 0 ? StandCells : SupportCells;
		const int32 FallCells = CellsOf(Options.FallM, Options.GridM);
		const int32 GapCells = FMath::Max(1, CellsOf(Options.GapM, Options.GridM));

		FVoxelCaveRouteParams& Params = OutRules.Params;
		Params.Clearance = Options.Clear;
		Params.ClearanceCells = Stencil;
		Params.bFallSinceGrounded = bCapsule;
		Params.MaxRiseCells = CellsOf(Options.RiseM, Options.GridM);
		Params.SupportCells = SupportCells;
		Params.MaxFallCells = FallCells;
		Params.MaxGapCells = GapCells;
		Params.StandCells = StandCells;
		// The edge rule (D254): no cell stood on with a drop deeper than the stand and the fall within the capsule's radius
		// and the margin. A fall with no limit has no depth to refuse, so fall=0 has no edge rule
		if (Options.bMargin)
		{
			if (FallCells > 0)
			{
				Params.EdgeColumns = FVoxelCaveRoute::MakeEdgeColumns(100.0 * (Options.RadiusM + Options.MarginM), Grid);
				Params.EdgeDepthCells = OutRules.StandUsedCells + FallCells;
				int32 Side = 0;
				for (const FIntPoint& Column : Params.EdgeColumns)
				{
					Side = FMath::Max3(Side, FMath::Abs(Column.X), FMath::Abs(Column.Y));
				}
				OutRules.EdgeReachCells = FMath::Max(Side, OutRules.GroundDepth + Params.EdgeDepthCells);
			}
			else
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: fall=0 sets no limit, so there is no edge rule: margin=%.2f is not read"),
					Command, *WorldName, Options.MarginM);
				Options.bMargin = false;
			}
		}
		return true;
	}

	FCheckChunks::FCheckChunks(UVoxelChunkManager& InManager, const UVoxelWorldConfiguration& InConfig)
		: Manager(InManager), Config(InConfig)
	{
		Generator.Initialize();
	}

	FCheckChunks::~FCheckChunks()
	{
		Generator.Shutdown();
	}

	bool FCheckChunks::Generate(const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)
	{
		FVoxelNoiseGenerationRequest Request;
		Manager.GetGenerationRequestForChunk(Chunk, Request);
		return Generator.GenerateChunkCPU(Request, OutVoxels);
	}

	bool FCheckChunks::TryIsSolidNear(const FVector& Position, bool& bOutSolid)
	{
		const FVector G = (Position - Config.WorldOrigin) / Config.VoxelSize;
		const FIntVector Grid(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
		const int32 N = Config.ChunkSize;
		const FIntVector Chunk(FMath::FloorToInt32(Grid.X / static_cast<double>(N)), FMath::FloorToInt32(Grid.Y / static_cast<double>(N)),
			FMath::FloorToInt32(Grid.Z / static_cast<double>(N)));
		TArray<FVoxelData>* Data = Chunks.Find(Chunk);
		if (!Data)
		{
			Data = &Chunks.Add(Chunk);
			if (!Generate(Chunk, *Data))
			{
				// Kept empty: every cell asked in this chunk is unchecked, and the chunk is not generated again
				Data->Reset();
			}
		}
		const FIntVector Local = Grid - Chunk * N;
		const int32 Index = Local.X + Local.Y * N + Local.Z * N * N;
		if (!Data->IsValidIndex(Index))
		{
			return false;
		}
		bOutSolid = (*Data)[Index].IsSolid();
		return true;
	}

	void GatherReader(UVoxelChunkManager& Manager, const IVoxelWorldMode& WorldMode, const FBox& Box, double GridUU, EWetRule WetRule,
		FCheckChunks& Chunks, FReader& Reader)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		Manager.EnsureCaveEntranceCells(Box);
		Reader.Noise = Config.GetNoiseParams();
		Reader.VoxelSize = Config.VoxelSize;
		Reader.bEnableBiomes = Config.bEnableBiomes;
		Reader.Caves = Config.bEnableCaves ? Config.CaveConfiguration.Get() : nullptr;
		Reader.Entrances = Manager.GetCaveEntrances();
		Manager.GatherConditioning(FBox2D(FVector2D(Box.Min), FVector2D(Box.Max)), EVoxelConditioningGather::Complete, Reader.Conditioning);
		Reader.Water = Manager.GatherWaterLevelsForChunkReader(Box);
		Reader.Origin = Config.WorldOrigin;
		Reader.Grid = GridUU;
		Reader.FloorZ = WorldMode.GetUndergroundDepth() > 0.0 ? WorldMode.GetFloorZ() : -TNumericLimits<double>::Max();
		Reader.WetRule = WetRule;
		// The wet test reads the chunks as the streaming generates them (the water fill and the pull's rule: FReader::WetOf)
		Reader.ChunkSize = Config.ChunkSize;
		Reader.GenerateChunk = [&Chunks](const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels) { return Chunks.Generate(Chunk, OutVoxels); };
	}

	/** How far down the floor search under a path cell looks, cells */
	constexpr int32 FloorSearchCells = 40;

	/** How far OpenCube looks about a path cell, cells */
	constexpr int32 CubeReachCells = 4;

	/**
	 * The route on one world: the start (a point, or the first passable point of a site's tunnel from its mouth on), the
	 * pieces gathered once over the box, the search, the path's cells measured, the check; logged and written to
	 * Saved/Caves/<configuration>_<tag>.json. Runs on the game thread and blocks it for the run. Options is a copy: a support of one
	 * cell is raised to two in it.
	 */
	void Route(UVoxelChunkManager& Manager, const FVector& Point, FOptions Options)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode* WorldMode = Manager.GetWorldMode();
		if (!WorldMode || !FVoxelCaveEntrances::AppliesToWorld(Config))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s]: not a plane or an island with caves on; nothing run"), *Config.GetName());
			return;
		}
		const double Grid = 100.0 * Options.GridM;

		// The rule set: the clearance (the pawn's capsule standing on the cell, the cell the pawn's feet, or with clear= the
		// cube about it), the support (raised to 2 cells from 1), the stand, the fall, the gap and the edge rule; refused by
		// name where the keys do not make one
		FRules Rules;
		if (!MakeRules(Options, TEXT("voxel.World.Caves.Route"), Config.GetName(), Rules))
		{
			return;
		}
		const bool bCapsule = Rules.bCapsule;
		const int32 StencilReach = Rules.StencilReach;
		const int32 GroundDepth = Rules.GroundDepth;
		const FString& StencilText = Rules.StencilText;
		// Written only for the touched stencil (the hold rule set), so a reference file is as before: a file without the key holds the centres
		const FString StencilCellsJson = Rules.Stencil.JsonKeys();
		const int32 SupportCells = Rules.Params.SupportCells;

		// The starts to try, in order: the point, or the site's tube points from the mouth on (with the capsule each on the
		// tube's floor, then the mouth's axis point and the arrival)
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
			if (bCapsule)
			{
				// The pawn stands on the tube's floor: each axis point lowered by the tube's radius, plus half a cell (the cell
				// whose bottom face is on the floor); then the mouth's axis point (the mouth lifted by the radius) and the arrival
				const double TubeRadius = 0.5 * Store->GetSettings().Width;
				for (const FVector& Axis : Site.Points)
				{
					Starts.Add(Axis - FVector(0.0, 0.0, TubeRadius - 0.5 * Grid));
				}
				Starts.Add(Site.Points[0]);
				Starts.Add(Site.Arrival);
			}
			else
			{
				Starts = Site.Points;
			}
		}
		else
		{
			Starts.Add(Point);
		}

		// The pieces the reader takes, gathered once over every start's box grown by the farthest cell read from a cell in
		// the box: the clearance's stencil and the support cells under it, the floor search under a path cell, OpenCube's
		// reach and, with the edge rule, the edge columns and their depth. The search itself reads no floor outside its box:
		// with the edge rule a cell whose edge columns reach past the box's sides is not stood on
		const double T0 = FPlatformTime::Seconds();
		const int32 FallCells = Rules.Params.MaxFallCells;
		const int32 GapCells = Rules.Params.MaxGapCells;
		const int32 PadCells = FMath::Max(FMath::Max3(StencilReach + SupportCells, FloorSearchCells, CubeReachCells), Rules.EdgeReachCells) + 2;
		const double Pad = Grid * PadCells + 2.0 * Config.VoxelSize;
		FBox Box(ForceInit);
		for (const FVector& Start : Starts)
		{
			Box += FBox(Start - FVector(100.0 * Options.HalfM + Pad, 100.0 * Options.HalfM + Pad, 100.0 * Options.DownM + Pad),
				Start + FVector(100.0 * Options.HalfM + Pad, 100.0 * Options.HalfM + Pad, 100.0 * Options.UpM + Pad));
		}
		FCheckChunks WetGenerator(Manager, Config);
		FReader Reader(*WorldMode);
		GatherReader(Manager, *WorldMode, Box, Grid, Options.WetRule, WetGenerator, Reader);
		const double GatherSeconds = FPlatformTime::Seconds() - T0;

		// The search: with the capsule from the starts in turn until one leaves its start by 2 m; with clear= from each
		// start in turn until one is passable
		FVoxelCaveRouteParams Params = Rules.Params;
		const int32 HalfCells = FMath::CeilToInt32(Options.HalfM / Options.GridM);
		Params.BoxMin = FIntVector(-HalfCells, -HalfCells, -FMath::CeilToInt32(Options.DownM / Options.GridM));
		Params.BoxMax = FIntVector(HalfCells, HalfCells, FMath::CeilToInt32(Options.UpM / Options.GridM));
		Params.MaxNodes = Options.Max;
		const double T1 = FPlatformTime::Seconds();
		FVoxelCaveRouteResult Result;
		FIntVector StartCell = FIntVector::ZeroValue;
		int32 StartIndex = INDEX_NONE;
		int32 NodesAll = 0;
		if (bCapsule)
		{
			// The cells are absolute (StartCell stays zero): the starts' frame is the lattice's
			TArray<FIntVector> StartCells;
			for (const FVector& Start : Starts)
			{
				StartCells.Add(Reader.CellOf(Start));
			}
			const int32 LeaveCells = FMath::CeilToInt32(2.0 / Options.GridM - 1.0e-6);
			Result = FVoxelCaveRoute::SearchFromStarts(Params, StartCells, LeaveCells, [&Reader](const FIntVector& Cell) { return Reader.IsOpen(Cell); },
				[&Reader, Target = Options.TargetM](const FIntVector& Cell) { return Target > 0.0 && Reader.DepthOf(Cell) >= Target; }, StartIndex);
			NodesAll = Result.NodesPopped;
			if (!Result.bStartFound)
			{
				// SearchFromStarts names the first start when none was passable: the file says none was taken
				StartIndex = INDEX_NONE;
			}
		}
		for (int32 Index = 0; !bCapsule && Index < Starts.Num(); ++Index)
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
		// The cells the search asked whose water was not shown, as the search ends: the reporting below (the open cube, the
		// floor under each path cell) asks more cells, which are not the search's
		const TSet<FIntVector> SearchUnresolved = Reader.UnresolvedCells;

		// The path's cells: world position, depth, distance along, the open cube about each, the column's water
		auto IsOpenAbsolute = [&Reader](const FIntVector& Cell) { return Reader.IsOpen(Cell); };
		const int32 N = Result.Path.Num();
		TArray<int32> Cubes;
		Cubes.SetNum(N);
		TArray<int32> GroundedFlags;
		GroundedFlags.SetNum(N);
		TArray<double> FloorM;
		FloorM.SetNum(N);
		int32 Narrowest = INDEX_NONE;
		for (int32 Index = 0; Index < N; ++Index)
		{
			const FIntVector Abs = StartCell + Result.Path[Index];
			Cubes[Index] = FVoxelCaveRoute::OpenCube(Abs, CubeReachCells, IsOpenAbsolute);
			GroundedFlags[Index] = SupportCells > 0 && FVoxelCaveRoute::IsGrounded(Abs, GroundDepth, SupportCells, IsOpenAbsolute) ? 1 : 0;
			// The floor: from the cell's centre down to the top of the first cell under it that is not open
			FloorM[Index] = -1.0;
			for (int32 Below = 1; Below <= FloorSearchCells; ++Below)
			{
				if (!Reader.IsOpen(Abs - FIntVector(0, 0, Below)))
				{
					FloorM[Index] = (Below - 0.5) * Options.GridM;
					break;
				}
			}
			if (Narrowest == INDEX_NONE || Cubes[Index] < Cubes[Narrowest])
			{
				Narrowest = Index;
			}
		}

		// The check: path cells spread evenly, each compared with the voxel nearest its centre in the generated chunk. A cell
		// whose chunk did not generate is unchecked, not counted as air: Checked counts only the cells really compared
		int32 Checked = 0;
		int32 Unchecked = 0;
		int32 Differing = 0;
		TArray<FString> DifferingLines;
		double CheckSeconds = 0.0;
		if (Options.Check > 0 && N > 0)
		{
			const double T2 = FPlatformTime::Seconds();
			FCheckChunks& Chunks = WetGenerator;
			TSet<int32> Picked;
			const int32 Count = FMath::Min(Options.Check, N);
			for (int32 K = 0; K < Count; ++K)
			{
				Picked.Add(Count > 1 ? FMath::RoundToInt32(static_cast<double>(K) * (N - 1) / (Count - 1)) : 0);
			}
			// The cell, and with a stencil whose lowest cells lie under the cell also the one under it (the capsule's is the cell itself)
			TArray<FIntVector, TInlineAllocator<2>> Checks;
			Checks.Add(FIntVector::ZeroValue);
			if (bCapsule && GroundDepth > 0)
			{
				Checks.Add(FIntVector(0, 0, -GroundDepth));
			}
			for (const int32 Index : Picked)
			{
				for (const FIntVector& Offset : Checks)
				{
					const FIntVector Cell = StartCell + Result.Path[Index] + Offset;
					const FVector At = Reader.PositionOf(Cell);
					bool bSolid = false;
					if (!Chunks.TryIsSolidNear(At, bSolid))
					{
						++Unchecked;
						continue;
					}
					++Checked;
					if (bSolid)
					{
						++Differing;
						DifferingLines.Add(FString::Printf(TEXT("path cell %d%s at %s (%.1f m deep) is solid in its chunk"), Index,
							Offset.Z != 0 ? TEXT(" (its stencil's lowest cell)") : TEXT(""), *JsonVector(At), Reader.DepthOf(Cell)));
					}
				}
			}
			CheckSeconds = FPlatformTime::Seconds() - T2;
		}

		// The JSON. A cell's wet is the game's water there (FReader::WetOf; "wet_rule": "cell"): 0 dry, 1 wet, 2 not shown (the
		// pull's flood stopped at a cap, or the chunk did not generate). With the capsule ("stencil": "capsule ...") a path cell
		// is the pawn's feet cell, with clear= ("cube k") the centre of its cube
		auto CellJson = [&Reader, StartCell](const FIntVector& Cell)
		{
			const FIntVector Abs = StartCell + Cell;
			return FString::Printf(TEXT("{\"position\": %s, \"depth\": %.2f, \"wet\": %d}"), *JsonVector(Reader.PositionOf(Abs)), Reader.DepthOf(Abs),
				static_cast<int32>(Reader.WetOf(Reader.PositionOf(Abs))));
		};
		FString PathJson;
		PathJson.Reserve(N * 96);
		int32 UnresolvedPathCells = 0;
		// The path's cells the open rule opened with their water not shown (dry=2; 0 under dry=0 and dry=1), and the cells
		// the search asked whose water was not shown, each once (0 under dry=0, which reads no water), listed by position
		int32 UnresolvedOpen = 0;
		const int32 UnresolvedAsked = SearchUnresolved.Num();
		bool bUnresolvedTruncated = false;
		FString UnresolvedJson;
		for (const FIntVector& Cell : SortedCells(SearchUnresolved, MaxListedUnresolvedCells, bUnresolvedTruncated))
		{
			UnresolvedJson += FString::Printf(TEXT("%s%s"), UnresolvedJson.IsEmpty() ? TEXT("") : TEXT(", "), *JsonVector(Reader.PositionOf(Cell)));
		}
		for (int32 Index = 0; Index < N; ++Index)
		{
			const FIntVector Abs = StartCell + Result.Path[Index];
			const FVector At = Reader.PositionOf(Abs);
			const VoxelCaveRouteConsole::EWet Wet = Reader.WetOf(At);
			UnresolvedPathCells += Wet == VoxelCaveRouteConsole::EWet::Unresolved ? 1 : 0;
			const bool bUnresolved = SearchUnresolved.Contains(Abs);
			UnresolvedOpen += bUnresolved ? 1 : 0;
			PathJson += FString::Printf(TEXT("%s  {\"i\": %d, \"x\": %.1f, \"y\": %.1f, \"z\": %.1f, \"depth\": %.2f, \"along\": %.2f, \"cube\": %d, \"wet\": %d, \"g\": %d, \"floor\": %.2f, \"unresolved\": %d}"),
				Index ? TEXT(",\n") : TEXT(""), Index, At.X, At.Y, At.Z, Reader.DepthOf(Abs), Index * Options.GridM, Cubes[Index], static_cast<int32>(Wet),
				GroundedFlags[Index], FloorM[Index], bUnresolved ? 1 : 0);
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
		FString StartsJson;
		for (const FVector& Start : Starts)
		{
			StartsJson += FString::Printf(TEXT("%s%s"), StartsJson.IsEmpty() ? TEXT("") : TEXT(", "), *JsonVector(Start));
		}
		const double PathM = N > 0 ? (N - 1) * Options.GridM : 0.0;
		// The stand that applies (the support when stand= is 0) and the margin of the edge rule (null without it)
		const double StandUsedM = Rules.Params.StandCells > 0 ? Options.StandM : Options.SupportM;
		const FString MarginText = Rules.Params.EdgeColumns.Num() > 0 ? FString::Printf(TEXT("%.2f"), Options.MarginM) : FString(TEXT("null"));
		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"world_origin\": %s, \"voxel_size\": %.1f, \"floor_z\": %s,\n")
			TEXT(" \"params\": {\"grid\": %.3f, \"clear\": %d, \"half\": %.1f, \"down\": %.1f, \"up\": %.1f, \"max\": %d, \"rise\": %.2f, \"rise_cells\": %d, \"dry\": %d, \"target\": %.1f, \"check\": %d, \"radius\": %.2f, \"height\": %.2f},\n")
			TEXT(" \"support_m\": %.2f, \"support_cells\": %d, \"fall_m\": %.2f, \"fall_cells\": %d, \"gap_m\": %.2f, \"gap_cells\": %d,\n")
			TEXT(" \"hold\": %d, \"stand_m\": %.2f, \"stand_cells\": %d, \"margin_m\": %s, \"edge_columns\": %d, \"edge_depth_cells\": %d, \"exposed_path_cells\": %d,\n")
			TEXT(" \"asked\": %s,\n%s")
			TEXT(" \"stencil\": \"%s\",%s \"fall_since_grounded\": %d, \"wet_rule\": \"cell\", \"wet_chunks\": %d,\n")
			TEXT(" \"wet_unresolved_path_cells\": %d, \"wet_unresolved_cells_asked\": %d, \"wet_unresolved_floods\": %d, \"wet_ungenerated_asks\": %d,\n")
			TEXT(" \"unresolved_open\": %d, \"unresolved_asked\": %d, \"unresolved_cells_truncated\": %s, \"unresolved_cells\": [%s],\n")
			TEXT(" \"start_index\": %d, \"nodes_all\": %d, \"starts\": [%s],\n")
			TEXT(" \"start_found\": %s, \"goal_reached\": %s, \"capped\": %s, \"path_too_large\": %s, \"nodes\": %d, \"nodes_all_starts\": %d, \"reached\": %d, \"grounded\": %d,\n")
			TEXT(" \"seconds\": %.2f, \"gather_seconds\": %.2f, \"check_seconds\": %.2f,\n")
			TEXT(" \"start\": %s,\n \"deepest\": %s,\n \"path_m\": %.2f, \"cells\": %d, \"longest_fall_m\": %.2f,\n")
			TEXT(" \"narrowest\": %s,\n \"checked\": %d, \"check_unchecked\": %d, \"check_differing\": %d, \"differing\": [%s],\n \"path\": [\n%s\n ]\n}\n"),
			*Config.GetName(), *Options.Tag, *JsonVector(Config.WorldOrigin), Config.VoxelSize,
			Reader.FloorZ > -1.0e300 ? *FString::Printf(TEXT("%.1f"), Reader.FloorZ) : TEXT("null"),
			Options.GridM, Options.Clear, Options.HalfM, Options.DownM, Options.UpM, Options.Max, Options.RiseM, Params.MaxRiseCells, static_cast<int32>(Options.WetRule),
			Options.TargetM, Options.Check, Options.RadiusM, Options.HeightM, Options.SupportM, SupportCells, Options.FallM, FallCells, Options.GapM, GapCells,
			Options.bHold ? 1 : 0, StandUsedM, Rules.StandUsedCells, *MarginText, Rules.Params.EdgeColumns.Num(), Rules.Params.EdgeDepthCells, Result.ExposedPathCells,
			*JsonVector(Options.bMouth ? FVector(Options.MouthPoint, 0.0) : Point), *SiteJson,
			*StencilText, *StencilCellsJson, Params.bFallSinceGrounded ? 1 : 0, Reader.WetChunks.Num(),
			UnresolvedPathCells, Reader.WetUnresolvedVoxels.Num(), Reader.WetUnresolvedFloods, Reader.WetUngeneratedAsks,
			UnresolvedOpen, UnresolvedAsked, bUnresolvedTruncated ? TEXT("true") : TEXT("false"), *UnresolvedJson,
			StartIndex, NodesAll, *StartsJson,
			Result.bStartFound ? TEXT("true") : TEXT("false"), Result.bGoalReached ? TEXT("true") : TEXT("false"), Result.bCapped ? TEXT("true") : TEXT("false"),
			Result.bPathTooLarge ? TEXT("true") : TEXT("false"), Result.NodesPopped, NodesAll, Result.Reached, Result.Grounded, Seconds, GatherSeconds, CheckSeconds,
			Result.bStartFound ? *CellJson(Result.Start) : TEXT("null"), Result.bStartFound ? *CellJson(Result.Deepest) : TEXT("null"), PathM, N, Result.LongestFallCells * Options.GridM,
			Narrowest != INDEX_NONE ? *FString::Printf(TEXT("{\"i\": %d, \"cube\": %d, \"cell\": %s}"), Narrowest, Cubes[Narrowest], *CellJson(Result.Path[Narrowest])) : TEXT("null"),
			Checked, Unchecked, Differing, *DifferingJson, *PathJson);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Caves");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Options.Tag);
		if (!FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s] %s: could not write %s"), *Config.GetName(), *Options.Tag, *Path);
		}
		if (Result.bPathTooLarge)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s] %s: the shortest-path pass would need more than 400 million states (%d reached cells): no path taken"),
				*Config.GetName(), *Options.Tag, Result.Reached);
		}

		const FVector StartAt = Reader.PositionOf(StartCell + Result.Start);
		const FVector DeepestAt = Reader.PositionOf(StartCell + Result.Deepest);
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Caves.Route [%s] %s: grid %.2f m stencil %s dry %d rise %d cells support %d cells fall %d cells gap %d cells hold %d stand_m %.2f margin_m %s target %.0f m; start found %d%s at (%.0f, %.0f, %.0f) %.1f m deep; ")
			TEXT("goal reached %d, capped %d, %d nodes, %d reached, %d grounded, exposed_path_cells %d; deepest (%.0f, %.0f, %.0f) %.1f m deep; path %.1f m (%d cells), longest_fall_m %.2f, narrowest cube %d at cell %d %.1f m deep; ")
			TEXT("checked %d, check_unchecked %d, %d differing; unresolved_open=%d unresolved_asked=%d; %.2f s (gather %.2f s, check %.2f s) -> %s"),
			*Config.GetName(), *Options.Tag, Options.GridM, *StencilText, static_cast<int32>(Options.WetRule), Params.MaxRiseCells, SupportCells, FallCells, GapCells,
			Options.bHold ? 1 : 0, StandUsedM, *MarginText, Options.TargetM, Result.bStartFound ? 1 : 0,
			bSite ? *FString::Printf(TEXT(" (start %d of %d)"), StartIndex, Starts.Num()) : TEXT(""),
			StartAt.X, StartAt.Y, StartAt.Z, Result.bStartFound ? Reader.DepthOf(StartCell + Result.Start) : 0.0,
			Result.bGoalReached ? 1 : 0, Result.bCapped ? 1 : 0, Result.NodesPopped, Result.Reached, Result.Grounded, Result.ExposedPathCells,
			DeepestAt.X, DeepestAt.Y, DeepestAt.Z, Result.bStartFound ? Reader.DepthOf(StartCell + Result.Deepest) : 0.0,
			PathM, N, Result.LongestFallCells * Options.GridM, Narrowest != INDEX_NONE ? Cubes[Narrowest] : -1, Narrowest, Narrowest != INDEX_NONE ? Reader.DepthOf(StartCell + Result.Path[Narrowest]) : 0.0,
			Checked, Unchecked, Differing, UnresolvedOpen, UnresolvedAsked, Seconds, GatherSeconds, CheckSeconds, *Path);
		if (UnresolvedPathCells > 0 || Reader.WetUnresolvedVoxels.Num() > 0)
		{
			const FString RuleNote = Options.WetRule == EWetRule::Closed ? FString(TEXT(", and dry=1 closed those cells"))
				: Options.WetRule == EWetRule::Open ? FString::Printf(TEXT(", and dry=2 opened those the search asked (%d, %d on the path)"), UnresolvedAsked, UnresolvedOpen)
				: FString();
			UE_LOG(LogVoxelStreaming, Warning,
				TEXT("voxel.World.Caves.Route [%s] %s: the water is not shown at %d path cells and %d cells asked (wet 2: the water pull's flood stopped at a cap, %d floods); the route's dryness is not shown there%s"),
				*Config.GetName(), *Options.Tag, UnresolvedPathCells, Reader.WetUnresolvedVoxels.Num(), Reader.WetUnresolvedFloods, *RuleNote);
		}
		for (int32 Index = 0; Index < FMath::Min(DifferingLines.Num(), 20); ++Index)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Caves.Route [%s] %s: check: %s"), *Config.GetName(), *Options.Tag, *DifferingLines[Index]);
		}
	}
}

// Console: voxel.World.Caves.Route <x> <y> <z> | pawn | mouth=<x>,<y> [grid=0.25] [radius=0.34] [height=1.76] [clear=<k>] [half=300]
// [down=250] [up=50] [max=4000000] [rise=0] [support=1.5] [fall=0] [gap=1.5] [dry=1 (0|1|2)] [target=0] [check=0] [tag=route]
// [hold=0|1] [stand=<m>] [margin=<m>]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveRouteCmd(
	TEXT("voxel.World.Caves.Route"),
	TEXT("A route through the generated air under the ground of every play world that is a plane or an island with caves on ")
	TEXT("(on a block world it reads the smooth density there, not the blocks): ")
	TEXT("voxel.World.Caves.Route <x> <y> <z> | pawn | mouth=<x>,<y> [grid=0.25] [radius=0.34] [height=1.76] [clear=<k>] [half=300] [down=250] [up=50] [max=4000000] [rise=0] ")
	TEXT("[support=1.5] [fall=0] [gap=1.5] [dry=1 (0|1|2)] [target=0] [check=0] [tag=route] [hold=0|1] [stand=<m>] [margin=<m>]. ")
	TEXT("The clearance: the pawn's capsule by default, radius=<m> and height=<m> (its full height), the cells whose centres lie in it standing on a cell's bottom face: ")
	TEXT("a path cell is the pawn's feet cell. clear=<k> selects instead the cube of k cells each way about a cell (a path cell its centre), every key then as before the capsule. ")
	TEXT("Changed meanings: grid is 0.25 by default (was 0.75); with the capsule fall=<m> limits the fall since the last grounded cell (level steps over air between ")
	TEXT("kept), with clear= a run of steps down as before; wet is per cell for every run. ")
	TEXT("The start: a point (uu), the pawn (with the capsule its feet: the actor's location less half the height), or mouth=<x>,<y> (uu): the site whose mouth is nearest. ")
	TEXT("With the capsule the site's starts are its tunnel's points lowered to the tube's floor (less the tube's radius, plus half a cell), then the mouth's axis point and ")
	TEXT("the arrival, and the search takes the first start whose route leaves it by 2 m (or reaches the goal), else the deepest; with clear= the first of the tunnel's points, ")
	TEXT("from the mouth on, that is passable. A start is snapped to the lattice of grid=<m> cells from the world's origin, then to a passable cell within 4. ")
	TEXT("A cell is open when the single-voxel reader (with the cave entrances' tunnels) finds air at its centre, more than one voxel under its column's generated ground ")
	TEXT("(the relief's top), at or above the world's floor and, with dry=1, is shown dry in the game: above every water level, or under one the water flag of the ")
	TEXT("voxel nearest its centre in its chunk generated on the CPU from the streaming's request (the fill keeps caves dry), and for dry air under the water the water ")
	TEXT("pull's rule over the chunks generated (air that meets the water across a chunk face fills, under any column); a flood that stops at its cap (64 chunks) ")
	TEXT("leaves its cells not shown (wet 2), and dry=1 closes them. dry=2 closes only the cells shown wet and opens those not shown, counting them; dry=0 reads ")
	TEXT("no water. Passable when every cell of its clearance is open. ")
	TEXT("The search floods the box (half=<m> in X and Y, down=<m> and up=<m>) lowest first to the deepest passable cell, or with target=<m> to the first that far under ")
	TEXT("its ground, and takes a shortest path; rise=<m> limits the climb above the last level step (0: none); max=<cells> caps the cells popped. ")
	TEXT("support=<m> (default 1.5) keeps the route where a player can stand: a cell is grounded when a cell that is not open lies within that far under its ")
	TEXT("clearance (under the capsule's feet cell, under the cube); a step down is always taken, a step up only onto a grounded cell, a level step onto a grounded cell or over cells that are not ")
	TEXT("while the level steps since the last grounded cell are within gap=<m> (default 1.5: a gap strided over; at least one cell, stepping off an edge), ")
	TEXT("and the route ends on a grounded cell. Support S cells also bounds an unbroken climb to S-1 cells (one cell allows none), so with the rule on ")
	TEXT("it is raised to 2 cells at least, with a Warning. support=0 turns the rule off with clear= only: the capsule's fall counts from a grounded cell, so with the ")
	TEXT("capsule support=0 is refused and nothing runs. fall=<m> (default 0: no limit). rise, support, fall and gap are rounded down to cells, at least one when over 0. ")
	TEXT("check=<n> compares n path cells, spread evenly, with the voxel nearest each in its chunk generated on the CPU from the streaming's request (the tunnels in it) ")
	TEXT("and counts the cells the chunk holds solid: at the voxel size's grid and clear=1 it must be 0; a cell whose chunk did not generate is counted in check_unchecked, ")
	TEXT("not in checked; with a stencil whose lowest cells lie under the path cell their centre's cell is checked too (the capsule's is the path cell). ")
	TEXT("floor_z in the file is null on a world with no floor. Blocks the game thread for its run. ")
	TEXT("Logs the numbers (longest_fall_m the tallest drop the path asks); the path (each cell's position, depth, distance along, open cube to 4, wet, ")
	TEXT("g: grounded, floor: metres down to the first cell that is not open, -1 past 40 cells) goes to Saved/Caves/<configuration>_<tag>.json, with stencil ")
	TEXT("(\"capsule r=<m> h=<m>\" or \"cube <k>\"), start_index (-1: none taken) and starts (the starts tried, in order), nodes_all, wet_rule (\"cell\"; wet 0 dry, 1 wet, 2 not shown), ")
	TEXT("wet_unresolved_path_cells, wet_unresolved_cells_asked, wet_unresolved_floods and wet_ungenerated_asks; a run with cells not shown logs a Warning. ")
	TEXT("The line and the file give unresolved_open (the path's cells dry=2 opened with their water not shown) and unresolved_asked (the cells the search ")
	TEXT("asked whose water was not shown, each once, counted as the search ends, before the path's reporting asks more: closed under dry=1, opened under dry=2; ")
	TEXT("0 under dry=0, which reads none). The file lists those cells in unresolved_cells (each cell's centre, [x, y, z] uu, sorted by the lattice's X, then Y, ")
	TEXT("then Z; at most 4000, unresolved_cells_truncated true when cut; empty under dry=0), and each path cell's unresolved is 1 where it is one of them. ")
	TEXT("dry= takes exactly 0, 1 or 2. ")
	TEXT("hold=1 is the hold rule set, which models the pawn (D254): support=1.25, stand=0.5, gap=0.5 and margin=0.34 where the line gives none, and the ")
	TEXT("capsule's stencil every cell the capsule touches except the cells the touch adds at or under the pawn's step height of 0.5 m, a lip it steps ")
	TEXT("over (FVoxelCaveRoute::CapsuleCellsTouched, G456: the file then has stencil_cells \"touched\" and stencil_step_m 0.50, its stencil text as ")
	TEXT("before); without it the cells whose centres the capsule holds, and no stencil_cells key. ")
	TEXT("stand=<m> (default 0: the support): a cell is stood on when a floor lies within that far under it, and a level step, the gap's and the fall's ")
	TEXT("counts and the route's end take a cell stood on where they took a grounded one; a step up still needs a floor within the support. stand over ")
	TEXT("support is refused and nothing runs. margin=<m> turns on the edge rule: a cell is stood on only when every column within the capsule's radius ")
	TEXT("plus the margin holds a floor from the cell's height down the stand's cells plus the fall's; with fall=0 (no limit) there is no edge rule, with ")
	TEXT("a Warning. The search reads no floor outside its box, so with the edge rule a cell whose columns reach past the box's sides is not stood on. ")
	TEXT("hold=1 or margin= with clear= is refused and nothing runs (they model the capsule). hold= takes exactly 0 or 1. The line and the file give ")
	TEXT("hold, stand_m (the stand that applies), margin_m (null without the edge rule) and exposed_path_cells (path cells with a floor within the ")
	TEXT("stand that the edge rule kept from being stood on); the file also stand_cells, edge_columns and edge_depth_cells."),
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
						TEXT("voxel.World.Caves.Route: the key %s=%s is not known (grid, clear, radius, height, half, down, up, max, rise, support, fall, gap, dry=0|1|2, target, check, tag, mouth=<x>,<y>, hold=0|1, stand, margin); nothing run"),
						*Key, *Value);
					return;
				}
			}
			else
			{
				Positional.Add(Arg);
			}
		}
		VoxelCaveRouteConsole::ApplyHold(Options);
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
				if (!Options.bCube)
				{
					// The capsule's cell is the pawn's feet cell: the actor's location is the capsule's centre
					Point.Z -= 50.0 * Options.HeightM - 50.0 * Options.GridM;
				}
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
