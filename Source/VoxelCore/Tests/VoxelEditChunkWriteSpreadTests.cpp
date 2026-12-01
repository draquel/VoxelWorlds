// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HAL/PlatformMemory.h"
#include "VoxelEditManager.h"
#include "VoxelWorldConfiguration.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#include "Windows/HideWindowsPlatformTypes.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G317: why the same dense chunk's write (VoxelDemo's 68,468 Set voxels of a 64^3 chunk) takes 2.4 to 6.2 ms from one world
// to the next. VoxelWorlds.Edit.ChunkWrite.Spread repeats the write into a fresh layer many times and logs each case's
// least, median and most, with the process's page faults: the whole call as the stamp makes it; the layer's map alone
// reserved and filled; the same with its reserved memory touched first (so the inserts land on warm pages); and each again
// while threads load memory as the streaming's workers do after a teleport (fresh pages from the OS; streaming over a large
// buffer). And the call with the map prepared beforehand and moved into the layer (the stamp's write since the fix). It
// checks the counts only; the times are a log for the measurement.
// ---------------------------------------------------------------------------

namespace VoxelEditChunkWriteSpreadTest
{
	constexpr int32 ChunkSize = 64;
	constexpr int32 Voxels = 68468;
	constexpr int32 Repeats = 15;

	uint64 PageFaults()
	{
#if PLATFORM_WINDOWS
		PROCESS_MEMORY_COUNTERS Counters;
		if (::GetProcessMemoryInfo(::GetCurrentProcess(), &Counters, sizeof(Counters)))
		{
			return Counters.PageFaultCount;
		}
#endif
		return 0;
	}

	/** A thread that loads memory until stopped: fresh OS pages touched and freed, or a large buffer streamed over. */
	class FMemoryLoad final : public FRunnable
	{
	public:
		explicit FMemoryLoad(bool bInFreshPages) : bFreshPages(bInFreshPages) {}

		virtual uint32 Run() override
		{
			constexpr SIZE_T Block = 8 * 1024 * 1024;
			TArray<uint8> Buffer;
			if (!bFreshPages)
			{
				Buffer.SetNumZeroed(64 * 1024 * 1024);
			}
			uint64 Sum = 0;
			while (!bStop)
			{
				if (bFreshPages)
				{
					uint8* Memory = static_cast<uint8*>(FPlatformMemory::BinnedAllocFromOS(Block));
					for (SIZE_T Offset = 0; Offset < Block; Offset += 4096)
					{
						Memory[Offset] = 1;
					}
					FPlatformMemory::BinnedFreeToOS(Memory, Block);
				}
				else
				{
					for (int32 Offset = 0; Offset < Buffer.Num(); Offset += 64)
					{
						Sum += Buffer[Offset]++;
					}
				}
			}
			Sink = Sum;
			return 0;
		}

		virtual void Stop() override { bStop = true; }

		std::atomic<bool> bStop{ false };
		bool bFreshPages = false;
		volatile uint64 Sink = 0;
	};

	struct FSeries
	{
		TArray<double> Ms;
		TArray<double> Faults;

		FString Line(const TCHAR* Name) const
		{
			TArray<double> M = Ms;
			TArray<double> F = Faults;
			M.Sort();
			F.Sort();
			return FString::Printf(TEXT("%s least=%.3f median=%.3f most=%.3f ms faults median=%.0f"),
				Name, M[0], M[M.Num() / 2], M.Last(), F[F.Num() / 2]);
		}
	};

	/** The voxels of a dense chunk: a slab of the chunk's first layers (68,468 indices from 0), all Set stone. */
	TArray<FVoxelChunkSetVoxel> MakeVoxels()
	{
		TArray<FVoxelChunkSetVoxel> Out;
		Out.Reserve(Voxels);
		FVoxelData Stone;
		Stone.Density = 255;
		Stone.MaterialID = 3;
		for (int32 Index = 0; Index < Voxels; ++Index)
		{
			Out.Add({ FIntVector(Index % ChunkSize, (Index / ChunkSize) % ChunkSize, Index / (ChunkSize * ChunkSize)), Stone });
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditChunkWriteSpreadTest, "VoxelWorlds.Edit.ChunkWrite.Spread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelEditChunkWriteSpreadTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditChunkWriteSpreadTest;
	const TArray<FVoxelChunkSetVoxel> Set = MakeVoxels();
	const FIntVector Chunk(-5, 2, -1);

	// The whole call as the stamp makes it: the one-pass write (G291), or with the map prepared beforehand (untimed, as the
	// stamp's planning worker makes it) and moved into the empty layer (G317).
	auto WholeCall = [&](FSeries& Out, bool bPrepared)
	{
		for (int32 Run = 0; Run < Repeats; ++Run)
		{
			FVoxelPreparedChunkSet Prepared;
			if (bPrepared)
			{
				UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, Set, Prepared);
			}
			UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
			Config->ChunkSize = ChunkSize;
			Config->VoxelSize = 100.0f;
			UVoxelEditManager* Manager = NewObject<UVoxelEditManager>();
			Manager->Initialize(Config);
			Manager->SetEditReplication(EVoxelEditReplication::Local);
			Manager->BeginEditOperation(TEXT("Spread"), /*bAddToUndoHistory=*/false);
			Manager->SetEditSource(EEditSource::System);
			const uint64 F0 = PageFaults();
			const double T0 = FPlatformTime::Seconds();
			const int32 Taken = bPrepared ? Manager->ApplyPreparedSetVoxelsInChunk(Chunk, Prepared, /*bKeepChangeRecord=*/false)
				: Manager->ApplySetVoxelsInChunk(Chunk, Set, /*bKeepChangeRecord=*/false);
			Out.Ms.Add((FPlatformTime::Seconds() - T0) * 1000.0);
			Out.Faults.Add(static_cast<double>(PageFaults() - F0));
			Manager->EndEditOperation();
			TestEqual(TEXT("Every voxel taken"), Taken, Voxels);
		}
	};

	// The layer's map alone: reserved and filled (Inserts), with its reserved memory first touched by placeholder inserts
	// and emptied keeping its memory (Warm: the touch apart, then the same inserts).
	auto MapOnly = [&](FSeries& Cold, FSeries& Touch, FSeries& Warm)
	{
		for (int32 Run = 0; Run < Repeats; ++Run)
		{
			{
				FChunkEditLayer Layer(Chunk, ChunkSize);
				const uint64 F0 = PageFaults();
				const double T0 = FPlatformTime::Seconds();
				Layer.Edits.Reserve(Voxels);
				for (const FVoxelChunkSetVoxel& V : Set)
				{
					Layer.Edits.Add(Layer.ToIndex(V.LocalPosition), FVoxelEdit(V.LocalPosition, V.Voxel, EEditMode::Set));
				}
				Cold.Ms.Add((FPlatformTime::Seconds() - T0) * 1000.0);
				Cold.Faults.Add(static_cast<double>(PageFaults() - F0));
				TestEqual(TEXT("Map filled"), Layer.Edits.Num(), Voxels);
			}
			{
				FChunkEditLayer Layer(Chunk, ChunkSize);
				uint64 F0 = PageFaults();
				double T0 = FPlatformTime::Seconds();
				Layer.Edits.Reserve(Voxels);
				for (int32 I = 0; I < Voxels; ++I)
				{
					Layer.Edits.Add(-1 - I);
				}
				Layer.Edits.Reset();
				Touch.Ms.Add((FPlatformTime::Seconds() - T0) * 1000.0);
				Touch.Faults.Add(static_cast<double>(PageFaults() - F0));
				F0 = PageFaults();
				T0 = FPlatformTime::Seconds();
				for (const FVoxelChunkSetVoxel& V : Set)
				{
					Layer.Edits.Add(Layer.ToIndex(V.LocalPosition), FVoxelEdit(V.LocalPosition, V.Voxel, EEditMode::Set));
				}
				Warm.Ms.Add((FPlatformTime::Seconds() - T0) * 1000.0);
				Warm.Faults.Add(static_cast<double>(PageFaults() - F0));
				TestEqual(TEXT("Map filled on warm pages"), Layer.Edits.Num(), Voxels);
			}
		}
	};

	auto Measure = [&](const TCHAR* Load)
	{
		FSeries Whole, Moved, Cold, Touch, Warm;
		WholeCall(Whole, false);
		WholeCall(Moved, true);
		MapOnly(Cold, Touch, Warm);
		const FString Line = FString::Printf(TEXT("[ChunkWriteSpread] load=%s voxels=%d | %s | %s | %s | %s | %s"), Load, Voxels,
			*Whole.Line(TEXT("call")), *Moved.Line(TEXT("prepared")), *Cold.Line(TEXT("map")), *Touch.Line(TEXT("touch")),
			*Warm.Line(TEXT("warm")));
		AddInfo(Line);
		UE_LOG(LogTemp, Display, TEXT("%s"), *Line);
	};

	Measure(TEXT("none"));
	for (const bool bFresh : { true, false })
	{
		TArray<TUniquePtr<FMemoryLoad>> Loads;
		TArray<FRunnableThread*> Threads;
		const int32 NumThreads = FMath::Clamp(FPlatformMisc::NumberOfCores() - 2, 2, 12);
		for (int32 I = 0; I < NumThreads; ++I)
		{
			Loads.Add(MakeUnique<FMemoryLoad>(bFresh));
			Threads.Add(FRunnableThread::Create(Loads.Last().Get(), TEXT("ChunkWriteSpreadLoad")));
		}
		FPlatformProcess::Sleep(0.2f);
		Measure(bFresh ? TEXT("fresh-pages") : TEXT("streaming"));
		for (FRunnableThread* Thread : Threads)
		{
			Thread->Kill(/*bShouldWait=*/true);
			delete Thread;
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
