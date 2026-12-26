// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Caves.RouteCheck: a stored path (a route file of voxel.World.Caves.Route, or a walk file of
// voxel.World.Relief.Overhangs) replayed under a rule set by FVoxelCaveRoute::CheckPath, in the world the file was
// written in and read as the writing command read it: the first step the rules refuse, or none (D254).

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "Diagnostics/VoxelCaveRouteReader.h"
#include "Diagnostics/VoxelCaveRouteRules.h"
#include "Diagnostics/VoxelOverhangField.h"
#include "VoxelCaveEntrances.h"
#include "VoxelCaveRoute.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "IVoxelWorldMode.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

#if !UE_BUILD_SHIPPING

namespace VoxelCaveRouteCheckConsole
{
	using VoxelCaveRouteConsole::FOptions;
	using VoxelCaveRouteConsole::FRules;

	/** The console's name, for its lines */
	const TCHAR* const Command = TEXT("voxel.World.Caves.RouteCheck");

	/** How far a path position may lie from its cell's centre, in cells: the files print positions to 0.1 uu */
	constexpr double CellTolerance = 0.01;

	/** How far a walk file's foot may lie from the world's relief top there, uu: the file prints it to 0.1 uu */
	constexpr double FootTolerance = 0.1;

	/** The keys the line takes */
	const TCHAR* const LineKeys[] = { TEXT("hold"), TEXT("stand"), TEXT("margin"), TEXT("support"), TEXT("gap"), TEXT("fall"), TEXT("tag"), TEXT("from") };

	/** The most closed stencil offsets a break's detail lists */
	constexpr int32 MaxClosedListed = 16;

	/** How far under a cell's stencil a break's detail looks for the floor, cells */
	constexpr int32 FloorLookCells = 80;

	/** @return A break's name as the line and the file write it */
	const TCHAR* BreakName(EVoxelCaveRouteBreak Why)
	{
		switch (Why)
		{
		case EVoxelCaveRouteBreak::None: return TEXT("none");
		case EVoxelCaveRouteBreak::NotAStep: return TEXT("not_a_step");
		case EVoxelCaveRouteBreak::NotPassable: return TEXT("not_passable");
		case EVoxelCaveRouteBreak::Climb: return TEXT("climb");
		case EVoxelCaveRouteBreak::Gap: return TEXT("gap");
		case EVoxelCaveRouteBreak::Fall: return TEXT("fall");
		case EVoxelCaveRouteBreak::Rise: return TEXT("rise");
		case EVoxelCaveRouteBreak::EndNotStood: return TEXT("end_not_stood");
		}
		return TEXT("unknown");
	}

	/**
	 * @param Object A JSON object
	 * @param Key An array field of three numbers
	 * @param Out The vector, when the call returns true
	 * @return False when the field is not an array of three numbers
	 */
	bool ReadVector(const FJsonObject& Object, const TCHAR* Key, FVector& Out)
	{
		const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
		if (!Object.TryGetArrayField(Key, Array) || !Array || Array->Num() != 3)
		{
			return false;
		}
		double V[3];
		for (int32 K = 0; K < 3; ++K)
		{
			if (!(*Array)[K].IsValid() || !(*Array)[K]->TryGetNumber(V[K]))
			{
				return false;
			}
		}
		Out = FVector(V[0], V[1], V[2]);
		return true;
	}

	/**
	 * The rules the file records, as options: the grid, the stencil, the support, stand, gap, fall and margin, hold and,
	 * for a route file, the wet rule. Each of the keys hold=1 fills is marked given (the file's), so the file's hold does
	 * not fill them again.
	 * @param Root The file's JSON
	 * @param bWalk A walk file (its rules in cells under params), else a route file
	 * @param Options The options set
	 * @param OutWhy Why the file was refused, when the call returns false
	 * @return False when a value the check needs is missing
	 */
	bool ReadFileRules(const FJsonObject& Root, bool bWalk, FOptions& Options, FString& OutWhy)
	{
		const TSharedPtr<FJsonObject>* ParamsObject = nullptr;
		if (!Root.TryGetObjectField(TEXT("params"), ParamsObject) || !ParamsObject || !ParamsObject->IsValid())
		{
			OutWhy = TEXT("the file has no params");
			return false;
		}
		const FJsonObject& Params = **ParamsObject;
		if (!Params.TryGetNumberField(TEXT("grid"), Options.GridM) || !(Options.GridM > 0.0))
		{
			OutWhy = TEXT("the file has no grid");
			return false;
		}
		FString Stencil;
		Root.TryGetStringField(TEXT("stencil"), Stencil);
		float Radius = 0.0f, Height = 0.0f;
		if (FParse::Value(*Stencil, TEXT("r="), Radius) && FParse::Value(*Stencil, TEXT("h="), Height) && Stencil.StartsWith(TEXT("capsule")))
		{
			Options.bCube = false;
			Options.RadiusM = Radius;
			Options.HeightM = Height;
		}
		else if (Stencil.StartsWith(TEXT("cube ")))
		{
			Options.bCube = true;
			Options.Clear = FMath::Clamp(FCString::Atoi(*Stencil.RightChop(5)), 0, 4);
		}
		else
		{
			OutWhy = FString::Printf(TEXT("the file's stencil \"%s\" is not a capsule or a cube"), *Stencil);
			return false;
		}

		int32 SupportCells = 0;
		double StandM = 0.0;
		if (bWalk)
		{
			double Support = 0.0, Fall = 0.0, Gap = 0.0, Stand = 0.0;
			if (!Params.TryGetNumberField(TEXT("support_cells"), Support) || !Params.TryGetNumberField(TEXT("fall_cells"), Fall)
				|| !Params.TryGetNumberField(TEXT("gap_cells"), Gap))
			{
				OutWhy = TEXT("the walk file has no support_cells, fall_cells or gap_cells");
				return false;
			}
			SupportCells = FMath::RoundToInt32(Support);
			Options.SupportM = SupportCells * Options.GridM;
			Options.FallM = FMath::RoundToInt32(Fall) * Options.GridM;
			Options.GapM = FMath::RoundToInt32(Gap) * Options.GridM;
			if (Params.TryGetNumberField(TEXT("stand_cells"), Stand))
			{
				StandM = FMath::RoundToInt32(Stand) * Options.GridM;
			}
			double Hold = 0.0;
			Options.bHold = Params.TryGetNumberField(TEXT("hold"), Hold) && Hold > 0.5;
			Options.bMargin = Params.TryGetNumberField(TEXT("margin_m"), Options.MarginM);
		}
		else
		{
			double Dry = 1.0, Hold = 0.0, Cells = 0.0;
			if (!Root.TryGetNumberField(TEXT("support_m"), Options.SupportM) || !Root.TryGetNumberField(TEXT("fall_m"), Options.FallM)
				|| !Root.TryGetNumberField(TEXT("gap_m"), Options.GapM) || !Params.TryGetNumberField(TEXT("dry"), Dry))
			{
				OutWhy = TEXT("the route file has no support_m, fall_m, gap_m or params.dry");
				return false;
			}
			Root.TryGetNumberField(TEXT("support_cells"), Cells);
			SupportCells = FMath::RoundToInt32(Cells);
			const FString DryText = FString::FromInt(FMath::RoundToInt32(Dry));
			if (!VoxelCaveRouteConsole::ParseWetRule(DryText, Options.WetRule))
			{
				OutWhy = FString::Printf(TEXT("the route file's dry %s is not 0, 1 or 2"), *DryText);
				return false;
			}
			Root.TryGetNumberField(TEXT("stand_m"), StandM);
			Options.bHold = Root.TryGetNumberField(TEXT("hold"), Hold) && Hold > 0.5;
			Options.bMargin = Root.TryGetNumberField(TEXT("margin_m"), Options.MarginM);
		}
		// The file writes the stand that applies: the support's own is the stand unset, as before the stand
		Options.StandM = VoxelCaveRouteConsole::CellsOf(StandM, Options.GridM) != SupportCells ? StandM : 0.0;
		Options.bSupportGiven = Options.bStandGiven = Options.bGapGiven = Options.bMarginGiven = true;
		return true;
	}

	/** The check on one world (see the console's help); logged and written to Saved/Caves/<file's name>_check_<tag>.json */
	void Check(UVoxelChunkManager& Manager, const FString& FileName, const TArray<TPair<FString, FString>>& Keys)
	{
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const FString WorldName = Config.GetName();
		auto Refuse = [&WorldName](const FString& Why)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: %s; nothing run"), Command, *WorldName, *Why);
		};
		const IVoxelWorldMode* WorldMode = Manager.GetWorldMode();
		if (!WorldMode)
		{
			Refuse(TEXT("the world has no world mode"));
			return;
		}

		// The file: a name or a relative path in Saved/Caves
		if (FileName.IsEmpty() || !FPaths::IsRelative(FileName) || FileName.Contains(TEXT("..")))
		{
			Refuse(FString::Printf(TEXT("the file %s is not a relative path in Saved/Caves"), *FileName));
			return;
		}
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Caves");
		const FString FilePath = Folder / FileName;
		FString Text;
		TSharedPtr<FJsonObject> Root;
		if (!FFileHelper::LoadFileToString(Text, *FilePath))
		{
			Refuse(FString::Printf(TEXT("the file %s could not be read"), *FilePath));
			return;
		}
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
		{
			Refuse(FString::Printf(TEXT("the file %s is not JSON"), *FilePath));
			return;
		}
		FString FileWorld;
		Root->TryGetStringField(TEXT("world"), FileWorld);
		if (FileWorld != WorldName)
		{
			Refuse(FString::Printf(TEXT("the file is the world %s's, and this world plays %s"), *FileWorld, *WorldName));
			return;
		}
		// A walk file of the overhang survey has its cliff's index; any other is a route file
		const bool bWalk = Root->HasField(TEXT("cliff"));
		if (bWalk ? (Config.WorldMode != EWorldMode::InfinitePlane && Config.WorldMode != EWorldMode::IslandBowl) : !FVoxelCaveEntrances::AppliesToWorld(Config))
		{
			Refuse(bWalk ? FString(TEXT("a walk file needs a plane or an island")) : FString(TEXT("a route file needs a plane or an island with caves on")));
			return;
		}

		// The rules: the file's, then hold= (when given) taking the keys it fills back to that hold's, then the line's keys
		FOptions Options;
		FString Why;
		if (!ReadFileRules(*Root, bWalk, Options, Why))
		{
			Refuse(Why);
			return;
		}
		Options.Tag.Reset();
		const bool bHoldGiven = Keys.ContainsByPredicate([](const TPair<FString, FString>& Key) { return Key.Key == TEXT("hold"); });
		if (bHoldGiven)
		{
			const FOptions Defaults;
			Options.SupportM = Defaults.SupportM;
			Options.StandM = Defaults.StandM;
			Options.GapM = Defaults.GapM;
			Options.MarginM = Defaults.MarginM;
			Options.bMargin = false;
			Options.bSupportGiven = Options.bStandGiven = Options.bGapGiven = Options.bMarginGiven = false;
		}
		for (const TPair<FString, FString>& Key : Keys)
		{
			if (Key.Key == TEXT("from"))
			{
				continue;
			}
			if (!VoxelCaveRouteConsole::ApplyKey(Key.Key, Key.Value, Options))
			{
				Refuse(FString::Printf(TEXT("%s=%s is not a value it takes"), *Key.Key, *Key.Value));
				return;
			}
		}
		VoxelCaveRouteConsole::ApplyHold(Options);
		// The stencil the file was searched with: stencil_cells "touched" (with stencil_step_m from the step on; without it a
		// hold file from before the step, step 0), else the centres. Checked by the file's own rules (no hold key), the
		// stencil is rebuilt as the file used it; with a hold key, the hold's own (G456)
		FString FileStencilCells;
		Root->TryGetStringField(TEXT("stencil_cells"), FileStencilCells);
		double FileStepM = 0.0;
		Root->TryGetNumberField(TEXT("stencil_step_m"), FileStepM);
		const VoxelCaveRouteConsole::FStencilChoice FileStencil = VoxelCaveRouteConsole::ChooseStencil(FileStencilCells == TEXT("touched"), FMath::Max(0.0, FileStepM));
		if (!bHoldGiven && FileStencil.bTouched)
		{
			Options.StencilStepM = FileStencil.StepM;
		}
		if (Options.Tag.IsEmpty())
		{
			Options.Tag = Options.bHold ? TEXT("hold1") : TEXT("hold0");
		}
		FRules Rules;
		if (!VoxelCaveRouteConsole::MakeRules(Options, Command, WorldName, Rules))
		{
			return;
		}
		// A file searched with another stencil than the check's (a hold file from before the touched stencil or the step,
		// checked with hold=1) is named, and checked with the check's
		auto Describe = [](const VoxelCaveRouteConsole::FStencilChoice& Choice)
		{
			return Choice.bTouched ? FString::Printf(TEXT("touched cells, step %.2f m"), Choice.StepM) : FString(TEXT("centres"));
		};
		if (!(FileStencil == Rules.Stencil))
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("%s [%s]: the file's path was searched with the stencil's %s; checked with its %s (hold=%d)"),
				Command, *WorldName, *Describe(FileStencil), *Describe(Rules.Stencil), Options.bHold ? 1 : 0);
		}
		// Written only for the touched stencil, so a check under the reference line is as before
		const FString StencilCellsJson = Rules.Stencil.JsonKeys();
		const double Grid = 100.0 * Options.GridM;

		// The path: every cell's position, each a cell's centre. The file must hold every path cell
		const TArray<TSharedPtr<FJsonValue>>* PathArray = nullptr;
		double CellsField = -1.0;
		if (!Root->TryGetArrayField(TEXT("path"), PathArray) || !PathArray || !Root->TryGetNumberField(TEXT("cells"), CellsField))
		{
			Refuse(TEXT("the file has no path or no cells count"));
			return;
		}
		if (FMath::RoundToInt32(CellsField) != PathArray->Num())
		{
			Refuse(FString::Printf(TEXT("the file holds %d path cells of its %d: it does not hold every path cell"), PathArray->Num(), FMath::RoundToInt32(CellsField)));
			return;
		}
		if (PathArray->Num() == 0)
		{
			Refuse(TEXT("the file holds no path"));
			return;
		}
		TArray<FVector> Positions;
		FBox PathBox(ForceInit);
		for (int32 Index = 0; Index < PathArray->Num(); ++Index)
		{
			const TSharedPtr<FJsonObject>* Cell = nullptr;
			double X = 0.0, Y = 0.0, Z = 0.0;
			if (!(*PathArray)[Index].IsValid() || !(*PathArray)[Index]->TryGetObject(Cell) || !Cell || !(*Cell)->TryGetNumberField(TEXT("x"), X)
				|| !(*Cell)->TryGetNumberField(TEXT("y"), Y) || !(*Cell)->TryGetNumberField(TEXT("z"), Z))
			{
				Refuse(FString::Printf(TEXT("path cell %d has no x, y and z"), Index));
				return;
			}
			Positions.Add(FVector(X, Y, Z));
			PathBox += FVector(X, Y, Z);
		}

		// The world read over the path grown by the rules' reach: the stencil, the floors under a cell, the edge columns
		const int32 ReachCells = Rules.StencilReach + Rules.GroundDepth + FMath::Max3(Rules.Params.SupportCells, Rules.StandUsedCells, Rules.EdgeReachCells) + 2;
		const FBox Box = PathBox.ExpandBy(Grid * ReachCells + 2.0 * Config.VoxelSize);
		const FVoxelNoiseParams Noise = Config.GetNoiseParams();
		// from=: the path replayed from that cell on, the break's index the whole path's
		int32 From = 0;
		for (const TPair<FString, FString>& Key : Keys)
		{
			if (Key.Key == TEXT("from"))
			{
				// Digits only, parsed to 64 bits: a sign, a fraction or a value past the path's cells is refused by name
				const FString Digits = Key.Value.StartsWith(TEXT("-")) ? Key.Value.RightChop(1) : Key.Value;
				bool bDigits = Digits.Len() > 0 && Digits.Len() <= 18;
				for (const TCHAR C : Digits)
				{
					bDigits = bDigits && FChar::IsDigit(C);
				}
				if (!bDigits)
				{
					Refuse(FString::Printf(TEXT("from=%s is not a path index"), *Key.Value));
					return;
				}
				const int64 Value = FCString::Atoi64(*Key.Value);
				if (Value < 0)
				{
					Refuse(FString::Printf(TEXT("from=%s is negative"), *Key.Value));
					return;
				}
				if (Value >= Positions.Num())
				{
					Refuse(FString::Printf(TEXT("from=%s is outside the path's %d cells"), *Key.Value, Positions.Num()));
					return;
				}
				From = static_cast<int32>(Value);
			}
		}
		VoxelCaveRouteConsole::FCheckChunks WetGenerator(Manager, Config);
		VoxelCaveRouteConsole::FReader Reader(*WorldMode);
		FVoxelConditioning Conditioning;
		FVoxelWaterLevels Water;
		TUniquePtr<VoxelOverhangConsole::FField> Field;
		FVector Origin = Config.WorldOrigin;
		if (bWalk)
		{
			// As the survey reads it: the terrain's field with no caves and no entrances, the water apart; the cells relative
			// to the start's foot, its top read again
			Manager.GatherConditioning(FBox2D(FVector2D(Box.Min), FVector2D(Box.Max)), EVoxelConditioningGather::Complete, Conditioning);
			Water = Manager.GatherWaterLevelsForChunkReader(FBox(FVector(Box.Min.X, Box.Min.Y, -1.0e6), FVector(Box.Max.X, Box.Max.Y, 1.0e6)));
			Field = MakeUnique<VoxelOverhangConsole::FField>(*WorldMode, Config, Noise, Conditioning.IsEmpty() ? nullptr : &Conditioning, Water);
			Field->Grid = Grid;
			FVector Foot;
			if (!ReadVector(*Root, TEXT("foot"), Foot))
			{
				Refuse(TEXT("the walk file has no foot"));
				return;
			}
			const float Top = Field->TopAt(Foot.X, Foot.Y);
			if (FMath::Abs(Top - Foot.Z) > FootTolerance)
			{
				Refuse(FString::Printf(TEXT("the walk file's foot (%.1f, %.1f, %.1f) is not on the world's relief top there (%.2f)"), Foot.X, Foot.Y, Foot.Z, Top));
				return;
			}
			// The survey's frame: the start cell's centre half a cell over the foot's top
			Origin = FVector(Foot.X, Foot.Y, Top + 0.5 * Grid);
			Field->Origin = Origin;
		}
		else
		{
			VoxelCaveRouteConsole::GatherReader(Manager, *WorldMode, Box, Grid, Options.WetRule, WetGenerator, Reader);
		}

		// The positions back to cells by the frame the writing command made them in
		TArray<FIntVector> Path;
		for (int32 Index = 0; Index < Positions.Num(); ++Index)
		{
			const FVector G = (Positions[Index] - Origin) / Grid;
			const FIntVector Cell(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
			if ((FVector(Cell) - G).GetAbsMax() > CellTolerance)
			{
				Refuse(FString::Printf(TEXT("path cell %d at (%.1f, %.1f, %.1f) is not a cell's centre on the lattice of %.2f m from (%.1f, %.1f, %.1f)"),
					Index, Positions[Index].X, Positions[Index].Y, Positions[Index].Z, Options.GridM, Origin.X, Origin.Y, Origin.Z));
				return;
			}
			Path.Add(Cell);
		}

		// The check, each cell asked once: the route reader's open rule (every closed cell a floor, as the route's search),
		// or the walk's (open and not wet; a wet cell no floor, as FindWalkUnder)
		FVoxelCaveRouteCheck Result;
		TMap<FIntVector, uint8> WalkCache;
		auto WalkBits = [&Field, &WalkCache](const FIntVector& Cell)
		{
			if (const uint8* Known = WalkCache.Find(Cell))
			{
				return *Known;
			}
			const uint8 Bits = Field->IsOpen(Cell) ? (Field->IsWet(Cell) ? 3 : 1) : 0;
			return WalkCache.Add(Cell, Bits);
		};
		// Open, and not a floor (open, or a wet cell of a walk), as the check reads them
		auto IsOpenCell = [bWalk, &WalkBits, &Reader](const FIntVector& Cell) { return bWalk ? WalkBits(Cell) == 1 : Reader.IsOpen(Cell); };
		auto IsNotFloor = [bWalk, &WalkBits, &Reader](const FIntVector& Cell) { return bWalk ? WalkBits(Cell) != 0 : Reader.IsOpen(Cell); };
		// The check of a part of the path: as the search would label a start at its first cell
		auto CheckCells = [bWalk, &WalkBits, &IsOpenCell](const FVoxelCaveRouteParams& Params, TConstArrayView<FIntVector> Cells)
		{
			if (bWalk)
			{
				return FVoxelCaveRoute::CheckPath(Params, Cells, IsOpenCell, [&WalkBits](const FIntVector& Cell) { return WalkBits(Cell) == 3; });
			}
			return FVoxelCaveRoute::CheckPath(Params, Cells, IsOpenCell);
		};
		Result = CheckCells(Rules.Params, TConstArrayView<FIntVector>(Path.GetData() + From, Path.Num() - From));
		if (Result.Index != INDEX_NONE)
		{
			Result.Index += From;
		}
		const bool bBreak = Result.Index != INDEX_NONE;

		// Why the break's cell is refused: for not_passable the stencil's closed cells; else whether a floor lies within the
		// stand under its centre, whether it is stood on alone with and without the edge rule (CheckPath on the one cell),
		// its wet state, and how far under the stencil the first floor lies
		FString DetailLine, DetailJson;
		if (bBreak)
		{
			const FIntVector Cell = Path[Result.Index];
			if (Result.Why == EVoxelCaveRouteBreak::NotPassable)
			{
				TArray<FIntVector> Offsets = Rules.Params.ClearanceCells;
				if (Offsets.Num() == 0)
				{
					const int32 K = FMath::Max(0, Rules.Params.Clearance);
					for (int32 DZ = -K; DZ <= K; ++DZ)
					{
						for (int32 DY = -K; DY <= K; ++DY)
						{
							for (int32 DX = -K; DX <= K; ++DX)
							{
								Offsets.Add(FIntVector(DX, DY, DZ));
							}
						}
					}
				}
				int32 Closed = 0;
				FString ListLine, ListJson;
				for (const FIntVector& Offset : Offsets)
				{
					if (!IsOpenCell(Cell + Offset))
					{
						if (Closed < MaxClosedListed)
						{
							ListLine += FString::Printf(TEXT(" (%d,%d,%d)"), Offset.X, Offset.Y, Offset.Z);
							ListJson += FString::Printf(TEXT("%s[%d, %d, %d]"), ListJson.IsEmpty() ? TEXT("") : TEXT(", "), Offset.X, Offset.Y, Offset.Z);
						}
						++Closed;
					}
				}
				DetailLine = FString::Printf(TEXT(" closed_count=%d closed=%s"), Closed, ListLine.IsEmpty() ? TEXT(" none") : *ListLine);
				DetailJson = FString::Printf(TEXT(", \"closed_count\": %d, \"closed\": [%s]"), Closed, *ListJson);
			}
			else
			{
				const bool bCentreFloor = FVoxelCaveRoute::IsGrounded(Cell, Rules.GroundDepth, Rules.StandUsedCells, IsNotFloor);
				const bool bSupportFloor = FVoxelCaveRoute::IsGrounded(Cell, Rules.GroundDepth, Rules.Params.SupportCells, IsNotFloor);
				const TConstArrayView<FIntVector> One(&Cell, 1);
				const bool bStood = CheckCells(Rules.Params, One).Index == INDEX_NONE;
				FVoxelCaveRouteParams NoEdge = Rules.Params;
				NoEdge.EdgeColumns.Reset();
				NoEdge.EdgeDepthCells = 0;
				const bool bStoodNoEdge = CheckCells(NoEdge, One).Index == INDEX_NONE;
				const bool bEdgeHeld = Rules.Params.EdgeColumns.Num() == 0 || bStood || !bStoodNoEdge;
				const TCHAR* WetText = TEXT("dry");
				if (bWalk)
				{
					WetText = WalkBits(Cell) == 3 ? TEXT("wet") : TEXT("dry");
				}
				else
				{
					const VoxelCaveRouteConsole::EWet Wet = Reader.WetOf(Reader.PositionOf(Cell));
					WetText = Wet == VoxelCaveRouteConsole::EWet::Wet ? TEXT("wet") : Wet == VoxelCaveRouteConsole::EWet::Unresolved ? TEXT("unresolved") : TEXT("dry");
				}
				int32 FloorUnder = INDEX_NONE;
				for (int32 Below = 1; Below <= FloorLookCells && FloorUnder == INDEX_NONE; ++Below)
				{
					FloorUnder = IsNotFloor(Cell - FIntVector(0, 0, Rules.GroundDepth + Below)) ? INDEX_NONE : Below;
				}
				const FString FloorText = FloorUnder != INDEX_NONE ? FString::FromInt(FloorUnder) : FString(TEXT("none"));
				DetailLine = FString::Printf(TEXT(" centre_floor=%d support_floor=%d cell_stood=%d cell_stood_no_edge=%d edge_held=%d wet=%s floor_under_cells=%s"),
					bCentreFloor ? 1 : 0, bSupportFloor ? 1 : 0, bStood ? 1 : 0, bStoodNoEdge ? 1 : 0, bEdgeHeld ? 1 : 0, WetText, *FloorText);
				DetailJson = FString::Printf(TEXT(", \"centre_floor\": %d, \"support_floor\": %d, \"cell_stood\": %d, \"cell_stood_no_edge\": %d, \"edge_held\": %d, \"wet\": \"%s\", \"floor_under_cells\": %s"),
					bCentreFloor ? 1 : 0, bSupportFloor ? 1 : 0, bStood ? 1 : 0, bStoodNoEdge ? 1 : 0, bEdgeHeld ? 1 : 0, WetText, FloorUnder != INDEX_NONE ? *FloorText : TEXT("null"));
			}
		}
		// The cell the line names: the break's, else the path's last
		const int32 AtIndex = bBreak ? Result.Index : Path.Num() - 1;
		const FVector At = bWalk ? Field->PositionOf(Path[AtIndex]) : Reader.PositionOf(Path[AtIndex]);
		const double DepthM = bWalk ? (Field->TopOf(Path[AtIndex]) - At.Z) / 100.0 : Reader.DepthOf(Path[AtIndex]);
		const FString BreakText = bBreak ? FString::FromInt(Result.Index) : FString(TEXT("none"));
		const double StandUsedM = Rules.Params.StandCells > 0 ? Options.StandM : Options.SupportM;
		const FString MarginText = Rules.Params.EdgeColumns.Num() > 0 ? FString::Printf(TEXT("%.2f"), Options.MarginM) : FString(TEXT("null"));

		const FString OutPath = Folder / FString::Printf(TEXT("%s_check_%s.json"), *FPaths::GetBaseFilename(FileName), *Options.Tag);
		const FString Json = FString::Printf(
			TEXT("{\n \"file\": \"%s\", \"kind\": \"%s\", \"world\": \"%s\", \"tag\": \"%s\", \"hold\": %d,\n")
			TEXT(" \"params\": {\"grid\": %.3f, \"stencil\": \"%s\",%s \"support_m\": %.2f, \"support_cells\": %d, \"stand_m\": %.2f, \"stand_cells\": %d, \"gap_m\": %.2f, \"gap_cells\": %d, ")
			TEXT("\"fall_m\": %.2f, \"fall_cells\": %d, \"margin_m\": %s, \"edge_columns\": %d, \"edge_depth_cells\": %d, \"dry\": %s},\n")
			TEXT(" \"break\": %s, \"why\": \"%s\", \"at\": %s, \"at_index\": %d, \"depth_m\": %.2f, \"stood\": %d, \"exposed\": %d, \"cells\": %d, \"from\": %d%s\n}\n"),
			*FPaths::GetCleanFilename(FileName), bWalk ? TEXT("walk") : TEXT("route"), *WorldName, *Options.Tag, Options.bHold ? 1 : 0,
			Options.GridM, *Rules.StencilText, *StencilCellsJson, Options.SupportM, Rules.Params.SupportCells, StandUsedM, Rules.StandUsedCells, Options.GapM, Rules.Params.MaxGapCells,
			Options.FallM, Rules.Params.MaxFallCells, *MarginText, Rules.Params.EdgeColumns.Num(), Rules.Params.EdgeDepthCells,
			bWalk ? TEXT("null") : *FString::FromInt(static_cast<int32>(Options.WetRule)),
			bBreak ? *BreakText : TEXT("null"), BreakName(Result.Why), *VoxelCaveRouteConsole::JsonVector(At), AtIndex, DepthM, Result.Stood, Result.Exposed, Path.Num(), From, *DetailJson);
		if (!FFileHelper::SaveStringToFile(Json, *OutPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s [%s]: could not write %s"), Command, *WorldName, *OutPath);
		}
		UE_LOG(LogVoxelStreaming, Log, TEXT("[RouteCheck] file=%s hold=%d break=%s why=%s at=(%.1f, %.1f, %.1f) depth_m=%.2f stood=%d exposed=%d cells=%d%s from=%d%s"),
			*FPaths::GetCleanFilename(FileName), Options.bHold ? 1 : 0, *BreakText, BreakName(Result.Why), At.X, At.Y, At.Z, DepthM, Result.Stood, Result.Exposed, Path.Num(),
			*Rules.Stencil.LineText(), From, *DetailLine);
	}
}

// Console: voxel.World.Caves.RouteCheck <file> [hold=0|1] [stand=<m>] [margin=<m>] [support=<m>] [gap=<m>] [fall=<m>] [tag=<name>] [from=<index>]
static FAutoConsoleCommandWithWorldAndArgs GVoxelCaveRouteCheckCmd(
	TEXT("voxel.World.Caves.RouteCheck"),
	TEXT("A stored path replayed under a rule set (D254): voxel.World.Caves.RouteCheck <file> [hold=0|1] [stand=<m>] [margin=<m>] [support=<m>] [gap=<m>] [fall=<m>] [tag=<name>] [from=<index>]. ")
	TEXT("The file is a name or a relative path in Saved/Caves: a walk file of voxel.World.Relief.Overhangs (it has a cliff key) or else a route file of ")
	TEXT("voxel.World.Caves.Route, of the world playing (its configuration's name). The rules: the file's grid, stencil (the capsule's radius and height, ")
	TEXT("or the cube), support, stand, gap, fall, margin and hold, and a route file's dry; the stencil's cells follow the hold checked under: with hold on every cell the ")
	TEXT("capsule touches except the cells the touch adds at or under the step height, a lip the pawn steps over (FVoxelCaveRoute::CapsuleCellsTouched, ")
	TEXT("G456), else the cells whose centres it holds. Given no hold key, a hold file's stencil is rebuilt as it was searched (stencil_cells \"touched\" ")
	TEXT("with stencil_step_m, or without it a file from before the step: step 0); given hold=1, the hold rule set's step of 0.5 m whatever the file ")
	TEXT("was searched with (a difference is logged); hold= given takes support, stand, gap and margin to that hold's ")
	TEXT("(hold=1 the hold rule set's 1.25, 0.5, 0.5 and 0.34; hold=0 the route's defaults 1.5, the support, 1.5 and no edge rule), and each key given ")
	TEXT("takes its own value, as voxel.World.Caves.Route takes them (stand over support refused, no edge rule at fall=0). The world is read as the ")
	TEXT("command that wrote the file read it: a route file by the route's open rule with the file's dry (every closed cell a floor; on a block world that rule ")
	TEXT("reads the smooth density there, not the blocks), a walk file by ")
	TEXT("the terrain's field with no caves and no entrances, a cell under a water surface neither open nor a floor. Each path cell's position (x, y, z) ")
	TEXT("is turned back into its cell: a route file's on the lattice of its grid from the world's origin, a walk file's from its foot's top read again ")
	TEXT("(half a cell over it); a position off a cell's centre, a file whose path does not hold its cells count, a foot off the relief's top or ")
	TEXT("another world's file is refused by name (a Warning ending \"nothing run\"). FVoxelCaveRoute::CheckPath replays the path (from=<index>, default 0: from that ")
	TEXT("path cell on, labelled as the search labels a start there; the break's index is the whole path's; a from that is negative, not a whole number or ")
	TEXT("outside the path is refused by name), the first cell the ")
	TEXT("rules refuse named: logs [RouteCheck] file=<name> hold=<0|1> break=<index|none> why=<none|not_a_step|not_passable|climb|gap|fall|rise|end_not_stood> ")
	TEXT("at=(x, y, z) depth_m=<m> stood=<cells> exposed=<cells> cells=<n> [stencil_cells=touched [stencil_step_m=<m>]] from=<index> [detail] (with from=, stood and exposed count over ")
	TEXT("the checked part only) (the detail, for a break: not_passable gives ")
	TEXT("closed_count=<n> closed= (dx,dy,dz)... (the stencil's closed cells, at most 16 listed); any other gives centre_floor=0|1 (a floor within the stand under the ")
	TEXT("cell's centre column) support_floor=0|1 (within the support) cell_stood=0|1 and cell_stood_no_edge=0|1 (the cell alone stood on, with and without the edge rule) ")
	TEXT("edge_held=0|1 (the edge rule does not refuse it) wet=dry|wet|unresolved floor_under_cells=<n|none> (the first floor under the stencil, within 80 cells); ")
	TEXT("at: the break's cell, else the path's last; depth_m under its column's ground) ")
	TEXT("and writes Saved/Caves/<file's name>_check_<tag>.json with the same values and the rules used; tag defaults to hold0 or hold1."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		using namespace VoxelCaveRouteCheckConsole;
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s: no PIE/Game world found (start PIE first)"), Command);
			return;
		}
		FString FileName;
		TArray<TPair<FString, FString>> Keys;
		for (const FString& Arg : Args)
		{
			FString Key, Value;
			if (Arg.Split(TEXT("="), &Key, &Value))
			{
				Key = Key.ToLower();
				bool bKnown = false;
				for (const TCHAR* Known : LineKeys)
				{
					bKnown |= Key == Known;
				}
				if (!bKnown)
				{
					UE_LOG(LogVoxelStreaming, Warning, TEXT("%s: the key %s=%s is not known (hold=0|1, stand, margin, support, gap, fall, tag, from); nothing run"), Command, *Key, *Value);
					return;
				}
				Keys.Add(TPair<FString, FString>(Key, Value));
			}
			else if (FileName.IsEmpty())
			{
				FileName = Arg;
			}
			else
			{
				UE_LOG(LogVoxelStreaming, Warning, TEXT("%s: %s is not read (one file); nothing run"), Command, *Arg);
				return;
			}
		}
		if (FileName.IsEmpty())
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("%s: give the file (a name in Saved/Caves); nothing run"), Command);
			return;
		}
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				Check(*CM, FileName, Keys);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
