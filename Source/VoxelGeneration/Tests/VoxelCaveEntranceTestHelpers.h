// Copyright Daniel Raquel. All Rights Reserved.

#pragma once

// The cave entrance tests' shared helpers (VoxelCaveEntranceTests.cpp, VoxelCaveEntranceFloorTests.cpp): the window of
// cells, the failure collector, the entrance world with its store and a CPU generator, the voxel grid, and the chunks
// generated with the store and without it.

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveEntrances.h"
#include "VoxelGenerationTestRequests.h"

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

		/** The global index of the voxel nearest a position */
		FIntVector Nearest(const FVector& P) const
		{
			const FVector G = (P - Origin) / VoxelSize;
			return FIntVector(FMath::RoundToInt32(G.X), FMath::RoundToInt32(G.Y), FMath::RoundToInt32(G.Z));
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
}

#endif // WITH_DEV_AUTOMATION_TESTS
