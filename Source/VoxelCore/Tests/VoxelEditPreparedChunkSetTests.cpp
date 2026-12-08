// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/FileManager.h"
#include "IVoxelEditValidator.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "VoxelEditManager.h"
#include "VoxelWorldConfiguration.h"
#include "Testing/VoxelTestScopedCVar.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G317: a chunk's Set voxels prepared off the game thread (UVoxelEditManager::PrepareChunkSetVoxels) and written by
// ApplyPreparedSetVoxelsInChunk, which moves the map into an empty layer, end as ApplySetVoxelsInChunk on the same voxels.
// VoxelWorlds.Edit.PreparedChunkSet.SameAsChunkWrite runs each case twice in fresh managers, once each way, and compares
// what every reader of the layer sees: the edits file (each layer's edits in their order and its marked voxels), the voxels
// taken and refused, the OnChunkEdited broadcasts and their bounds, the replicated changes, the layer's memory, the merge of
// the edits over generated voxels (the mesher's and generator's read), and an undo where the operation is in the history.
// It also checks which cases moved the map (the prepared map's elements become the layer's, at the same address): a dense
// chunk (68,468 voxels of a 64^3 chunk, the stamp's), a validator that lets everything through by its AcceptsEveryEdit or
// asked per voxel, a sparse chunk (7 voxels), a layer emptied by a clear, voxels outside the chunk; and which fell back to
// the one-pass write: a validator refusing some, a layer holding a player's replicated dig (the mixed chunk: the Local rule),
// the record kept, an operation in the history, a replicated operation, no operation open, voxel.Edit.ChunkSetWrite 1 and 0,
// and a layer holding a Local edit (G334: not marked, but not empty).
//
// G334: VoxelWorlds.Edit.PreparedChunkSet.WouldMove asks UVoxelEditManager::WouldMovePreparedSet before each case's prepared
// write, with the record the write keeps and its source, and checks its answer is what the write then did: "moved" for an
// untouched chunk, "written" for a chunk whose layer holds an edit (a player's replicated dig, a Local edit), and so on for
// every case. A caller pricing the write ahead of it (a dungeon stamp's tick) asks the same rule the write uses.
// ---------------------------------------------------------------------------

namespace VoxelEditPreparedChunkSetTest
{
	constexpr int32 ChunkSize = 64;
	constexpr float VoxelSize = 100.0f;
	const FIntVector Chunk(-3, 5, -1);
	const FVector WorldOrigin(-1713.0, 942.0, -2611.0);

	/** A voxel's centre in the world (the edit manager's own conversion). */
	FVector VoxelCentre(const FIntVector& Local)
	{
		return WorldOrigin + (FVector(Chunk * ChunkSize + Local) + FVector(0.5)) * VoxelSize;
	}

	/** Lets every edit but a player's through, and says so (the POI claims' validator). */
	class FSystemValidator final : public IVoxelEditValidator
	{
	public:
		virtual bool CanApplyEdit(const FVector& WorldPos, EEditSource Source) const override { return Source != EEditSource::Player; }
		virtual bool AcceptsEveryEdit(EEditSource Source) const override { return Source != EEditSource::Player; }
	};

	/** Lets everything through without saying so: asked per voxel. */
	class FQuietValidator final : public IVoxelEditValidator
	{
	public:
		virtual bool CanApplyEdit(const FVector& WorldPos, EEditSource Source) const override { return true; }
	};

	/** Refuses the voxels in a box, whoever edits. */
	class FBoxValidator final : public IVoxelEditValidator
	{
	public:
		FBox Box;
		virtual bool CanApplyEdit(const FVector& WorldPos, EEditSource Source) const override { return !Box.IsInsideOrOn(WorldPos); }
	};

	struct FCase
	{
		FString Name;
		TArray<FVoxelChunkSetVoxel> Voxels;
		const IVoxelEditValidator* Validator = nullptr;
		bool bLocal = true;
		bool bInHistory = false;
		bool bKeepRecord = false;
		bool bOpenOperation = true;
		int32 CVar = 2;
		TFunction<void(UVoxelEditManager*)> Before;
		bool bExpectMove = true;
	};

	struct FRun
	{
		TArray<uint8> File;
		TArray<uint8> FileAfterUndo;
		TArray<FString> Broadcasts;
		TArray<FString> Replicated;
		int32 Taken = 0;
		int32 Rejected = 0;
		SIZE_T LayerMemory = 0;
		uint32 MergedCrc = 0;
		bool bMoved = false;
		/** What WouldMovePreparedSet said before the prepared write (G334). */
		bool bPredictedMove = false;
	};

	TArray<uint8> Save(UVoxelEditManager* Manager, const FString& Name)
	{
		TArray<uint8> Bytes;
		const FString File = FPaths::Combine(FPaths::AutomationTransientDir(), Name + TEXT(".vedits"));
		if (Manager->SaveEditsToFile(File))
		{
			FFileHelper::LoadFileToArray(Bytes, *File);
			IFileManager::Get().Delete(*File);
		}
		return Bytes;
	}

	FRun Run(const FCase& Case, bool bPrepared)
	{
		FRun Out;
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->ChunkSize = ChunkSize;
		Config->VoxelSize = VoxelSize;
		Config->WorldOrigin = WorldOrigin;
		UVoxelEditManager* Manager = NewObject<UVoxelEditManager>();
		Manager->Initialize(Config);
		Manager->SetEditValidator(Case.Validator);
		if (Case.Before)
		{
			Case.Before(Manager);
		}
		Manager->ClearHistory();
		Manager->OnChunkEdited.AddLambda([&Out, Manager](const FIntVector& C, EEditSource Source, const FVector& Centre, float Radius)
		{
			FIntVector Min, Max;
			const bool bBounds = Manager->GetBroadcastEditBounds(Min, Max);
			Out.Broadcasts.Add(FString::Printf(TEXT("%s s=%d r=%.1f b=%d %s..%s"), *C.ToString(), static_cast<int32>(Source), Radius,
				bBounds ? 1 : 0, *Min.ToString(), *Max.ToString()));
		});
		Manager->OnReplicatedChange.AddLambda([&Out](const FVoxelReplicatedChange& Change)
		{
			for (const FVoxelReplicatedChunkChange& C : Change.Chunks)
			{
				Out.Replicated.Add(FString::Printf(TEXT("%s %u->%u whole=%d voxels=%d"), *C.Wire.Coord.ToString(), C.PreviousRevision,
					C.Revision, C.bResendWhole ? 1 : 0, C.Wire.Voxels.Num()));
			}
		});

		VoxelTesting::FScopedCVar Path(TEXT("voxel.Edit.ChunkSetWrite"), Case.CVar);
		Manager->SetEditReplication(Case.bLocal ? EVoxelEditReplication::Local : EVoxelEditReplication::Replicated);
		if (Case.bOpenOperation)
		{
			Manager->BeginEditOperation(TEXT("Case"), Case.bInHistory);
		}
		Manager->SetEditSource(EEditSource::System);
		if (bPrepared)
		{
			FVoxelPreparedChunkSet Prepared;
			UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, Case.Voxels, Prepared);
			const int32 FirstKey = Prepared.Edits.Num() > 0 ? Prepared.Edits.CreateConstIterator().Key() : INDEX_NONE;
			const FVoxelEdit* FirstEdit = FirstKey != INDEX_NONE ? Prepared.Edits.Find(FirstKey) : nullptr;
			// The record the write keeps, as it works it out: the caller's, or an operation in the history (the one it begins
			// with none open) or not Local.
			const bool bRecord = Case.bKeepRecord || !Case.bOpenOperation || Case.bInHistory || !Case.bLocal;
			Out.bPredictedMove = Manager->WouldMovePreparedSet(Chunk, Prepared, bRecord, EEditSource::System);
			Out.Taken = Manager->ApplyPreparedSetVoxelsInChunk(Chunk, Prepared, Case.bKeepRecord);
			const FChunkEditLayer* Layer = Manager->GetEditLayer(Chunk);
			Out.bMoved = FirstEdit && Layer && Layer->Edits.Find(FirstKey) == FirstEdit;
		}
		else
		{
			Out.Taken = Manager->ApplySetVoxelsInChunk(Chunk, Case.Voxels, Case.bKeepRecord);
		}
		Out.Rejected = Manager->GetLastRejectedEditCount();
		if (Case.bOpenOperation)
		{
			Manager->EndEditOperation();
		}

		Out.File = Save(Manager, Case.Name + (bPrepared ? TEXT("_P") : TEXT("_C")));
		if (const FChunkEditLayer* Layer = Manager->GetEditLayer(Chunk))
		{
			Out.LayerMemory = Layer->GetMemoryUsage();
		}
		TArray<FVoxelData> Generated;
		Generated.SetNumUninitialized(ChunkSize * ChunkSize * ChunkSize);
		for (int32 Index = 0; Index < Generated.Num(); ++Index)
		{
			Generated[Index].Density = static_cast<uint8>(Index * 7);
			Generated[Index].MaterialID = static_cast<uint8>(Index % 5);
			Generated[Index].BiomeID = 0;
			Generated[Index].Metadata = 0;
		}
		Manager->ApplyEditsToVoxelData(Chunk, Generated);
		Out.MergedCrc = FCrc::MemCrc32(Generated.GetData(), Generated.Num() * sizeof(FVoxelData));
		if (Manager->CanUndo())
		{
			Manager->Undo();
			Out.FileAfterUndo = Save(Manager, Case.Name + (bPrepared ? TEXT("_PU") : TEXT("_CU")));
		}
		return Out;
	}

	FVoxelData Stone(int32 I)
	{
		FVoxelData V;
		V.Density = static_cast<uint8>(I % 2 == 0 ? 255 : 0);
		V.MaterialID = static_cast<uint8>(1 + I % 7);
		V.BiomeID = static_cast<uint8>(I % 3);
		V.Metadata = 0;
		return V;
	}

	/** A dense chunk: VoxelDemo's densest stamp chunk's count, in rooms' order (slabs of a box, not the index order). */
	TArray<FVoxelChunkSetVoxel> Dense()
	{
		TArray<FVoxelChunkSetVoxel> Out;
		for (int32 X = 2; X < 62 && Out.Num() < 68468; ++X)
		{
			for (int32 Z = 0; Z < 40 && Out.Num() < 68468; ++Z)
			{
				for (int32 Y = 3; Y < 61 && Out.Num() < 68468; ++Y)
				{
					Out.Add({ FIntVector(X, Y, Z), Stone(Out.Num()) });
				}
			}
		}
		return Out;
	}

	/**
	 * The cases both tests run (the validators they point at live here, so the table is built in place and never copied).
	 */
	struct FCaseTable
	{
		FSystemValidator System;
		FQuietValidator Quiet;
		FBoxValidator Box;
		TArray<FCase> Cases;

		FCaseTable()
		{
			{
				// Refuses the voxels of the dense chunk's first slabs (world positions of locals X 2..4).
				const FVector Origin(-1713.0, 942.0, -2611.0);
				const FVector First = Origin + FVector(Chunk * ChunkSize) * VoxelSize;
				Box.Box = FBox(First + FVector(2.0, 0.0, 0.0) * VoxelSize, First + FVector(5.0, 64.0, 64.0) * VoxelSize);
			}
			const TArray<FVoxelChunkSetVoxel> DenseVoxels = Dense();
			TArray<FVoxelChunkSetVoxel> Sparse;
			for (int32 I = 0; I < 7; ++I)
			{
				Sparse.Add({ FIntVector(10 + I, 20, 30 - I), Stone(I) });
			}
			TArray<FVoxelChunkSetVoxel> WithOutside = Sparse;
			WithOutside.Insert({ FIntVector(64, 3, 3), Stone(1) }, 2);
			WithOutside.Add({ FIntVector(-1, 0, 0), Stone(2) });

			// A player's replicated dig in the dense chunk's volume, before the stamp: its voxels marked, its edits relative.
			auto Dig = [](UVoxelEditManager* Manager)
			{
				Manager->SetEditReplication(EVoxelEditReplication::Replicated);
				Manager->SetEditSource(EEditSource::Player);
				FVoxelBrushParams Brush;
				Brush.Radius = VoxelSize * 3.5f;
				Brush.DensityDelta = 200;
				Manager->ApplyBrushEdit(VoxelCentre(FIntVector(20, 20, 10)), Brush, EEditMode::Subtract);
			};
			// A Local edit left in the layer (G334): nothing marked, but the layer not empty.
			auto LocalEdit = [](UVoxelEditManager* Manager)
			{
				Manager->SetEditReplication(EVoxelEditReplication::Local);
				Manager->SetEditSource(EEditSource::System);
				Manager->ApplyEdit(VoxelCentre(FIntVector(1, 1, 1)), Stone(0), EEditMode::Set);
			};
			// A layer edited and cleared, Local: present, empty, nothing marked.
			auto Emptied = [](UVoxelEditManager* Manager)
			{
				Manager->SetEditReplication(EVoxelEditReplication::Local);
				Manager->SetEditSource(EEditSource::System);
				Manager->ApplyEdit(VoxelCentre(FIntVector(1, 1, 1)), Stone(0), EEditMode::Set);
				Manager->ClearChunkEdits(Chunk);
			};

			auto Add = [this](const TCHAR* Name, const TArray<FVoxelChunkSetVoxel>& Voxels) -> FCase&
			{
				FCase& C = Cases.AddDefaulted_GetRef();
				C.Name = Name;
				C.Voxels = Voxels;
				return C;
			};
			Add(TEXT("dense, the stamp's"), DenseVoxels).Validator = &System;
			Add(TEXT("dense, no validator"), DenseVoxels);
			Add(TEXT("dense, a validator asked per voxel"), DenseVoxels).Validator = &Quiet;
			{ FCase& C = Add(TEXT("dense, a validator refusing some"), DenseVoxels); C.Validator = &Box; C.bExpectMove = false; }
			Add(TEXT("sparse"), Sparse).Validator = &System;
			Add(TEXT("a layer emptied"), Sparse).Before = Emptied;
			Add(TEXT("outside voxels"), WithOutside);
			{ FCase& C = Add(TEXT("mixed: a replicated dig first"), DenseVoxels); C.Before = Dig; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("the record kept"), DenseVoxels); C.bKeepRecord = true; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("in the history"), Sparse); C.bInHistory = true; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("replicated"), Sparse); C.bLocal = false; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("no operation open"), Sparse); C.bOpenOperation = false; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("ChunkSetWrite 1"), DenseVoxels); C.CVar = 1; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("ChunkSetWrite 0"), Sparse); C.CVar = 0; C.bExpectMove = false; }
			{ FCase& C = Add(TEXT("a layer holding a Local edit"), DenseVoxels); C.Before = LocalEdit; C.bExpectMove = false; }
		}

		FCaseTable(const FCaseTable&) = delete;
		FCaseTable& operator=(const FCaseTable&) = delete;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditPreparedChunkSetSameTest, "VoxelWorlds.Edit.PreparedChunkSet.SameAsChunkWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelEditPreparedChunkSetSameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditPreparedChunkSetTest;
	const FCaseTable Table;
	const TArray<FCase>& Cases = Table.Cases;

	// "outside voxels": each way warns once.
	AddExpectedMessage(TEXT("outside chunk"), EAutomationExpectedMessageFlags::Contains, 2);

	for (const FCase& Case : Cases)
	{
		const FRun A = Run(Case, /*bPrepared=*/false);
		const FRun B = Run(Case, /*bPrepared=*/true);
		const FString& N = Case.Name;
		TestTrue(N + TEXT(": the edits file is written (non-vacuous)"), A.File.Num() > 20);
		TestTrue(N + TEXT(": the same edits file"), A.File == B.File);
		TestEqual(N + TEXT(": the same voxels taken"), B.Taken, A.Taken);
		TestEqual(N + TEXT(": the same refusals"), B.Rejected, A.Rejected);
		TestEqual(N + TEXT(": the same broadcasts"), FString::Join(B.Broadcasts, TEXT("\n")), FString::Join(A.Broadcasts, TEXT("\n")));
		TestEqual(N + TEXT(": the same replicated changes"), FString::Join(B.Replicated, TEXT("\n")), FString::Join(A.Replicated, TEXT("\n")));
		TestEqual(N + TEXT(": the same layer memory"), static_cast<int64>(B.LayerMemory), static_cast<int64>(A.LayerMemory));
		TestEqual(N + TEXT(": the same merge over generated voxels"), B.MergedCrc, A.MergedCrc);
		TestTrue(N + TEXT(": the same after an undo"), A.FileAfterUndo == B.FileAfterUndo);
		TestEqual(N + TEXT(": the map moved or written as expected"), B.bMoved, Case.bExpectMove);
		AddInfo(FString::Printf(TEXT("%s: %d taken, %d refused, layer %lld bytes, %s"), *N, B.Taken, B.Rejected,
			static_cast<int64>(B.LayerMemory), B.bMoved ? TEXT("moved") : TEXT("written")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditPreparedChunkSetWouldMoveTest, "VoxelWorlds.Edit.PreparedChunkSet.WouldMove",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelEditPreparedChunkSetWouldMoveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditPreparedChunkSetTest;
	const FCaseTable Table;
	AddExpectedMessage(TEXT("outside chunk"), EAutomationExpectedMessageFlags::Contains, 1);
	int32 Moved = 0;
	int32 Written = 0;
	for (const FCase& Case : Table.Cases)
	{
		const FRun B = Run(Case, /*bPrepared=*/true);
		const FString& N = Case.Name;
		TestEqual(N + TEXT(": WouldMovePreparedSet said what the write then did"), B.bPredictedMove, B.bMoved);
		TestEqual(N + TEXT(": ... and what the case expects"), B.bPredictedMove, Case.bExpectMove);
		AddInfo(FString::Printf(TEXT("%s: said %s, %s"), *N, B.bPredictedMove ? TEXT("moved") : TEXT("written"),
			B.bMoved ? TEXT("moved") : TEXT("written")));
		(B.bMoved ? Moved : Written) += 1;
	}
	TestTrue(TEXT("Both answers among the cases (non-vacuous)"), Moved >= 3 && Written >= 3);

	// An untouched chunk, then the same chunk once a player's replicated dig reached it (a client stamping after the dig).
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->ChunkSize = ChunkSize;
		Config->VoxelSize = VoxelSize;
		Config->WorldOrigin = WorldOrigin;
		UVoxelEditManager* Manager = NewObject<UVoxelEditManager>();
		Manager->Initialize(Config);
		FVoxelPreparedChunkSet Prepared;
		UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, Dense(), Prepared);
		TestTrue(TEXT("Untouched: moved"), Manager->WouldMovePreparedSet(Chunk, Prepared, /*bRecord=*/false, EEditSource::System));
		TestFalse(TEXT("Untouched, the record kept: written"), Manager->WouldMovePreparedSet(Chunk, Prepared, /*bRecord=*/true, EEditSource::System));
		Manager->SetEditReplication(EVoxelEditReplication::Replicated);
		Manager->SetEditSource(EEditSource::Player);
		FVoxelBrushParams Brush;
		Brush.Radius = VoxelSize * 2.5f;
		Brush.DensityDelta = 200;
		Manager->ApplyBrushEdit(VoxelCentre(FIntVector(40, 40, 50)), Brush, EEditMode::Subtract);
		TestFalse(TEXT("Dug: written"), Manager->WouldMovePreparedSet(Chunk, Prepared, /*bRecord=*/false, EEditSource::System));
		TestTrue(TEXT("... the neighbour untouched: moved"),
			Manager->WouldMovePreparedSet(Chunk + FIntVector(1, 0, 0), Prepared, /*bRecord=*/false, EEditSource::System));
		TestFalse(TEXT("An unprepared map: written"),
			Manager->WouldMovePreparedSet(Chunk + FIntVector(1, 0, 0), FVoxelPreparedChunkSet(), /*bRecord=*/false, EEditSource::System));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
