// Copyright Daniel Raquel. All Rights Reserved.

// voxel.World.Valleys.Survey: the valley network over a window of every play world that has valleys
// (Documentation/VALLEYS_PLAN.md, section 6.1; the spike's measures, kept as a diagnostic).

#include "VoxelChunkManager.h"
#include "VoxelStreaming.h"
#include "Diagnostics/VoxelConsoleHelpers.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShape.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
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

namespace VoxelValleyConsole
{
	/** @return Whether two doubles hold the same bits */
	bool SameBits(double A, double B)
	{
		return FMemory::Memcmp(&A, &B, sizeof(double)) == 0;
	}

	/** @return Whether two vectors hold the same bits */
	bool SameBits(const FVector& A, const FVector& B)
	{
		return SameBits(A.X, B.X) && SameBits(A.Y, B.Y) && SameBits(A.Z, B.Z);
	}

	/** @return Whether two segments are the same, bit for bit */
	bool SameSegment(const FVoxelValleySegment& P, const FVoxelValleySegment& Q)
	{
		return SameBits(P.A, Q.A) && SameBits(P.B, Q.B) && SameBits(P.FloorA, Q.FloorA) && SameBits(P.FloorB, Q.FloorB)
			&& P.FloorHalfWidth == Q.FloorHalfWidth && P.ValleyHalfWidth == Q.ValleyHalfWidth && P.RiverHalfWidth == Q.RiverHalfWidth
			&& P.TaperA == Q.TaperA && P.TaperB == Q.TaperB && P.LinkA == Q.LinkA && P.LinkB == Q.LinkB && P.Link == Q.Link
			&& P.RavinePreviousX == Q.RavinePreviousX && P.RavinePreviousY == Q.RavinePreviousY;
	}

	/** A kept ravine as the survey reads it: the ravine and its pieces, copied out of its tile */
	struct FSurveyRavine
	{
		FVoxelRavine Ravine;
		TArray<FVoxelValleySegment> Pieces;
	};

	/** @return Whether two kept ravines are the same, bit for bit, but for where their pieces lie in their tiles */
	bool SameRavine(const FSurveyRavine& A, const FSurveyRavine& B)
	{
		const FVoxelRavine& P = A.Ravine;
		const FVoxelRavine& Q = B.Ravine;
		bool bSame = P.Seed == Q.Seed && P.Depth == Q.Depth && P.FloorHalfWidth == Q.FloorHalfWidth && P.OuterHalfWidth == Q.OuterHalfWidth
			&& SameBits(P.Length, Q.Length) && SameBits(P.GreatestCut, Q.GreatestCut) && P.End == Q.End && P.NumSegments == Q.NumSegments
			&& SameBits(P.Bounds.Min, Q.Bounds.Min) && SameBits(P.Bounds.Max, Q.Bounds.Max) && A.Pieces.Num() == B.Pieces.Num();
		for (int32 K = 0; bSame && K < A.Pieces.Num(); ++K)
		{
			bSame = SameSegment(A.Pieces[K], B.Pieces[K]);
		}
		return bSame;
	}

	/** Adds a ravine tile's kept ravines to a map, by seed, each with its pieces */
	void AddRavines(const FVoxelRavineTile& Tile, TMap<FIntPoint, FSurveyRavine>& Out)
	{
		for (const FVoxelRavine& Ravine : Tile.Ravines)
		{
			FSurveyRavine& Kept = Out.Add(Ravine.Seed);
			Kept.Ravine = Ravine;
			for (int32 K = 0; K < Ravine.NumSegments; ++K)
			{
				Kept.Pieces.Add(Tile.Segments[Ravine.FirstSegment + K]);
			}
		}
	}

	/** @return A sorted list's value at a fraction of the way from its first to its last, linear between two values; 0 when empty */
	double Quantile(const TArray<double>& Sorted, double Fraction)
	{
		if (Sorted.Num() == 0)
		{
			return 0.0;
		}
		const double Position = Fraction * (Sorted.Num() - 1);
		const int32 Low = FMath::FloorToInt32(Position);
		const int32 High = FMath::Min(Low + 1, Sorted.Num() - 1);
		return FMath::Lerp(Sorted[Low], Sorted[High], Position - Low);
	}

	/** @return An end's kind as the survey writes it */
	const TCHAR* EndName(EVoxelRavineEnd End)
	{
		return End == EVoxelRavineEnd::Valley ? TEXT("valley") : End == EVoxelRavineEnd::Shore ? TEXT("shore") : TEXT("daylight");
	}

	/**
	 * The ravines over the window's tiles (D237), for a world whose valleys have ravines on: the counts the tiles keep,
	 * the kept ravines by end, length and cut, the rule's checks (a floor that rises, an end whose ground stands over its
	 * floor, a ravine another tile size builds otherwise, water a ravine adds), a ravine tile's cost and the most ravine
	 * rows an LOD 0 chunk's list holds along the ravines' lines.
	 * @param Config The world's configuration (its chunks' size and origin, the steep face's density)
	 * @param Network The world's network, its valley tiles over the window built and no ravine tile built yet
	 * @param TileCoords The window's tiles
	 * @param InWindow Whether a network point lies in the window
	 * @param WindowLand The land nodes that lie in the window
	 * @param bLines Whether the JSON lists each kept ravine
	 * @param OutJson The "ravines" object, its key included; empty when the window has no tile
	 * @param OutLine The log line; empty when the window has no tile
	 */
	void SurveyRavines(const UVoxelWorldConfiguration& Config, const FVoxelValleyNetwork& Network, const TArray<FIntPoint>& TileCoords,
		TFunctionRef<bool(const FVector&)> InWindow, int32 WindowLand, bool bLines, FString& OutJson, FString& OutLine)
	{
		OutJson.Reset();
		OutLine.Reset();
		if (TileCoords.Num() == 0)
		{
			// No tile in the window: no ravine line and no object, as a world without ravines
			return;
		}
		const FVoxelValleySettings& Settings = Network.GetSettings();
		const FVoxelValleyGround& Ground = Network.GetGround();
		const double L = Network.GetLattice().GetCellSize();

		// One ravine tile from nothing on this thread: the median over the 3 x 3 tiles about the window's middle tile, each
		// timed alone with its valley tiles and their neighbours built first, so the time is the ravines' own (their paths,
		// their ground samples, their floors)
		const FIntPoint Middle = (TileCoords[0] + TileCoords.Last()) / 2;
		for (int32 DY = -2; DY <= 2; ++DY)
		{
			for (int32 DX = -2; DX <= 2; ++DX)
			{
				Network.GetTile(Middle + FIntPoint(DX, DY));
			}
		}
		TArray<double> TileTimes;
		int32 TimedSeeds = 0;
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				const double T0 = FPlatformTime::Seconds();
				TimedSeeds += Network.GetRavineTile(Middle + FIntPoint(DX, DY))->Seeds;
				TileTimes.Add((FPlatformTime::Seconds() - T0) * 1.0e3);
			}
		}
		TileTimes.Sort();
		const double RavineTileMs = TileTimes[TileTimes.Num() / 2];

		// Every ravine tile of the window, on the workers (the network keeps them)
		ParallelFor(TileCoords.Num(), [&](int32 Index) { Network.GetRavineTile(TileCoords[Index]); });

		// The tiles' counts, their land (a node a cell, so the tiles' land is their land nodes' cells), their kept ravines
		int32 Seeds = 0, DroppedSink = 0, DroppedShort = 0, DroppedShallow = 0, TileLand = 0;
		TMap<FIntPoint, FSurveyRavine> Kept;
		for (const FIntPoint& Coord : TileCoords)
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(Coord);
			Seeds += Tile->Seeds;
			DroppedSink += Tile->DroppedSink;
			DroppedShort += Tile->DroppedShort;
			DroppedShallow += Tile->DroppedShallow;
			AddRavines(*Tile, Kept);
			for (const FVoxelValleyNode& Node : Network.GetTile(Coord)->Nodes)
			{
				TileLand += Node.bSea ? 0 : 1;
			}
		}
		Kept.KeySort([](const FIntPoint& A, const FIntPoint& B) { return A.Y != B.Y ? A.Y < B.Y : A.X < B.X; });
		TArray<const FSurveyRavine*> List;
		for (const TPair<FIntPoint, FSurveyRavine>& Pair : Kept)
		{
			List.Add(&Pair.Value);
		}

		// Per km2 of land: the tiles' kept over their land, and the ravines seeded in the window over the window's land
		// nodes' cells. A km2 is 1e10 uu2.
		const double CellKm2 = L * L / 1.0e10;
		const double LandKm2 = TileLand * CellKm2;
		const double WindowLandKm2 = WindowLand * CellKm2;
		int32 KeptInWindow = 0;
		int32 Ends[3] = { 0, 0, 0 };
		int32 Cut20 = 0, NinetyPct = 0, FloorRises = 0, EndsAboveFloor = 0;
		TArray<double> Lengths, Cuts;
		for (const FSurveyRavine* Each : List)
		{
			const FVoxelRavine& Ravine = Each->Ravine;
			KeptInWindow += InWindow(Network.GetNode(Ravine.Seed).Position) ? 1 : 0;
			++Ends[static_cast<int32>(Ravine.End)];
			Lengths.Add(Ravine.Length / 100.0);
			Cuts.Add(Ravine.GreatestCut / 100.0);
			Cut20 += Ravine.GreatestCut >= 2000.0 ? 1 : 0;
			NinetyPct += Ravine.GreatestCut >= 0.9 * Ravine.Depth ? 1 : 0;
			// The floor never rises: along each piece, and from one piece's end to the next one's start
			for (int32 K = 0; K < Each->Pieces.Num(); ++K)
			{
				const FVoxelValleySegment& Piece = Each->Pieces[K];
				FloorRises += Piece.FloorB > Piece.FloorA + 0.01 ? 1 : 0;
				FloorRises += K > 0 && Piece.FloorA > Each->Pieces[K - 1].FloorB + 0.01 ? 1 : 0;
			}
			// The end's valley-carved ground at or under its floor (1 uu for the point query's frame against the build's)
			if (Each->Pieces.Num() > 0)
			{
				const FVoxelValleySegment& Last = Each->Pieces.Last();
				const double EndGround = Network.ApplyValleysToHeight(Last.B.X, Last.B.Y, Ground.Height(Last.B.X, Last.B.Y));
				EndsAboveFloor += EndGround > Last.FloorB + 1.0 ? 1 : 0;
			}
		}
		Lengths.Sort();
		Cuts.Sort();

		// The same ravines from another tile size (4 cells, or 8 where the world's tiles are 4), keyed by seed, piece for
		// piece and bit for bit: those of the window's tiles, both ways
		FVoxelValleySettings OtherSettings = Settings;
		OtherSettings.TileCells = Settings.TileCells == 4 ? 8 : 4;
		const TSharedRef<FVoxelValleyNetwork> Other = MakeShared<FVoxelValleyNetwork>(OtherSettings, Ground);
		TSet<FIntPoint> WindowTiles;
		WindowTiles.Append(TileCoords);
		TSet<FIntPoint> OtherTileSet;
		for (const FIntPoint& Coord : TileCoords)
		{
			FIntPoint First, Size;
			if (Network.GetLattice().GetTileCells(Coord, First, Size))
			{
				const FIntPoint Low = Other->TileOf(First), High = Other->TileOf(First + Size - FIntPoint(1, 1));
				for (int32 TY = Low.Y; TY <= High.Y; ++TY)
				{
					for (int32 TX = Low.X; TX <= High.X; ++TX)
					{
						OtherTileSet.Add(FIntPoint(TX, TY));
					}
				}
			}
		}
		const TArray<FIntPoint> OtherTiles = OtherTileSet.Array();
		ParallelFor(OtherTiles.Num(), [&](int32 Index) { Other->GetRavineTile(OtherTiles[Index]); });
		TMap<FIntPoint, FSurveyRavine> OtherKept;
		for (const FIntPoint& Coord : OtherTiles)
		{
			AddRavines(*Other->GetRavineTile(Coord), OtherKept);
		}
		int32 TileMismatches = 0;
		for (const TPair<FIntPoint, FSurveyRavine>& Pair : Kept)
		{
			const FSurveyRavine* Found = OtherKept.Find(Pair.Key);
			TileMismatches += Found && SameRavine(Pair.Value, *Found) ? 0 : 1;
		}
		for (const TPair<FIntPoint, FSurveyRavine>& Pair : OtherKept)
		{
			// Seeded in a cell of the window's tiles, and missing from them
			TileMismatches += WindowTiles.Contains(Network.TileOf(Pair.Key)) && !Kept.Contains(Pair.Key) ? 1 : 0;
		}

		// Water a ravine adds where there was none: the no-pit measure's two fills on a grid 600 uu apart, over 25 uu
		TArray<double> Floods;
		Floods.SetNumZeroed(List.Num());
		ParallelFor(List.Num(), [&](int32 Index) { Floods[Index] = Network.MeasureRavineNewFlood(List[Index]->Ravine, 600.0); });
		int32 NewFloods = 0;
		double NewFloodMax = 0.0;
		FString FloodList;
		for (int32 Index = 0; Index < List.Num(); ++Index)
		{
			if (Floods[Index] > 25.0)
			{
				++NewFloods;
				const FIntPoint& Seed = List[Index]->Ravine.Seed;
				FloodList += FString::Printf(TEXT("%s[%d, %d, %.0f]"), FloodList.IsEmpty() ? TEXT("") : TEXT(", "), Seed.X, Seed.Y, Floods[Index]);
			}
			NewFloodMax = FMath::Max(NewFloodMax, Floods[Index]);
		}

		// The most ravine rows (one a piece) an LOD 0 chunk's list holds, over the chunks along each kept ravine's line: its
		// pieces sampled every half chunk, each chunk's box as the chunk's list takes it (a voxel more each way with the
		// steep face's density or the 3D relief)
		const double ChunkWorldSize = Config.GetChunkWorldSize();
		const double Margin = FVoxelTerrainShape::UsesSlopeCorrectedDensity(Config) || FVoxelRelief3D::UsesRelief3D(Config)
			? Config.VoxelSize : 0.0;
		const FVector2D Origin(Config.WorldOrigin);
		TSet<FIntPoint> Chunks;
		for (const FSurveyRavine* Each : List)
		{
			for (const FVoxelValleySegment& Piece : Each->Pieces)
			{
				const FVector2D A(Piece.A), B(Piece.B);
				const int32 Steps = FMath::Max(1, FMath::CeilToInt32(FVector2D::Distance(A, B) / (0.5 * ChunkWorldSize)));
				for (int32 Step = 0; Step <= Steps; ++Step)
				{
					const FVector2D P = FMath::Lerp(A, B, static_cast<double>(Step) / Steps) - Origin;
					Chunks.Add(FIntPoint(FMath::FloorToInt32(P.X / ChunkWorldSize), FMath::FloorToInt32(P.Y / ChunkWorldSize)));
				}
			}
		}
		int32 RowsMax = 0;
		for (const FIntPoint& Chunk : Chunks)
		{
			const FVector2D Min = Origin + FVector2D(Chunk) * ChunkWorldSize;
			TArray<FVoxelValleySegment> Pieces;
			Network.GatherRavineSegments(FBox2D(Min, Min + FVector2D(ChunkWorldSize)).ExpandBy(Margin), Pieces);
			RowsMax = FMath::Max(RowsMax, Pieces.Num());
		}

		const int32 Count = List.Num();
		const double PerKm2 = LandKm2 > 0.0 ? Count / LandKm2 : 0.0;
		const double PerKm2InWindow = WindowLandKm2 > 0.0 ? KeptInWindow / WindowLandKm2 : 0.0;
		const double Share20 = Count > 0 ? static_cast<double>(Cut20) / Count : 0.0;
		const double Share90 = Count > 0 ? static_cast<double>(NinetyPct) / Count : 0.0;
		OutJson = FString::Printf(
			TEXT(" \"ravines\": {\n  \"density\": %.3f, \"max_links\": %d, \"wander\": %.0f, \"wander_length\": %.0f, \"seeds\": %d, \"kept\": %d, \"dropped_sink\": %d, \"dropped_short\": %d, \"dropped_shallow\": %d,\n")
			TEXT("  \"land_km2\": %.2f, \"per_km2\": %.3f, \"kept_in_window\": %d, \"window_land_km2\": %.2f, \"per_km2_in_window\": %.3f,\n")
			TEXT("  \"ends\": {\"daylight\": %d, \"valley\": %d, \"shore\": %d},\n")
			TEXT("  \"length_m\": {\"median\": %.1f, \"p90\": %.1f, \"max\": %.1f}, \"greatest_cut_m\": {\"median\": %.2f, \"p90\": %.2f, \"max\": %.2f},\n")
			TEXT("  \"share_cut_20m\": %.3f, \"share_90pct_depth\": %.3f, \"floor_rises\": %d, \"ends_above_floor\": %d, \"tile_mismatches\": %d,\n")
			TEXT("  \"new_floods\": %d, \"new_flood_max_uu\": %.1f, \"new_flood_list\": [%s], \"ravine_tile_ms\": %.2f, \"ravine_tile_ms_range\": [%.2f, %.2f], \"ravine_tile_seeds\": %d, \"rows_per_chunk_max\": %d"),
			Settings.RavineDensity, Settings.RavineMaxLinks, Settings.RavineWander, Settings.RavineWanderLength, Seeds, Count, DroppedSink, DroppedShort, DroppedShallow,
			LandKm2, PerKm2, KeptInWindow, WindowLandKm2, PerKm2InWindow,
			Ends[static_cast<int32>(EVoxelRavineEnd::Daylight)], Ends[static_cast<int32>(EVoxelRavineEnd::Valley)], Ends[static_cast<int32>(EVoxelRavineEnd::Shore)],
			Quantile(Lengths, 0.5), Quantile(Lengths, 0.9), Lengths.Num() ? Lengths.Last() : 0.0, Quantile(Cuts, 0.5), Quantile(Cuts, 0.9), Cuts.Num() ? Cuts.Last() : 0.0,
			Share20, Share90, FloorRises, EndsAboveFloor, TileMismatches,
			NewFloods, NewFloodMax, *FloodList, RavineTileMs, TileTimes[0], TileTimes.Last(), TimedSeeds, RowsMax);
		if (bLines)
		{
			// Each kept ravine: its values (uu) and its vertices, each piece's start and the last piece's end, with the floor
			// and the valley-carved ground there
			OutJson += TEXT(",\n  \"lines\": [");
			for (int32 Index = 0; Index < List.Num(); ++Index)
			{
				const FSurveyRavine& Each = *List[Index];
				const FVoxelRavine& Ravine = Each.Ravine;
				FString Vertices;
				for (int32 K = 0; K <= Each.Pieces.Num(); ++K)
				{
					const bool bEnd = K == Each.Pieces.Num();
					const FVector& P = bEnd ? Each.Pieces[K - 1].B : Each.Pieces[K].A;
					const double Floor = bEnd ? Each.Pieces[K - 1].FloorB : Each.Pieces[K].FloorA;
					const double Carved = Network.ApplyValleysToHeight(P.X, P.Y, Ground.Height(P.X, P.Y));
					Vertices += FString::Printf(TEXT("%s[%.0f, %.0f, %.1f, %.1f]"), K == 0 ? TEXT("") : TEXT(", "), P.X, P.Y, Floor, Carved);
				}
				OutJson += FString::Printf(TEXT("%s\n   {\"seed\": [%d, %d], \"end\": \"%s\", \"depth\": %.0f, \"floor_half\": %.0f, \"length\": %.0f, \"greatest_cut\": %.1f, \"vertices\": [%s]}"),
					Index == 0 ? TEXT("") : TEXT(","), Ravine.Seed.X, Ravine.Seed.Y, EndName(Ravine.End), Ravine.Depth, Ravine.FloorHalfWidth, Ravine.Length,
					Ravine.GreatestCut, *Vertices);
			}
			OutJson += TEXT("\n  ]");
		}
		OutJson += TEXT("\n }");
		OutLine = FString::Printf(
			TEXT("voxel.World.Valleys.Survey [%s] ravines: %d seeds, %d kept (%.3f per km2), dropped %d at a sink, %d short, %d shallow; ends %d daylight, %d valley, %d shore; length median %.0f m, max %.0f m; greatest cut median %.1f m, max %.1f m; floor rises %d, ends above their floor %d, tile mismatches %d, new floods %d (the deepest %.0f uu); one ravine tile %.2f ms"),
			*Config.GetName(), Seeds, Count, PerKm2, DroppedSink, DroppedShort, DroppedShallow,
			Ends[static_cast<int32>(EVoxelRavineEnd::Daylight)], Ends[static_cast<int32>(EVoxelRavineEnd::Valley)], Ends[static_cast<int32>(EVoxelRavineEnd::Shore)],
			Quantile(Lengths, 0.5), Lengths.Num() ? Lengths.Last() : 0.0, Quantile(Cuts, 0.5), Cuts.Num() ? Cuts.Last() : 0.0,
			FloorRises, EndsAboveFloor, TileMismatches, NewFloods, NewFloodMax, RavineTileMs);
	}

	/**
	 * The network over a window: its counts, the valley length, the longest valley, the cost of a tile; logged and written
	 * to Saved/Valleys/. A world whose valleys have ravines on gets a second line and a "ravines" object (SurveyRavines).
	 */
	void Survey(const UVoxelWorldConfiguration& Config, const FVector2D& Centre, double Half, const FString& Tag, bool bLines)
	{
		const TSharedPtr<FVoxelValleyNetwork> Network = FVoxelValleyNetwork::Create(Config);
		if (!Network.IsValid())
		{
			// A refusal by name, so a caller waiting for the survey's file knows at once that none comes (G458)
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Valleys.Survey [%s]: no valleys (no valley configuration, or not a plane, an island or a planet); nothing run"), *Config.GetName());
			return;
		}
		// A heightmap world's window; a planet's every tile (the window is not read: the whole planet, V5)
		const bool bWhole = Network->IsRadial();
		const FBox2D Window(Centre - FVector2D(Half), Centre + FVector2D(Half));
		const auto InWindow = [&Window, bWhole](const FVector& Point) { return bWhole || Window.IsInside(FVector2D(Point)); };
		TArray<FIntPoint> TileCoords;
		if (bWhole)
		{
			const int32 PerEdge = Network->GetLattice().GetTilesPerEdge();
			for (int32 TY = 0; TY < PerEdge; ++TY)
			{
				for (int32 TX = 0; TX < 6 * PerEdge; ++TX)
				{
					TileCoords.Add(FIntPoint(TX, TY));
				}
			}
		}
		else
		{
			const FIntPoint Low = Network->TileOf(Network->CellOf(Window.Min));
			const FIntPoint High = Network->TileOf(Network->CellOf(Window.Max));
			for (int32 TY = Low.Y; TY <= High.Y; ++TY)
			{
				for (int32 TX = Low.X; TX <= High.X; ++TX)
				{
					TileCoords.Add(FIntPoint(TX, TY));
				}
			}
		}
		// The tiles, built on the workers (the network keeps them), and the cost of one from nothing on this thread
		const double T0 = FPlatformTime::Seconds();
		ParallelFor(TileCoords.Num(), [&](int32 Index) { Network->GetTile(TileCoords[Index]); });
		const double BuildSeconds = FPlatformTime::Seconds() - T0;
		const double T1 = FPlatformTime::Seconds();
		FVoxelValleyNetwork::BuildTile(Network->GetSettings(), Network->GetGround(), TileCoords[0]);
		const double TileMs = (FPlatformTime::Seconds() - T1) * 1.0e3;

		int32 Land = 0, Sea = 0, Sinks = 0, SinksLeft = 0, BreachSteps = 0, Links = 0, Heads = 0, FloorRises = 0;
		double ValleyLength = 0.0;
		TMap<FIntPoint, double> LinkLength;
		for (const FIntPoint& Coord : TileCoords)
		{
			const TSharedRef<const FVoxelValleyTile> Tile = Network->GetTile(Coord);
			for (const FVoxelValleySegment& Segment : Tile->Segments)
			{
				LinkLength.FindOrAdd(Segment.Link) += FVector::Distance(Segment.A, Segment.B);
				FloorRises += Segment.FloorB > Segment.FloorA + 0.01 ? 1 : 0;
			}
			for (const FVoxelValleyNode& Node : Tile->Nodes)
			{
				if (!InWindow(Node.Position))
				{
					continue;
				}
				Node.bSea ? ++Sea : ++Land;
				Sinks += Node.bSink ? 1 : 0;
				SinksLeft += (Node.bSink && !Node.bHasLink) ? 1 : 0;
				BreachSteps += Node.bBreach ? 1 : 0;
				if (Node.bValley)
				{
					++Links;
					Heads += Node.bHead ? 1 : 0;
					ValleyLength += LinkLength.FindRef(Node.Cell);
				}
			}
		}
		// The longest valley: from each head in the window down its valley links (across tiles) to its end
		double Longest = 0.0;
		FVector2D LongestHead = FVector2D::ZeroVector;
		int32 ToSea = 0, ToSink = 0;
		for (const FIntPoint& Coord : TileCoords)
		{
			for (const FVoxelValleyNode& Head : Network->GetTile(Coord)->Nodes)
			{
				if (!Head.bHead || !InWindow(Head.Position))
				{
					continue;
				}
				double Length = 0.0;
				FVoxelValleyNode Node = Head;
				for (int32 Guard = 0; Node.bValley && Guard < 4096; ++Guard)
				{
					const double* Known = LinkLength.Find(Node.Cell);
					Length += Known ? *Known : FVector::Distance(Node.Position, Network->GetNode(Node.Down).Position);
					Node = Network->GetNode(Node.Down);
				}
				Node.bSea ? ++ToSea : ++ToSink;
				if (Length > Longest)
				{
					Longest = Length;
					LongestHead = FVector2D(Head.Position);
				}
			}
		}

		// The ravines (a world with them on); a world without them writes and logs what it did before they existed
		FString RavineJson, RavineLine, RavineTail;
		if (Network->HasRavines())
		{
			SurveyRavines(Config, *Network, TileCoords, InWindow, Land, bLines, RavineJson, RavineLine);
			RavineTail = RavineJson.IsEmpty() ? FString() : TEXT(",\n") + RavineJson;
		}

		const FString Json = FString::Printf(
			TEXT("{\n \"world\": \"%s\", \"tag\": \"%s\", \"version\": %d, \"settings\": \"%s\", \"hash\": \"%08X\",\n \"centre\": [%.0f, %.0f], \"half\": %.0f, \"tiles\": %d, \"build_ms\": %.1f, \"tile_ms\": %.2f,\n")
			TEXT(" \"nodes_land\": %d, \"nodes_sea\": %d, \"sinks\": %d, \"sinks_left\": %d, \"breach_steps\": %d, \"valley_links\": %d, \"heads\": %d, \"valley_km\": %.2f,\n")
			TEXT(" \"heads_to_sea\": %d, \"heads_to_sink\": %d, \"longest_km\": %.2f, \"longest_head\": [%.0f, %.0f], \"floor_rises\": %d%s\n}\n"),
			*Config.GetName(), *Tag, FVoxelValleyNetwork::Version, *Network->GetSettings().DescribeGeneration(), Network->GetSettings().GetGenerationHash(),
			Centre.X, Centre.Y, Half, TileCoords.Num(), BuildSeconds * 1.0e3, TileMs,
			Land, Sea, Sinks, SinksLeft, BreachSteps, Links, Heads, ValleyLength / 1.0e5, ToSea, ToSink, Longest / 1.0e5, LongestHead.X, LongestHead.Y, FloorRises,
			*RavineTail);
		const FString Folder = FPaths::ProjectSavedDir() / TEXT("Valleys");
		IFileManager::Get().MakeDirectory(*Folder, true);
		const FString Path = Folder / FString::Printf(TEXT("%s_%s.json"), *Config.GetName(), *Tag);
		FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		UE_LOG(LogVoxelStreaming, Log,
			TEXT("voxel.World.Valleys.Survey [%s]: (%.0f, %.0f) +- %.0f uu, %d tiles in %.0f ms (one tile %.2f ms): %d land nodes, %d sea; %d sinks (%d left), %d breach steps; %d valley links, %d heads (%d to the sea, %d to a sink), %.1f km of valley, the longest %.2f km; floor rises %d -> %s"),
			*Config.GetName(), Centre.X, Centre.Y, Half, TileCoords.Num(), BuildSeconds * 1.0e3, TileMs, Land, Sea, Sinks, SinksLeft, BreachSteps, Links, Heads, ToSea, ToSink,
			ValleyLength / 1.0e5, Longest / 1.0e5, FloorRises, *Path);
		if (!RavineLine.IsEmpty())
		{
			UE_LOG(LogVoxelStreaming, Log, TEXT("%s"), *RavineLine);
		}
	}
}

// Console: voxel.World.Valleys.Survey [x y | pawn] [half] [tag] [lines]
static FAutoConsoleCommandWithWorldAndArgs GVoxelValleySurveyCmd(
	TEXT("voxel.World.Valleys.Survey"),
	TEXT("The valley network over a window of every play world that has valleys (the valleys plan, section 6.1): voxel.World.Valleys.Survey [x y | pawn] [half=1200000] [tag] [lines]. ")
	TEXT("Builds the window's tiles and logs the nodes, the sinks and breaches, the valley links and their length, the longest valley and the cost of a tile; ")
	TEXT("a world whose valleys have ravines on gets a second line, its ravines over the window's tiles (lines: the JSON lists each kept ravine); ")
	TEXT("the numbers go to Saved/Valleys/<configuration>_<tag>.json. A world with no valleys (no valley configuration, or not a plane, an island or a planet) ")
	TEXT("logs one Warning that ends \"nothing run\" and writes no file."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda([](const TArray<FString>& Args, UWorld* World)
	{
		UWorld* TargetWorld = VoxelEditAuditHelpers::FindGameWorld(World);
		if (!TargetWorld)
		{
			UE_LOG(LogVoxelStreaming, Warning, TEXT("voxel.World.Valleys.Survey: no PIE/Game world found (start PIE first)"));
			return;
		}
		FVector2D Centre = FVector2D::ZeroVector;
		int32 Next = 0;
		if (Args.Num() >= 1 && Args[0].Equals(TEXT("pawn"), ESearchCase::IgnoreCase))
		{
			const APlayerController* PC = TargetWorld->GetFirstPlayerController();
			if (PC && PC->GetPawn())
			{
				Centre = FVector2D(PC->GetPawn()->GetActorLocation());
			}
			Next = 1;
		}
		else if (Args.Num() >= 2)
		{
			Centre = FVector2D(FCString::Atod(*Args[0]), FCString::Atod(*Args[1]));
			Next = 2;
		}
		const double Half = Args.Num() > Next ? FMath::Max(1000.0, FCString::Atod(*Args[Next])) : 1200000.0;
		const FString Tag = Args.Num() > Next + 1 ? Args[Next + 1] : TEXT("survey");
		const bool bLines = Args.Num() > Next + 2 && Args[Next + 2].Equals(TEXT("lines"), ESearchCase::IgnoreCase);
		for (UVoxelChunkManager* CM : UVoxelChunkManager::FindAll(TargetWorld))
		{
			if (CM && CM->GetConfiguration())
			{
				VoxelValleyConsole::Survey(*CM->GetConfiguration(), Centre, Half, Tag, bLines);
			}
		}
	}));

#endif // !UE_BUILD_SHIPPING
