// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "ChunkRenderData.h"
#include "VoxelVertex.h"
#include "VoxelSeamBucketMerge.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The seam bucket's merge with prepared slots (F1: a seam's render vertices and box made on its worker, the bucket's
// merge concatenating them). MergeVoxelSeamSlots over seven synthetic slots: empty slots between valid ones, a Dual
// Contouring slot with blends beside a Marching Cubes-like slot without, a slot whose x positions are all 0.0 and -0.0
// mixed (min equals max on that axis) and a slot of one vertex; and a bucket whose every x is 0.0 or -0.0, so the sign
// of a tie decides the box's bytes across the slots' union. Each set is merged as today (bUsePrepared false: the
// attributes, then the renderer's conversion and the region's box loop) and with its slots prepared (bUsePrepared
// true): the vertices, the indices and the six doubles of the box must be the same bytes. A set where one slot lacks
// UVs must not take the prepared path, and gives the converted result.
//
// The prepared path is the next step's (F1.2, Task 5e). Until it is built MergeVoxelSeamSlots always falls back and
// bOutPrepared is false, so the one assertion that needs it (bOutPrepared true) is held behind bPreparedBranchBuilt,
// which that step sets true; the test says so in its output and asserts the fallback meanwhile. Every other assertion
// runs now, on the result as the renderer would take it (the prepared vertices and box when the path was taken, else
// the conversion of the merged attributes and the region's box). Pure CPU; headless.
// ---------------------------------------------------------------------------

namespace VoxelSeamBucketMergeTests
{
	/** Set true by the step that builds the prepared branch (F1.2): then bOutPrepared is asserted true */
	constexpr bool bPreparedBranchBuilt = false;

	enum class EXMode : uint8
	{
		Random,
		SignedZeros, // every x is 0.0 or -0.0, mixed
	};

	enum class ESetKind : uint8
	{
		Mixed,           // DC with blends, MC-like without, a signed-zero slot, a one-vertex slot
		SignedZeroBucket, // every slot's x is 0.0 or -0.0: the bucket's box ties on x across slots
		OneLacksUVs,     // Mixed with the MC-like slot's UVs absent: not every slot alike
	};

	/** A synthetic seam mesh: NumVerts vertices, every attribute full-size but the blends (a DC slot's) and UVs if asked */
	static FChunkMeshData MakeSlot(int32 Seed, int32 NumVerts, bool bBlends, bool bUVs, EXMode XMode)
	{
		FRandomStream Rand(Seed);
		FChunkMeshData Mesh;
		for (int32 i = 0; i < NumVerts; ++i)
		{
			const float X = (XMode == EXMode::SignedZeros) ? ((Rand.RandRange(0, 1) == 0) ? 0.0f : -0.0f) : Rand.FRandRange(-50.0f, 3250.0f);
			const float Y = Rand.FRandRange(-50.0f, 3250.0f);
			const float Z = Rand.FRandRange(-50.0f, 3250.0f);
			Mesh.Positions.Add(FVector3f(X, Y, Z));
			Mesh.Normals.Add(FVector3f(Rand.GetUnitVector()));
			if (bUVs)
			{
				const float U = Rand.FRandRange(-8.0f, 8.0f);
				const float V = Rand.FRandRange(-8.0f, 8.0f);
				Mesh.UVs.Add(FVector2f(U, V));
			}
			const float MaterialId = static_cast<float>(Rand.RandRange(0, 255));
			const float FaceType = static_cast<float>(Rand.RandRange(0, 2));
			Mesh.UV1s.Add(FVector2f(MaterialId, FaceType));
			FColor Color;
			Color.R = static_cast<uint8>(Rand.RandRange(0, 255));
			Color.G = static_cast<uint8>(Rand.RandRange(0, 255));
			Color.B = static_cast<uint8>(Rand.RandRange(0, 255));
			Color.A = static_cast<uint8>(Rand.RandRange(0, 255));
			Mesh.Colors.Add(Color);
			if (bBlends)
			{
				Mesh.MaterialBlends.Add(Rand.GetUnsignedInt());
			}
		}
		// Triangles over the slot's own vertices (one vertex: one degenerate triangle, so the slot is valid)
		const int32 NumTris = FMath::Max(1, NumVerts - 2);
		for (int32 t = 0; t < NumTris * 3; ++t)
		{
			Mesh.Indices.Add(static_cast<uint32>(Rand.RandRange(0, NumVerts - 1)));
		}
		return Mesh;
	}

	/** An owner's seven slots: valid slots at 0, 2, 4 and 5, empty ones between and after */
	static TArray<FChunkMeshData> MakeSlotSet(int32 Seed, ESetKind Kind)
	{
		const EXMode Free = (Kind == ESetKind::SignedZeroBucket) ? EXMode::SignedZeros : EXMode::Random;
		TArray<FChunkMeshData> Slots;
		Slots.SetNum(7);
		Slots[0] = MakeSlot(Seed + 1, 40, /*bBlends*/ true, /*bUVs*/ true, Free);                               // Dual Contouring
		Slots[2] = MakeSlot(Seed + 2, 27, /*bBlends*/ false, /*bUVs*/ Kind != ESetKind::OneLacksUVs, Free);    // Marching Cubes-like
		Slots[4] = MakeSlot(Seed + 3, 18, /*bBlends*/ true, /*bUVs*/ true, EXMode::SignedZeros);
		Slots[5] = MakeSlot(Seed + 4, 1, /*bBlends*/ false, /*bUVs*/ true, Free);
		return Slots;
	}

	static constexpr int32 SetVertices = 40 + 27 + 18 + 1;
	static constexpr int32 SignedZeroSlotFirst = 40 + 27; // the slot at 4, after slots 0 and 2

	static TArray<FChunkMeshData*> Pointers(TArray<FChunkMeshData>& Slots)
	{
		TArray<FChunkMeshData*> Out;
		for (FChunkMeshData& Slot : Slots)
		{
			Out.Add(&Slot);
		}
		return Out;
	}

	/** The region's box as the seam submit makes it today: point by point in double from the converted vertices */
	static FBox RegionBox(TConstArrayView<FVoxelVertex> Vertices)
	{
		FBox Box(ForceInit);
		for (const FVoxelVertex& Vertex : Vertices)
		{
			Box += FVector(Vertex.Position);
		}
		return Box;
	}

	static bool SameBoxBytes(const FBox& A, const FBox& B)
	{
		const double ADoubles[6] = { A.Min.X, A.Min.Y, A.Min.Z, A.Max.X, A.Max.Y, A.Max.Z };
		const double BDoubles[6] = { B.Min.X, B.Min.Y, B.Min.Z, B.Max.X, B.Max.Y, B.Max.Z };
		return FMemory::Memcmp(ADoubles, BDoubles, sizeof(ADoubles)) == 0 && A.IsValid == B.IsValid;
	}

	static bool SameVertexBytes(const TArray<FVoxelVertex>& A, const TArray<FVoxelVertex>& B)
	{
		return A.Num() == B.Num() && FMemory::Memcmp(A.GetData(), B.GetData(), sizeof(FVoxelVertex) * A.Num()) == 0;
	}

	/** What the renderer would take from a merge: the prepared vertices and box, else the merged attributes converted */
	static void TakenResult(const FChunkMeshData& Merged, bool bPrepared, TArray<FVoxelVertex>& OutVertices, FBox& OutBox)
	{
		if (bPrepared)
		{
			OutVertices = Merged.RenderVertices;
			OutBox = Merged.RenderBounds;
			return;
		}
		FBox UnusedBounds(ForceInit);
		FChunkMeshData::ConvertToVoxelVertices(Merged, OutVertices, UnusedBounds);
		OutBox = RegionBox(OutVertices);
	}
}

/**
 * The seam bucket's merge of prepared slots gives today's vertices, indices and box byte for byte; a slot set with one
 * slot lacking UVs falls back to the converted result.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSeamBucketPreparedMergeTest,
	"VoxelWorlds.Streaming.SeamBucket.PreparedMerge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSeamBucketPreparedMergeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSeamBucketMergeTests;

	if (!bPreparedBranchBuilt)
	{
		AddInfo(TEXT("Not asserted yet: bOutPrepared true. MergeVoxelSeamSlots' prepared branch is F1.2's next step (Task 5e), "
			"which sets bPreparedBranchBuilt; until then the merge falls back, and the fallback is asserted instead"));
	}

	const TPair<ESetKind, const TCHAR*> Kinds[] = {
		{ ESetKind::Mixed, TEXT("mixed") },
		{ ESetKind::SignedZeroBucket, TEXT("signed-zero bucket") },
		{ ESetKind::OneLacksUVs, TEXT("one slot without UVs") },
	};
	for (const TPair<ESetKind, const TCHAR*>& Kind : Kinds)
	{
		for (const int32 Seed : { 100, 200, 300 })
		{
			const FString Set = FString::Printf(TEXT("%s, seed %d"), Kind.Value, Seed);

			// Today: the slots as the seam workers send them now (no render vertices), the attribute merge, the renderer's
			// conversion and the region's box
			TArray<FChunkMeshData> PlainSlots = MakeSlotSet(Seed, Kind.Key);
			FChunkMeshData TodayMerged;
			bool bTodayPrepared = true;
			MergeVoxelSeamSlots(Pointers(PlainSlots), /*bUsePrepared*/ false, TodayMerged, bTodayPrepared);
			TestFalse(*FString::Printf(TEXT("%s: bUsePrepared false never takes the prepared path"), *Set), bTodayPrepared);
			TArray<FVoxelVertex> TodayVertices;
			FBox TodayBox(ForceInit);
			TakenResult(TodayMerged, /*bPrepared*/ false, TodayVertices, TodayBox);
			if (!TestEqual(*FString::Printf(TEXT("%s: every valid slot's vertices merged (non-vacuous)"), *Set), TodayVertices.Num(), SetVertices))
			{
				continue;
			}
			TestEqual(*FString::Printf(TEXT("%s: the blends padded to one a vertex"), *Set), TodayMerged.MaterialBlends.Num(), SetVertices);
			const FBox SignedZeroSlotBox = RegionBox(TConstArrayView<FVoxelVertex>(TodayVertices.GetData() + SignedZeroSlotFirst, 18));
			TestTrue(*FString::Printf(TEXT("%s: the signed-zero slot's x has min equal to max (the case is present)"), *Set),
				SignedZeroSlotBox.IsValid && SignedZeroSlotBox.Min.X == 0.0 && SignedZeroSlotBox.Max.X == 0.0);
			if (Kind.Key == ESetKind::SignedZeroBucket)
			{
				TestTrue(*FString::Printf(TEXT("%s: the bucket's x has min equal to max"), *Set), TodayBox.Min.X == 0.0 && TodayBox.Max.X == 0.0);
			}

			// The same slots, each with its render vertices and box made as a seam worker would make them
			TArray<FChunkMeshData> PreparedSlots = MakeSlotSet(Seed, Kind.Key);
			for (FChunkMeshData& Slot : PreparedSlots)
			{
				if (Slot.IsValid())
				{
					Slot.PrepareRenderVertices(/*bDropConverted*/ false);
				}
			}
			FChunkMeshData PreparedMerged;
			bool bPrepared = false;
			MergeVoxelSeamSlots(Pointers(PreparedSlots), /*bUsePrepared*/ true, PreparedMerged, bPrepared);
			if (Kind.Key == ESetKind::OneLacksUVs)
			{
				TestFalse(*FString::Printf(TEXT("%s: no prepared path"), *Set), bPrepared);
				TestFalse(*FString::Printf(TEXT("%s: no render vertices merged"), *Set), PreparedMerged.HasRenderVertices());
			}
			else if (bPreparedBranchBuilt)
			{
				TestTrue(*FString::Printf(TEXT("%s: the prepared path is taken"), *Set), bPrepared);
			}
			else
			{
				TestFalse(*FString::Printf(TEXT("%s: the prepared branch is not built yet, the merge falls back"), *Set), bPrepared);
			}

			TArray<FVoxelVertex> PreparedVertices;
			FBox PreparedBox(ForceInit);
			TakenResult(PreparedMerged, bPrepared, PreparedVertices, PreparedBox);
			TestEqual(*FString::Printf(TEXT("%s: the same vertex count"), *Set), PreparedVertices.Num(), TodayVertices.Num());
			TestTrue(*FString::Printf(TEXT("%s: the same vertex bytes"), *Set), SameVertexBytes(PreparedVertices, TodayVertices));
			TestTrue(*FString::Printf(TEXT("%s: the same indices"), *Set), PreparedMerged.Indices == TodayMerged.Indices);
			TestTrue(*FString::Printf(TEXT("%s: the same six bound doubles"), *Set), SameBoxBytes(PreparedBox, TodayBox));
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
