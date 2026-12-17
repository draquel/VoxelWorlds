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
// Scatter's clear ring about a cave entrance's mouth (G396; Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6.1).
//
// - Scatter.CaveEntrances.ClearRing: on the entrance world (MakeEntranceWorld) at a ClearRadius of 1500 with its cells
//   stored, a site whose mouth lies within the ring of a neighbour chunk that no tube row reaches. The chunks of the
//   mouth's column and of that neighbour's (the mouth's chunk layer and the layers over and under it) are generated with
//   the store and extracted with the context the scatter manager makes (the store where rows reach the chunk, the mouths
//   gathered by FScatterExtractionContext::GatherEntranceMouths). With the ring no surface point on the ground lies within
//   ClearRadius of the mouth in XY, in either chunk; every other point, the ones under the ground inside the ring
//   included, is the twin's (the same world at ClearRadius 0). The twin, a gather with no store and no gather at all
//   extract the same points, point for point.
// - Scatter.CaveEntrances.ClearRadiusSetting: ClearRadius's default and range (held to MaxLength, as held, too), and that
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

	FRingCheck Compare(const TArray<FVoxelSurfacePoint>& Twin, const TArray<FVoxelSurfacePoint>& Ring, const FVector2D& Mouth, double Radius)
	{
		const auto InRing = [&Mouth, Radius](const FVoxelSurfacePoint& Point)
		{
			return FVector2D::DistSquared(FVector2D(Point.Position.X, Point.Position.Y), Mouth) < Radius * Radius;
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
		const TArray<FVoxelSurfacePoint> Ring = ExtractStack(Grid, Chunks, Stack, [&](const FIntVector& Coord)
		{
			FScatterExtractionContext Context = MakeContext(S, Store, Grid, Coord);
			Context.GatherEntranceMouths(Store.Get(), Grid.ChunkBox(Coord));
			bRingMouth &= Context.EntranceMouths.Contains(Mouth) && Context.EntranceClearRadius == Radius;
			return Context;
		});
		TestFalse(FString::Printf(TEXT("%s: a gather with no store finds no mouth"), Name), bAbsentMouths);
		TestFalse(FString::Printf(TEXT("%s: a gather at ClearRadius 0 finds no mouth"), Name), bTwinMouths);
		TestTrue(FString::Printf(TEXT("%s: the gather finds the mouth for every chunk of the stack"), Name), bRingMouth);
		TestTrue(FString::Printf(TEXT("%s: a gather with no store extracts the points with no gather, point for point"), Name), SamePoints(Plain, Absent));
		TestTrue(FString::Printf(TEXT("%s: the twin at ClearRadius 0 extracts the points with no gather, point for point"), Name), SamePoints(Plain, Twin));

		const FRingCheck Check = Compare(Twin, Ring, Mouth, Radius);
		AddInfo(FString::Printf(TEXT("[EntranceRing] %s: %d points at ClearRadius 0, %d on the ground inside %.0f of the mouth, %d under the ground inside it; %d with the ring, %d on the ground inside it; %d of the points to keep missing"),
			Name, Check.TwinPoints, Check.TwinGroundInRing, Radius, Check.TwinUndergroundInRing, Check.Points, Check.GroundInRing, Check.KeptMissing));
		TestTrue(FString::Printf(TEXT("%s: without the ring points lie on the ground inside it (non-vacuous)"), Name), Check.TwinGroundInRing > 0);
		TestTrue(FString::Printf(TEXT("%s: points lie under the ground inside the ring (non-vacuous)"), Name), Check.TwinUndergroundInRing > 0);
		TestEqual(FString::Printf(TEXT("%s: no surface point on the ground inside the ring"), Name), Check.GroundInRing, 0);
		TestEqual(FString::Printf(TEXT("%s: the points removed are the ones on the ground inside the ring"), Name), Check.Points, Check.TwinPoints - Check.TwinGroundInRing);
		TestEqual(FString::Printf(TEXT("%s: every point outside the ring, and under the ground inside it, is kept"), Name), Check.KeptMissing, 0);
	}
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

	// No wider than the longest tunnel, as held: the store's cells about a chunk hold the mouths within it
	FVoxelCaveEntranceSettings Short;
	Short.MaxLength = 1000.0f;
	Short.ClearRadius = 2000.0f;
	TestEqual(TEXT("ClearRadius 2000 with MaxLength 1000 is held to 1000"), Short.Sanitized(75.0f).ClearRadius, 1000.0f);
	Short.ClearRadius = 800.0f;
	TestEqual(TEXT("ClearRadius 800 with MaxLength 1000 stays 800"), Short.Sanitized(75.0f).ClearRadius, 800.0f);
	Short.MaxLength = 100.0f;
	Short.ClearRadius = 2000.0f;
	TestEqual(TEXT("MaxLength 100 is held to 600 first, and ClearRadius 2000 to that"), Short.Sanitized(75.0f).ClearRadius, 600.0f);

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
	TestTrue(TEXT("the entrance world has the term"), Term.StartsWith(TEXT("CaveEntrances=2:")));
	for (const float Other : { 0.0f, 1500.0f, 3000.0f })
	{
		Caves->Entrances.ClearRadius = Other;
		TestEqual(FString::Printf(TEXT("ClearRadius %.0f leaves the entrance term"), Other), FVoxelCaveEntrances::GetFingerprintTerm(*Held.Config), Term);
		TestEqual(FString::Printf(TEXT("ClearRadius %.0f leaves the fingerprint's shape"), Other), FVoxelWorldModeFactory::MakeFingerprint(*Held.Config).Shape, Shape);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
