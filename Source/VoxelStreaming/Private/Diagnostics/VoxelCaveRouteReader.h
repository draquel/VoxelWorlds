// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The open rule voxel.World.Caves.Route searches with (VoxelCaveRouteConsole.cpp), in a header of its own so the
// streaming tests can ask it cell by cell (VoxelWorlds.Streaming.CaveRoute.OpenRule, VoxelWorlds.Streaming.CaveRoute.WetRule).

#include "CoreMinimal.h"
#include "IVoxelWorldMode.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelData.h"
#include "VoxelNoiseTypes.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelWaterLevels.h"

namespace VoxelCaveRouteConsole
{
	/** What the game holds at a cell: no water, water, or not shown (the water pull's flood stopped at a cap first) */
	enum class EWet : uint8
	{
		Dry = 0,
		Wet = 1,
		Unresolved = 2,
	};

	/**
	 * What the open rule does with the game's water at a cell (the route's dry=0|1|2): Ignore reads none; Closed closes
	 * every cell not shown dry (Wet or Unresolved); Open closes the cells shown wet and opens those not shown, counting
	 * them (G435)
	 */
	enum class EWetRule : uint8
	{
		Ignore = 0,
		Closed = 1,
		Open = 2,
	};

	/**
	 * The route's dry= value read: only the exact texts 0, 1 and 2 (no fraction, sign, space or leading zero).
	 * @param Value The key's value
	 * @param OutRule The rule, set when the call returns true
	 * @return False for any other text
	 */
	inline bool ParseWetRule(const FString& Value, EWetRule& OutRule)
	{
		if (Value.Len() != 1 || Value[0] < TEXT('0') || Value[0] > TEXT('2'))
		{
			return false;
		}
		OutRule = static_cast<EWetRule>(Value[0] - TEXT('0'));
		return true;
	}

	/** The most cells the route's file lists in unresolved_cells */
	constexpr int32 MaxListedUnresolvedCells = 4000;

	/**
	 * A set of lattice cells in a fixed order, X then Y then Z ascending, cut to a cap.
	 * @param Cells The cells
	 * @param Cap The most kept
	 * @param bOutTruncated Whether cells were cut
	 * @return The first Cap cells in that order
	 */
	inline TArray<FIntVector> SortedCells(const TSet<FIntVector>& Cells, int32 Cap, bool& bOutTruncated)
	{
		TArray<FIntVector> Sorted = Cells.Array();
		Sorted.Sort([](const FIntVector& A, const FIntVector& B)
		{
			return A.X != B.X ? A.X < B.X : (A.Y != B.Y ? A.Y < B.Y : A.Z < B.Z);
		});
		bOutTruncated = Sorted.Num() > FMath::Max(Cap, 0);
		if (bOutTruncated)
		{
			Sorted.SetNum(FMath::Max(Cap, 0));
		}
		return Sorted;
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
	 * voxel under its column's generated ground, at or above the world's floor (a world with an underground depth), and
	 * the game's water there passes WetRule (Closed: WetOf is Dry; Open: WetOf is not Wet, an Unresolved cell counted in
	 * UnresolvedCells; Ignore: not read). Cells are lattice indices from the
	 * world's origin, Grid apart; each cell's answer and each column are cached. Single-threaded: the caches are unguarded,
	 * so one reader is asked from one thread at a time (the console runs it on the game thread).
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
		/** What IsOpen does with the game's water at a cell */
		EWetRule WetRule = EWetRule::Closed;
		/** The cells IsOpen asked whose water was not shown (WetOf Unresolved), each once: closed under Closed, open under Open */
		TSet<FIntVector> UnresolvedCells;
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

		/** A chunk the wet test generated: its voxels and what the water pull's rule gave each */
		struct FWetChunk
		{
			/** The voxels, ChunkSize^3 from the voxel at the chunk's lowest corner; empty when the chunk did not generate */
			TArray<FVoxelData> Voxels;
			/** Per voxel, for dry air under the water: 0 not asked, 1 dry, 2 wet by the pull, 3 not resolved (the flood's cap), 4 in a flood */
			TArray<uint8> Pulled;
		};

		/** Voxels per chunk axis: the chunks GenerateChunk makes, on the world's voxel grid from Origin */
		int32 ChunkSize = 64;
		/**
		 * Makes a chunk's voxels as the streaming generates them (its request, GenerateChunkCPU, the water fill included);
		 * false when it did not. Unset: WetOf keeps the column's rule (a cell is wet where water stands over its column)
		 */
		TFunction<bool(const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)> GenerateChunk;
		/** The most chunks one flood of the water pull's rule reads before it stops, its air then Unresolved */
		int32 WetMaxChunks = 64;
		/** The most voxels one flood holds before it stops, as WetMaxChunks */
		int32 WetMaxVoxels = 2000000;
		/** Floods a cap stopped */
		int32 WetUnresolvedFloods = 0;
		/** The voxels (grid indices from Origin) of the cells asked whose answer was Unresolved, each once */
		TSet<FIntVector> WetUnresolvedVoxels;
		/** Asks whose chunk did not generate (answered Unresolved) */
		int32 WetUngeneratedAsks = 0;
		/** The chunks the wet test generated, by chunk coordinate */
		TMap<FIntVector, TUniquePtr<FWetChunk>> WetChunks;

		/** @return The voxel (grid indices from Origin) nearest a world position */
		FIntVector VoxelOf(const FVector& Position) const
		{
			const FVector G = (Position - Origin) / VoxelSize;
			return FIntVector(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
		}

		/** @return The chunk holding a voxel */
		FIntVector ChunkOfVoxel(const FIntVector& Voxel) const
		{
			const double N = ChunkSize;
			return FIntVector(FMath::FloorToInt32(Voxel.X / N), FMath::FloorToInt32(Voxel.Y / N), FMath::FloorToInt32(Voxel.Z / N));
		}

		/** @return A voxel's index in its chunk's array */
		int32 IndexInChunk(const FIntVector& Voxel, const FIntVector& Chunk) const
		{
			const FIntVector Local = Voxel - Chunk * ChunkSize;
			return Local.X + Local.Y * ChunkSize + Local.Z * ChunkSize * ChunkSize;
		}

		/** @return A chunk of the wet test, generated on its first ask (Voxels empty when it did not generate) */
		FWetChunk& WetChunkOf(const FIntVector& Chunk)
		{
			if (TUniquePtr<FWetChunk>* Known = WetChunks.Find(Chunk))
			{
				return **Known;
			}
			TUniquePtr<FWetChunk> Made = MakeUnique<FWetChunk>();
			const int32 Volume = ChunkSize * ChunkSize * ChunkSize;
			if (GenerateChunk && GenerateChunk(Chunk, Made->Voxels) && Made->Voxels.Num() == Volume)
			{
				Made->Pulled.SetNumZeroed(Volume);
			}
			else
			{
				Made->Voxels.Reset();
			}
			return *WetChunks.Add(Chunk, MoveTemp(Made));
		}

		/** @return Whether a voxel lies at or under the water over it (the water pull's level test) */
		bool IsVoxelUnderWater(const FIntVector& Voxel) const
		{
			return Water.IsUnder(Origin + FVector(Voxel) * VoxelSize);
		}

		/**
		 * The water pull's rule over the chunks this reader generates, from one voxel of dry air under the water: a flood
		 * through dry air under the water (six neighbours, across chunks) that ends wet when it meets a water voxel across a
		 * chunk face. Every voxel it held takes the answer: 2 wet, 1 dry, 3 (Unresolved) when a cap stopped it first. Water
		 * comes only from generated chunks: a chunk GenerateChunk refuses brings none, as a chunk the streaming has not loaded.
		 * @param Start The voxel, dry air under the water, not asked before
		 */
		void FloodPull(const FIntVector& Start)
		{
			static const FIntVector Steps[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
			// The highest voxel first: water meets a cave's air where the cave breaks out under the open water, at its top,
			// so a flood that will end wet usually does so before a cap
			auto Higher = [](const FIntVector& A, const FIntVector& B) { return A.Z > B.Z; };
			TArray<FIntVector> Waiting;
			Waiting.HeapPush(Start, Higher);
			// Every voxel the flood held, for the answer
			TArray<FIntVector> Queue;
			Queue.Add(Start);
			const FIntVector StartChunk = ChunkOfVoxel(Start);
			WetChunkOf(StartChunk).Pulled[IndexInChunk(Start, StartChunk)] = 4;
			TSet<FIntVector> ChunksRead;
			ChunksRead.Add(StartChunk);
			bool bWet = false;
			bool bCapped = false;
			while (Waiting.Num() > 0 && !bWet && !bCapped)
			{
				FIntVector Here;
				Waiting.HeapPop(Here, Higher, EAllowShrinking::No);
				const FIntVector HereChunk = ChunkOfVoxel(Here);
				for (const FIntVector& Step : Steps)
				{
					const FIntVector Next = Here + Step;
					const FIntVector NextChunk = ChunkOfVoxel(Next);
					if (!ChunksRead.Contains(NextChunk))
					{
						if (ChunksRead.Num() >= WetMaxChunks)
						{
							bCapped = true;
							break;
						}
						ChunksRead.Add(NextChunk);
					}
					FWetChunk& Chunk = WetChunkOf(NextChunk);
					if (Chunk.Voxels.Num() == 0)
					{
						// Not generated: no water comes from it, as from a chunk the streaming has not loaded
						continue;
					}
					const int32 Index = IndexInChunk(Next, NextChunk);
					const FVoxelData& Voxel = Chunk.Voxels[Index];
					if (Voxel.IsSolid())
					{
						continue;
					}
					if (Voxel.HasWaterFlag())
					{
						// Water in its own chunk does not flow in (the fill keeps a cave's air dry); across a face the pull seeds from it
						if (NextChunk != HereChunk)
						{
							bWet = true;
							break;
						}
						continue;
					}
					const uint8 Known = Chunk.Pulled[Index];
					if (Known == 2)
					{
						bWet = true;
						break;
					}
					if (Known == 3)
					{
						bCapped = true;
						break;
					}
					if (Known != 0 || !IsVoxelUnderWater(Next))
					{
						continue;
					}
					Chunk.Pulled[Index] = 4;
					Queue.Add(Next);
					Waiting.HeapPush(Next, Higher);
					if (Queue.Num() >= WetMaxVoxels)
					{
						bCapped = true;
						break;
					}
				}
			}
			const uint8 Answer = bWet ? 2 : (bCapped ? 3 : 1);
			WetUnresolvedFloods += Answer == 3 ? 1 : 0;
			for (const FIntVector& Held : Queue)
			{
				const FIntVector Chunk = ChunkOfVoxel(Held);
				WetChunkOf(Chunk).Pulled[IndexInChunk(Held, Chunk)] = Answer;
			}
		}

		/**
		 * What the game holds at a cell: the voxel nearest the centre in its chunk as the streaming generates it
		 * (GenerateChunk: the fill, which keeps caves' and tunnels' air dry), and for dry air under the water the water pull's
		 * rule over the generated chunks (FloodPull).
		 *
		 * The pull (UVoxelChunkManager::PropagateWaterFromNeighbors, run when a chunk's mesh lands and again when a
		 * neighbour's water changes) reaches cave cells: the fill clears the cave flags it used as barriers, and the pull
		 * seeds any dry air under the water beside a neighbour's water voxel across a chunk face, then floods all dry air
		 * under the water in the chunk, with no cave barrier and whatever the column over it. So a cave whose air under the
		 * water meets the water across a chunk face fills, from chunk to chunk; one that meets it only inside a chunk stays
		 * dry. A cell is answered Dry without generating only where it lies above every water level (the fill and the pull
		 * flag only voxels at or under the water: FVoxelWaterLevels::IsUnder at the voxel); no cheaper test is sound, since a
		 * flood under a dry column can reach water far off. What it does not see: edits, and water past the caps (Unresolved).
		 *
		 * @param Centre The cell's centre, world position
		 * @return Dry, Wet, or Unresolved where a cap stopped the flood or the chunk did not generate. With no GenerateChunk,
		 *         the column's rule (Wet where water stands over the column's ground)
		 */
		EWet WetOf(const FVector& Centre)
		{
			if (!GenerateChunk)
			{
				return ColumnOf(CellOf(Centre)).bWet ? EWet::Wet : EWet::Dry;
			}
			const FIntVector Voxel = VoxelOf(Centre);
			if (!IsVoxelUnderWater(Voxel))
			{
				return EWet::Dry;
			}
			const FIntVector Chunk = ChunkOfVoxel(Voxel);
			FWetChunk& Data = WetChunkOf(Chunk);
			if (Data.Voxels.Num() == 0)
			{
				++WetUngeneratedAsks;
				WetUnresolvedVoxels.Add(Voxel);
				return EWet::Unresolved;
			}
			const int32 Index = IndexInChunk(Voxel, Chunk);
			const FVoxelData& At = Data.Voxels[Index];
			if (At.HasWaterFlag())
			{
				return EWet::Wet;
			}
			if (At.IsSolid())
			{
				return EWet::Dry;
			}
			if (Data.Pulled[Index] == 0)
			{
				FloodPull(Voxel);
			}
			switch (Data.Pulled[Index])
			{
			case 2: return EWet::Wet;
			case 1: return EWet::Dry;
			default:
				WetUnresolvedVoxels.Add(Voxel);
				return EWet::Unresolved;
			}
		}

		/**
		 * @param Centre The cell's centre, world position
		 * @return Whether the game is shown to hold water at a cell (WetOf is Wet; Unresolved is not)
		 */
		bool IsWetCell(const FVector& Centre)
		{
			return WetOf(Centre) == EWet::Wet;
		}

		/** @return Whether a cell is open by the rule, computed once */
		bool IsOpen(const FIntVector& Cell)
		{
			if (const bool* Known = Open.Find(Cell))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			bool bOpen = At.Z < ColumnOf(Cell).Ground - VoxelSize && At.Z >= FloorZ;
			if (bOpen)
			{
				bOpen = !FVoxelSurfaceQuery::GenerateVoxelAt(WorldMode, At, VoxelSize, Noise, ConditioningOrNull(), Caves, Water, bEnableBiomes, -1,
					nullptr, 0.0f, Entrances.Get()).IsSolid();
			}
			// Closed: a cell whose water is not shown absent (Wet or Unresolved) is closed. Open: only a cell shown wet is
			// closed, and a cell not shown is kept open and counted (G435)
			if (bOpen && WetRule != EWetRule::Ignore)
			{
				const EWet Wet = WetOf(At);
				if (Wet == EWet::Unresolved)
				{
					UnresolvedCells.Add(Cell);
				}
				bOpen = Wet == EWet::Dry || (Wet == EWet::Unresolved && WetRule == EWetRule::Open);
			}
			Open.Add(Cell, bOpen);
			return bOpen;
		}
	};
}
