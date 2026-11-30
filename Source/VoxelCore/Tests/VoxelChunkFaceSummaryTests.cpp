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
