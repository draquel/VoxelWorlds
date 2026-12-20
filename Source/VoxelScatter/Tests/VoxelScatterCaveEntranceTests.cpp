// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterExtraction.h"
#include "VoxelScatterTypes.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelWaterLevels.h"

#if WITH_DEV_AUTOMATION_TESTS

// The cave entrance tests' helpers live in VoxelGeneration's Tests folder, which is on no module's include path: included
// by its path, as VoxelScatterReliefTests.cpp includes VoxelGenerationTestRequests.h
#include "../../VoxelGeneration/Tests/VoxelCaveEntranceTestHelpers.h"

// ---------------------------------------------------------------------------
// Scatter's clear area at a cave entrance (G396; a capsule along the tunnel's first metres since D249, G428;
// Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6.1).
//
// - Scatter.CaveEntrances.ClearRing: on the entrance world (MakeEntranceWorld) at a ClearRadius of 1500 with its cells
//   stored, a site whose mouth lies within the radius of a neighbour chunk that no tube row reaches. The chunks of the
//   mouth's column and of that neighbour's (the mouth's chunk layer and the layers over and under it) are generated with
//   the store and extracted with the context the scatter manager makes (the store where rows reach the chunk, the clear
//   segments gathered by FScatterExtractionContext::GatherEntranceMouths). With the clear area no surface point on the
//   ground lies within ClearRadius of a gathered segment in XY, in either chunk; every other point, the ones under the
//   ground inside a capsule included, is the twin's (the same world at ClearRadius 0). The twin, a gather with no store
//   and no gather at all extract the same points, point for point.
// - Scatter.CaveEntrances.ClearCapsule: on the same world at the default ClearRadius (600) with the main window's cells
//   stored, the first site whose tube's first step leaves the mouth in XY, its far end computed in the test. A small box
//   about the far end gathers the site's segment, one past it by more than the radius does not. The chunks about the
//   segment are generated and extracted: the ground within the radius of the far end and further than it from the mouth
//   (kept by the old disc) is removed, the ground past the far end by more than the radius is kept, and the twin at
//   ClearRadius 0 extracts what no gather does, point for point.
// - Scatter.CaveEntrances.ClearRadiusSetting: ClearRadius's default and range (held to MaxLength less 800 uu, as held,
//   too, and to at least 0), and that
//   it moves neither the settings' description nor the save fingerprint's entrance term.
// ---------------------------------------------------------------------------

namespace VoxelScatterEntranceTestUtils
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** Whether the store's rows reach a chunk's columns grown by two voxels, as MakeExtractionContext asks */
	bool RowsReach(const FVoxelCaveEntrances& Store, const FGrid& Grid, const FIntVector& Coord)
	{
		const FBox Box = Grid.ChunkBox(Coord);
		const double Margin = 2.0 * Grid.VoxelSize;
		const FBox Columns(FVector(Box.Min.X - Margin, Box.Min.Y - Margin, -UE_LARGE_WORLD_MAX), FVector(Box.Max.X + Margin, Box.Max.Y + Margin, UE_LARGE_WORLD_MAX));
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::BuildForBox(Store, Box.Min, Columns, Rows, EVoxelCaveEntranceUnstored::Skip);
		return Rows.Num() > 0;
	}

	/** The context UVoxelScatterManager::MakeExtractionContext makes for a chunk, without the mouths' gather */
	FScatterExtractionContext MakeContext(const FStoreWorld& S, const TSharedPtr<FVoxelCaveEntrances>& Store, const FGrid& Grid, const FIntVector& Coord)
	{
		FScatterExtractionContext Context;
		Context.WorldMode = S.Context.WorldMode.Get();
		Context.WorldModeOwner = S.Context.WorldMode;
		Context.NoiseParams = S.Config().GetNoiseParams();
		Context.Water = FVoxelWaterLevels::FromConfig(S.Config());
		Context.CaveConfiguration = S.Config().bEnableCaves ? S.Config().CaveConfiguration.Get() : nullptr;
		Context.bEnableBiomes = S.Config().bEnableBiomes;
		if (RowsReach(*Store, Grid, Coord))
		{
			Context.CaveEntrances = Store;
		}
		return Context;
	}

	/** The surface points of a stack of generated chunks, each extracted with the context Make gives for it */
	TArray<FVoxelSurfacePoint> ExtractStack(const FGrid& Grid, const FChunks& Chunks, const TArray<FIntVector>& Coords,
		TFunctionRef<FScatterExtractionContext(const FIntVector&)> Make)
	{
		TArray<FVoxelSurfacePoint> Out;
		for (const FIntVector& Coord : Coords)
		{
			const FScatterExtractionContext Context = Make(Coord);
			FChunkSurfaceData Surface;
			UVoxelScatterManager::ExtractChunkSurfacePoints(false, Chunks[Coord], Coord, Grid.ChunkOrigin(Coord), Grid.ChunkSize, Grid.VoxelSize,
				Grid.VoxelSize, {}, Context, Surface);
			Out.Append(Surface.SurfacePoints);
		}
		return Out;
	}

	/** Whether two lists hold the same points in the same order, every field the extraction sets */
	bool SamePoints(const TArray<FVoxelSurfacePoint>& A, const TArray<FVoxelSurfacePoint>& B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			const FVoxelSurfacePoint& P = A[Index];
			const FVoxelSurfacePoint& Q = B[Index];
			if (P.Position != Q.Position || P.Normal != Q.Normal || P.MaterialID != Q.MaterialID || P.BiomeID != Q.BiomeID || P.FaceType != Q.FaceType
				|| P.AmbientOcclusion != Q.AmbientOcclusion || P.bIsUnderground != Q.bIsUnderground || P.bIsUnderwater != Q.bIsUnderwater
				|| P.bIsUnderRelief != Q.bIsUnderRelief || P.SlopeAngle != Q.SlopeAngle || P.LocalUp != Q.LocalUp || P.SpawnWeight != Q.SpawnWeight)
			{
				return false;
			}
		}
		return true;
	}

	/** What the ring left of its twin's points */
	struct FRingCheck
	{
		/** The twin's points: all, those on the ground inside the ring, those under the ground inside it */
		int32 TwinPoints = 0;
		int32 TwinGroundInRing = 0;
		int32 TwinUndergroundInRing = 0;
		/** With the ring: all, those on the ground inside it, and the twin's points it should keep that are missing */
		int32 Points = 0;
		int32 GroundInRing = 0;
		int32 KeptMissing = 0;
	};

	FIntVector PointKey(const FVoxelSurfacePoint& Point)
	{
		return FIntVector(FMath::RoundToInt32(Point.Position.X * 4.0), FMath::RoundToInt32(Point.Position.Y * 4.0), FMath::RoundToInt32(Point.Position.Z * 4.0));
	}

	/** Whether a point lies within Radius, in XY, of one of the clear segments (inside a capsule) */
	bool InCapsules(const FVoxelSurfacePoint& Point, const TArray<FScatterEntranceClearSegment>& Segments, double Radius)
	{
		const FVector2D Position(Point.Position.X, Point.Position.Y);
		for (const FScatterEntranceClearSegment& Segment : Segments)
		{
			if (Segment.DistSquaredTo(Position) < Radius * Radius)
			{
				return true;
			}
		}
		return false;
	}

	/** The twin's points and the clear area's, compared against the capsules of the segments the gathers found */
	FRingCheck Compare(const TArray<FVoxelSurfacePoint>& Twin, const TArray<FVoxelSurfacePoint>& Ring, const TArray<FScatterEntranceClearSegment>& Segments, double Radius)
	{
		const auto InRing = [&Segments, Radius](const FVoxelSurfacePoint& Point)
		{
			return InCapsules(Point, Segments, Radius);
		};
		FRingCheck Check;
		Check.TwinPoints = Twin.Num();
		Check.Points = Ring.Num();
		TSet<FIntVector> Kept;
		for (const FVoxelSurfacePoint& Point : Ring)
		{
			Kept.Add(PointKey(Point));
			Check.GroundInRing += (!Point.bIsUnderground && InRing(Point)) ? 1 : 0;
		}
		for (const FVoxelSurfacePoint& Point : Twin)
		{
			if (InRing(Point))
			{
				if (!Point.bIsUnderground)
				{
					++Check.TwinGroundInRing;
					continue;
				}
				++Check.TwinUndergroundInRing;
			}
			Check.KeptMissing += Kept.Contains(PointKey(Point)) ? 0 : 1;
		}
		return Check;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterCaveEntranceClearRingTest,
	"VoxelWorlds.Scatter.CaveEntrances.ClearRing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterCaveEntranceClearRingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterEntranceTestUtils;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelCaveConfiguration* Caves = Held.Config->CaveConfiguration;
	// A ring wider than the default: a tube's first segment runs from the mouth lifted by its radius, so its rows reach every
	// chunk within the radius and four voxels of the mouth (500 here), and a ring of 600 meets a chunk no row reaches by a
	// strip of a voxel at most
	const float Radius = 1500.0f;
	Caves->Entrances.ClearRadius = Radius;
	FStoreWorld S(MoveTemp(Held));
	const TSharedPtr<FVoxelCaveEntrances> Store = S.Store;
	// The twin: the same world at ClearRadius 0, its store holding the same cells
	Caves->Entrances.ClearRadius = 0.0f;
	const TSharedPtr<FVoxelCaveEntrances> TwinStore = FVoxelCaveEntrances::Create(S.Config());
	Caves->Entrances.ClearRadius = Radius;
	if (!TestTrue(TEXT("the entrance world has a store"), Store.IsValid() && TwinStore.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("the store holds the ring's radius"), Store->GetSettings().ClearRadius, Radius);
	TestEqual(TEXT("the twin's store holds none"), TwinStore->GetSettings().ClearRadius, 0.0f);

	// The window's cells, stored in both
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
	StoreAll(*Store, Cells);
	StoreAll(*TwinStore, Cells);
	const FGrid Grid(S.Config());

	// The first site, in the window's order, whose mouth's ring reaches a neighbour chunk (by more than two voxels) that no
	// tube row reaches
	const FVoxelCaveEntranceSite* Site = nullptr;
	FIntVector MouthChunk = FIntVector::ZeroValue;
	FIntVector Neighbour = FIntVector::ZeroValue;
	int32 Near = 0;
	int32 Reached = 0;
	for (const FCellRef& Cell : Cells)
	{
		if (!Cell->bHasSite || Site)
		{
			continue;
		}
		const FIntVector Chunk = Grid.ChunkOfPosition(Cell->Site.Mouth);
		const FVector2D Mouth(Cell->Site.Mouth.X, Cell->Site.Mouth.Y);
		for (int32 DY = -1; DY <= 1 && !Site; ++DY)
		{
			for (int32 DX = -1; DX <= 1 && !Site; ++DX)
			{
				if (DX == 0 && DY == 0)
				{
					continue;
				}
				const FIntVector Candidate = Chunk + FIntVector(DX, DY, 0);
				const FBox Box = Grid.ChunkBox(Candidate);
				const FBox2D Columns(FVector2D(Box.Min.X, Box.Min.Y), FVector2D(Box.Max.X, Box.Max.Y));
				if (Columns.ComputeSquaredDistanceToPoint(Mouth) >= FMath::Square(Radius - 2.0 * Grid.VoxelSize))
				{
					continue;
				}
				EnsureCells(S.Context, *Store, Box.ExpandBy(FVector(2.0 * Grid.VoxelSize, 2.0 * Grid.VoxelSize, 0.0)));
				++Near;
				if (RowsReach(*Store, Grid, Candidate))
				{
					++Reached;
				}
				else
				{
					Site = &Cell->Site;
					MouthChunk = Chunk;
					Neighbour = Candidate;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[EntranceRing] %d sites in %d cells; %d neighbour chunks within the ring looked at up to the one chosen, %d of them reached by rows"),
		CountSites(Cells), Cells.Num(), Near, Reached));
	if (!TestNotNull(TEXT("a site's ring reaches a neighbour chunk no tube row reaches"), Site))
	{
		return false;
	}
	const FVector2D Mouth(Site->Mouth.X, Site->Mouth.Y);
	TestTrue(TEXT("the tube's rows reach the mouth's chunk"), RowsReach(*Store, Grid, MouthChunk));

	// The stacks: the mouth's chunk layer and the layers over and under it, in the mouth's column and the neighbour's
	TArray<FIntVector> MouthStack;
	TArray<FIntVector> NeighbourStack;
	for (int32 DZ = -1; DZ <= 1; ++DZ)
	{
		MouthStack.Add(MouthChunk + FIntVector(0, 0, DZ));
		NeighbourStack.Add(Neighbour + FIntVector(0, 0, DZ));
	}
	TArray<FIntVector> Coords = MouthStack;
	Coords.Append(NeighbourStack);
	FChunks Chunks;
	FChunks Unused;
	GeneratePairs(S, Store, S.Context, Coords, Chunks, Unused, TFunction<void(FVoxelNoiseGenerationRequest&)>(), false);

	for (const bool bNeighbour : { false, true })
	{
		const TArray<FIntVector>& Stack = bNeighbour ? NeighbourStack : MouthStack;
		const TCHAR* Name = bNeighbour ? TEXT("the neighbour chunk no row reaches") : TEXT("the mouth's chunk");

		// No gather (the context before the ring), a gather with no store, and the twin's
		const TArray<FVoxelSurfacePoint> Plain = ExtractStack(Grid, Chunks, Stack, [&](const FIntVector& Coord)
		{
			return MakeContext(S, Store, Grid, Coord);
		});
		bool bAbsentMouths = false;
		const TArray<FVoxelSurfacePoint> Absent = ExtractStack(Grid, Chunks, Stack, [&](const FIntVector& Coord)
		{
			FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
			bAbsentMouths |= Context.GatherEntranceMouths(nullptr, Grid.ChunkBox(Coord));
			return Context;
		});
		bool bTwinMouths = false;
		const TArray<FVoxelSurfacePoint> Twin = ExtractStack(Grid, Chunks, Stack, [&](const FIntVector& Coord)
		{
			FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
			bTwinMouths |= Context.GatherEntranceMouths(TwinStore.Get(), Grid.ChunkBox(Coord));
			return Context;
		});
		bool bRingMouth = true;
		TArray<FScatterEntranceClearSegment> Segments;
		const TArray<FVoxelSurfacePoint> Ring = ExtractStack(Grid, Chunks, Stack, [&](const FIntVector& Coord)
		{
			FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
			Context.GatherEntranceMouths(Store.Get(), Grid.ChunkBox(Coord));
			bRingMouth &= Context.EntranceClearSegments.ContainsByPredicate([&Mouth](const FScatterEntranceClearSegment& Segment) { return Segment.A == Mouth; })
				&& Context.EntranceClearRadius == Radius;
			for (const FScatterEntranceClearSegment& Segment : Context.EntranceClearSegments)
			{
				Segments.AddUnique(Segment);
			}
			return Context;
		});
		TestFalse(FString::Printf(TEXT("%s: a gather with no store finds no mouth"), Name), bAbsentMouths);
		TestFalse(FString::Printf(TEXT("%s: a gather at ClearRadius 0 finds no mouth"), Name), bTwinMouths);
		TestTrue(FString::Printf(TEXT("%s: the gather finds the mouth for every chunk of the stack"), Name), bRingMouth);
		TestTrue(FString::Printf(TEXT("%s: a gather with no store extracts the points with no gather, point for point"), Name), SamePoints(Plain, Absent));
		TestTrue(FString::Printf(TEXT("%s: the twin at ClearRadius 0 extracts the points with no gather, point for point"), Name), SamePoints(Plain, Twin));

		const FRingCheck Check = Compare(Twin, Ring, Segments, Radius);
		AddInfo(FString::Printf(TEXT("[EntranceRing] %s: %d clear segments; %d points at ClearRadius 0, %d on the ground inside %.0f of a segment, %d under the ground inside it; %d with the clear area, %d on the ground inside it; %d of the points to keep missing"),
			Name, Segments.Num(), Check.TwinPoints, Check.TwinGroundInRing, Radius, Check.TwinUndergroundInRing, Check.Points, Check.GroundInRing, Check.KeptMissing));
		TestTrue(FString::Printf(TEXT("%s: without the ring points lie on the ground inside it (non-vacuous)"), Name), Check.TwinGroundInRing > 0);
		TestTrue(FString::Printf(TEXT("%s: points lie under the ground inside the ring (non-vacuous)"), Name), Check.TwinUndergroundInRing > 0);
		TestEqual(FString::Printf(TEXT("%s: no surface point on the ground inside the ring"), Name), Check.GroundInRing, 0);
		TestEqual(FString::Printf(TEXT("%s: the points removed are the ones on the ground inside the ring"), Name), Check.Points, Check.TwinPoints - Check.TwinGroundInRing);
		TestEqual(FString::Printf(TEXT("%s: every point outside the ring, and under the ground inside it, is kept"), Name), Check.KeptMissing, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterCaveEntranceClearCapsuleTest,
	"VoxelWorlds.Scatter.CaveEntrances.ClearCapsule",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterCaveEntranceClearCapsuleTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterEntranceTestUtils;
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelCaveConfiguration* Caves = Held.Config->CaveConfiguration;
	// The default radius, under ScatterEntranceClearLength: ground within it of the segment's far end and further than it
	// from the mouth exists, and the old disc about the mouth kept it
	const float Radius = 600.0f;
	Caves->Entrances.ClearRadius = Radius;
	FStoreWorld S(MoveTemp(Held));
	const TSharedPtr<FVoxelCaveEntrances> Store = S.Store;
	Caves->Entrances.ClearRadius = 0.0f;
	const TSharedPtr<FVoxelCaveEntrances> TwinStore = FVoxelCaveEntrances::Create(S.Config());
	Caves->Entrances.ClearRadius = Radius;
	if (!TestTrue(TEXT("the entrance world has a store"), Store.IsValid() && TwinStore.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("the clear length is under the radius's reach of the far end (non-vacuous)"), ScatterEntranceClearLength > Radius);
	const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
	StoreAll(*Store, Cells);
	StoreAll(*TwinStore, Cells);
	const FGrid Grid(S.Config());

	// The first site, in the window's order, whose tube's first step leaves the mouth in XY; its segment's far end computed
	// here from the site, apart from FScatterEntranceClearSegment::FromSite
	const FVoxelCaveEntranceSite* Site = nullptr;
	FVector2D A = FVector2D::ZeroVector;
	FVector2D B = FVector2D::ZeroVector;
	for (const FCellRef& Cell : Cells)
	{
		if (!Cell->bHasSite || Cell->Site.Points.Num() < 2)
		{
			continue;
		}
		const FVector Step = Cell->Site.Points[1] - Cell->Site.Points[0];
		const FVector2D Heading(Step.X, Step.Y);
		if (Heading.Size() < 1.0)
		{
			continue;
		}
		Site = &Cell->Site;
		A = FVector2D(Site->Mouth.X, Site->Mouth.Y);
		B = A + Heading.GetSafeNormal() * static_cast<double>(ScatterEntranceClearLength);
		break;
	}
	if (!TestNotNull(TEXT("a site's tube leaves its mouth in XY"), Site))
	{
		return false;
	}
	AddInfo(FString::Printf(TEXT("[EntranceCapsule] %d sites in %d cells; the site at (%.0f, %.0f), its segment's far end at (%.0f, %.0f)"),
		CountSites(Cells), Cells.Num(), A.X, A.Y, B.X, B.Y));
	const auto IsSiteSegment = [&A](const FScatterEntranceClearSegment& Segment) { return Segment.A == A; };

	// The gather alone, on small boxes: one about the far end (further than the radius from the mouth) finds the site's
	// segment with that far end; one past the far end by more than the radius does not find it
	{
		const double Half = 50.0;
		const FVector2D Past = B + (B - A).GetSafeNormal() * (Radius + 2.0 * Half);
		FScatterExtractionContext Near;
		Near.GatherEntranceMouths(Store.Get(), FBox(FVector(B.X - Half, B.Y - Half, 0.0), FVector(B.X + Half, B.Y + Half, 1.0)));
		const FScatterEntranceClearSegment* Found = Near.EntranceClearSegments.FindByPredicate(IsSiteSegment);
		TestNotNull(TEXT("a box about the far end, further than the radius from the mouth, gathers the site's segment"), Found);
		TestTrue(TEXT("... with its far end ScatterEntranceClearLength along the tube's first step"), Found && Found->B.Equals(B, 0.01));
		FScatterExtractionContext Far;
		Far.GatherEntranceMouths(Store.Get(), FBox(FVector(Past.X - Half, Past.Y - Half, 0.0), FVector(Past.X + Half, Past.Y + Half, 1.0)));
		TestFalse(TEXT("a box past the far end by more than the radius does not gather it"), Far.EntranceClearSegments.ContainsByPredicate(IsSiteSegment));
	}

	// The chunks whose columns meet the segment's box grown by the radius and 700 more, in the mouth's chunk layer and the
	// layers over and under it
	FBox2D Area(ForceInit);
	Area += A;
	Area += B;
	Area = Area.ExpandBy(static_cast<double>(Radius) + 700.0);
	const int32 MouthLayer = Grid.ChunkOfPosition(Site->Mouth).Z;
	const FIntVector Low = Grid.ChunkOfPosition(FVector(Area.Min.X, Area.Min.Y, Site->Mouth.Z));
	const FIntVector High = Grid.ChunkOfPosition(FVector(Area.Max.X, Area.Max.Y, Site->Mouth.Z));
	TArray<FIntVector> Coords;
	for (int32 Y = Low.Y; Y <= High.Y; ++Y)
	{
		for (int32 X = Low.X; X <= High.X; ++X)
		{
			for (int32 DZ = -1; DZ <= 1; ++DZ)
			{
				Coords.Add(FIntVector(X, Y, MouthLayer + DZ));
			}
		}
	}
	FChunks Chunks;
	FChunks Unused;
	GeneratePairs(S, Store, S.Context, Coords, Chunks, Unused, TFunction<void(FVoxelNoiseGenerationRequest&)>(), false);

	// No gather, a gather with no store, the twin (ClearRadius 0) and the clear area
	const TArray<FVoxelSurfacePoint> Plain = ExtractStack(Grid, Chunks, Coords, [&](const FIntVector& Coord)
	{
		return MakeContext(S, Store, Grid, Coord);
	});
	bool bAbsentFound = false;
	const TArray<FVoxelSurfacePoint> Absent = ExtractStack(Grid, Chunks, Coords, [&](const FIntVector& Coord)
	{
		FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
		bAbsentFound |= Context.GatherEntranceMouths(nullptr, Grid.ChunkBox(Coord));
		return Context;
	});
	bool bTwinFound = false;
	const TArray<FVoxelSurfacePoint> Twin = ExtractStack(Grid, Chunks, Coords, [&](const FIntVector& Coord)
	{
		FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
		bTwinFound |= Context.GatherEntranceMouths(TwinStore.Get(), Grid.ChunkBox(Coord));
		return Context;
	});
	TArray<FScatterEntranceClearSegment> Segments;
	const TArray<FVoxelSurfacePoint> Clear = ExtractStack(Grid, Chunks, Coords, [&](const FIntVector& Coord)
	{
		FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
		Context.GatherEntranceMouths(Store.Get(), Grid.ChunkBox(Coord));
		for (const FScatterEntranceClearSegment& Segment : Context.EntranceClearSegments)
		{
			Segments.AddUnique(Segment);
		}
		return Context;
	});
	TestFalse(TEXT("a gather with no store finds no segment"), bAbsentFound);
	TestFalse(TEXT("a gather at ClearRadius 0 finds no segment"), bTwinFound);
	TestTrue(TEXT("a gather with no store extracts the points with no gather, point for point"), SamePoints(Plain, Absent));
	TestTrue(TEXT("the twin at ClearRadius 0 (entrances' clear area off) extracts the points with no gather, point for point"), SamePoints(Plain, Twin));
	const FScatterEntranceClearSegment* Own = Segments.FindByPredicate(IsSiteSegment);
	TestNotNull(TEXT("the chunks' gathers find the site's segment"), Own);
	TestTrue(TEXT("... with its far end ScatterEntranceClearLength along the tube's first step"), Own && Own->B.Equals(B, 0.01));

	// The capsules of every segment the gathers found: exactly the ground inside them removed
	const FRingCheck Check = Compare(Twin, Clear, Segments, Radius);
	TestEqual(TEXT("no surface point on the ground inside a capsule"), Check.GroundInRing, 0);
	TestEqual(TEXT("the points removed are the ones on the ground inside a capsule"), Check.Points, Check.TwinPoints - Check.TwinGroundInRing);
	TestEqual(TEXT("every point outside the capsules, and under the ground inside them, is kept"), Check.KeptMissing, 0);

	// The site's own capsule, from the far end computed here: the ground within the radius of the far end and further than
	// it from the mouth (the old disc kept it) is removed; the ground past the far end by more than the radius, outside
	// every other site's capsule, is kept
	TSet<FIntVector> Kept;
	for (const FVoxelSurfacePoint& Point : Clear)
	{
		Kept.Add(PointKey(Point));
	}
	TArray<FScatterEntranceClearSegment> Others = Segments;
	Others.RemoveAll(IsSiteSegment);
	const FVector2D Direction = (B - A).GetSafeNormal();
	int32 NearFarEnd = 0;
	int32 NearFarEndKept = 0;
	int32 PastFarEnd = 0;
	int32 PastFarEndMissing = 0;
	for (const FVoxelSurfacePoint& Point : Twin)
	{
		if (Point.bIsUnderground)
		{
			continue;
		}
		const FVector2D P(Point.Position.X, Point.Position.Y);
		const bool bKept = Kept.Contains(PointKey(Point));
		if (FVector2D::DistSquared(P, B) < FMath::Square(Radius) && FVector2D::DistSquared(P, A) >= FMath::Square(Radius))
		{
			++NearFarEnd;
			NearFarEndKept += bKept ? 1 : 0;
		}
		else if (FVector2D::DotProduct(P - B, Direction) > 0.0 && FVector2D::DistSquared(P, B) > FMath::Square(Radius) && !InCapsules(Point, Others, Radius))
		{
			++PastFarEnd;
			PastFarEndMissing += bKept ? 0 : 1;
		}
	}
	AddInfo(FString::Printf(TEXT("[EntranceCapsule] %d chunks, %d segments; %d points at ClearRadius 0, %d with the clear area; %d on the ground near the far end and not the mouth (%d kept), %d past the far end (%d missing)"),
		Coords.Num(), Segments.Num(), Check.TwinPoints, Check.Points, NearFarEnd, NearFarEndKept, PastFarEnd, PastFarEndMissing));
	TestTrue(TEXT("ground lies within the radius of the far end and further than it from the mouth (non-vacuous)"), NearFarEnd > 0);
	TestEqual(TEXT("that ground, which the disc about the mouth kept, is removed"), NearFarEndKept, 0);
	TestTrue(TEXT("ground lies past the far end by more than the radius (non-vacuous)"), PastFarEnd > 0);
	TestEqual(TEXT("that ground is kept"), PastFarEndMissing, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterCaveEntranceClearRadiusSettingTest,
	"VoxelWorlds.Scatter.CaveEntrances.ClearRadiusSetting",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterCaveEntranceClearRadiusSettingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	const FVoxelCaveEntranceSettings Defaults;
	TestEqual(TEXT("ClearRadius is 600 by default"), Defaults.ClearRadius, 600.0f);
	TestEqual(TEXT("the default is inside its range"), Defaults.Sanitized(75.0f).ClearRadius, 600.0f);
	FVoxelCaveEntranceSettings Odd;
	Odd.ClearRadius = -50.0f;
	TestEqual(TEXT("ClearRadius -50 is held to 0"), Odd.Sanitized(75.0f).ClearRadius, 0.0f);
	Odd.ClearRadius = 0.0f;
	TestEqual(TEXT("ClearRadius 0 (no ring) stays 0"), Odd.Sanitized(75.0f).ClearRadius, 0.0f);
	Odd.ClearRadius = 5000.0f;
	TestEqual(TEXT("ClearRadius 5000 is held to 3000"), Odd.Sanitized(75.0f).ClearRadius, 3000.0f);

	// No wider than the longest tunnel, as held, less the capsule's length (ScatterEntranceClearLength, 800): the store's
	// cells about a chunk hold the mouths within the longest tunnel of it, and the capsule reaches its radius past its
	// segment's far end (G441)
	FVoxelCaveEntranceSettings Short;
	Short.MaxLength = 1000.0f;
	Short.ClearRadius = 600.0f;
	TestEqual(TEXT("ClearRadius 600 with MaxLength 1000 is held to 200"), Short.Sanitized(75.0f).ClearRadius, 200.0f);
	Short.ClearRadius = 2000.0f;
	TestEqual(TEXT("ClearRadius 2000 with MaxLength 1000 is held to MaxLength - ScatterEntranceClearLength (the 800 of VoxelCaveConfiguration.cpp is the constant)"),
		Short.Sanitized(75.0f).ClearRadius, Short.MaxLength - ScatterEntranceClearLength);
	Short.ClearRadius = 150.0f;
	TestEqual(TEXT("ClearRadius 150 with MaxLength 1000 stays 150"), Short.Sanitized(75.0f).ClearRadius, 150.0f);
	Short.MaxLength = 100.0f;
	Short.ClearRadius = 2000.0f;
	TestEqual(TEXT("MaxLength 100 is held to 600 first, and ClearRadius to at least 0 under it"), Short.Sanitized(75.0f).ClearRadius, 0.0f);
	FVoxelCaveEntranceSettings Long;
	Long.MaxLength = 3500.0f;
	Long.ClearRadius = 3000.0f;
	TestEqual(TEXT("ClearRadius 3000 with MaxLength 3500 is held to 2700"), Long.Sanitized(75.0f).ClearRadius, 2700.0f);
	TestTrue(TEXT("the defaults sanitise unchanged (MaxLength 20000, ClearRadius 600)"),
		Defaults.Sanitized(75.0f).ClearRadius == Defaults.ClearRadius && Defaults.Sanitized(75.0f).MaxLength == Defaults.MaxLength);

	// Not in the description
	FVoxelCaveEntranceSettings On;
	On.bEnableEntrances = true;
	FVoxelCaveEntranceSettings Wide = On;
	Wide.ClearRadius = 2000.0f;
	FVoxelCaveEntranceSettings None = On;
	None.ClearRadius = 0.0f;
	TestEqual(TEXT("a different ClearRadius describes alike"), Wide.Sanitized(75.0f).Describe(), On.Sanitized(75.0f).Describe());
	TestEqual(TEXT("... and no ring describes alike"), None.Sanitized(75.0f).Describe(), On.Sanitized(75.0f).Describe());
	TestFalse(TEXT("the description names no ring"), On.Sanitized(75.0f).Describe().Contains(TEXT("Clear")));

	// Not in the fingerprint: the entrance world's term and shape at two radii
	FHeldWorld Held = MakeEntranceWorld();
	UVoxelCaveConfiguration* Caves = Held.Config->CaveConfiguration;
	const FString Term = FVoxelCaveEntrances::GetFingerprintTerm(*Held.Config);
	const FString Shape = FVoxelWorldModeFactory::MakeFingerprint(*Held.Config).Shape;
	TestTrue(TEXT("the entrance world has the term"), Term.StartsWith(TEXT("CaveEntrances=3:")));
	for (const float Other : { 0.0f, 1500.0f, 3000.0f })
	{
		Caves->Entrances.ClearRadius = Other;
		TestEqual(FString::Printf(TEXT("ClearRadius %.0f leaves the entrance term"), Other), FVoxelCaveEntrances::GetFingerprintTerm(*Held.Config), Term);
		TestEqual(FString::Printf(TEXT("ClearRadius %.0f leaves the fingerprint's shape"), Other), FVoxelWorldModeFactory::MakeFingerprint(*Held.Config).Shape, Shape);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
