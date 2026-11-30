// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "VoxelChunkFaceSummary.h"
#include "VoxelData.h"
#include "VoxelWaterPullFaces.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G307: the water pull found its seeds by reading every voxel of a chunk's six faces, and the neighbour's where its own was
// dry air under the water (VoxelWaterPullFaces::ScanFace), about 0.2 ms a pull on VoxelDemo and 0.33 on a planet, at every
// mesh submit under the water and every second pull. With both chunks' face summaries it ANDs our dry air with the
// neighbour's water and tests the level only at the bits left (SummaryFace).
//
// - Streaming.Water.PullFaces.SummaryMatchesScan: two hand-made chunks across each of the six faces, at chunk sizes 16, 32
//   and 64 and at several bands (the rows a pull tests: all, half, one, the clamp to the highest level over the chunk), the
//   summaries' seeds equal the scan's, in the same order, and the scan before G294 (A outer) finds the same set:
//   1. no water across (the neighbour dry): no seed;
//   2. all water across and all dry air here, under the sea: every voxel of the band seeds;
//   3. a waterline through the face (the neighbour flagged below a sea plane, our side dry air over a seabed): the voxels
//      under the plane over the seabed seed, none over it;
//   4. a body above the sea (a lake's level over a footprint of columns, the sea's elsewhere, by the voxel's own column):
//      the voxels under the lake inside the footprint seed, the ones above the sea outside it do not;
//   5. random voxels on both sides (rock, air, flagged air) and a level varying by column.
//   Each case asserts its own count where it is known, so none is vacuous.
// ---------------------------------------------------------------------------

namespace VoxelWaterPullFacesTestUtils
{
	using FLevel = TFunction<bool(int32, int32, int32)>;

	struct FChunkPair
	{
		TArray<FVoxelData> Own;
		TArray<FVoxelData> Neighbour;
	};

	FVoxelData Flagged()
	{
		FVoxelData V = FVoxelData::Air();
		V.SetWaterFlag(true);
		return V;
	}

	/** Seeds from both ways; false (with errors) when they differ. */
	bool Compare(FAutomationTestBase& Test, const FString& What, const FChunkPair& Pair, int32 CS, int32 Face, int32 MaxB,
		const FLevel& IsBelow, int32& OutSeeds)
	{
		VoxelWaterPullFaces::FSeeds Scan;
		VoxelWaterPullFaces::FSeeds Strided;
		VoxelWaterPullFaces::FSeeds Summary;
		VoxelWaterPullFaces::ScanFace(Pair.Own, Pair.Neighbour, CS, Face, MaxB, false, IsBelow, Scan);
		VoxelWaterPullFaces::ScanFace(Pair.Own, Pair.Neighbour, CS, Face, MaxB, true, IsBelow, Strided);
		const TSharedPtr<const FVoxelChunkFaceSummary> OwnS = FVoxelChunkFaceSummary::Build(Pair.Own, CS);
		const TSharedPtr<const FVoxelChunkFaceSummary> NbrS = FVoxelChunkFaceSummary::Build(Pair.Neighbour, CS);
		VoxelWaterPullFaces::SummaryFace(*OwnS, *NbrS, Face, MaxB, IsBelow, Summary);
		OutSeeds = Scan.Order.Num();
		bool bOk = true;
		if (Summary.Order != Scan.Order)
		{
			Test.AddError(FString::Printf(TEXT("%s: the summaries give %d seeds, the scan %d, or another order"), *What, Summary.Order.Num(), Scan.Order.Num()));
			bOk = false;
		}
		if (Strided.Order.Num() != Scan.Order.Num() || Strided.Set.Difference(Scan.Set).Num() != 0)
		{
			Test.AddError(FString::Printf(TEXT("%s: the strided scan's %d seeds are not the scan's %d"), *What, Strided.Order.Num(), Scan.Order.Num()));
			bOk = false;
		}
		// Every seed lies on our face, inside the band, is dry air here, under the water, with water across.
		for (const int32 Index : Scan.Order)
		{
			const FVoxelData& V = Pair.Own[Index];
			if (V.IsSolid() || V.HasWaterFlag())
			{
				Test.AddError(FString::Printf(TEXT("%s: seed %d is not dry air"), *What, Index));
				bOk = false;
				break;
			}
		}
		return bOk;
	}

	/** The band's voxels of a face with our voxel dry air over the given test (the expected count of case 2). */
	int32 CountBand(int32 CS, int32 Face, int32 MaxB, const FLevel& IsBelow, TFunctionRef<bool(const FIntVector&)> Extra)
	{
		int32 N = 0;
		for (int32 B = 0; B <= MaxB; ++B)
		{
			for (int32 A = 0; A < CS; ++A)
			{
				const FIntVector P = VoxelWaterPullFaces::FaceVoxel(Face, A, B, CS);
				N += (IsBelow(P.X, P.Y, P.Z) && Extra(P)) ? 1 : 0;
			}
		}
		return N;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterPullFacesSummaryMatchesScanTest,
	"VoxelWorlds.Streaming.Water.PullFaces.SummaryMatchesScan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterPullFacesSummaryMatchesScanTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterPullFacesTestUtils;
	int32 Cases = 0;
	int64 TotalSeeds = 0;
	for (const int32 CS : { 16, 32, 64 })
	{
		const int32 Volume = CS * CS * CS;
		const int32 Slice = CS * CS;
		// The voxel's world height in voxels: our chunk at Z 0 to CS - 1 (the neighbour across +Z or -Z is a chunk up or
		// down, but the level test is only ever of our voxels).
		const int32 Sea = CS / 2 + 1;
		const FLevel UnderSea = [Sea](int32, int32, int32 Z) { return Z < Sea; };
		const FLevel Everywhere = [](int32, int32, int32) { return true; };
		for (int32 Face = 0; Face < 6; ++Face)
		{
			for (const int32 MaxB : { CS - 1, CS / 2, 0, Sea })
			{
				const FString At = FString::Printf(TEXT("size %d face %d band 0-%d"), CS, Face, MaxB);
				int32 Seeds = 0;

				// 1. No water across.
				{
					FChunkPair P;
					P.Own.Init(FVoxelData::Air(), Volume);
					P.Neighbour.Init(FVoxelData::Air(), Volume);
					Compare(*this, At + TEXT(" no water"), P, CS, Face, MaxB, Everywhere, Seeds);
					TestEqual(*(At + TEXT(" no water: no seed")), Seeds, 0);
					++Cases;
				}
				// 2. All water across, all dry air here.
				{
					FChunkPair P;
					P.Own.Init(FVoxelData::Air(), Volume);
					P.Neighbour.Init(Flagged(), Volume);
					Compare(*this, At + TEXT(" all water"), P, CS, Face, MaxB, Everywhere, Seeds);
					TestEqual(*(At + TEXT(" all water: the band seeds")), Seeds, (MaxB + 1) * CS);
					TotalSeeds += Seeds;
					++Cases;
				}
				// 3. A waterline: the neighbour flagged under the sea plane (rock under a seabed at Z 2), our side dry air over
				// the same seabed.
				{
					FChunkPair P;
					P.Own.SetNumUninitialized(Volume);
					P.Neighbour.SetNumUninitialized(Volume);
					for (int32 I = 0; I < Volume; ++I)
					{
						const int32 Z = I / Slice;
						P.Own[I] = Z < 2 ? FVoxelData::Solid(2) : FVoxelData::Air();
						P.Neighbour[I] = Z < 2 ? FVoxelData::Solid(2) : (Z < Sea ? Flagged() : FVoxelData::Air());
					}
					Compare(*this, At + TEXT(" waterline"), P, CS, Face, MaxB, UnderSea, Seeds);
					// Across +Z our top row (Z = CS - 1) is over the sea and the neighbour's bottom row under it is rock
					// below Z 2: no seed; across -Z our bottom row is rock: no seed. The side faces seed rows 2 to Sea - 1.
					const int32 Expected = Face >= 4 ? 0 : CountBand(CS, Face, MaxB, UnderSea, [](const FIntVector& V) { return V.Z >= 2; });
					TestEqual(*(At + TEXT(" waterline: the rows under the plane over the seabed seed")), Seeds, Expected);
					TotalSeeds += Seeds;
					++Cases;
				}
				// 4. A body above the sea: a lake's level of CS - 2 over the columns X, Y < CS / 2, the sea's (Sea) elsewhere;
				// the neighbour flagged to CS - 2 everywhere (a lake on its side), our side dry air.
				{
					const int32 Lake = CS - 2;
					const int32 Half = CS / 2;
					const FLevel Body = [Lake, Sea, Half](int32 X, int32 Y, int32 Z) { return Z < ((X < Half && Y < Half) ? Lake : Sea); };
					FChunkPair P;
					P.Own.Init(FVoxelData::Air(), Volume);
					P.Neighbour.SetNumUninitialized(Volume);
					for (int32 I = 0; I < Volume; ++I)
					{
						P.Neighbour[I] = (I / Slice) < Lake ? Flagged() : FVoxelData::Air();
					}
					Compare(*this, At + TEXT(" body"), P, CS, Face, MaxB, Body, Seeds);
					// Across +Z the neighbour's bottom row is flagged; across -Z its top row (Z = CS - 1) is over the lake.
					const int32 Expected = Face == 5 ? 0 : CountBand(CS, Face, MaxB, Body, [](const FIntVector&) { return true; });
					TestEqual(*(At + TEXT(" body: the voxels under their column's level seed")), Seeds, Expected);
					TotalSeeds += Seeds;
					++Cases;
				}
				// 5. Random voxels and a level varying by column.
				for (int32 Round = 0; Round < 3; ++Round)
				{
					FRandomStream Random(CS * 1000 + Face * 10 + Round + MaxB * 7);
					FChunkPair P;
					P.Own.SetNumUninitialized(Volume);
					P.Neighbour.SetNumUninitialized(Volume);
					auto RandomVoxel = [&Random]()
					{
						const float R = Random.FRand();
						return R < 0.3f ? FVoxelData::Solid(1) : (R < 0.65f ? Flagged() : FVoxelData::Air());
					};
					for (int32 I = 0; I < Volume; ++I)
					{
						P.Own[I] = RandomVoxel();
						P.Neighbour[I] = RandomVoxel();
					}
					const FLevel Varying = [CS](int32 X, int32 Y, int32 Z) { return Z < (X * 7 + Y * 3) % CS; };
					Compare(*this, At + FString::Printf(TEXT(" random %d"), Round), P, CS, Face, MaxB, Varying, Seeds);
					TotalSeeds += Seeds;
					++Cases;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d cases, %lld seeds in all"), Cases, TotalSeeds));
	TestTrue(TEXT("seeds found (non-vacuous)"), TotalSeeds > 10000);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
