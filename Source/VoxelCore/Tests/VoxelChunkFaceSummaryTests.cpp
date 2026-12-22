// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "ChunkDescriptor.h"
#include "VoxelChunkFaceSummary.h"
#include "Math/RandomStream.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G307: the water pull reads, at every pull, every voxel of a chunk's six faces and the neighbour's across them; a summary
// of each face (a bit a voxel of its dry air and of its water-flagged voxels, FVoxelChunkFaceSummary) lets it AND two
// faces' bits instead. The summary must describe the voxels exactly, and the chunk's descriptor must never keep one its
// voxels no longer match.
//
// - Core.FaceSummary.MatchesVoxels: on mixed voxels (solid, air, water-flagged air, flagged rock) at chunk sizes 16, 32
//   and 64, every bit of every face equals the voxel's own tests (dry: air without the flag; water: the flag); a face of one
//   kind is held as None or All, not as bits; a uniform chunk's summary (no voxel read) equals the one built from its
//   voxels, for rock, open air and open water.
// - Core.FaceSummary.WaterAdded: the flags a flood sets (random voxels, the faces, edges and corners among them), applied to
//   the summary (WithWaterAdded), give the summary built from the flooded voxels.
// - Core.FaceSummary.DescriptorWrites: the descriptor holds the summary it was given with its voxels; every write of the
//   voxels drops it (GetVoxelDataMutable, SetVoxel, SetVoxelByIndex, DetachVoxelArray, SetResidentVoxelData without one,
//   AllocateVoxelData, ClearVoxelData); a residency change keeps it (a uniform collapse and its expansion, a compression
//   and its expansion, the drop of the resident array for the cached form), as does a copy of the descriptor.
// - Core.FaceSummary.WetColumns (F3): the water tile's column mask held by the summary (Build and BuildUniform with
//   bWithWetColumns) equals the shared scan's (BuildWetColumns, the body of FVoxelWaterMesher::BuildColumnMask, which this
//   module cannot call) and a column-by-column reference written from FVoxelData's own tests, with the same return value:
//   random voxels at sizes 32 and 64 (rock, a sparse sea, a cave's underground-flagged water), uniform water, rock and cave
//   water, water only in the top slice and only at Z 0. After a flood (air flagged, some of it underground), the update
//   (WithWaterAdded with the voxels after) holds the columns built after it and the faces of the faces-only update. Without
//   the flag no mask is built, and a summary without one answers no water.
// ---------------------------------------------------------------------------

namespace VoxelChunkFaceSummaryTestUtils
{
	/** Mixed voxels: about a third rock (a tenth of it flagged, which nothing generates but the summary must read as it is), the rest air, half of it flagged. */
	TArray<FVoxelData> MakeMixed(int32 ChunkSize, int32 Seed)
	{
		FRandomStream Random(Seed);
		TArray<FVoxelData> Data;
		Data.SetNumUninitialized(ChunkSize * ChunkSize * ChunkSize);
		for (FVoxelData& V : Data)
		{
			const bool bSolid = Random.FRand() < 0.35f;
			V = bSolid ? FVoxelData::Solid(static_cast<uint8>(Random.RandRange(1, 9))) : FVoxelData::Air();
			if (bSolid ? Random.FRand() < 0.1f : Random.FRand() < 0.5f)
			{
				V.SetWaterFlag(true);
			}
			if (!bSolid && Random.FRand() < 0.2f)
			{
				V.Density = static_cast<uint8>(Random.RandRange(0, 126)); // air of some density
			}
		}
		return Data;
	}

	/** Every bit of every face against the voxels; the faces' bits counted for the caller. */
	int32 CheckBits(FAutomationTestBase& Test, const FString& What, const FVoxelChunkFaceSummary& S, const TArray<FVoxelData>& Data, int32 CS)
	{
		int32 Wrong = 0;
		for (int32 Face = 0; Face < FVoxelChunkFaceSummary::NumFaces; ++Face)
		{
			for (int32 B = 0; B < CS; ++B)
			{
				for (int32 A = 0; A < CS; ++A)
				{
					const FVoxelData& V = Data[FVoxelChunkFaceSummary::FaceVoxelIndex(Face, A, B, CS)];
					const int32 Bit = A + B * CS;
					const bool bDry = !V.IsSolid() && !V.HasWaterFlag();
					const bool bWater = V.HasWaterFlag();
					if (S.IsSet(Face, FVoxelChunkFaceSummary::Dry, Bit) != bDry || S.IsSet(Face, FVoxelChunkFaceSummary::Water, Bit) != bWater)
					{
						if (++Wrong <= 4)
						{
							Test.AddError(FString::Printf(TEXT("%s: face %d voxel (%d, %d): summary dry %d water %d, voxel dry %d water %d"), *What,
								Face, A, B, S.IsSet(Face, FVoxelChunkFaceSummary::Dry, Bit) ? 1 : 0, S.IsSet(Face, FVoxelChunkFaceSummary::Water, Bit) ? 1 : 0,
								bDry ? 1 : 0, bWater ? 1 : 0));
						}
					}
				}
			}
		}
		return Wrong;
	}

	/** A resident chunk with mixed voxels and their summary. */
	FChunkDescriptor MakeSummarised(int32 ChunkSize, int32 Seed)
	{
		FChunkDescriptor D(FIntVector(1, 2, -3), ChunkSize);
		TArray<FVoxelData> Data = MakeMixed(ChunkSize, Seed);
		TSharedPtr<const FVoxelChunkFaceSummary> S = FVoxelChunkFaceSummary::Build(Data, ChunkSize);
		D.SetResidentVoxelData(MoveTemp(Data), S);
		return D;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelChunkFaceSummaryMatchesVoxelsTest,
	"VoxelWorlds.Core.FaceSummary.MatchesVoxels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelChunkFaceSummaryMatchesVoxelsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelChunkFaceSummaryTestUtils;
	TestFalse(TEXT("a chunk size whose face is not whole words is refused"), FVoxelChunkFaceSummary::SupportsChunkSize(4));
	TestNull(TEXT("an array of the wrong size gives no summary"), FVoxelChunkFaceSummary::Build(TArray<FVoxelData>(), 16).Get());
	for (const int32 CS : { 16, 32, 64 })
	{
		const TArray<FVoxelData> Data = MakeMixed(CS, 100 + CS);
		const TSharedPtr<const FVoxelChunkFaceSummary> S = FVoxelChunkFaceSummary::Build(Data, CS);
		if (!TestNotNull(*FString::Printf(TEXT("size %d: built"), CS), S.Get()))
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("size %d: words a face"), CS), S->WordsPerFace, CS * CS / 64);
		TestEqual(*FString::Printf(TEXT("size %d: mixed voxels, every bit right"), CS), CheckBits(*this, FString::Printf(TEXT("mixed %d"), CS), *S, Data, CS), 0);
		int32 Bits = 0;
		for (int32 Slot = 0; Slot < FVoxelChunkFaceSummary::NumFaces * 2; ++Slot)
		{
			Bits += S->Kinds[Slot] == FVoxelChunkFaceSummary::EMaskKind::Bits ? 1 : 0;
		}
		TestEqual(*FString::Printf(TEXT("size %d: mixed faces are held as bits"), CS), Bits, 12);
		TestEqual(*FString::Printf(TEXT("size %d: the bytes it holds"), CS), static_cast<int64>(S->GetAllocatedSize()),
			static_cast<int64>(sizeof(FVoxelChunkFaceSummary) + 12 * CS * CS / 8));

		// One kind a face: a column of sea over rock, cut so each face holds one kind.
		struct FCase { const TCHAR* Name; FVoxelData Value; FVoxelChunkFaceSummary::EMaskKind Dry; FVoxelChunkFaceSummary::EMaskKind Water; };
		FVoxelData FlaggedAir = FVoxelData::Air();
		FlaggedAir.SetWaterFlag(true);
		const FCase Cases[] = {
			{ TEXT("rock"), FVoxelData::Solid(3), FVoxelChunkFaceSummary::EMaskKind::None, FVoxelChunkFaceSummary::EMaskKind::None },
			{ TEXT("open air"), FVoxelData::Air(), FVoxelChunkFaceSummary::EMaskKind::All, FVoxelChunkFaceSummary::EMaskKind::None },
			{ TEXT("open water"), FlaggedAir, FVoxelChunkFaceSummary::EMaskKind::None, FVoxelChunkFaceSummary::EMaskKind::All },
		};
		for (const FCase& Case : Cases)
		{
			TArray<FVoxelData> Uniform;
			Uniform.Init(Case.Value, CS * CS * CS);
			const TSharedPtr<const FVoxelChunkFaceSummary> FromVoxels = FVoxelChunkFaceSummary::Build(Uniform, CS);
			const TSharedPtr<const FVoxelChunkFaceSummary> FromValue = FVoxelChunkFaceSummary::BuildUniform(Case.Value, CS);
			if (!FromVoxels.IsValid() || !FromValue.IsValid())
			{
				AddError(FString::Printf(TEXT("size %d %s: not built"), CS, Case.Name));
				continue;
			}
			TestTrue(*FString::Printf(TEXT("size %d %s: the uniform summary equals the built one"), CS, Case.Name), FromValue->SameBits(*FromVoxels));
			TestEqual(*FString::Printf(TEXT("size %d %s: bits right"), CS, Case.Name), CheckBits(*this, Case.Name, *FromVoxels, Uniform, CS), 0);
			TestEqual(*FString::Printf(TEXT("size %d %s: no words held"), CS, Case.Name), FromVoxels->Words.Num(), 0);
			TestEqual(*FString::Printf(TEXT("size %d %s: dry kind"), CS, Case.Name), static_cast<int32>(FromVoxels->GetKind(2, FVoxelChunkFaceSummary::Dry)), static_cast<int32>(Case.Dry));
			TestEqual(*FString::Printf(TEXT("size %d %s: water kind"), CS, Case.Name), static_cast<int32>(FromVoxels->GetKind(5, FVoxelChunkFaceSummary::Water)), static_cast<int32>(Case.Water));
		}

		// A sea over rock: the bottom half rock, the top half flagged air. The side faces hold both; +Z only water; -Z only rock.
		TArray<FVoxelData> Sea;
		Sea.SetNumUninitialized(CS * CS * CS);
		for (int32 I = 0; I < Sea.Num(); ++I)
		{
			Sea[I] = (I / (CS * CS)) < CS / 2 ? FVoxelData::Solid(2) : FlaggedAir;
		}
		const TSharedPtr<const FVoxelChunkFaceSummary> SeaS = FVoxelChunkFaceSummary::Build(Sea, CS);
		TestEqual(*FString::Printf(TEXT("size %d sea: bits right"), CS), CheckBits(*this, TEXT("sea"), *SeaS, Sea, CS), 0);
		TestEqual(*FString::Printf(TEXT("size %d sea: +Z all water"), CS), static_cast<int32>(SeaS->GetKind(4, FVoxelChunkFaceSummary::Water)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::All));
		TestEqual(*FString::Printf(TEXT("size %d sea: -Z no water"), CS), static_cast<int32>(SeaS->GetKind(5, FVoxelChunkFaceSummary::Water)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::None));
		TestEqual(*FString::Printf(TEXT("size %d sea: +X water as bits"), CS), static_cast<int32>(SeaS->GetKind(0, FVoxelChunkFaceSummary::Water)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::Bits));
		TestEqual(*FString::Printf(TEXT("size %d sea: no dry air anywhere"), CS), static_cast<int32>(SeaS->GetKind(1, FVoxelChunkFaceSummary::Dry)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::None));
	}

	// What a build costs (information only): 64 distinct 64^3 chunks of mixed voxels, each built once, so most of the six
	// faces' cache lines come from memory as a chunk's readback's do.
	{
		const int32 CS = 64;
		TArray<TArray<FVoxelData>> Chunks;
		for (int32 I = 0; I < 64; ++I)
		{
			Chunks.Add(MakeMixed(CS, 5000 + I));
		}
		const double T0 = FPlatformTime::Seconds();
		int64 Bytes = 0;
		for (const TArray<FVoxelData>& Chunk : Chunks)
		{
			Bytes += static_cast<int64>(FVoxelChunkFaceSummary::Build(Chunk, CS)->GetAllocatedSize());
		}
		AddInfo(FString::Printf(TEXT("a 64^3 chunk's summary built in %.1f us on average (64 chunks, %lld B each)"),
			(FPlatformTime::Seconds() - T0) * 1e6 / Chunks.Num(), Bytes / Chunks.Num()));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelChunkFaceSummaryWaterAddedTest,
	"VoxelWorlds.Core.FaceSummary.WaterAdded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelChunkFaceSummaryWaterAddedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelChunkFaceSummaryTestUtils;
	for (const int32 CS : { 16, 32, 64 })
	{
		TArray<FVoxelData> Data = MakeMixed(CS, 7 * CS);
		const TSharedPtr<const FVoxelChunkFaceSummary> Before = FVoxelChunkFaceSummary::Build(Data, CS);
		FRandomStream Random(CS);
		TArray<int32> Flagged;
		// The eight corners and some edge and face voxels, then random voxels anywhere.
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			Flagged.Add((Corner & 1 ? CS - 1 : 0) + (Corner & 2 ? CS - 1 : 0) * CS + (Corner & 4 ? CS - 1 : 0) * CS * CS);
		}
		for (int32 I = 0; I < 4 * CS; ++I)
		{
			Flagged.Add(FVoxelChunkFaceSummary::FaceVoxelIndex(Random.RandRange(0, 5), Random.RandRange(0, CS - 1), Random.RandRange(0, CS - 1), CS));
			Flagged.Add(Random.RandRange(0, CS * CS * CS - 1));
		}
		for (const int32 Index : Flagged)
		{
			Data[Index].SetWaterFlag(true);
		}
		const TSharedPtr<const FVoxelChunkFaceSummary> Rebuilt = FVoxelChunkFaceSummary::Build(Data, CS);
		const TSharedPtr<const FVoxelChunkFaceSummary> Added = Before->WithWaterAdded(Flagged);
		TestTrue(*FString::Printf(TEXT("size %d: the summary with the flood's flags equals the one built after the flood"), CS), Added->SameBits(*Rebuilt));
		TestEqual(*FString::Printf(TEXT("size %d: its bits right"), CS), CheckBits(*this, TEXT("flooded"), *Added, Data, CS), 0);
		TestFalse(*FString::Printf(TEXT("size %d: the summary before differs (non-vacuous)"), CS), Before->SameBits(*Rebuilt));
	}
	// A face that becomes all water is held as All again.
	{
		const int32 CS = 16;
		TArray<FVoxelData> Air;
		Air.Init(FVoxelData::Air(), CS * CS * CS);
		const TSharedPtr<const FVoxelChunkFaceSummary> Dry = FVoxelChunkFaceSummary::Build(Air, CS);
		TArray<int32> TopFace;
		for (int32 B = 0; B < CS; ++B)
		{
			for (int32 A = 0; A < CS; ++A)
			{
				TopFace.Add(FVoxelChunkFaceSummary::FaceVoxelIndex(4, A, B, CS));
			}
		}
		const TSharedPtr<const FVoxelChunkFaceSummary> Wet = Dry->WithWaterAdded(TopFace);
		TestEqual(TEXT("a face flooded whole: water held as All"), static_cast<int32>(Wet->GetKind(4, FVoxelChunkFaceSummary::Water)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::All));
		TestEqual(TEXT("a face flooded whole: no dry air left"), static_cast<int32>(Wet->GetKind(4, FVoxelChunkFaceSummary::Dry)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::None));
		TestEqual(TEXT("a side face: one row of water, as bits"), static_cast<int32>(Wet->GetKind(0, FVoxelChunkFaceSummary::Water)), static_cast<int32>(FVoxelChunkFaceSummary::EMaskKind::Bits));
	}
	return true;
}

namespace VoxelChunkFaceSummaryTestUtils
{
	/**
	 * Voxels for the column mask: 40 % rock, the rest air (a fifth of it of some density under the surface's); in the air a
	 * sparse sea (flagged air, so some columns stay dry), a denser cave's water (flagged and underground-flagged, which the
	 * mask leaves out) and some underground-flagged dry air.
	 */
	TArray<FVoxelData> MakeColumnVoxels(int32 ChunkSize, int32 Seed)
	{
		FRandomStream Random(Seed);
		TArray<FVoxelData> Data;
		Data.SetNumUninitialized(ChunkSize * ChunkSize * ChunkSize);
		for (FVoxelData& V : Data)
		{
			if (Random.FRand() < 0.4f)
			{
				V = FVoxelData::Solid(static_cast<uint8>(Random.RandRange(1, 9)));
				continue;
			}
			V = FVoxelData::Air();
			if (Random.FRand() < 0.2f)
			{
				V.Density = static_cast<uint8>(Random.RandRange(0, VOXEL_SURFACE_THRESHOLD - 1));
			}
			const float R = Random.FRand();
			if (R < 0.004f)
			{
				V.SetWaterFlag(true); // the sea's water
			}
			else if (R < 0.03f)
			{
				V.SetWaterFlag(true); // a cave's water
				V.SetUndergroundFlag(true);
			}
			else if (R < 0.05f)
			{
				V.SetUndergroundFlag(true); // a dry cave
			}
		}
		return Data;
	}

	/** The mask by the column, written out here from FVoxelData's own tests (BuildColumnMaskByColumn's), not the shared word test. */
	bool ReferenceColumns(const TArray<FVoxelData>& Data, int32 CS, TArray<bool>& OutMask)
	{
		OutMask.Init(false, CS * CS);
		bool bAny = false;
		for (int32 Y = 0; Y < CS; ++Y)
		{
			for (int32 X = 0; X < CS; ++X)
			{
				for (int32 Z = 0; Z < CS; ++Z)
				{
					const FVoxelData& V = Data[X + Y * CS + Z * CS * CS];
					if (V.IsAir() && V.HasWaterFlag() && !V.HasUndergroundFlag())
					{
						OutMask[X + Y * CS] = true;
						bAny = true;
						break;
					}
				}
			}
		}
		return bAny;
	}

	/** A summary's column mask (all false and false when it holds none). */
	bool SummaryColumns(const FVoxelChunkFaceSummary& S, int32 CS, TArray<bool>& OutMask)
	{
		OutMask.Init(false, CS * CS);
		return S.CopyWetColumns(OutMask);
	}

	/** Two masks element for element; the first differences logged. */
	int32 CountDiffering(FAutomationTestBase& Test, const FString& What, const TArray<bool>& A, const TArray<bool>& B)
	{
		if (A.Num() != B.Num())
		{
			Test.AddError(FString::Printf(TEXT("%s: %d entries against %d"), *What, A.Num(), B.Num()));
			return FMath::Max(A.Num(), B.Num());
		}
		int32 Differ = 0;
		for (int32 I = 0; I < A.Num(); ++I)
		{
			if (A[I] != B[I] && ++Differ <= 3)
			{
				Test.AddError(FString::Printf(TEXT("%s: column %d is %d against %d"), *What, I, A[I] ? 1 : 0, B[I] ? 1 : 0));
			}
		}
		return Differ;
	}

	/** Build(..., true)'s columns against the shared scan and the column-by-column reference, the same return value from each. */
	void CheckBuilt(FAutomationTestBase& Test, const FString& What, const TArray<FVoxelData>& Data, int32 CS, const FVoxelChunkFaceSummary* Uniform = nullptr)
	{
		const TSharedPtr<const FVoxelChunkFaceSummary> S = FVoxelChunkFaceSummary::Build(Data, CS, true);
		if (!Test.TestNotNull(*FString::Printf(TEXT("%s: built"), *What), S.Get()))
		{
			return;
		}
		TArray<bool> Reference, Scan, FromSummary;
		const bool bReference = ReferenceColumns(Data, CS, Reference);
		Scan.Init(false, CS * CS);
		const bool bScan = FVoxelChunkFaceSummary::BuildWetColumns(Data, CS, Scan);
		const bool bSummary = SummaryColumns(*S, CS, FromSummary);
		Test.TestTrue(*FString::Printf(TEXT("%s: holds the column mask"), *What), S->HasWetColumns());
		Test.TestEqual(*FString::Printf(TEXT("%s: the shared scan equals the reference"), *What), CountDiffering(Test, What + TEXT(" scan"), Scan, Reference), 0);
		Test.TestEqual(*FString::Printf(TEXT("%s: the summary's columns equal the scan's"), *What), CountDiffering(Test, What + TEXT(" summary"), FromSummary, Scan), 0);
		Test.TestEqual(*FString::Printf(TEXT("%s: the scan's return value"), *What), bScan, bReference);
		Test.TestEqual(*FString::Printf(TEXT("%s: the summary's return value"), *What), bSummary, bScan);
		Test.TestEqual(*FString::Printf(TEXT("%s: bAnyWetColumn"), *What), S->bAnyWetColumn, bScan);
		if (Uniform)
		{
			TArray<bool> FromUniform;
			const bool bUniform = SummaryColumns(*Uniform, CS, FromUniform);
			Test.TestTrue(*FString::Printf(TEXT("%s: the uniform summary holds the column mask"), *What), Uniform->HasWetColumns());
			Test.TestEqual(*FString::Printf(TEXT("%s: the uniform summary's columns equal the scan's"), *What), CountDiffering(Test, What + TEXT(" uniform"), FromUniform, Scan), 0);
			Test.TestEqual(*FString::Printf(TEXT("%s: the uniform summary's return value"), *What), bUniform, bScan);
		}
	}
}

/**
 * F3: the water tile's column mask built with the face summary (off the game thread) must be the scan's at the submit,
 * and the flood's update of it the mask of the flooded voxels.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelChunkFaceSummaryWetColumnsTest,
	"VoxelWorlds.Core.FaceSummary.WetColumns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelChunkFaceSummaryWetColumnsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelChunkFaceSummaryTestUtils;
	FVoxelData Sea = FVoxelData::Air();
	Sea.SetWaterFlag(true);
	int32 WetSeen = 0;
	int32 DrySeen = 0;
	for (const int32 CS : { 32, 64 })
	{
		const int32 Volume = CS * CS * CS;
		const int32 Slice = CS * CS;
		// Random voxels: sea water, a cave's water, solid.
		for (int32 Round = 0; Round < 3; ++Round)
		{
			const TArray<FVoxelData> Data = MakeColumnVoxels(CS, 31 * CS + Round);
			CheckBuilt(*this, FString::Printf(TEXT("size %d random %d"), CS, Round), Data, CS);
			TArray<bool> Reference;
			ReferenceColumns(Data, CS, Reference);
			for (const bool B : Reference)
			{
				(B ? WetSeen : DrySeen) += 1;
			}
		}
		// Uniform chunks: water, rock, and a cave's water (flagged, underground: no column).
		FVoxelData CaveWater = Sea;
		CaveWater.SetUndergroundFlag(true);
		const struct { const TCHAR* Name; FVoxelData Value; } Uniforms[] = {
			{ TEXT("uniform water"), Sea }, { TEXT("uniform rock"), FVoxelData::Solid(2) }, { TEXT("uniform cave water"), CaveWater } };
		for (const auto& U : Uniforms)
		{
			TArray<FVoxelData> Data;
			Data.Init(U.Value, Volume);
			const TSharedPtr<const FVoxelChunkFaceSummary> FromValue = FVoxelChunkFaceSummary::BuildUniform(U.Value, CS, true);
			CheckBuilt(*this, FString::Printf(TEXT("size %d %s"), CS, U.Name), Data, CS, FromValue.Get());
		}
		// Water only in the top slice, and only at Z 0, each over a few columns.
		for (const int32 Z : { CS - 1, 0 })
		{
			TArray<FVoxelData> Data;
			Data.Init(FVoxelData::Solid(3), Volume);
			for (int32 I = 0; I < Slice; I += 7)
			{
				Data[I + Z * Slice] = Sea;
			}
			CheckBuilt(*this, FString::Printf(TEXT("size %d water at Z %d only"), CS, Z), Data, CS);
		}

		// After a flood: air voxels flagged, some of them underground-flagged (a cave the pull floods: no column).
		{
			TArray<FVoxelData> Data = MakeColumnVoxels(CS, 77 * CS);
			const TSharedPtr<const FVoxelChunkFaceSummary> Before = FVoxelChunkFaceSummary::Build(Data, CS, true);
			FRandomStream Random(CS + 5);
			TArray<int32> Flagged;
			for (int32 Tries = 0; Tries < 40 * CS; ++Tries)
			{
				const int32 Index = Random.RandRange(0, Volume - 1);
				if (Data[Index].IsAir() && !Data[Index].HasWaterFlag())
				{
					Data[Index].SetWaterFlag(true);
					Flagged.Add(Index);
				}
			}
			int32 Underground = 0;
			for (const int32 Index : Flagged)
			{
				Underground += Data[Index].HasUndergroundFlag() ? 1 : 0;
			}
			const TSharedPtr<const FVoxelChunkFaceSummary> Rebuilt = FVoxelChunkFaceSummary::Build(Data, CS, true);
			const TSharedPtr<const FVoxelChunkFaceSummary> Added = Before->WithWaterAdded(Flagged, Data);
			const TSharedPtr<const FVoxelChunkFaceSummary> FacesOnly = Before->WithWaterAdded(Flagged);
			TArray<bool> AddedColumns, RebuiltColumns, BeforeColumns;
			const bool bAdded = SummaryColumns(*Added, CS, AddedColumns);
			const bool bRebuilt = SummaryColumns(*Rebuilt, CS, RebuiltColumns);
			SummaryColumns(*Before, CS, BeforeColumns);
			const FString At = FString::Printf(TEXT("size %d flood (%d voxels, %d of them underground)"), CS, Flagged.Num(), Underground);
			TestTrue(*(At + TEXT(": the update holds the column mask")), Added->HasWetColumns());
			TestEqual(*(At + TEXT(": its columns equal the ones built after the flood")), CountDiffering(*this, At, AddedColumns, RebuiltColumns), 0);
			TestEqual(*(At + TEXT(": its return value")), bAdded, bRebuilt);
			TestTrue(*(At + TEXT(": its faces equal the faces-only update's")), Added->SameBits(*FacesOnly));
			TestTrue(*(At + TEXT(": its faces equal the ones built after the flood")), Added->SameBits(*Rebuilt));
			TestTrue(*(At + TEXT(": the faces-only update holds no column mask")), !FacesOnly->HasWetColumns());
			TestTrue(*(At + TEXT(": some flagged voxels are underground (non-vacuous)")), Underground > 0 && Underground < Flagged.Num());
			int32 Changed = 0;
			for (int32 I = 0; I < Slice; ++I)
			{
				Changed += BeforeColumns[I] != RebuiltColumns[I] ? 1 : 0;
			}
			TestTrue(*(At + TEXT(": the flood wets columns (non-vacuous)")), Changed > 0);
			// A summary without the mask stays without it, and a short array drops it.
			const TSharedPtr<const FVoxelChunkFaceSummary> NoMask = FVoxelChunkFaceSummary::Build(Data, CS)->WithWaterAdded(Flagged, Data);
			TestTrue(*(At + TEXT(": an update of a summary without the mask holds none")), !NoMask->HasWetColumns());
			const TSharedPtr<const FVoxelChunkFaceSummary> Short = Before->WithWaterAdded(Flagged, TArray<FVoxelData>());
			TestTrue(*(At + TEXT(": an update with the wrong voxels drops the mask")), !Short->HasWetColumns());
		}

		// The default builds no column mask (the game thread's builds never pay its pass).
		{
			const TArray<FVoxelData> Data = MakeColumnVoxels(CS, 9 * CS);
			TestTrue(*FString::Printf(TEXT("size %d: Build without the flag holds no column mask"), CS), !FVoxelChunkFaceSummary::Build(Data, CS)->HasWetColumns());
			TestTrue(*FString::Printf(TEXT("size %d: Build(..., false) holds no column mask"), CS), !FVoxelChunkFaceSummary::Build(Data, CS, false)->HasWetColumns());
			TestTrue(*FString::Printf(TEXT("size %d: BuildUniform without the flag holds no column mask"), CS), !FVoxelChunkFaceSummary::BuildUniform(Sea, CS)->HasWetColumns());
			TArray<bool> Mask;
			Mask.Init(false, CS * CS);
			TestFalse(*FString::Printf(TEXT("size %d: CopyWetColumns of a summary without one says no water"), CS), FVoxelChunkFaceSummary::Build(Data, CS)->CopyWetColumns(Mask));
			TestEqual(*FString::Printf(TEXT("size %d: and writes nothing"), CS), Mask.Find(true), static_cast<int32>(INDEX_NONE));
		}
	}
	// The random arrays hold both kinds of column, so the comparisons are not vacuous.
	TestTrue(TEXT("random voxels: wet columns (non-vacuous)"), WetSeen > 100);
	TestTrue(TEXT("random voxels: dry columns (non-vacuous)"), DrySeen > 100);
	AddInfo(FString::Printf(TEXT("random voxels: %d wet columns, %d dry"), WetSeen, DrySeen));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelChunkFaceSummaryDescriptorWritesTest,
	"VoxelWorlds.Core.FaceSummary.DescriptorWrites",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelChunkFaceSummaryDescriptorWritesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelChunkFaceSummaryTestUtils;
	const int32 CS = 16;
	{
		FChunkDescriptor D = MakeSummarised(CS, 1);
		TestNotNull(TEXT("installed with its voxels"), D.FaceSummary.Get());
		const FChunkDescriptor Copy = D;
		TestTrue(TEXT("a copy shares it"), Copy.FaceSummary == D.FaceSummary);
	}

	struct FWrite { const TCHAR* Name; TFunction<void(FChunkDescriptor&)> Do; };
	const FWrite Writes[] = {
		{ TEXT("GetVoxelDataMutable"), [](FChunkDescriptor& D) { D.GetVoxelDataMutable()[5].SetWaterFlag(true); } },
		{ TEXT("SetVoxel"), [](FChunkDescriptor& D) { D.SetVoxel(FIntVector(0, 1, 2), FVoxelData::Air()); } },
		{ TEXT("SetVoxelByIndex"), [](FChunkDescriptor& D) { D.SetVoxelByIndex(17, FVoxelData::Solid(4)); } },
		{ TEXT("DetachVoxelArray"), [](FChunkDescriptor& D) { D.DetachVoxelArray()[3] = FVoxelData::Air(); } },
		{ TEXT("SetResidentVoxelData without one"), [CS](FChunkDescriptor& D) { D.SetResidentVoxelData(MakeMixed(CS, 2)); } },
		{ TEXT("AllocateVoxelData"), [](FChunkDescriptor& D) { D.AllocateVoxelData(); } },
		{ TEXT("ClearVoxelData"), [](FChunkDescriptor& D) { D.ClearVoxelData(); } },
	};
	for (const FWrite& Write : Writes)
	{
		FChunkDescriptor D = MakeSummarised(CS, 3);
		Write.Do(D);
		TestNull(*FString::Printf(TEXT("%s drops the summary"), Write.Name), D.FaceSummary.Get());
	}
	{
		// A write that installs the new summary after it (the pull's flood) keeps the one it installs.
		FChunkDescriptor D = MakeSummarised(CS, 4);
		const TSharedPtr<const FVoxelChunkFaceSummary> Before = D.FaceSummary;
		D.GetVoxelDataMutable()[FVoxelChunkFaceSummary::FaceVoxelIndex(0, 2, 3, CS)].SetWaterFlag(true);
		D.SetFaceSummary(Before->WithWaterAdded({ FVoxelChunkFaceSummary::FaceVoxelIndex(0, 2, 3, CS) }));
		const TSharedPtr<const FVoxelChunkFaceSummary> Rebuilt = FVoxelChunkFaceSummary::Build(D.GetResidentArray(), CS);
		TestTrue(TEXT("the flood's summary installed after its write matches the voxels"), D.FaceSummary.IsValid() && D.FaceSummary->SameBits(*Rebuilt));
	}

	// The residency changes keep the voxels, so they keep the summary.
	{
		FChunkDescriptor D(FIntVector::ZeroValue, CS);
		TArray<FVoxelData> Rock;
		Rock.Init(FVoxelData::Solid(2), CS * CS * CS);
		D.SetResidentVoxelData(MoveTemp(Rock), FVoxelChunkFaceSummary::BuildUniform(FVoxelData::Solid(2), CS));
		const TSharedPtr<const FVoxelChunkFaceSummary> S = D.FaceSummary;
		TestTrue(TEXT("a uniform collapse"), D.CollapseToUniform(FVoxelData::Solid(2)));
		TestTrue(TEXT("a uniform collapse keeps it"), D.FaceSummary == S);
		D.EnsureResident();
		TestTrue(TEXT("the expansion of a uniform chunk keeps it"), D.FaceSummary == S);
		TestTrue(TEXT("a collapse found by its scan"), D.TryCollapseUniform());
		TestTrue(TEXT("TryCollapseUniform keeps it"), D.FaceSummary == S);
	}
	{
		FChunkDescriptor D(FIntVector::ZeroValue, CS);
		TArray<FVoxelData> Layers;
		Layers.SetNumUninitialized(CS * CS * CS);
		for (int32 I = 0; I < Layers.Num(); ++I)
		{
			Layers[I] = (I / (CS * CS)) < CS / 2 ? FVoxelData::Solid(2) : FVoxelData::Air();
		}
		TSharedPtr<const FVoxelChunkFaceSummary> Built = FVoxelChunkFaceSummary::Build(Layers, CS);
		D.SetResidentVoxelData(MoveTemp(Layers), Built);
		const TSharedPtr<const FVoxelChunkFaceSummary> S = D.FaceSummary;
		TestTrue(TEXT("a compression"), D.TryCompress(EVoxelChunkCodec::LZ4));
		TestTrue(TEXT("a compression keeps it"), D.FaceSummary == S);
		D.EnsureResident();
		TestTrue(TEXT("the expansion of a compressed chunk keeps it"), D.FaceSummary == S);
		TestTrue(TEXT("the resident array dropped for the cached form"), D.DropResidentForCachedForm());
		TestTrue(TEXT("DropResidentForCachedForm keeps it"), D.FaceSummary == S);
		D.EnsureResident();
		TestTrue(TEXT("and it still matches the voxels"), D.FaceSummary->SameBits(*FVoxelChunkFaceSummary::Build(D.GetResidentArray(), CS)));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
