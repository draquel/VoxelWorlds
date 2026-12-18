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
		 * false when it did not. Unset: IsWetCell keeps the column's rule (a cell is wet where water stands over its column)
		 */
		TFunction<bool(const FIntVector& Chunk, TArray<FVoxelData>& OutVoxels)> GenerateChunk;
		/** The most chunks one flood of the water pull's rule reads before it stops, its air left dry and counted in WetUnresolved */
		int32 WetMaxChunks = 64;
		/** The most voxels one flood holds before it stops, as WetMaxChunks */
		int32 WetMaxVoxels = 2000000;
		/** Floods the caps stopped: their air was read as dry */
		int32 WetUnresolved = 0;
		/** Wet tests whose chunk did not generate: the column's rule answered */
		int32 WetUngenerated = 0;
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
		 * chunk face. Every voxel it held takes the answer: 2 wet, 1 dry, 3 when a cap stopped it first.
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
			WetUnresolved += Answer == 3 ? 1 : 0;
			for (const FIntVector& Held : Queue)
			{
				const FIntVector Chunk = ChunkOfVoxel(Held);
				WetChunkOf(Chunk).Pulled[IndexInChunk(Held, Chunk)] = Answer;
			}
		}

		/**
		 * Whether the game holds water at a cell: false without generating when its column is under no water level (the
		 * column's rule, ColumnOf().bWet); else the water flag of the voxel nearest the centre in its chunk as the streaming
		 * generates it (GenerateChunk: the fill, which keeps caves' and tunnels' air dry), and for dry air under the water
		 * the water pull's rule over the generated chunks (FloodPull).
		 *
		 * The pull (UVoxelChunkManager::PropagateWaterFromNeighbors, run when a chunk's mesh lands and again when a
		 * neighbour's water changes) reaches cave cells: the fill clears the cave flags it used as barriers, and the pull
		 * seeds any dry air under the water beside a neighbour's water voxel across a chunk face, then floods all dry air
		 * under the water in the chunk, with no cave barrier. So a cave whose air under the water meets the water across a
		 * chunk face fills, from chunk to chunk; one that meets it only inside a chunk stays dry. FloodPull runs that rule
		 * over the chunks this reader generates. What it does not see: a chunk not generated (beyond the caps, counted in
		 * WetUnresolved), a cell under a column with no water over its ground (never asked, false), and edits.
		 *
		 * @param Centre The cell's centre, world position
		 * @return True where the game holds water there
		 */
		bool IsWetCell(const FVector& Centre)
		{
			if (!ColumnOf(CellOf(Centre)).bWet)
			{
				return false;
			}
			if (!GenerateChunk)
			{
				return true;
			}
			const FIntVector Voxel = VoxelOf(Centre);
			const FIntVector Chunk = ChunkOfVoxel(Voxel);
			FWetChunk& Data = WetChunkOf(Chunk);
			if (Data.Voxels.Num() == 0)
			{
				++WetUngenerated;
				return true;
			}
			const int32 Index = IndexInChunk(Voxel, Chunk);
			const FVoxelData& At = Data.Voxels[Index];
			if (At.HasWaterFlag())
			{
				return true;
			}
			if (At.IsSolid() || !IsVoxelUnderWater(Voxel))
			{
				return false;
			}
			if (Data.Pulled[Index] == 0)
			{
				FloodPull(Voxel);
			}
			return Data.Pulled[Index] == 2;
		}

		/** @return Whether a cell is open by the rule, computed once */
		bool IsOpen(const FIntVector& Cell)
		{
			if (const bool* Known = Open.Find(Cell))
			{
				return *Known;
			}
			const FVector At = PositionOf(Cell);
			const FColumn Column = ColumnOf(Cell);
			bool bOpen = At.Z < Column.Ground - VoxelSize && At.Z >= FloorZ;
			if (bOpen)
			{
				bOpen = !FVoxelSurfaceQuery::GenerateVoxelAt(WorldMode, At, VoxelSize, Noise, ConditioningOrNull(), Caves, Water, bEnableBiomes, -1,
					nullptr, 0.0f, Entrances.Get()).IsSolid();
			}
			if (bOpen && bDry && Column.bWet)
			{
				bOpen = !IsWetCell(At);
			}
			Open.Add(Cell, bOpen);
			return bOpen;
		}
	};
}
