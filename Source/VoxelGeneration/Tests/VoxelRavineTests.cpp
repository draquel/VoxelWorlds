// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Async/ParallelFor.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Ravines on the valley network (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.5; D226, D237).
//
// - Generation.Ravines.Fingerprint: a valley world with ravines off has the fingerprint string it had (the valleys' term
//   and nothing more); with them on it gains a term of its own and the valleys' term does not move; each ravine setting
//   moves the term; a planet ignores ravines and has no term.
// - Generation.Ravines.Settings: Sanitize holds each ravine setting in its range; the description is empty with
//   ravines off.
// - Generation.Ravines.PlanetWarns: a planet whose valleys have ravines on has one settings warning; a plane has none.
// - Generation.Ravines.Off: with ravines off a network has no ravine tile, row or piece, and its valley tiles are the
//   ones a network with ravines on has, bit for bit; a planet with ravines on has none either.
// - Generation.Ravines.Rules: over every kept ravine of 6 x 6 tiles of the made hills (at a density of 0.5, at 1, and
//   with no valley at all): its seed is eligible; its pieces chain with one floor half width and one outer half width
//   in the settings' ranges; its floor never rises and never lies under the sea's level plus MinFloorHeight; its head
//   tapers from 0; it is long and deep enough; its end's ground lies at or under its floor, and so does every sample
//   on to the path's lowest ground; no piece starts on a valley's floor; each tile's seeds are its kept and dropped.
// - Generation.Ravines.Regions: the same ravines from tiles of 8 cells and of 4, bit for bit; a tile asked for from
//   four threads at once is one kept tile, the one built alone; the gather finds every piece that reaches a box.
// - Generation.Ravines.Seeds: the seeds are exactly the eligible nodes the seed's hash picks at the density, and each
//   ravine's depth and floor half width are the lerps of their hashes.
// ---------------------------------------------------------------------------

namespace VoxelValleyNetworkPrivate
{
	/** The network's hash of a cell and a seed (VoxelValleyNetwork.cpp) */
	uint32 HashCell(int32 X, int32 Y, int32 Seed);
}

namespace VoxelRavineTest
{
	/** The text of a valley world's default settings as the base build describes them: pinned, so a change of the format fails here */
	static const TCHAR* DefaultValleyDescription = TEXT("lattice=35000.000,0.7000,200.000;breach=6;drainage=4,3,40;shape=0.2000,300.000,4000.000,12000.000,12000.000,30000.000;river=450.000,1500.000,0.8000,2");

	/** @return The ravine term's text of the settings on a plane world */
	static FString RavineTermOf(const FVoxelValleySettings& Settings)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
		Valleys->Settings = Settings;
		Config->ValleyConfiguration = Valleys;
		return FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineFingerprintTest,
	"VoxelWorlds.Generation.Ravines.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineFingerprintTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
	Config->ValleyConfiguration = Valleys;

	// Ravines off (the default): the valleys' term is the one the base build gives, and there is no other
	TestEqual(TEXT("the default valley description is the base build's"), Valleys->Settings.DescribeGeneration(), FString(VoxelRavineTest::DefaultValleyDescription));
	const FString ValleyTerm = FString::Printf(TEXT("Valleys=3:%08X"), FCrc::StrCrc32(VoxelRavineTest::DefaultValleyDescription));
	TestEqual(TEXT("the valleys' term is Valleys=3 and the hash of that text"), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	TestTrue(TEXT("ravines are off by default"), !Valleys->Settings.bEnableRavines);
	TestTrue(TEXT("... so the ravine term is empty"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	TestTrue(TEXT("... and the description is empty"), Valleys->Settings.DescribeRavines().IsEmpty());
	const FVoxelWorldFingerprint Off = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestFalse(TEXT("the shape has no ravine term"), Off.Shape.Contains(TEXT("Ravines")));
	TestTrue(TEXT("... and holds the valleys' term"), Off.Shape.Contains(ValleyTerm));

	// Ravines on: a term of their own after the valleys', and the valleys' term does not move
	Valleys->Settings.bEnableRavines = true;
	const FString RavineTerm = FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config);
	TestTrue(TEXT("the ravine term starts Ravines=1:"), RavineTerm.StartsWith(TEXT("Ravines=1:")));
	TestEqual(TEXT("the valleys' term is unchanged"), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("the shape holds the ravine term"), On.Shape.Contains(RavineTerm));
	TestTrue(TEXT("... after the valleys' term"), On.Shape.Find(RavineTerm) > On.Shape.Find(ValleyTerm));
	TestFalse(TEXT("... so a save made without ravines is refused"), On.Matches(Off));
	TestEqual(TEXT("... and the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);

	// Each of the twelve other settings moves the ravine term and not the valleys'
	const FVoxelValleySettings Base = Valleys->Settings;
	struct FChange
	{
		const TCHAR* Name;
		TFunction<void(FVoxelValleySettings&)> Apply;
	};
	const FChange Changes[] = {
		{ TEXT("RavineDensity"), [](FVoxelValleySettings& S) { S.RavineDensity = 0.3f; } },
		{ TEXT("RavineDepthMin"), [](FVoxelValleySettings& S) { S.RavineDepthMin = 2500.0f; } },
		{ TEXT("RavineDepthMax"), [](FVoxelValleySettings& S) { S.RavineDepthMax = 4500.0f; } },
		{ TEXT("RavineFloorHalfWidthMin"), [](FVoxelValleySettings& S) { S.RavineFloorHalfWidthMin = 450.0f; } },
		{ TEXT("RavineFloorHalfWidthMax"), [](FVoxelValleySettings& S) { S.RavineFloorHalfWidthMax = 850.0f; } },
		{ TEXT("RavineWallWidth"), [](FVoxelValleySettings& S) { S.RavineWallWidth = 600.0f; } },
		{ TEXT("RavineMaxLinks"), [](FVoxelValleySettings& S) { S.RavineMaxLinks = 3; } },
		{ TEXT("RavineRunMin"), [](FVoxelValleySettings& S) { S.RavineRunMin = 0.6f; } },
		{ TEXT("RavineRunMax"), [](FVoxelValleySettings& S) { S.RavineRunMax = 1.4f; } },
		{ TEXT("RavineMinCut"), [](FVoxelValleySettings& S) { S.RavineMinCut = 400.0f; } },
		{ TEXT("RavineWander"), [](FVoxelValleySettings& S) { S.RavineWander = 2500.0f; } },
		{ TEXT("RavineWanderLength"), [](FVoxelValleySettings& S) { S.RavineWanderLength = 16000.0f; } },
	};
	for (const FChange& Change : Changes)
	{
		Valleys->Settings = Base;
		Change.Apply(Valleys->Settings);
		TestNotEqual(FString::Printf(TEXT("%s moves the ravine term"), Change.Name), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config), RavineTerm);
		TestEqual(FString::Printf(TEXT("%s leaves the valleys' term"), Change.Name), FVoxelValleyNetwork::GetFingerprintTerm(*Config), ValleyTerm);
	}
	Valleys->Settings = Base;

	// An island has the term too; a planet ignores ravines and has none
	Config->WorldMode = EWorldMode::IslandBowl;
	TestEqual(TEXT("an island has the same term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config), RavineTerm);
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestTrue(TEXT("a planet with ravines on has no ravine term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	TestFalse(TEXT("... and none in its shape"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("Ravines")));
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->ValleyConfiguration = nullptr;
	TestTrue(TEXT("a world with no valleys has no ravine term"), FVoxelValleyNetwork::GetRavineFingerprintTerm(*Config).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineSettingsTest,
	"VoxelWorlds.Generation.Ravines.Settings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineSettingsTest::RunTest(const FString& Parameters)
{
	FVoxelValleySettings Defaults;
	Defaults.bEnableRavines = true;
	TestEqual(TEXT("the defaults are in range already"), FVoxelValleyNetwork::Sanitize(Defaults).DescribeRavines(), Defaults.DescribeRavines());

	FVoxelValleySettings S = Defaults;
	S.RavineDensity = -1.0f;
	TestEqual(TEXT("a density of -1 gives 0"), FVoxelValleyNetwork::Sanitize(S).RavineDensity, 0.0f);
	S.RavineDensity = 2.0f;
	TestEqual(TEXT("a density of 2 gives 1"), FVoxelValleyNetwork::Sanitize(S).RavineDensity, 1.0f);

	S = Defaults;
	S.RavineDepthMin = 4000.0f;
	S.RavineDepthMax = 2000.0f;
	FVoxelValleySettings Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a depth range given upside down: the max is the min"), Out.RavineDepthMax, 4000.0f);
	TestEqual(TEXT("... and the min stays"), Out.RavineDepthMin, 4000.0f);
	S.RavineDepthMin = 5.0f;
	TestEqual(TEXT("a depth under 100 gives 100"), FVoxelValleyNetwork::Sanitize(S).RavineDepthMin, 100.0f);

	S = Defaults;
	S.RavineWallWidth = 0.0f;
	TestEqual(TEXT("a wall width of 0 gives 50"), FVoxelValleyNetwork::Sanitize(S).RavineWallWidth, 50.0f);
	S.RavineWallWidth = S.CellSize;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a wall of one cell gives a quarter of a cell less 100"), Out.RavineWallWidth, S.CellSize * 0.25f - 100.0f);
	TestEqual(TEXT("... and the floor half width max then gives 100"), Out.RavineFloorHalfWidthMax, 100.0f);
	TestEqual(TEXT("... (min)"), Out.RavineFloorHalfWidthMin, 100.0f);

	S = Defaults;
	S.RavineMaxLinks = 0;
	TestEqual(TEXT("0 links gives 1"), FVoxelValleyNetwork::Sanitize(S).RavineMaxLinks, 1);
	S.RavineMaxLinks = 99;
	TestEqual(TEXT("99 links gives 6"), FVoxelValleyNetwork::Sanitize(S).RavineMaxLinks, 6);

	S = Defaults;
	S.RavineMaxLinks = 2;
	S.RavineRunMin = 3.0f;
	S.RavineRunMax = 1.0f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a run range (3, 1) with 2 links: the min is 2"), Out.RavineRunMin, 2.0f);
	TestEqual(TEXT("... and the max is 2"), Out.RavineRunMax, 2.0f);
	S.RavineRunMin = 0.0f;
	TestEqual(TEXT("a run of 0 gives a quarter of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineRunMin, 0.25f);

	S = Defaults;
	S.RavineMinCut = -5.0f;
	TestEqual(TEXT("a least cut under 0 gives 0"), FVoxelValleyNetwork::Sanitize(S).RavineMinCut, 0.0f);

	S = Defaults;
	S.RavineWander = S.CellSize;
	TestEqual(TEXT("a wander of one cell gives a quarter of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineWander, S.CellSize * 0.25f);
	S.RavineWander = -1.0f;
	TestEqual(TEXT("a wander under 0 gives 0 (the curve)"), FVoxelValleyNetwork::Sanitize(S).RavineWander, 0.0f);
	S = Defaults;
	S.RavineWanderLength = 1.0f;
	TestEqual(TEXT("a wander length under a sixth of a cell gives a sixth of a cell"), FVoxelValleyNetwork::Sanitize(S).RavineWanderLength, S.CellSize / 6.0f);

	S = Defaults;
	S.RavineFloorHalfWidthMax = S.CellSize * 0.5f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a floor half width of half a cell gives a quarter of a cell less the wall"), Out.RavineFloorHalfWidthMax, S.CellSize * 0.25f - S.RavineWallWidth);
	TestTrue(TEXT("... the floor and the wall stay within a quarter of a cell"), Out.RavineFloorHalfWidthMax + Out.RavineWallWidth <= S.CellSize * 0.25f + 0.01f);
	S.RavineFloorHalfWidthMin = 5.0f;
	S.RavineFloorHalfWidthMax = 5.0f;
	Out = FVoxelValleyNetwork::Sanitize(S);
	TestEqual(TEXT("a floor half width under 100 gives 100 (max)"), Out.RavineFloorHalfWidthMax, 100.0f);
	TestEqual(TEXT("... (min)"), Out.RavineFloorHalfWidthMin, 100.0f);

	// The description is empty with ravines off, whatever the other values, and not with them on
	S = Defaults;
	S.RavineDensity = 0.9f;
	S.RavineDepthMax = 9000.0f;
	S.bEnableRavines = false;
	TestTrue(TEXT("the description is empty with ravines off"), S.DescribeRavines().IsEmpty());
	S.bEnableRavines = true;
	TestTrue(TEXT("... the format with them on"), S.DescribeRavines().StartsWith(TEXT("ravines=0.9000;depth=2000.000,9000.000;floor=400.000,800.000;wall=500.000;links=4;run=0.5000,1.5000;cut=300.000;wander=2000.000,15000.000")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavinePlanetWarnsTest,
	"VoxelWorlds.Generation.Ravines.PlanetWarns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavinePlanetWarnsTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
	Config->ValleyConfiguration = Valleys;
	auto CountWarnings = [Config]()
	{
		int32 Count = 0;
		for (const FString& Warning : Config->GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("turns on ravines")) ? 1 : 0;
		}
		return Count;
	};

	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestEqual(TEXT("a planet with ravines off has no ravine warning"), CountWarnings(), 0);
	Valleys->Settings.bEnableRavines = true;
	TestEqual(TEXT("a planet with ravines on has the warning once"), CountWarnings(), 1);
	bool bText = false;
	for (const FString& Warning : Config->GetSettingsWarnings())
	{
		bText |= Warning == FString::Printf(TEXT("the valley configuration %s turns on ravines, but a planet ignores ravines: the terrain generates without them"), *Valleys->GetName());
	}
	TestTrue(TEXT("... in the words of the plan"), bText);

	Config->WorldMode = EWorldMode::InfinitePlane;
	TestEqual(TEXT("a plane has none"), CountWarnings(), 0);
	Config->WorldMode = EWorldMode::IslandBowl;
	TestEqual(TEXT("an island has none"), CountWarnings(), 0);
	return true;
}

namespace VoxelRavineTest
{
	/** The made ground of VoxelValleyNetworkTests.cpp: hills on ground falling 1 % toward the sea on both sides of X = 0 */
	double Hills(double X, double Y)
	{
		return 6000.0 - 0.01 * FMath::Abs(X) + 3000.0 * FMath::Sin(X / 80000.0) * FMath::Cos(Y / 65000.0) + 1500.0 * FMath::Sin((X - Y) / 31000.0);
	}

	/** The hills with a sea at 0, seed 1234 (VoxelValleyNetworkTests.cpp's ground) */
	FVoxelValleyGround MakeHillsGround()
	{
		FVoxelValleyGround Ground;
		Ground.Height = &Hills;
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.Seed = 1234;
		return Ground;
	}

	/** The default valley settings with ravines on at set B's values (D237) and a density */
	FVoxelValleySettings MakeRavineSettings(int32 TileCells, float Density)
	{
		FVoxelValleySettings Settings;
		Settings.TileCells = TileCells;
		Settings.bEnableRavines = true;
		Settings.RavineDensity = Density;
		Settings.RavineDepthMin = 2000.0f;
		Settings.RavineDepthMax = 4000.0f;
		Settings.RavineFloorHalfWidthMin = 400.0f;
		Settings.RavineFloorHalfWidthMax = 800.0f;
		Settings.RavineWallWidth = 500.0f;
		Settings.RavineMaxLinks = 4;
		Settings.RavineRunMin = 0.5f;
		Settings.RavineRunMax = 1.5f;
		Settings.RavineMinCut = 300.0f;
		return Settings;
	}

	/** A network on the made hills with ravines on at set B's values and a density */
	TSharedRef<FVoxelValleyNetwork> MakeRavineNetwork(int32 TileCells, float Density = 0.5f)
	{
		return MakeShared<FVoxelValleyNetwork>(MakeRavineSettings(TileCells, Density), MakeHillsGround());
	}

	/** The window the tests walk: cells [-24, 24) each way, 6 x 6 tiles of 8 */
	constexpr int32 WindowCells = 24;

	/** @return The tiles that cover the window */
	TArray<FIntPoint> WindowTiles(const FVoxelValleyNetwork& Network)
	{
		TArray<FIntPoint> Out;
		const FIntPoint Low = Network.TileOf(FIntPoint(-WindowCells, -WindowCells));
		const FIntPoint High = Network.TileOf(FIntPoint(WindowCells - 1, WindowCells - 1));
		for (int32 TY = Low.Y; TY <= High.Y; ++TY)
		{
			for (int32 TX = Low.X; TX <= High.X; ++TX)
			{
				Out.Add(FIntPoint(TX, TY));
			}
		}
		return Out;
	}

	/** @return Whether a node may seed a ravine: land, with a link, not a valley, its link not a breach step */
	bool IsEligible(const FVoxelValleyNode& Node)
	{
		return !Node.bSea && Node.bHasLink && !Node.bValley && !Node.bBreach;
	}

	/** @return A cell's hash with a salt as a fraction in [0, 1) */
	double Fraction(const FIntPoint& Cell, int32 Seed, uint32 Salt)
	{
		return (VoxelValleyNetworkPrivate::HashCell(Cell.X, Cell.Y, Seed ^ static_cast<int32>(Salt)) & 0xffffff) / 16777216.0;
	}

	/**
	 * The valley-carved ground at a point: the natural height through VoxelValleyCarve over the valley segments
	 * GatherSegments returns there, rows relative to an origin, the sea rule as ApplyToHeight's.
	 * @param OutWeight The greatest valley weight there
	 */
	double CarvedGroundAt(const FVoxelValleyNetwork& Network, const FVector& Point, const FVector& Origin, float& OutWeight)
	{
		TArray<FVoxelValleySegment> Segments;
		const FVector2D At(Point.X, Point.Y);
		Network.GatherSegments(FBox2D(At - FVector2D(1.0), At + FVector2D(1.0)), Segments);
		TArray<FVector4f> Rows;
		for (const FVoxelValleySegment& Segment : Segments)
		{
			VoxelValleyCarve::AppendRows(Segment, Origin, Rows);
		}
		const FVoxelValleyGround& Ground = Network.GetGround();
		const double Natural = Ground.Height(Point.X, Point.Y);
		const FVector3f Local(Point - Origin);
		const float N = static_cast<float>(Natural);
		float Cut = 0.0f, Fill = 0.0f;
		OutWeight = 0.0f;
		for (int32 Row = 0; Row < Rows.Num(); Row += VoxelValleyCarve::SegmentStride)
		{
			float Weight = 0.0f, Floor = 0.0f;
			VoxelValleyCarve::SegmentAt(Local, Rows[Row], Rows[Row + 1], Rows[Row + 2], Weight, Floor);
			OutWeight = FMath::Max(OutWeight, Weight);
			if (Weight > 0.0f)
			{
				VoxelValleyCarve::Fold(Weight, Floor, N, Cut, Fill);
			}
		}
		if ((Ground.bSea && Natural < Ground.SeaLevel) || (Cut == 0.0f && Fill == 0.0f))
		{
			return Natural;
		}
		return static_cast<double>(VoxelValleyCarve::Finish(N, Cut, Fill));
	}

	bool SameBits(const double& A, const double& B)
	{
		return FMemory::Memcmp(&A, &B, sizeof(double)) == 0;
	}

	bool SameBits(const FVector& A, const FVector& B)
	{
		return SameBits(A.X, B.X) && SameBits(A.Y, B.Y) && SameBits(A.Z, B.Z);
	}

	bool SameNode(const FVoxelValleyNode& A, const FVoxelValleyNode& B)
	{
		return A.Cell == B.Cell && SameBits(A.Position, B.Position) && SameBits(A.Height, B.Height) && SameBits(A.Floor, B.Floor)
			&& A.bHasLink == B.bHasLink && A.Down == B.Down && A.bSea == B.bSea && A.bSink == B.bSink && A.bBreach == B.bBreach
			&& A.Drainage == B.Drainage && A.bValley == B.bValley && A.bHead == B.bHead;
	}

	bool SameSegment(const FVoxelValleySegment& P, const FVoxelValleySegment& Q)
	{
		return SameBits(P.A, Q.A) && SameBits(P.B, Q.B) && SameBits(P.FloorA, Q.FloorA) && SameBits(P.FloorB, Q.FloorB)
			&& P.FloorHalfWidth == Q.FloorHalfWidth && P.ValleyHalfWidth == Q.ValleyHalfWidth && P.RiverHalfWidth == Q.RiverHalfWidth
			&& P.TaperA == Q.TaperA && P.TaperB == Q.TaperB && P.LinkA == Q.LinkA && P.LinkB == Q.LinkB && P.Link == Q.Link;
	}

	/** A kept ravine and its pieces, copied out of its tile */
	struct FKept
	{
		FVoxelRavine Ravine;
		TArray<FVoxelValleySegment> Pieces;
	};

	/** @return Whether two kept ravines are the same, bit for bit (but where their pieces lie in their tiles) */
	bool SameKept(const FKept& A, const FKept& B)
	{
		const FVoxelRavine& P = A.Ravine;
		const FVoxelRavine& Q = B.Ravine;
		bool bSame = P.Seed == Q.Seed && P.Depth == Q.Depth && P.FloorHalfWidth == Q.FloorHalfWidth && P.OuterHalfWidth == Q.OuterHalfWidth
			&& SameBits(P.Length, Q.Length) && SameBits(P.GreatestCut, Q.GreatestCut) && P.End == Q.End && P.NumSegments == Q.NumSegments
			&& SameBits(P.Bounds.Min, Q.Bounds.Min) && SameBits(P.Bounds.Max, Q.Bounds.Max) && A.Pieces.Num() == B.Pieces.Num();
		for (int32 K = 0; bSame && K < A.Pieces.Num(); ++K)
		{
			bSame = SameSegment(A.Pieces[K], B.Pieces[K]);
		}
		return bSame;
	}

	/** @return The kept ravines of the window's tiles, by seed */
	TMap<FIntPoint, FKept> RavinesBySeed(const FVoxelValleyNetwork& Network)
	{
		TMap<FIntPoint, FKept> Out;
		for (const FIntPoint& TileCoord : WindowTiles(Network))
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(TileCoord);
			for (const FVoxelRavine& Ravine : Tile->Ravines)
			{
				FKept& Kept = Out.Add(Ravine.Seed);
				Kept.Ravine = Ravine;
				for (int32 K = 0; K < Ravine.NumSegments; ++K)
				{
					Kept.Pieces.Add(Tile->Segments[Ravine.FirstSegment + K]);
				}
			}
		}
		return Out;
	}

	/** @return Whether two ravine tiles hold the same ravines, pieces and counts, bit for bit */
	bool SameTile(const FVoxelRavineTile& A, const FVoxelRavineTile& B)
	{
		bool bSame = A.Tile == B.Tile && A.Seeds == B.Seeds && A.DroppedSink == B.DroppedSink && A.DroppedShort == B.DroppedShort
			&& A.DroppedShallow == B.DroppedShallow && A.Ravines.Num() == B.Ravines.Num() && A.Segments.Num() == B.Segments.Num()
			&& SameBits(A.Bounds.Min, B.Bounds.Min) && SameBits(A.Bounds.Max, B.Bounds.Max);
		for (int32 K = 0; bSame && K < A.Ravines.Num(); ++K)
		{
			bSame = A.Ravines[K].FirstSegment == B.Ravines[K].FirstSegment && A.Ravines[K].Seed == B.Ravines[K].Seed;
		}
		for (int32 K = 0; bSame && K < A.Segments.Num(); ++K)
		{
			bSame = SameSegment(A.Segments[K], B.Segments[K]);
		}
		return bSame;
	}

	/** What a walk over a window's ravines counted */
	struct FRuleStats
	{
		int32 Seeds = 0;
		int32 Kept = 0;
		int32 Ends[3] = { 0, 0, 0 };
		int32 DroppedSink = 0;
		int32 DroppedShort = 0;
		int32 DroppedShallow = 0;
		TArray<double> Lengths;
		TArray<double> Cuts;
	};

	double Median(TArray<double> Values)
	{
		if (Values.Num() == 0)
		{
			return 0.0;
		}
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	/**
	 * Checks the ravine rule's invariants over every kept ravine of the window, and logs what was counted.
	 * @return What was counted
	 */
	FRuleStats CheckRavineRules(FAutomationTestBase& Test, const FVoxelValleyNetwork& Network, const FString& Case)
	{
		const FVoxelValleySettings& S = Network.GetSettings();
		const FVoxelValleyGround& Ground = Network.GetGround();
		const double L = S.CellSize;
		const double Hold = Ground.SeaLevel + S.MinFloorHeight;
		int32 Failures = 0;
		auto Fail = [&Test, &Case, &Failures](const FIntPoint& Seed, const TCHAR* What)
		{
			if (++Failures <= 10)
			{
				Test.AddError(FString::Printf(TEXT("%s: ravine [%d, %d]: %s"), *Case, Seed.X, Seed.Y, What));
			}
		};
		FRuleStats Stats;
		for (const FIntPoint& TileCoord : WindowTiles(Network))
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(TileCoord);
			if (Tile->Seeds != Tile->Ravines.Num() + Tile->DroppedSink + Tile->DroppedShort + Tile->DroppedShallow)
			{
				Fail(TileCoord, TEXT("(a tile) its seeds are not its kept and dropped ravines"));
			}
			Stats.Seeds += Tile->Seeds;
			Stats.DroppedSink += Tile->DroppedSink;
			Stats.DroppedShort += Tile->DroppedShort;
			Stats.DroppedShallow += Tile->DroppedShallow;
			for (const FVoxelRavine& Ravine : Tile->Ravines)
			{
				const FIntPoint Seed = Ravine.Seed;
				const FVoxelValleyNode SeedNode = Network.GetNode(Seed);
				++Stats.Kept;
				++Stats.Ends[static_cast<int32>(Ravine.End)];
				Stats.Lengths.Add(Ravine.Length);
				Stats.Cuts.Add(Ravine.GreatestCut);
				if (!IsEligible(SeedNode))
				{
					Fail(Seed, TEXT("its seed node is not eligible"));
				}
				if (Network.TileOf(Seed) != TileCoord)
				{
					Fail(Seed, TEXT("its seed is not in its tile"));
				}
				if (Ravine.NumSegments < 1 || Ravine.FirstSegment < 0 || Ravine.FirstSegment + Ravine.NumSegments > Tile->Segments.Num())
				{
					Fail(Seed, TEXT("its pieces are not in its tile"));
					continue;
				}
				if (Ravine.FloorHalfWidth < S.RavineFloorHalfWidthMin || Ravine.FloorHalfWidth > S.RavineFloorHalfWidthMax)
				{
					Fail(Seed, TEXT("its floor half width is out of the settings' range"));
				}
				if (Ravine.OuterHalfWidth != Ravine.FloorHalfWidth + S.RavineWallWidth)
				{
					Fail(Seed, TEXT("its outer half width is not the floor's plus the wall"));
				}
				if (Ravine.GreatestCut < S.RavineMinCut)
				{
					Fail(Seed, TEXT("its greatest cut is under the least"));
				}
				if (Ravine.Length < L / 2.0)
				{
					Fail(Seed, TEXT("it is shorter than half a cell"));
				}
				for (int32 K = 0; K < Ravine.NumSegments; ++K)
				{
					const FVoxelValleySegment& Piece = Tile->Segments[Ravine.FirstSegment + K];
					if (Piece.FloorHalfWidth != Ravine.FloorHalfWidth || Piece.ValleyHalfWidth != Ravine.OuterHalfWidth || Piece.RiverHalfWidth != 0.0f)
					{
						Fail(Seed, TEXT("a piece's widths are not the ravine's"));
					}
					if (Piece.Link != Seed)
					{
						Fail(Seed, TEXT("a piece's link is not the seed's cell"));
					}
					if (Piece.FloorB > Piece.FloorA)
					{
						Fail(Seed, TEXT("its floor rises along a piece"));
					}
					if (Piece.TaperA < 0.0f || Piece.TaperA > 1.0f || Piece.TaperB < 0.0f || Piece.TaperB > 1.0f)
					{
						Fail(Seed, TEXT("a taper is out of [0, 1]"));
					}
					if (K == 0 && (Piece.TaperA != 0.0f || Piece.LinkA != 0.0f))
					{
						Fail(Seed, TEXT("its first piece does not start at a taper of 0"));
					}
					if (K > 0)
					{
						const FVoxelValleySegment& Before = Tile->Segments[Ravine.FirstSegment + K - 1];
						if (Piece.A != Before.B || Piece.FloorA != Before.FloorB || Piece.TaperA != Before.TaperB || Piece.LinkA != Before.LinkB)
						{
							Fail(Seed, TEXT("its pieces do not chain"));
						}
					}
					if (Ground.bSea && FMath::Min(Piece.FloorA, Piece.FloorB) < Hold)
					{
						Fail(Seed, TEXT("a floor lies under the sea's level plus MinFloorHeight"));
					}
					float Weight = 0.0f;
					CarvedGroundAt(Network, Piece.A, SeedNode.Position, Weight);
					if (Weight >= 0.5f)
					{
						Fail(Seed, TEXT("a piece starts on a valley's floor (weight 0.5 or more)"));
					}
				}
				const FVoxelValleySegment& Last = Tile->Segments[Ravine.FirstSegment + Ravine.NumSegments - 1];
				if (Last.LinkB != 1.0f)
				{
					Fail(Seed, TEXT("its last piece does not end at the kept length"));
				}
				float EndWeight = 0.0f;
				if (CarvedGroundAt(Network, Last.B, SeedNode.Position, EndWeight) > Last.FloorB + 1.0)
				{
					Fail(Seed, TEXT("the ground at its end stands over its floor"));
				}

				// The path as the rule samples it: past the end, on to the path's lowest ground, nothing stands over the end's floor
				TArray<FVector> Points;
				TArray<double> PathGround, PathFloor;
				if (!Network.BuildRavinePathForTests(Seed, Points, PathGround, PathFloor) || Points.Num() != PathGround.Num() || Points.Num() != PathFloor.Num())
				{
					Fail(Seed, TEXT("its path is not given"));
					continue;
				}
				const int32 EndIndex = Points.IndexOfByKey(Last.B);
				if (EndIndex != Ravine.NumSegments)
				{
					Fail(Seed, TEXT("its end is not the path's sample after its last piece"));
					continue;
				}
				for (int32 K = 0; K < Ravine.NumSegments; ++K)
				{
					const FVoxelValleySegment& Piece = Tile->Segments[Ravine.FirstSegment + K];
					if (Points[K] != Piece.A || PathFloor[K] != Piece.FloorA)
					{
						Fail(Seed, TEXT("its pieces are not the path's samples and floors"));
						break;
					}
				}
				int32 LowIndex = 0;
				for (int32 J = 1; J < PathGround.Num(); ++J)
				{
					LowIndex = PathGround[J] < PathGround[LowIndex] ? J : LowIndex;
				}
				for (int32 J = EndIndex; J <= LowIndex; ++J)
				{
					if (PathGround[J] > Last.FloorB + 1.0)
					{
						Fail(Seed, TEXT("past its end the ground rises over its floor before the path's lowest ground"));
						break;
					}
				}
			}
		}
		Test.TestTrue(FString::Printf(TEXT("%s: the window holds at least 20 kept ravines (%d)"), *Case, Stats.Kept), Stats.Kept >= 20);
		Test.TestEqual(FString::Printf(TEXT("%s: every invariant holds"), *Case), Failures, 0);
		double LongestLength = 0.0, GreatestCut = 0.0;
		for (const double Value : Stats.Lengths)
		{
			LongestLength = FMath::Max(LongestLength, Value);
		}
		for (const double Value : Stats.Cuts)
		{
			GreatestCut = FMath::Max(GreatestCut, Value);
		}
		Test.AddInfo(FString::Printf(TEXT("[RavineRules] %s: %d seeds, %d kept (ends: %d daylight, %d valley, %d shore); dropped %d sink, %d short, %d shallow; length median %.0f, greatest %.0f uu; cut median %.0f, greatest %.0f uu"),
			*Case, Stats.Seeds, Stats.Kept, Stats.Ends[0], Stats.Ends[1], Stats.Ends[2], Stats.DroppedSink, Stats.DroppedShort, Stats.DroppedShallow,
			Median(Stats.Lengths), LongestLength, Median(Stats.Cuts), GreatestCut));
		return Stats;
	}

	/** The made planet of VoxelValleyPlanetTests.cpp: hills a few kilometres across over a sea at the datum */
	constexpr double PlanetRadius = 1000000.0;

	double PlanetHills(const FVector& Direction)
	{
		const FVector P = Direction * PlanetRadius;
		return 2000.0 + 6000.0 * FMath::Sin(P.X / 180000.0) * FMath::Cos(P.Y / 150000.0) + 3000.0 * FMath::Sin((P.X + P.Z) / 110000.0) * FMath::Cos((P.Y - P.Z) / 130000.0)
			+ 600.0 * FMath::Sin(P.Z / 37000.0 + 1.7) * FMath::Sin(P.X / 41000.0 + 0.3);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineOffTest,
	"VoxelWorlds.Generation.Ravines.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
	OffSettings.bEnableRavines = false;
	const TSharedRef<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, MakeHillsGround());
	const TSharedRef<FVoxelValleyNetwork> On = MakeRavineNetwork(8);
	TestFalse(TEXT("ravines off: HasRavines is false"), Off->HasRavines());
	TestTrue(TEXT("ravines on: HasRavines is true"), On->HasRavines());

	// No ravine tile, no piece, no path; nothing built to answer
	int32 OffRavines = 0, OnRavines = 0;
	for (int32 TY = -1; TY <= 1; ++TY)
	{
		for (int32 TX = -1; TX <= 1; ++TX)
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Off->GetRavineTile(FIntPoint(TX, TY));
			OffRavines += Tile->Ravines.Num() + Tile->Segments.Num() + Tile->Seeds + Tile->DroppedSink + Tile->DroppedShort + Tile->DroppedShallow;
			OnRavines += On->GetRavineTile(FIntPoint(TX, TY))->Ravines.Num();
		}
	}
	TestEqual(TEXT("ravines off: the 9 tiles are empty"), OffRavines, 0);
	TArray<FVoxelValleySegment> Gathered;
	Off->GatherRavineSegments(FBox2D(FVector2D(-1000000.0), FVector2D(1000000.0)), Gathered);
	TestEqual(TEXT("ravines off: the gather returns nothing"), Gathered.Num(), 0);
	TArray<FVector> Points;
	TArray<double> PathGround, PathFloor;
	TestFalse(TEXT("ravines off: no cell seeds a path"), Off->BuildRavinePathForTests(FIntPoint(3, 3), Points, PathGround, PathFloor));
	TestEqual(TEXT("ravines off: no valley tile was built to answer"), Off->GetNumTiles(), 0);
	TestTrue(TEXT("ravines on: the same tiles hold ravines"), OnRavines > 0);

	// The valley tiles with ravines on are the ones with them off, bit for bit
	int32 Nodes = 0, Segments = 0, Mismatches = 0;
	for (int32 TY = -1; TY <= 1; ++TY)
	{
		for (int32 TX = -1; TX <= 1; ++TX)
		{
			const TSharedRef<const FVoxelValleyTile> A = On->GetTile(FIntPoint(TX, TY));
			const TSharedRef<const FVoxelValleyTile> B = Off->GetTile(FIntPoint(TX, TY));
			if (A->Nodes.Num() != B->Nodes.Num() || A->Segments.Num() != B->Segments.Num() || !SameBits(A->Bounds.Min, B->Bounds.Min) || !SameBits(A->Bounds.Max, B->Bounds.Max))
			{
				++Mismatches;
				continue;
			}
			for (int32 K = 0; K < A->Nodes.Num(); ++K)
			{
				Mismatches += SameNode(A->Nodes[K], B->Nodes[K]) ? 0 : 1;
			}
			for (int32 K = 0; K < A->Segments.Num(); ++K)
			{
				Mismatches += SameSegment(A->Segments[K], B->Segments[K]) ? 0 : 1;
			}
			Nodes += A->Nodes.Num();
			Segments += A->Segments.Num();
		}
	}
	TestEqual(TEXT("the valley tiles with ravines on are the ones with them off, node for node and segment for segment"), Mismatches, 0);
	TestTrue(TEXT("... over tiles with nodes and valley segments"), Nodes > 0 && Segments > 0);

	// A planet with ravines on has none
	FVoxelValleyGround PlanetGround;
	PlanetGround.bRadial = true;
	PlanetGround.PlanetRadius = PlanetRadius;
	PlanetGround.Altitude = &PlanetHills;
	PlanetGround.bSea = true;
	PlanetGround.SeaLevel = 0.0;
	PlanetGround.Seed = 4242;
	FVoxelValleySettings PlanetSettings = MakeRavineSettings(8, 1.0f);
	PlanetSettings.DrainageReach = 3;
	PlanetSettings.BreachCells = 3;
	const FVoxelValleyNetwork Planet(PlanetSettings, PlanetGround);
	TestFalse(TEXT("a planet: HasRavines is false"), Planet.HasRavines());
	int32 PlanetRavines = 0;
	for (int32 TX = 0; TX < 6; ++TX)
	{
		const TSharedRef<const FVoxelRavineTile> Tile = Planet.GetRavineTile(FIntPoint(TX, 0));
		PlanetRavines += Tile->Ravines.Num() + Tile->Segments.Num() + Tile->Seeds;
		PlanetRavines += Planet.BuildRavinePathForTests(FIntPoint(TX * 8 + 3, 3), Points, PathGround, PathFloor) ? 1 : 0;
	}
	Gathered.Reset();
	Planet.GatherRavineSegments(FBox2D(FVector2D(-2000000.0), FVector2D(2000000.0)), Gathered);
	TestEqual(TEXT("a planet: no ravine, piece or path"), PlanetRavines + Gathered.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineRulesTest,
	"VoxelWorlds.Generation.Ravines.Rules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineRulesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	CheckRavineRules(*this, *MakeRavineNetwork(8), TEXT("default"));
	CheckRavineRules(*this, *MakeRavineNetwork(8, 1.0f), TEXT("dense"));

	// No valley at all (a valley drainage out of reach): ravines are still made, under the same rule
	FVoxelValleySettings Settings = MakeRavineSettings(8, 0.5f);
	Settings.ValleyDrainage = 1000;
	const TSharedRef<FVoxelValleyNetwork> NoValleys = MakeShared<FVoxelValleyNetwork>(Settings, MakeHillsGround());
	int32 ValleySegments = 0;
	for (const FIntPoint& TileCoord : WindowTiles(*NoValleys))
	{
		ValleySegments += NoValleys->GetTile(TileCoord)->Segments.Num();
	}
	TestEqual(TEXT("no valleys: the window has no valley segment"), ValleySegments, 0);
	const FRuleStats Stats = CheckRavineRules(*this, *NoValleys, TEXT("no valleys"));
	TestEqual(TEXT("no valleys: no ravine ends at a valley"), Stats.Ends[static_cast<int32>(EVoxelRavineEnd::Valley)], 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineRegionsTest,
	"VoxelWorlds.Generation.Ravines.Regions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineRegionsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	const TSharedRef<FVoxelValleyNetwork> Eight = MakeRavineNetwork(8);
	const TSharedRef<FVoxelValleyNetwork> Four = MakeRavineNetwork(4);
	TestEqual(TEXT("a ravine's pieces lie within RavineMaxLinks + 1 cells of its seed's tile"), Eight->GetRavineReachCells(), Eight->GetSettings().RavineMaxLinks + 1);

	// The same ravines from tiles of 8 and of 4
	const TMap<FIntPoint, FKept> A = RavinesBySeed(*Eight);
	const TMap<FIntPoint, FKept> B = RavinesBySeed(*Four);
	TestTrue(FString::Printf(TEXT("the window holds at least 20 kept ravines (%d)"), A.Num()), A.Num() >= 20);
	TestEqual(TEXT("tiles of 8 and of 4 keep as many ravines"), A.Num(), B.Num());
	int32 Mismatches = 0;
	for (const TPair<FIntPoint, FKept>& Pair : A)
	{
		const FKept* Other = B.Find(Pair.Key);
		if (!Other || !SameKept(Pair.Value, *Other))
		{
			if (++Mismatches <= 3)
			{
				AddError(FString::Printf(TEXT("ravine [%d, %d]: tiles of 8 and of 4 disagree"), Pair.Key.X, Pair.Key.Y));
			}
		}
	}
	TestEqual(TEXT("every ravine is the same from tiles of 8 and of 4, bit for bit"), Mismatches, 0);

	// A tile asked for from four threads at once: one kept tile, the one built alone
	FIntPoint Busiest = FIntPoint::ZeroValue;
	int32 Most = -1;
	for (const FIntPoint& TileCoord : WindowTiles(*Eight))
	{
		const int32 Count = Eight->GetRavineTile(TileCoord)->Ravines.Num();
		if (Count > Most)
		{
			Most = Count;
			Busiest = TileCoord;
		}
	}
	const TSharedRef<FVoxelValleyNetwork> Threaded = MakeRavineNetwork(8);
	TArray<const FVoxelRavineTile*> Got;
	Got.Init(nullptr, 4);
	ParallelFor(4, [&Threaded, &Got, Busiest](int32 Index)
	{
		Got[Index] = &Threaded->GetRavineTile(Busiest).Get();
	});
	const FVoxelRavineTile* Kept = &Threaded->GetRavineTile(Busiest).Get();
	TestTrue(TEXT("four threads at once get one kept tile"), Got[0] == Kept && Got[1] == Kept && Got[2] == Kept && Got[3] == Kept);
	const TSharedRef<FVoxelValleyNetwork> Alone = MakeRavineNetwork(8);
	TestTrue(TEXT("... the tile built alone"), SameTile(*Kept, Alone->GetRavineTile(Busiest).Get()));
	TestTrue(TEXT("... which holds ravines"), Kept->Ravines.Num() > 0);

	// The gather: every piece that reaches a box, from ravines seeded in tiles well beyond the gather's reach
	const double L = Eight->GetSettings().CellSize;
	const FBox2D Box(FVector2D(0.0), FVector2D(8.0 * L));
	TArray<FVoxelValleySegment> Gathered;
	Eight->GatherRavineSegments(Box, Gathered);
	TArray<FVoxelValleySegment> Expected;
	for (int32 TY = -2; TY <= 2; ++TY)
	{
		for (int32 TX = -2; TX <= 2; ++TX)
		{
			for (const FVoxelValleySegment& Piece : Eight->GetRavineTile(FIntPoint(TX, TY))->Segments)
			{
				FBox2D PieceBox(ForceInit);
				PieceBox += FVector2D(Piece.A);
				PieceBox += FVector2D(Piece.B);
				if (PieceBox.ExpandBy(Piece.ValleyHalfWidth).Intersect(Box))
				{
					Expected.Add(Piece);
				}
			}
		}
	}
	int32 Missing = 0;
	for (const FVoxelValleySegment& Piece : Expected)
	{
		Missing += Gathered.ContainsByPredicate([&Piece](const FVoxelValleySegment& Other) { return SameSegment(Piece, Other); }) ? 0 : 1;
	}
	TestTrue(TEXT("the box is reached by ravine pieces"), Expected.Num() > 0);
	TestEqual(TEXT("the gather returns every piece that reaches the box"), Missing, 0);
	TestEqual(TEXT("... and no other"), Gathered.Num(), Expected.Num());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineSeedsTest,
	"VoxelWorlds.Generation.Ravines.Seeds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineSeedsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8, 0.15f);
	const FVoxelValleySettings& S = Network->GetSettings();
	const int32 Seed = Network->GetGround().Seed;

	// The seeds are exactly the eligible nodes whose hash is under the density
	TMap<FIntPoint, int32> SeedsByTile;
	int32 Expected = 0, Mismatches = 0;
	TArray<FVector> Points;
	TArray<double> PathGround, PathFloor;
	for (int32 Y = -WindowCells; Y < WindowCells; ++Y)
	{
		for (int32 X = -WindowCells; X < WindowCells; ++X)
		{
			const FIntPoint Cell(X, Y);
			const bool bSeeds = IsEligible(Network->GetNode(Cell)) && Fraction(Cell, Seed, 0x52415649u) < 0.15;
			Expected += bSeeds ? 1 : 0;
			SeedsByTile.FindOrAdd(Network->TileOf(Cell)) += bSeeds ? 1 : 0;
			if (Network->BuildRavinePathForTests(Cell, Points, PathGround, PathFloor) != bSeeds && ++Mismatches <= 3)
			{
				AddError(FString::Printf(TEXT("cell (%d, %d): seeds a path %d, the hash says %d"), X, Y, !bSeeds, bSeeds));
			}
		}
	}
	TestEqual(TEXT("a cell seeds a path exactly when it is eligible and its hash is under 0.15"), Mismatches, 0);
	TestTrue(FString::Printf(TEXT("the window has seeds (%d)"), Expected), Expected > 0);

	int32 Kept = 0, TileMismatches = 0, ValueMismatches = 0;
	for (const FIntPoint& TileCoord : WindowTiles(*Network))
	{
		const TSharedRef<const FVoxelRavineTile> Tile = Network->GetRavineTile(TileCoord);
		TileMismatches += Tile->Seeds == SeedsByTile.FindRef(TileCoord) ? 0 : 1;
		for (const FVoxelRavine& Ravine : Tile->Ravines)
		{
			++Kept;
			const float Depth = static_cast<float>(FMath::Lerp(static_cast<double>(S.RavineDepthMin), static_cast<double>(S.RavineDepthMax), Fraction(Ravine.Seed, Seed, 0x44455054u)));
			const float FloorHalf = static_cast<float>(FMath::Lerp(static_cast<double>(S.RavineFloorHalfWidthMin), static_cast<double>(S.RavineFloorHalfWidthMax), Fraction(Ravine.Seed, Seed, 0x57494454u)));
			ValueMismatches += Ravine.Depth == Depth && Ravine.FloorHalfWidth == FloorHalf ? 0 : 1;
		}
	}
	TestEqual(TEXT("each tile's seeds are the hash's in its cells"), TileMismatches, 0);
	TestTrue(FString::Printf(TEXT("the window holds at least 20 kept ravines (%d)"), Kept), Kept >= 20);
	TestEqual(TEXT("each ravine's depth and floor half width are the lerps of their hashes"), ValueMismatches, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
