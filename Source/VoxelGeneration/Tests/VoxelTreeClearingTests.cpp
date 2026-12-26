// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelTreeInjector.h"

// ---------------------------------------------------------------------------
// Voxel trees and the clear area at a cave entrance (D435).
//
// - Generation.Trees.MouthClearing: a chunk's trees on the entrance fixture's block world. With a clearing whose segment
//   starts at one of them that tree is gone, no tree lies within the radius of the segment, and every other tree is the one
//   planted without it, position, template and seed, in the same order; with a conditioning set too. A null clearing, one
//   with no segment and one with a radius of 0 change nothing. The trunk query and the stamp refuse the same tree. The edge:
//   a position at the radius is cleared, one a hundredth past it is not.
// - Generation.CaveEntrances.ClearSegments: FVoxelCaveEntranceClearSegment::FromSite for a site with a heading, with one
//   point and with a vertical first step; its distances to a point and to a box; and FVoxelCaveEntrances::GatherClearSegments
//   over cells stored by hand: the segments within the radius of the region (the radius included), by cell Y then X, and
//   none at a ClearRadius of 0.
// ---------------------------------------------------------------------------

namespace VoxelTreeClearingTestUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** One column of chunks' trees */
	struct FTrees
	{
		TArray<FIntVector> Positions;
		TArray<int32> Templates;
		TArray<uint32> Seeds;

		bool operator==(const FTrees& Other) const
		{
			return Positions == Other.Positions && Templates == Other.Templates && Seeds == Other.Seeds;
		}
	};

	/** Two templates of different trunks, planted on any slope */
	TArray<FVoxelTreeTemplate> MakeTemplates()
	{
		FVoxelTreeTemplate Oak;
		Oak.MaxSlopeDegrees = 90.0f;
		FVoxelTreeTemplate Spruce = Oak;
		Spruce.TemplateID = 1;
		Spruce.TrunkRadius = 1;
		Spruce.CanopyShape = ETreeCanopyShape::Cone;
		return { Oak, Spruce };
	}

	/** A site whose tube starts at a mouth and takes one step */
	FVoxelCaveEntranceSite MakeSite(const FVector& Mouth, const FVector& Step)
	{
		FVoxelCaveEntranceSite Site;
		Site.Mouth = Mouth;
		Site.Points = { Mouth + FVector(0.0, 0.0, 175.0), Mouth + FVector(0.0, 0.0, 175.0) + Step };
		return Site;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelTreeMouthClearingTest,
	"VoxelWorlds.Generation.Trees.MouthClearing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelTreeMouthClearingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeClearingTestUtil;
	FStoreWorld S(MakeMeshedEntranceWorld(EMeshingMode::Cubic));
	const UVoxelWorldConfiguration& Config = S.Config();
	const TArray<FVoxelTreeTemplate> Templates = MakeTemplates();
	constexpr float Density = 40.0f;
	const double V = Config.VoxelSize;
	const int32 N = Config.ChunkSize;
	const FVoxelNoiseParams Noise = Config.GetNoiseParams();
	const auto TreesOf = [&](const FVoxelTreeClearings* Clearings, const FVoxelConditioning* Conditioning)
	{
		FTrees Out;
		FVoxelTreeInjector::ComputeTreePositionsForChunk(FIntVector::ZeroValue, N, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Noise, *S.Context.WorldMode,
			Density, Templates, Config.BiomeConfiguration, false, 0.0f, Out.Positions, Out.Templates, Out.Seeds, Conditioning, nullptr, Clearings);
		return Out;
	};
	const auto At = [&](const FIntVector& Base) { return FVector2D(Config.WorldOrigin.X + Base.X * V, Config.WorldOrigin.Y + Base.Y * V); };

	const FTrees All = TreesOf(nullptr, nullptr);
	if (!TestTrue(TEXT("not vacuous: trees in the chunk"), All.Positions.Num() >= 10))
	{
		return false;
	}
	// Whether the stamp writes a tree's trunk into the chunk its base lies in
	const auto TrunkStamped = [&](const FIntVector& Tree, const FVoxelTreeClearings* Given)
	{
		const FIntVector Chunk(0, 0, FMath::FloorToInt32(static_cast<double>(Tree.Z) / N));
		TArray<FVoxelData> Voxels;
		Voxels.Init(FVoxelData::Air(), N * N * N);
		FVoxelTreeInjector::InjectTrees(Chunk, N, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Templates, Noise, *S.Context.WorldMode, Density,
			Config.BiomeConfiguration, false, 0.0f, Voxels, nullptr, nullptr, Given);
		const FIntVector Local = Tree - Chunk * N;
		const FVoxelData& Voxel = Voxels[Local.X + Local.Y * N + Local.Z * N * N];
		return Voxel.IsSolid() && Voxel.MaterialID == Templates[0].TrunkMaterialID;
	};
	// The segment starts at the tree nearest the chunk's middle whose trunk the stamp writes (it leaves out one under another's leaves)
	const FVector2D Middle = FVector2D(Config.WorldOrigin.X, Config.WorldOrigin.Y) + FVector2D(0.5 * N * V);
	int32 Chosen = INDEX_NONE;
	for (int32 Index = 0; Index < All.Positions.Num(); ++Index)
	{
		if ((Chosen == INDEX_NONE || FVector2D::DistSquared(At(All.Positions[Index]), Middle) < FVector2D::DistSquared(At(All.Positions[Chosen]), Middle))
			&& TrunkStamped(All.Positions[Index], nullptr))
		{
			Chosen = Index;
		}
	}
	if (!TestTrue(TEXT("the stamp writes a tree"), Chosen != INDEX_NONE))
	{
		return false;
	}
	const FIntVector Base = All.Positions[Chosen];
	FVoxelTreeClearings Clearings;
	Clearings.Radius = 600.0f;
	Clearings.Segments.Add(FVoxelCaveEntranceClearSegment::FromSite(MakeSite(FVector(At(Base), 0.0), FVector(120.0, 90.0, -80.0))));

	// A set that holds a zone far from the chunk: the trees are the same, by the injector's conditioned path
	FVoxelConditioning Conditioning;
	Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(1.0e6, 1.0e6), 1000.0f, 500.0f, 0.0f));
	for (const FVoxelConditioning* Set : { static_cast<const FVoxelConditioning*>(nullptr), static_cast<const FVoxelConditioning*>(&Conditioning) })
	{
		PushContext(Set ? TEXT("with a conditioning set") : TEXT("no conditioning"));
		ON_SCOPE_EXIT { PopContext(); };
		const FTrees Without = TreesOf(nullptr, Set);
		const FTrees With = TreesOf(&Clearings, Set);
		FTrees Expected;
		for (int32 Index = 0; Index < Without.Positions.Num(); ++Index)
		{
			if (Clearings.Segments[0].DistSquaredTo(At(Without.Positions[Index])) > 600.0 * 600.0)
			{
				Expected.Positions.Add(Without.Positions[Index]);
				Expected.Templates.Add(Without.Templates[Index]);
				Expected.Seeds.Add(Without.Seeds[Index]);
			}
		}
		AddInfo(FString::Printf(TEXT("[TreeClearing] %d trees, %d with the clearing, %d within the radius"), Without.Positions.Num(), With.Positions.Num(),
			Without.Positions.Num() - Expected.Positions.Num()));
		TestTrue(TEXT("the same trees without the clearing"), Without == All);
		TestFalse(TEXT("the tree the segment starts at is gone"), With.Positions.Contains(Base));
		TestTrue(TEXT("not vacuous: trees stand past the radius"), Expected.Positions.Num() > 0);
		TestTrue(TEXT("the trees left are the ones past the radius, templates and seeds alike"), With == Expected);

		FVoxelTreeClearings Zero = Clearings;
		Zero.Radius = 0.0f;
		FVoxelTreeClearings NoSegment;
		NoSegment.Radius = 600.0f;
		TestTrue(TEXT("a radius of 0 clears nothing"), Zero.IsEmpty() && TreesOf(&Zero, Set) == Without);
		TestTrue(TEXT("no segment clears nothing"), NoSegment.IsEmpty() && TreesOf(&NoSegment, Set) == Without);
	}

	// The trunk query and the stamp take the clearings as the positions do
	const auto Found = [&](const FVoxelTreeClearings* Given)
	{
		TArray<FVoxelTreeInstance> Trees;
		FVoxelTreeInjector::FindTreesWithTrunkAt(Base + FIntVector(0, 0, 1), N, Config.VoxelSize, Config.WorldOrigin, Config.WorldSeed, Templates, Noise, *S.Context.WorldMode,
			Density, Config.BiomeConfiguration, false, 0.0f, Trees, nullptr, nullptr, Given);
		return Trees.ContainsByPredicate([&Base](const FVoxelTreeInstance& Tree) { return Tree.BaseVoxel == Base; });
	};
	TestTrue(TEXT("the trunk query finds the tree without the clearing"), Found(nullptr));
	TestFalse(TEXT("the trunk query does not find it with the clearing"), Found(&Clearings));
	TestFalse(TEXT("the stamp does not write it with the clearing"), TrunkStamped(Base, &Clearings));

	FVoxelTreeClearings Disc;
	Disc.Radius = 600.0f;
	Disc.Segments.AddDefaulted();
	TestTrue(TEXT("a position at the radius is cleared"), Disc.IsClearedAt(600.0, 0.0));
	TestFalse(TEXT("a position past the radius is not"), Disc.IsClearedAt(600.01, 0.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceClearSegmentsTest,
	"VoxelWorlds.Generation.CaveEntrances.ClearSegments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceClearSegmentsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelTreeClearingTestUtil;
	using FSegment = FVoxelCaveEntranceClearSegment;
	const FVector Mouth(1000.0, -2000.0, 300.0);
	const FVector2D A(1000.0, -2000.0);

	// A heading of (0.6, 0.8): the far end 800 uu along it, whatever the step's length and fall
	const FSegment Headed = FSegment::FromSite(MakeSite(Mouth, FVector(60.0, 80.0, -90.0)));
	TestTrue(TEXT("a heading: A is the mouth"), Headed.A == A);
	TestTrue(TEXT("a heading: B is 800 uu along the first step"), Headed.B.Equals(FVector2D(1480.0, -1360.0), 1.0e-6));
	TestEqual(TEXT("beside the segment's middle"), Headed.DistSquaredTo(FVector2D(1240.0 - 80.0, -1680.0 + 60.0)), 10000.0, 1.0e-4);
	TestEqual(TEXT("behind the mouth"), Headed.DistSquaredTo(FVector2D(1000.0 - 30.0, -2000.0 - 40.0)), 2500.0, 1.0e-4);
	TestEqual(TEXT("past the far end"), Headed.DistSquaredTo(FVector2D(1480.0 + 60.0, -1360.0 + 80.0)), 10000.0, 1.0e-4);

	FVoxelCaveEntranceSite OnePoint;
	OnePoint.Mouth = Mouth;
	OnePoint.Points = { Mouth };
	for (const FVoxelCaveEntranceSite& Site : { OnePoint, MakeSite(Mouth, FVector(0.0, 0.0, -150.0)) })
	{
		const FSegment Disc = FSegment::FromSite(Site);
		TestTrue(TEXT("one point or a vertical first step: both ends at the mouth"), Disc.A == A && Disc.B == A);
		TestEqual(TEXT("... and the distance is the mouth's"), Disc.DistSquaredTo(FVector2D(1030.0, -1960.0)), 2500.0, 1.0e-4);
	}

	// To a box: crossed, an end nearest, a corner nearest
	FSegment Along;
	Along.B = FVector2D(800.0, 0.0);
	TestEqual(TEXT("a box the segment crosses with no end in it"), Along.DistSquaredToBox(FBox2D(FVector2D(300.0, -50.0), FVector2D(400.0, 50.0))), 0.0);
	TestEqual(TEXT("a box past the far end"), Along.DistSquaredToBox(FBox2D(FVector2D(900.0, -50.0), FVector2D(1000.0, 50.0))), 10000.0, 1.0e-6);
	TestEqual(TEXT("a box beside the middle"), Along.DistSquaredToBox(FBox2D(FVector2D(300.0, 200.0), FVector2D(400.0, 300.0))), 40000.0, 1.0e-6);

	// The gather: cells stored by hand, a mouth in each, whose segments run 800 uu toward +X
	FHeldWorld Held = MakeMeshedEntranceWorld(EMeshingMode::Cubic);
	FVoxelCaveEntranceSettings& Settings = Held.Config->CaveConfiguration->Entrances;
	const auto Gather = [&](float ClearRadius, const FBox2D& Region)
	{
		Settings.ClearRadius = ClearRadius;
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(*Held.Config);
		const double Size = Store->GetSettings().CellSize;
		// Stored out of order; one cell has no site
		for (const FIntPoint& Cell : { FIntPoint(1, 1), FIntPoint(0, 0), FIntPoint(1, 0), FIntPoint(0, 1) })
		{
			const TSharedRef<FVoxelCaveEntranceCell> Made = MakeShared<FVoxelCaveEntranceCell>();
			Made->Cell = Cell;
			Made->bHasSite = Cell != FIntPoint(0, 1);
			Made->Site = MakeSite(FVector((Cell.X + 0.5) * Size, (Cell.Y + 0.5) * Size, 0.0), FVector(150.0, 0.0, -50.0));
			Store->StoreCell(Made);
		}
		TArray<FSegment> Out;
		Out.AddDefaulted(); // replaced, not added to
		Store->GatherClearSegments(Region, Out);
		return Out;
	};
	const double Size = Settings.Sanitized(Held.Config->VoxelSize).CellSize;
	const FBox2D Whole(FVector2D(0.0, 0.0), FVector2D(2.0 * Size, 2.0 * Size));
	const TArray<FSegment> Every = Gather(600.0f, Whole);
	if (TestEqual(TEXT("every stored site over the whole region"), Every.Num(), 3))
	{
		TestTrue(TEXT("by cell Y then X"), Every[0].A == FVector2D(0.5 * Size, 0.5 * Size) && Every[1].A == FVector2D(1.5 * Size, 0.5 * Size) && Every[2].A == FVector2D(1.5 * Size, 1.5 * Size));
	}
	TestEqual(TEXT("none at a ClearRadius of 0"), Gather(0.0f, Whole).Num(), 0);
	const FVector2D End(0.5 * Size + 800.0, 0.5 * Size);
	const auto Past = [&End](double Distance) { return FBox2D(End + FVector2D(Distance, -10.0), End + FVector2D(Distance + 100.0, 10.0)); };
	TestEqual(TEXT("a region at the radius from the far end"), Gather(600.0f, Past(600.0)).Num(), 1);
	TestEqual(TEXT("a region past the radius from the far end"), Gather(600.0f, Past(601.0)).Num(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
