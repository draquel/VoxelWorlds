// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelChunkManager.h"
#include "VoxelCoordinates.h"
#include "VoxelData.h"
#include "VoxelSeaSurface.h"
#include "VoxelWaterLevels.h"
#include "VoxelWorldConfiguration.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "Misc/Crc.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "VoxelEditManager.h"
#include "VoxelEditTypes.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelWaterPropagation.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G70 (WORLD_MODES_REVIEW_PLAN.md §14.1). A chunk pulls the water flags across its faces from its neighbours once, when
// its mesh lands (UVoxelChunkManager::PropagateWaterFromNeighbors), and a chunk wholly under the sea has no water of its
// own: it gets all of it that way. So water that reaches a chunk only through a neighbour that flooded after it pulled
// never came, and which voxels flooded depended on the order the chunks finished meshing in (a corner of a planet chunk
// flooded in some runs of Streaming.Planet.FarReadsOffGameThread and not in others).
//
// - Streaming.Water.PullOrder.Plane / .Planet: a sea two chunk layers deeper than the seabed's top, streamed from a viewer
//   down at the seabed, so the chunks under the sea mesh from the bottom up, each pulling before the one above it has
//   water. Afterwards the flags must be closed under the flood: no dry air below the sea in a loaded chunk next to a
//   flagged voxel, in its own chunk or across a face. With each neighbour pulling again when a chunk's water rises there
//   is none (with one pull each, before G70, there were many).
// - Streaming.Water.PullOrder.LakePlane / .LakePlanet (the hydrology plan's H2): the same with the sea off and a lake
//   in its place, a footprint 4,800 uu across at the level the sea stood at, so the pull and the flood test a voxel
//   against the level over its own column (the chunk's water columns): the flags are closed under that flood, and no
//   voxel holds the flag over its column's level or outside the footprint.
// - Streaming.Water.PullOrder.StridedScansSame (G294): the plane's sea and the lake's streamed twice, the pull's face scan
//   in the array's order (the default) and along each face's columns as before G294 (voxel.Water.StridedScans 1): every
//   chunk loaded in both holds the same water flags, voxel for voxel, and the same chunks are loaded.
// - Streaming.Water.PullOrder.FaceSummarySame (G307): worlds streamed with the pull's seeds found from the faces' summaries
//   (voxel.Water.FaceSummary 1, the default) and by reading the faces' voxels (0): the plane's sea (then a dig that opens
//   the seabed to the sea across a chunk face, a fill plugging the sea and a sealed basin dug under it, and the edits' save
//   and load), the plane's sea over caves (dry from generation: the pulls flood them across chunk faces, about 14,600
//   seeds), a lake on the plane, a block world's sea, the planet's sea and a lake on the planet. Every chunk loaded in both
//   holds the same flags, voxel for voxel; with the summaries every pull's seeds equal the scan's of the same pull, in
//   order (voxel.Water.FaceSummaryVerify); every summary came with its chunk's generation, none built on the game thread.
// ---------------------------------------------------------------------------

namespace VoxelWaterPullOrderTestUtils
{
	/** What a streamed sea's flags look like against their closure under the flood. */
	struct FPullResult
	{
		int32 Chunks = 0;
		int64 Flagged = 0;
		/** Dry air below the sea reachable from a flagged voxel through air below the sea in loaded chunks. */
		int64 Missed = 0;
		/** Chunks holding missed voxels. */
		int32 ChunksMissed = 0;
		/** Flagged voxels that are not at or under the water over their own column. */
		int64 Stray = 0;
		UVoxelChunkManager::FWaterRepullStats Repulls;
	};

	/**
	 * Every loaded chunk's voxels (edit-merged snapshots; no edits here), and the flood's closure of their flags: from each
	 * flagged voxel, its six neighbours (across chunk faces into loaded chunks) that are air below the sea and dry are
	 * missed, and so on from those. The sea test is the pull's own (FVoxelSeaSurface on the voxel's world position).
	 */
	FPullResult Measure(VoxelTesting::FTestChunkWorld& W)
	{
		FPullResult Out;
		const int32 CS = W.Config->ChunkSize;
		const float VS = W.Config->VoxelSize;
		const FVoxelSeaSurface Sea = FVoxelSeaSurface::FromConfig(*W.Config);
		TArray<FIntVector> Loaded;
		W.Manager->GetLoadedChunks(Loaded);
		TMap<FIntVector, TSharedPtr<const TArray<FVoxelData>>> Voxels;
		for (const FIntVector& Coord : Loaded)
		{
			if (TSharedPtr<const TArray<FVoxelData>> Snapshot = W.Manager->GetVoxelSnapshot(Coord))
			{
				Voxels.Add(Coord, Snapshot);
			}
		}
		Out.Chunks = Voxels.Num();

		auto Split = [CS](const FIntVector& Global, FIntVector& OutChunk, int32& OutIndex)
		{
			OutChunk = FIntVector(FMath::FloorToInt32(static_cast<float>(Global.X) / CS), FMath::FloorToInt32(static_cast<float>(Global.Y) / CS),
				FMath::FloorToInt32(static_cast<float>(Global.Z) / CS));
			const FIntVector L = Global - OutChunk * CS;
			OutIndex = L.X + L.Y * CS + L.Z * CS * CS;
		};
		// With a lake or a river reach in the world, the level over the voxel's own column (the pull's test there).
		const bool bBodies = W.Manager->HasWaterBodies();
		auto IsBelowSea = [&](const FIntVector& Global)
		{
			if (bBodies)
			{
				FIntVector Chunk;
				int32 Index;
				Split(Global, Chunk, Index);
				return W.Manager->IsVoxelUnderWater(Chunk, Global - Chunk * CS);
			}
			return Sea.IsBelow(W.Config->WorldOrigin + FVector(Global) * VS);
		};
		TSet<FIntVector> Missed;
		TArray<FIntVector> Queue;
		auto Visit = [&](const FIntVector& Global)
		{
			FIntVector Chunk;
			int32 Index;
			Split(Global, Chunk, Index);
			const TSharedPtr<const TArray<FVoxelData>>* Data = Voxels.Find(Chunk);
			if (!Data)
			{
				return;
			}
			const FVoxelData& V = (**Data)[Index];
			if (V.IsSolid() || V.HasWaterFlag() || !IsBelowSea(Global) || Missed.Contains(Global))
			{
				return;
			}
			Missed.Add(Global);
			Queue.Add(Global);
		};
		static const FIntVector Steps[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
		for (const TPair<FIntVector, TSharedPtr<const TArray<FVoxelData>>>& Pair : Voxels)
		{
			const TArray<FVoxelData>& Data = *Pair.Value;
			for (int32 Index = 0; Index < Data.Num(); ++Index)
			{
				if (Data[Index].IsSolid() || !Data[Index].HasWaterFlag())
				{
					continue;
				}
				++Out.Flagged;
				const FIntVector Global = Pair.Key * CS + FIntVector(Index % CS, (Index / CS) % CS, Index / (CS * CS));
				Out.Stray += IsBelowSea(Global) ? 0 : 1;
				for (const FIntVector& Step : Steps)
				{
					Visit(Global + Step);
				}
			}
		}
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			for (const FIntVector& Step : Steps)
			{
				Visit(Queue[Head] + Step);
			}
		}
		Out.Missed = Missed.Num();
		TSet<FIntVector> ChunksMissed;
		for (const FIntVector& Global : Missed)
		{
			FIntVector Chunk;
			int32 Index;
			Split(Global, Chunk, Index);
			ChunksMissed.Add(Chunk);
		}
		Out.ChunksMissed = ChunksMissed.Num();
		Out.Repulls = W.Manager->GetWaterRepullStats();
		return Out;
	}

	/** Stream the world and measure: the flood must miss nothing. */
	void RunPullOrder(FAutomationTestBase& Test, const TCHAR* Name, TFunctionRef<void(VoxelTesting::FTestChunkWorld&)> Configure,
		TFunctionRef<FVector(VoxelTesting::FTestChunkWorld&)> Viewer, TFunction<void(VoxelTesting::FTestChunkWorld&)> AddBodies = nullptr)
	{
		FPullResult Result;
		{
			VoxelTesting::FTestChunkWorld W;
			W.Create(TEXT("WaterPullOrder"));
			Configure(W);
			W.StartManager();
			if (AddBodies)
			{
				// At the world's start, before the first generation request.
				AddBodies(W);
			}
			W.SetViewer(Viewer(W));
			Test.TestTrue(*FString::Printf(TEXT("%s: the pipeline settled"), Name), W.Settle());
			// The second pulls run about a millisecond a tick: let the queue drain.
			for (int32 Tick = 0; Tick < 600 && W.Manager->GetWaterRepullStats().Pending > 0; ++Tick)
			{
				W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
			}
			Result = Measure(W);
			W.Stop();
			const FPullResult& R = Result;
			Test.AddInfo(FString::Printf(TEXT("%s: %d chunks, %lld flagged voxels, %lld dry voxels the flood reaches (in %d chunks); second pulls %lld queued, %lld run, %lld flooded (%lld voxels), %lld skipped, %d pending"),
				Name, R.Chunks, R.Flagged, R.Missed, R.ChunksMissed, R.Repulls.Queued, R.Repulls.Run, R.Repulls.Flooded,
				R.Repulls.FloodedVoxels, R.Repulls.Skipped, R.Repulls.Pending));
		}
		Test.TestTrue(*FString::Printf(TEXT("%s: the sea floods (non-vacuous)"), Name), Result.Flagged > 10000);
		Test.TestEqual(*FString::Printf(TEXT("%s: no dry voxel the flood reaches"), Name), Result.Missed, static_cast<int64>(0));
		Test.TestEqual(*FString::Printf(TEXT("%s: no flagged voxel over the water over its column"), Name), Result.Stray, static_cast<int64>(0));
		Test.TestEqual(*FString::Printf(TEXT("%s: the queue drained"), Name), Result.Repulls.Pending, 0);
	}
}

namespace VoxelWaterPullOrderTestUtils
{
	/** Per loaded chunk, a CRC of its water flags (one bit a voxel) and how many it holds. */
	TMap<FIntVector, TPair<uint32, int32>> FlagDigests(VoxelTesting::FTestChunkWorld& W)
	{
		TMap<FIntVector, TPair<uint32, int32>> Out;
		TArray<FIntVector> Loaded;
		W.Manager->GetLoadedChunks(Loaded);
		for (const FIntVector& Coord : Loaded)
		{
			const TSharedPtr<const TArray<FVoxelData>> Snapshot = W.Manager->GetVoxelSnapshot(Coord);
			if (!Snapshot.IsValid())
			{
				continue;
			}
			TArray<uint8> Bits;
			Bits.SetNumZeroed((Snapshot->Num() + 7) / 8);
			int32 Flagged = 0;
			for (int32 Index = 0; Index < Snapshot->Num(); ++Index)
			{
				if ((*Snapshot)[Index].HasWaterFlag())
				{
					Bits[Index / 8] |= static_cast<uint8>(1u << (Index % 8));
					++Flagged;
				}
			}
			Out.Add(Coord, TPair<uint32, int32>(FCrc::MemCrc32(Bits.GetData(), Bits.Num()), Flagged));
		}
		return Out;
	}

	/** Stream the world with the pull's scans in one order and take its flags. */
	TMap<FIntVector, TPair<uint32, int32>> StreamFlags(FAutomationTestBase& Test, const FString& Name, int32 StridedScans,
		TFunctionRef<void(VoxelTesting::FTestChunkWorld&)> Configure, TFunction<void(VoxelTesting::FTestChunkWorld&)> AddBodies)
	{
		const VoxelTesting::FScopedCVar Scans(TEXT("voxel.Water.StridedScans"), StridedScans);
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("WaterPullScans"));
		Configure(W);
		W.StartManager();
		if (AddBodies)
		{
			AddBodies(W);
		}
		W.SetViewer(FVector(0.0, 0.0, -1200.0));
		Test.TestTrue(*FString::Printf(TEXT("%s, strided scans %d: the pipeline settled"), *Name, StridedScans), W.Settle());
		for (int32 Tick = 0; Tick < 600 && W.Manager->GetWaterRepullStats().Pending > 0; ++Tick)
		{
			W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
		}
		TMap<FIntVector, TPair<uint32, int32>> Flags = FlagDigests(W);
		W.Stop();
		return Flags;
	}

	/** The same flags from both scan orders. */
	void RunScansSame(FAutomationTestBase& Test, const FString& Name, TFunctionRef<void(VoxelTesting::FTestChunkWorld&)> Configure,
		TFunction<void(VoxelTesting::FTestChunkWorld&)> AddBodies = nullptr)
	{
		const TMap<FIntVector, TPair<uint32, int32>> InOrder = StreamFlags(Test, Name, 0, Configure, AddBodies);
		const TMap<FIntVector, TPair<uint32, int32>> Strided = StreamFlags(Test, Name, 1, Configure, AddBodies);
		int32 Common = 0;
		int32 Differ = 0;
		int64 Flagged = 0;
		for (const TPair<FIntVector, TPair<uint32, int32>>& Pair : InOrder)
		{
			if (const TPair<uint32, int32>* Other = Strided.Find(Pair.Key))
			{
				++Common;
				Flagged += Pair.Value.Value;
				if (*Other != Pair.Value)
				{
					++Differ;
					Test.AddError(FString::Printf(TEXT("%s: chunk %s holds %d flags in order, %d strided (CRC %08x, %08x)"), *Name,
						*Pair.Key.ToString(), Pair.Value.Value, Other->Value, Pair.Value.Key, Other->Key));
				}
			}
		}
		Test.AddInfo(FString::Printf(TEXT("%s: %d chunks in order, %d strided, %d in both, %lld flagged voxels in them, %d differ"),
			*Name, InOrder.Num(), Strided.Num(), Common, Flagged, Differ));
		Test.TestEqual(*FString::Printf(TEXT("%s: the same chunks loaded"), *Name), Common, InOrder.Num());
		Test.TestEqual(*FString::Printf(TEXT("%s: the same chunks loaded (strided)"), *Name), Common, Strided.Num());
		Test.TestTrue(*FString::Printf(TEXT("%s: the sea floods (non-vacuous)"), *Name), Flagged > 10000);
		Test.TestEqual(*FString::Printf(TEXT("%s: no chunk's flags differ"), *Name), Differ, 0);
	}
}

namespace VoxelWaterPullOrderTestUtils
{
	/** Tick until streaming and the edit-driven water propagation have been idle for 90 ticks, and the second pulls drained. */
	bool SettleAll(VoxelTesting::FTestChunkWorld& W)
	{
		if (!W.Settle())
		{
			return false;
		}
		const UVoxelWaterPropagation* Water = W.Manager->GetWaterPropagation();
		int32 Idle = 0;
		for (int32 Tick = 0; Tick < 3000 && Idle < 90; ++Tick)
		{
			W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
			const bool bIdle = W.IsIdle() && W.Manager->GetWaterRepullStats().Pending == 0 && (!Water || !Water->HasPendingWork());
			Idle = bIdle ? Idle + 1 : 0;
			FPlatformProcess::Sleep(0.001f);
		}
		return Idle >= 90;
	}

	/** A player's sphere brush at full strength (Subtract digs, Add fills with stone). */
	void Brush(VoxelTesting::FTestChunkWorld& W, const FVector& Center, float RadiusVoxels, EEditMode Mode)
	{
		UVoxelEditManager* Edits = W.Manager->GetEditManager();
		const EEditSource Previous = Edits->GetEditSource();
		Edits->SetEditSource(EEditSource::Player);
		FVoxelBrushParams Params;
		Params.Shape = EVoxelBrushShape::Sphere;
		Params.Radius = RadiusVoxels * W.Config->VoxelSize;
		Params.Strength = 1.0f;
		Params.FalloffType = EVoxelBrushFalloff::Sharp;
		Params.DensityDelta = 255;
		Params.MaterialID = EVoxelMaterial::Stone;
		Edits->ApplyBrushEdit(Center, Params, Mode);
		Edits->SetEditSource(Previous);
	}

	/** The seabed's height under (X, Y) on the plane: the first solid edit-merged voxel down from Top. */
	double SeabedZ(VoxelTesting::FTestChunkWorld& W, double X, double Y, double Top)
	{
		for (double Z = Top; Z > Top - 6000.0; Z -= W.Config->VoxelSize)
		{
			if (W.Manager->GetVoxelAt(FVector(X, Y, Z)).IsSolid())
			{
				return Z;
			}
		}
		return Top - 6000.0;
	}

	/** What one world streamed with the face summaries on or off holds. */
	struct FSummaryRun
	{
		TMap<FIntVector, TPair<uint32, int32>> Flags;
		/** After the edits, and after their save and load. */
		TMap<FIntVector, TPair<uint32, int32>> EditedFlags;
		TMap<FIntVector, TPair<uint32, int32>> LoadedFlags;
		UVoxelChunkManager::FWaterPullStats Pulls;
		UVoxelChunkManager::FWaterRepullStats Repulls;
		UVoxelChunkManager::FFaceSummaryMemory Memory;
	};

	/**
	 * Stream a world with voxel.Water.FaceSummary at Summary (and with 1, voxel.Water.FaceSummaryVerify 1: every pull's seeds
	 * from the summaries checked against the scan's), take its flags; with bEdits, then a dig that opens the seabed to the sea
	 * across a chunk face, a fill that plugs the sea elsewhere and a dig under the plug (a sealed basin), the flags again, and
	 * again after the edits' save and load.
	 */
	FSummaryRun StreamWithSummaries(FAutomationTestBase& Test, const FString& Name, int32 Summary,
		TFunctionRef<void(VoxelTesting::FTestChunkWorld&)> Configure, TFunction<void(VoxelTesting::FTestChunkWorld&)> AddBodies,
		const FVector& Viewer, bool bEdits)
	{
		const VoxelTesting::FScopedCVar Summaries(TEXT("voxel.Water.FaceSummary"), Summary);
		const VoxelTesting::FScopedCVar Verify(TEXT("voxel.Water.FaceSummaryVerify"), Summary);
		FSummaryRun Out;
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("WaterPullSummaries"));
		Configure(W);
		W.StartManager();
		if (AddBodies)
		{
			AddBodies(W);
		}
		W.SetViewer(Viewer);
		Test.TestTrue(*FString::Printf(TEXT("%s, summaries %d: the pipeline settled"), *Name, Summary), SettleAll(W));
		Out.Flags = FlagDigests(W);
		if (bEdits)
		{
			// A dig through the seabed on the chunk face X = 0 (it opens the rock under it to the sea), a fill over the seabed
			// 1,000 uu away and a dig under it (sealed from the sea by the fill: it stays dry).
			const double Top = W.Config->WaterLevel - 100.0;
			const FVector DigAt(0.0, 300.0, SeabedZ(W, 0.0, 300.0, Top) - 2.0 * W.Config->VoxelSize);
			Brush(W, DigAt, 4.0f, EEditMode::Subtract);
			const FVector PlugAt(1000.0, -700.0, SeabedZ(W, 1000.0, -700.0, Top) + 2.0 * W.Config->VoxelSize);
			Brush(W, PlugAt, 5.0f, EEditMode::Add);
			Brush(W, PlugAt - FVector(0.0, 0.0, 5.0 * W.Config->VoxelSize), 2.5f, EEditMode::Subtract);
			Test.TestTrue(*FString::Printf(TEXT("%s, summaries %d: settles after the edits"), *Name, Summary), SettleAll(W));
			Out.EditedFlags = FlagDigests(W);
			UVoxelEditManager* Edits = W.Manager->GetEditManager();
			const FString Path = FPaths::Combine(FPaths::AutomationTransientDir(), FString::Printf(TEXT("WaterPullSummaries%d.edits.bin"), Summary));
			Test.TestTrue(*FString::Printf(TEXT("%s, summaries %d: the edits save"), *Name, Summary), Edits->SaveEditsToFile(Path));
			Test.TestTrue(*FString::Printf(TEXT("%s, summaries %d: the edits load"), *Name, Summary), Edits->LoadEditsFromFile(Path));
			Test.TestTrue(*FString::Printf(TEXT("%s, summaries %d: settles after the load"), *Name, Summary), SettleAll(W));
			IFileManager::Get().Delete(*Path);
			Out.LoadedFlags = FlagDigests(W);
		}
		Out.Pulls = W.Manager->GetWaterPullStats();
		Out.Repulls = W.Manager->GetWaterRepullStats();
		Out.Memory = W.Manager->GetFaceSummaryMemory();
		W.Stop();
		return Out;
	}

	/** The chunks both maps hold, and how many of them differ (each logged). */
	int32 CompareFlags(FAutomationTestBase& Test, const FString& What, const TMap<FIntVector, TPair<uint32, int32>>& Off,
		const TMap<FIntVector, TPair<uint32, int32>>& On, int64& OutFlagged)
	{
		int32 Common = 0;
		int32 Differ = 0;
		OutFlagged = 0;
		for (const TPair<FIntVector, TPair<uint32, int32>>& Pair : Off)
		{
			if (const TPair<uint32, int32>* Other = On.Find(Pair.Key))
			{
				++Common;
				OutFlagged += Pair.Value.Value;
				if (*Other != Pair.Value)
				{
					++Differ;
					Test.AddError(FString::Printf(TEXT("%s: chunk %s holds %d flags with the scan, %d with the summaries"), *What,
						*Pair.Key.ToString(), Pair.Value.Value, Other->Value));
				}
			}
		}
		Test.TestEqual(*FString::Printf(TEXT("%s: the same chunks loaded"), *What), Common, Off.Num());
		Test.TestEqual(*FString::Printf(TEXT("%s: the same chunks loaded (summaries)"), *What), Common, On.Num());
		Test.TestEqual(*FString::Printf(TEXT("%s: no chunk's flags differ"), *What), Differ, 0);
		return Common;
	}

	/** The same flags with the summaries off and on; with them on every pull's seeds checked against the scan's. */
	void RunSummariesSame(FAutomationTestBase& Test, const FString& Name, TFunctionRef<void(VoxelTesting::FTestChunkWorld&)> Configure,
		TFunction<void(VoxelTesting::FTestChunkWorld&)> AddBodies, const FVector& Viewer, bool bEdits, bool bExpectSeeds)
	{
		const FSummaryRun Off = StreamWithSummaries(Test, Name, 0, Configure, AddBodies, Viewer, bEdits);
		const FSummaryRun On = StreamWithSummaries(Test, Name, 1, Configure, AddBodies, Viewer, bEdits);
		int64 Flagged = 0;
		const int32 Common = CompareFlags(Test, Name, Off.Flags, On.Flags, Flagged);
		Test.TestTrue(*FString::Printf(TEXT("%s: the water floods (non-vacuous)"), *Name), Flagged > 10000);
		if (bEdits)
		{
			int64 Edited = 0;
			int64 Loaded = 0;
			CompareFlags(Test, Name + TEXT(" after the edits"), Off.EditedFlags, On.EditedFlags, Edited);
			CompareFlags(Test, Name + TEXT(" after their save and load"), Off.LoadedFlags, On.LoadedFlags, Loaded);
			Test.TestTrue(*FString::Printf(TEXT("%s: the edits flooded (non-vacuous)"), *Name), Edited > Flagged);
		}
		const UVoxelChunkManager::FWaterPullStats& P = On.Pulls;
		Test.AddInfo(FString::Printf(TEXT("%s: %d chunks in both, %lld flagged voxels; scan: %lld pulls, %lld faces by the voxels, %lld level tests, %lld seeds in %lld pulls; summaries: %lld pulls, %lld faces by the summaries (%lld empty), %lld by the voxels, %lld level tests, %lld seeds in %lld pulls, %lld built on the game thread, %lld verified, %lld differed; %d summaries, %lld B; second pulls %lld / %lld run"),
			*Name, Common, Flagged, Off.Pulls.Calls, Off.Pulls.VoxelFaces, Off.Pulls.LevelTests, Off.Pulls.Seeds, Off.Pulls.SeededPulls,
			P.Calls, P.SummaryFaces, P.SummaryFacesEmpty, P.VoxelFaces, P.LevelTests, P.Seeds, P.SeededPulls, P.SummariesBuilt, P.Verified,
			P.VerifyMismatches, On.Memory.ChunksWithSummary, On.Memory.Bytes, Off.Repulls.Run, On.Repulls.Run));
		Test.TestEqual(*FString::Printf(TEXT("%s: the scan tests no face by summaries"), *Name), Off.Pulls.SummaryFaces, static_cast<int64>(0));
		Test.TestEqual(*FString::Printf(TEXT("%s: the scan builds no summary"), *Name), Off.Memory.ChunksWithSummary, 0);
		Test.TestTrue(*FString::Printf(TEXT("%s: the summaries test the faces"), *Name), P.SummaryFaces > 0);
		Test.TestEqual(*FString::Printf(TEXT("%s: no face read by the voxels with the summaries on"), *Name), P.VoxelFaces, static_cast<int64>(0));
		Test.TestEqual(*FString::Printf(TEXT("%s: no summary built on the game thread (generation built them)"), *Name), P.SummariesBuilt, static_cast<int64>(0));
		Test.TestTrue(*FString::Printf(TEXT("%s: the pulls were verified"), *Name), P.Verified > 0);
		// The counts of pulls and seeds follow the order the chunks finish meshing in, which differs run to run; the flags do
		// not (G70), and each pull's seeds are checked against its own scan above.
		Test.TestEqual(*FString::Printf(TEXT("%s: no pull's seeds differed from the scan's"), *Name), P.VerifyMismatches, static_cast<int64>(0));
		if (bExpectSeeds)
		{
			Test.TestTrue(*FString::Printf(TEXT("%s: the pulls seeded (non-vacuous)"), *Name), P.Seeds > 0);
		}
	}
}

/**
 * G307: the pull's seeds from the faces' summaries against the scan's, streamed: the plane's sea (with a dig that opens the
 * seabed to the sea across a chunk face, a fill and a sealed basin under it, and the edits' save and load), the plane's sea
 * over caves (which generation leaves dry and the pull floods across chunk faces), a lake on the plane, a block world's
 * sea, the planet's sea and a lake on the planet. Every chunk holds the same flags, voxel for voxel, and every pull with the
 * summaries seeded what the scan of the same pull seeded, in the same order (voxel.Water.FaceSummaryVerify).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullFaceSummarySameTest,
	"VoxelWorlds.Streaming.Water.PullOrder.FaceSummarySame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullFaceSummarySameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	const FVector PlaneViewer(0.0, 0.0, -1200.0);
	RunSummariesSame(*this, TEXT("Sea on a plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterLevel = 2900.0f;
		}, nullptr, PlaneViewer, true, false);
	// The default cave layers (cheese, spaghetti, noodles) with no depth kept under the water: generation leaves the caves
	// dry under the sea (a barrier to its fill), and the pull floods a cave a neighbour's water touches across a face.
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Caves->AddToRoot();
	Caves->bEnableCaves = true;
	Caves->UnderwaterMinDepth = 0.0f;
	RunSummariesSame(*this, TEXT("Sea over caves on a plane"),
		[Caves](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterLevel = 2900.0f;
			W.Config->bEnableCaves = true;
			W.Config->CaveConfiguration = Caves;
		}, nullptr, PlaneViewer, false, true);
	Caves->RemoveFromRoot();
	RunSummariesSame(*this, TEXT("Lake on a plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = false;
		},
		[](VoxelTesting::FTestChunkWorld& W)
		{
			const FVoxelWaterFrame Frame = W.Manager->GetWaterLevels().GetFrame();
			W.Manager->AddWaterBody(FVoxelWaterBody::MakeLake(54, 2900.0,
				FVoxelWaterLake::Make(FVector2D(-2400.0, -2400.0), 400.0, FIntPoint(12, 12), TBitArray<>(true, 144)), Frame, 6000.0));
		}, PlaneViewer, false, false);
	RunSummariesSame(*this, TEXT("Sea on a block world"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->MeshingMode = EMeshingMode::Cubic;
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterLevel = 2900.0f;
		}, nullptr, PlaneViewer, false, false);
	const double Lat = FMath::DegreesToRadians(45.0);
	const double Lon = FMath::DegreesToRadians(20.0);
	const FVector Up(FMath::Cos(Lat) * FMath::Cos(Lon), FMath::Cos(Lat) * FMath::Sin(Lon), FMath::Sin(Lat));
	const FVector PlanetViewer = Up * (20000.0 - 1200.0);
	RunSummariesSame(*this, TEXT("Sea on a planet"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlanet();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterRadius = W.Config->WorldRadius + 2300.0f;
			W.Config->WaterLevel = 1.0e9f;
		}, nullptr, PlanetViewer, false, false);
	RunSummariesSame(*this, TEXT("Lake on a planet"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlanet();
			W.Config->bEnableWaterLevel = false;
		},
		[Up](VoxelTesting::FTestChunkWorld& W)
		{
			const FVoxelWaterFrame Frame = W.Manager->GetWaterLevels().GetFrame();
			W.Manager->AddWaterBody(FVoxelWaterBody::MakeLake(55, Frame.DatumRadius + 2300.0,
				FVoxelWaterLake::MakeOnSphere(Up, Frame.DatumRadius, 400.0, FIntPoint(12, 12), TBitArray<>(true, 144)), Frame, 6000.0));
		}, PlanetViewer, false, false);
	return true;
}

/**
 * G294: the pull's face scan in either order floods the same voxels, on the plane under the sea (the PullOrder.Plane
 * world) and under a lake (PullOrder.LakePlane's).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullStridedScansSameTest,
	"VoxelWorlds.Streaming.Water.PullOrder.StridedScansSame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullStridedScansSameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	RunScansSame(*this, TEXT("Sea on a plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterLevel = 2900.0f;
		});
	RunScansSame(*this, TEXT("Lake on a plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = false;
		},
		[](VoxelTesting::FTestChunkWorld& W)
		{
			const FVoxelWaterFrame Frame = W.Manager->GetWaterLevels().GetFrame();
			W.Manager->AddWaterBody(FVoxelWaterBody::MakeLake(53, 2900.0,
				FVoxelWaterLake::Make(FVector2D(-2400.0, -2400.0), 400.0, FIntPoint(12, 12), TBitArray<>(true, 144)), Frame, 6000.0));
		});
	return true;
}

/**
 * G70 on a heightmap world: the small plane (terrain within +-800, chunks of 1,600 uu) under a sea at 2,900, so the chunk
 * layer from 0 to 1,600 is wholly under it and the one below holds the seabed; the viewer 1,200 under the datum.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullOrderPlaneTest,
	"VoxelWorlds.Streaming.Water.PullOrder.Plane",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullOrderPlaneTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	RunPullOrder(*this, TEXT("Plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterLevel = 2900.0f;
		},
		[](VoxelTesting::FTestChunkWorld& W) { return FVector(0.0, 0.0, -1200.0); });
	return true;
}

/**
 * G70 on a planet: the small planet (radius 20,000, terrain within +-1,000) under a sea 2,300 over the datum, the viewer
 * 1,200 under the datum at 45N 20E.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullOrderPlanetTest,
	"VoxelWorlds.Streaming.Water.PullOrder.Planet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullOrderPlanetTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	RunPullOrder(*this, TEXT("Planet"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlanet();
			W.Config->bEnableWaterLevel = true;
			W.Config->WaterRadius = W.Config->WorldRadius + 2300.0f;
			W.Config->WaterLevel = 1.0e9f; // the Z plane plays no part on a planet
		},
		[](VoxelTesting::FTestChunkWorld& W)
		{
			const double Lat = FMath::DegreesToRadians(45.0);
			const double Lon = FMath::DegreesToRadians(20.0);
			const FVector Up(FMath::Cos(Lat) * FMath::Cos(Lon), FMath::Cos(Lat) * FMath::Sin(Lon), FMath::Sin(Lat));
			return W.Config->WorldOrigin + Up * (W.Config->WorldRadius - 1200.0);
		});
	return true;
}

/**
 * The plane's pull order with a lake in the sea's place (the sea off): a footprint of 12 x 12 cells of 400 uu around the
 * origin at level 2,900, the viewer 1,200 under the datum.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullOrderLakePlaneTest,
	"VoxelWorlds.Streaming.Water.PullOrder.LakePlane",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullOrderLakePlaneTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	RunPullOrder(*this, TEXT("Lake on a plane"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlane();
			W.Config->bEnableWaterLevel = false;
		},
		[](VoxelTesting::FTestChunkWorld& W) { return FVector(0.0, 0.0, -1200.0); },
		[](VoxelTesting::FTestChunkWorld& W)
		{
			const FVoxelWaterFrame Frame = W.Manager->GetWaterLevels().GetFrame();
			W.Manager->AddWaterBody(FVoxelWaterBody::MakeLake(51, 2900.0,
				FVoxelWaterLake::Make(FVector2D(-2400.0, -2400.0), 400.0, FIntPoint(12, 12), TBitArray<>(true, 144)), Frame, 6000.0));
		});
	return true;
}

/**
 * The planet's pull order with a lake in the sea's place (the sea off): a footprint of 12 x 12 cells of 400 uu around
 * 45N 20E, 2,300 over the datum, the viewer 1,200 under the datum there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullOrderLakePlanetTest,
	"VoxelWorlds.Streaming.Water.PullOrder.LakePlanet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullOrderLakePlanetTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullOrderTestUtils;
	const double Lat = FMath::DegreesToRadians(45.0);
	const double Lon = FMath::DegreesToRadians(20.0);
	const FVector Up(FMath::Cos(Lat) * FMath::Cos(Lon), FMath::Cos(Lat) * FMath::Sin(Lon), FMath::Sin(Lat));
	RunPullOrder(*this, TEXT("Lake on a planet"),
		[](VoxelTesting::FTestChunkWorld& W)
		{
			W.ConfigureSmallPlanet();
			W.Config->bEnableWaterLevel = false;
		},
		[Up](VoxelTesting::FTestChunkWorld& W) { return W.Config->WorldOrigin + Up * (W.Config->WorldRadius - 1200.0); },
		[Up](VoxelTesting::FTestChunkWorld& W)
		{
			const FVoxelWaterFrame Frame = W.Manager->GetWaterLevels().GetFrame();
			W.Manager->AddWaterBody(FVoxelWaterBody::MakeLake(52, Frame.DatumRadius + 2300.0,
				FVoxelWaterLake::MakeOnSphere(Up, Frame.DatumRadius, 400.0, FIntPoint(12, 12), TBitArray<>(true, 144)), Frame, 6000.0));
		});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
