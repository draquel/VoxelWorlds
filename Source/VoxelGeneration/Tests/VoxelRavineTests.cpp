// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Async/ParallelFor.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelChunkReliefColumns.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelData.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWaterLevels.h"
#include "VoxelGenerationTestRequests.h"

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
// - Generation.Ravines.Shape: with no wander, a ravine's samples lie on the line the rule draws (straight from the seed
//   to the first link's middle, a quadratic Bezier about each node between, straight to the last node), from the seed to
//   the last node, L / 24 of arc apart; with the wander they stray from those points by no more than RavineWander, and
//   not at the seed or the last node.
// - Generation.Ravines.Chord: the samples left out for lying within a least chord of the last one kept: the seed's and
//   the last node's always kept, a kept sample close to the last node left out instead, each kept sample its own arc.
// - Generation.Ravines.Seeds: the seeds are exactly the eligible nodes the seed's hash picks at the density, and each
//   ravine's depth and floor half width are the lerps of their hashes.
//
// The carve (the ravines' cut in the valleys' height, in every CPU reader):
// - Generation.Ravines.Carve: on the made hills, at six chunks over ravines (a floor's middle, a wall, a head in its
//   taper, an end, a piece across a tile's border, a ravine in a valley's side) with voxels of 75 and of 300 uu: the
//   point query, a chunk's segment list and its columns give one height at every column; a floor's middle past the
//   taper is at the floor where the valleys' height stands over it; three outer half widths off a piece, where no
//   ravine reaches, the height is the valleys'; nowhere is it over the valleys'.
// - Generation.HeightParity.Ravines: on the valleys' noise plane (GPUvsCPUValleyParity's world) and on an island of
//   the same noise, with ravines, the analytic height (GetTerrainHeightAt) sits on the surface the CPU generator makes,
//   within a voxel, at the same six kinds of site.
// - Generation.Ravines.Slab: on the noise plane, a footprint's surface range (GetSurfaceRange) never lies over the
//   lowest height in it, over footprints on ravines; the valleys' floors alone would have left some of them out.
// - Generation.Ravines.NoNewPit: for the 8 longest ravines of the made hills, a depression fill of the height with
//   ravines puts at most 25 uu of water where the fill of the valleys' height left none (MeasureRavineNewFlood).
// - Generation.Ravines.FloodMeasure: the measure's own fill on made grids whose answer is known: a pit in flat ground,
//   the same pit drained by a channel, a pit where there was water already, a pit in a slope.
// - Generation.Ravines.ReliefWeight: the carve weight is 1 on a ravine floor's middle and the valleys' own three outer
//   half widths off; a chunk's relief keep table over a ravine is KeepAt at every column.
// - Generation.Ravines.Off (extended): with ravines off the point query is the valleys' alone, bit for bit, and a
//   chunk's list holds no ravine segment.
//
// The floor along the line (a piece's cap before its start counts only in the wedge its predecessor leaves open):
// - Generation.Ravines.FloorFollowsLine: on the made hills, every 25 uu of arc along every kept ravine's centre line,
//   where no other ravine and no valley reaches: the height is not under the line's floor (or the valleys' height, where
//   that is lower) by more than 2 uu, nor over the floor by more than 2 uu where the piece's weight is 1 and the ground
//   stands over it; at half the floor half width to either side not under it by more than 30 uu (a bend's inner side
//   keeps a small step). Logs the steepest ravine's profile ("[RavineProfile]") and what decides a place under its floor.
// - Generation.Ravines.StraightChain: three hand-made pieces through the ravines' own step and fold: straight, the height
//   is linear in the arc along the axis and at half the floor half width; bent 30 degrees a joint, the axis is the line's
//   floor and every point within the floor half width has a weight of 1, the outer wedge included.
// - Generation.Ravines.RowsNotValleys: a ravine row with a predecessor gives, at a parameter of 0 or more and in the
//   wedge, what the same piece with none gives, bit for bit, and nothing behind its predecessor's end; with none, the
//   valleys' step's values.
//
// The cost:
// - Generation.Ravines.Timing: CPU generation of 64 chunks along the ravines of the noise plane (set B's density, the
//   steep face's density on), five passes, each chunk off and on in turn (even chunks off first, odd ones on first),
//   the median milliseconds a chunk of each logged ("[RavineTiming]"); it asserts no time, only that the ravines
//   change the chunks' voxels.
// ---------------------------------------------------------------------------

namespace VoxelValleyNetworkPrivate
{
	/** The network's hash of a cell and a seed (VoxelValleyNetwork.cpp) */
	uint32 HashCell(int32 X, int32 Y, int32 Seed);
}

namespace VoxelRavinesPrivate
{
	/** The ravine's samples thinned to a least chord (VoxelRavines.cpp) */
	void ThinSamples(double LeastChord, TArray<FVector>& InOutPoints, TArray<double>& InOutArcs, int32& InOutDrops);

	/** The deepest standing water a second height adds on a grid where the first had none (VoxelRavines.cpp) */
	double MeasureNewFlood(const FBox2D& Box, double GridStep, TFunctionRef<double(double, double)> Before, TFunctionRef<double(double, double)> After);
}

namespace VoxelRavineTest
{
	/** The text of a valley world's default settings as the base build describes them: pinned, so a change of the format fails here */
	static const TCHAR* DefaultValleyDescription = TEXT("lattice=35000.000,0.7000,200.000;breach=6;drainage=4,3,40;shape=0.2000,300.000,4000.000,12000.000,12000.000,30000.000;river=450.000,1500.000,0.8000,2");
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
	TestTrue(TEXT("the ravine term starts Ravines=2:"), RavineTerm.StartsWith(TEXT("Ravines=2:")));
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
			&& P.TaperA == Q.TaperA && P.TaperB == Q.TaperB && P.LinkA == Q.LinkA && P.LinkB == Q.LinkB && P.Link == Q.Link
			&& P.RavinePreviousX == Q.RavinePreviousX && P.RavinePreviousY == Q.RavinePreviousY;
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

	/** @return A kept ravine's path nodes as the rule walks them: the seed, then down the links to the first sea or valley node, at most RavineMaxLinks links */
	TArray<FVector> PathNodes(const FVoxelValleyNetwork& Network, const FIntPoint& Seed)
	{
		TArray<FVector> Nodes;
		FVoxelValleyNode Node = Network.GetNode(Seed);
		Nodes.Add(Node.Position);
		for (int32 Link = 0; Link < Network.GetSettings().RavineMaxLinks && Node.bHasLink; ++Link)
		{
			Node = Network.GetNode(Node.Down);
			Nodes.Add(Node.Position);
			if (Node.bSea || Node.bValley)
			{
				break;
			}
		}
		return Nodes;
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
		int32 ChordDrops = 0;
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
		const double Step = L / 24.0;
		double ShortestPiece = MAX_dbl;
		FRuleStats Stats;
		for (const FIntPoint& TileCoord : WindowTiles(Network))
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(TileCoord);
			if (Tile->Seeds != Tile->Ravines.Num() + Tile->DroppedSink + Tile->DroppedShort + Tile->DroppedShallow && ++Failures <= 10)
			{
				Test.AddError(FString::Printf(TEXT("%s: tile [%d, %d]: its seeds are not its kept and dropped ravines"), *Case, TileCoord.X, TileCoord.Y));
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
					if (K == 0 && (Piece.RavinePreviousX != 0 || Piece.RavinePreviousY != 0))
					{
						Fail(Seed, TEXT("its first piece has a predecessor"));
					}
					if (K > 0)
					{
						const FVoxelValleySegment& Before = Tile->Segments[Ravine.FirstSegment + K - 1];
						if (Piece.A != Before.B || Piece.FloorA != Before.FloorB || Piece.TaperA != Before.TaperB || Piece.LinkA != Before.LinkB)
						{
							Fail(Seed, TEXT("its pieces do not chain"));
						}
						// Its predecessor's direction: the piece before's, in XY, to the rounding of 32767ths
						const FVector2D Direction = FVector2D(Before.B - Before.A).GetSafeNormal();
						if (FMath::Abs(Piece.RavinePreviousX / 32767.0 - Direction.X) > 1.0 / 32767.0 || FMath::Abs(Piece.RavinePreviousY / 32767.0 - Direction.Y) > 1.0 / 32767.0)
						{
							Fail(Seed, TEXT("its predecessor's direction is not the piece before's"));
						}
					}
					if (Ground.bSea && FMath::Min(Piece.FloorA, Piece.FloorB) < Hold)
					{
						Fail(Seed, TEXT("a floor lies under the sea's level plus MinFloorHeight"));
					}
					// No piece of near-zero length (SegmentAt divides by its length squared, which the CPU and the shader round apart)
					const double Chord = FVector2D::Distance(FVector2D(Piece.A), FVector2D(Piece.B));
					ShortestPiece = FMath::Min(ShortestPiece, Chord);
					if (Chord < L / 192.0)
					{
						Fail(Seed, TEXT("a piece is shorter than L / 192 in XY"));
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
				int32 Drops = 0;
				if (!Network.BuildRavinePathForTests(Seed, Points, PathGround, PathFloor, &Drops) || Points.Num() != PathGround.Num() || Points.Num() != PathFloor.Num())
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
				// The greatest cut and the length, recomputed from the path, against what the tile stored and the least the rule keeps
				double Cut = -MAX_dbl;
				for (int32 J = 0; J <= EndIndex; ++J)
				{
					Cut = FMath::Max(Cut, PathGround[J] - PathFloor[J]);
				}
				if (FMath::Abs(Cut - Ravine.GreatestCut) > 1e-9)
				{
					Fail(Seed, TEXT("its stored greatest cut is not the path's"));
				}
				if (Cut < S.RavineMinCut)
				{
					Fail(Seed, TEXT("its greatest cut is under the least"));
				}
				// The length is the arc to the end along the line through the nodes: a regular sample's is its place among
				// the regular samples times L / 24, its index when no sample was left out for the chord and at most that many
				// places further when some were; the last node's lies a quarter step to a step and a quarter past the regular
				// sample before it (as many steps further as samples were left out)
				Stats.ChordDrops += Drops;
				const TArray<FVector> Nodes = PathNodes(Network, Seed);
				const bool bEndAtLastNode = Points[EndIndex] == Nodes.Last();
				const int32 Place = FMath::RoundToInt32(Ravine.Length / Step);
				if (!bEndAtLastNode && (FMath::Abs(Ravine.Length - Place * Step) > 1e-6 || Place < EndIndex || Place > EndIndex + Drops))
				{
					Fail(Seed, TEXT("its stored length is not its end's arc (its place among the samples times L / 24)"));
				}
				if (bEndAtLastNode && (Ravine.Length < (EndIndex - 1) * Step + 0.25 * Step || Ravine.Length >= (EndIndex + Drops) * Step + 0.25 * Step))
				{
					Fail(Seed, TEXT("its stored length is not its last node's arc (a quarter step to a step and a quarter past the sample before)"));
				}
				if ((!bEndAtLastNode && Place * Step < L / 2.0) || Ravine.Length < L / 2.0)
				{
					Fail(Seed, TEXT("it is shorter than half a cell"));
				}
				int32 LowIndex = 0;
				for (int32 J = 1; J < PathGround.Num(); ++J)
				{
					LowIndex = PathGround[J] < PathGround[LowIndex] ? J : LowIndex;
				}
				if (EndIndex > LowIndex)
				{
					Fail(Seed, TEXT("its end lies past the path's lowest ground"));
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
		Test.AddInfo(FString::Printf(TEXT("[RavineRules] %s: %d seeds, %d kept (ends: %d daylight, %d valley, %d shore); dropped %d sink, %d short, %d shallow; length median %.0f, greatest %.0f uu; cut median %.0f, greatest %.0f uu; shortest piece %.1f uu; %d samples left out for the chord"),
			*Case, Stats.Seeds, Stats.Kept, Stats.Ends[0], Stats.Ends[1], Stats.Ends[2], Stats.DroppedSink, Stats.DroppedShort, Stats.DroppedShallow,
			Median(Stats.Lengths), LongestLength, Median(Stats.Cuts), GreatestCut, ShortestPiece, Stats.ChordDrops));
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
	TestTrue(TEXT("ravines off: two tiles asked for are one shared empty tile"),
		&Off->GetRavineTile(FIntPoint(0, 0)).Get() == &Off->GetRavineTile(FIntPoint(5, -3)).Get());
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

	// With ravines off the point query is the valleys' alone, bit for bit, over 64 x 64 points of the window (with them
	// on, some of the same points are cut)
	int32 Differ = 0, OnCut = 0;
	for (int32 J = 0; J < 64; ++J)
	{
		for (int32 I = 0; I < 64; ++I)
		{
			const double X = -800000.0 + 25000.0 * I + 137.0, Y = -800000.0 + 25000.0 * J + 59.0;
			const double Natural = Hills(X, Y);
			const double Full = Off->ApplyToHeight(X, Y, Natural);
			const double Valleys = Off->ApplyValleysToHeight(X, Y, Natural);
			Differ += SameBits(Full, Valleys) ? 0 : 1;
			OnCut += On->ApplyToHeight(X, Y, Natural) < On->ApplyValleysToHeight(X, Y, Natural) ? 1 : 0;
		}
	}
	TestEqual(TEXT("ravines off: ApplyToHeight is ApplyValleysToHeight, bit for bit, at 4,096 points"), Differ, 0);
	AddInfo(FString::Printf(TEXT("ravines on: %d of the 4,096 points cut"), OnCut));

	// A chunk at a ravine's piece: no ravine segment in its list with ravines off, some with them on
	const TSharedRef<const FVoxelRavineTile> OnTile = On->GetRavineTile(FIntPoint(0, 0));
	if (TestTrue(TEXT("ravines on: tile (0, 0) has pieces"), OnTile->Segments.Num() > 0))
	{
		const FVector2D At = FVector2D(0.5 * (OnTile->Segments[0].A + OnTile->Segments[0].B));
		FVoxelNoiseGenerationRequest Request;
		Request.ChunkSize = 32;
		Request.VoxelSize = 75.0f;
		Request.WorldMode = EWorldMode::InfinitePlane;
		Request.ChunkCoord = FIntVector(FMath::FloorToInt32(At.X / 2400.0), FMath::FloorToInt32(At.Y / 2400.0), 0);
		Request.Valleys = Off;
		FVoxelChunkValleySegments OffList;
		FVoxelChunkValleySegments::Build(Request, OffList);
		Request.Valleys = On;
		FVoxelChunkValleySegments OnList;
		FVoxelChunkValleySegments::Build(Request, OnList);
		TestEqual(TEXT("ravines off: a chunk's RavineData is empty"), OffList.RavineData.Num(), 0);
		TestTrue(TEXT("ravines on: the same chunk's list holds ravine segments"), OnList.NumRavines() > 0);
		TestTrue(TEXT("... and the same valley rows"), OffList.Data == OnList.Data);
	}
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

	// The wander at its clamp (a quarter cell) over its shortest period (a sixth of a cell), every eligible node a seed:
	// the rule holds. On this fixture no sample comes within L / 192 of the last kept one even so (the shortest piece is
	// logged): the samples left out for the chord are tested directly, Ravines.Chord
	FVoxelValleySettings Folded = MakeRavineSettings(8, 1.0f);
	Folded.RavineWander = Folded.CellSize * 0.25f;
	Folded.RavineWanderLength = Folded.CellSize / 6.0f;
	const TSharedRef<FVoxelValleyNetwork> FoldedNetwork = MakeShared<FVoxelValleyNetwork>(Folded, MakeHillsGround());
	TestEqual(TEXT("folded: the wander is at its clamp"), FoldedNetwork->GetSettings().RavineWander, Folded.CellSize * 0.25f);
	const FRuleStats FoldedStats = CheckRavineRules(*this, *FoldedNetwork, TEXT("folded"));
	AddInfo(FString::Printf(TEXT("folded: %d samples left out for the chord"), FoldedStats.ChordDrops));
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

namespace VoxelRavineTest
{
	/** The line the rule draws through a path's nodes, measured densely: its points and their arc lengths */
	struct FDenseLine
	{
		TArray<FVector> Points;
		TArray<double> Arc;

		/** @return The distance in XY from a point to the line, and the arc length of the line's nearest place */
		double Project(const FVector& Point, double& OutArc) const
		{
			double Best = MAX_dbl;
			for (int32 K = 0; K + 1 < Points.Num(); ++K)
			{
				const FVector2D A(Points[K]), B(Points[K + 1]), P(Point);
				const FVector2D AB = B - A;
				const double Length2 = AB.SizeSquared();
				const double T = Length2 > 0.0 ? FMath::Clamp(FVector2D::DotProduct(P - A, AB) / Length2, 0.0, 1.0) : 0.0;
				const double D = FVector2D::Distance(P, A + AB * T);
				if (D < Best)
				{
					Best = D;
					OutArc = FMath::Lerp(Arc[K], Arc[K + 1], T);
				}
			}
			return Best;
		}
	};

	/** @return The rule's centre line through nodes, drawn again here in 512 steps a piece */
	FDenseLine DrawLine(const TArray<FVector>& Nodes)
	{
		struct FPiece { FVector A, C, B; bool bCurve; };
		TArray<FPiece> Pieces;
		const int32 Links = Nodes.Num() - 1;
		auto Middle = [&Nodes](int32 Link) { return 0.5 * (Nodes[Link - 1] + Nodes[Link]); };
		Pieces.Add({ Nodes[0], FVector::ZeroVector, Middle(1), false });
		for (int32 Index = 1; Index < Links; ++Index)
		{
			Pieces.Add({ Middle(Index), Nodes[Index], Middle(Index + 1), true });
		}
		Pieces.Add({ Middle(Links), FVector::ZeroVector, Nodes[Links], false });
		FDenseLine Line;
		for (const FPiece& Piece : Pieces)
		{
			for (int32 Q = Line.Points.Num() == 0 ? 0 : 1; Q <= 512; ++Q)
			{
				const double T = Q / 512.0;
				const FVector At = Piece.bCurve ? (1.0 - T) * (1.0 - T) * Piece.A + 2.0 * T * (1.0 - T) * Piece.C + T * T * Piece.B : (1.0 - T) * Piece.A + T * Piece.B;
				Line.Arc.Add(Line.Points.Num() == 0 ? 0.0 : Line.Arc.Last() + FVector::Distance(Line.Points.Last(), At));
				Line.Points.Add(At);
			}
		}
		return Line;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineShapeTest,
	"VoxelWorlds.Generation.Ravines.Shape",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineShapeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	FVoxelValleySettings StillSettings = MakeRavineSettings(8, 0.5f);
	StillSettings.RavineWander = 0.0f;
	const TSharedRef<FVoxelValleyNetwork> Still = MakeShared<FVoxelValleyNetwork>(StillSettings, MakeHillsGround());
	const TSharedRef<FVoxelValleyNetwork> Wandering = MakeRavineNetwork(8);
	const double L = StillSettings.CellSize;
	const double Step = L / 24.0;
	const double Wander = Wandering->GetSettings().RavineWander;
	// The test draws the line in 512 steps a piece, the rule measures it in 64: their arc lengths differ by up to about
	// 1 % of a step on the tightest corners, so a gap is checked to 2 % of a step; a point lies on the line to 1 uu
	const double GapTolerance = 0.02 * Step;

	int32 Kept = 0, Untruncated = 0, Curved = 0, Failures = 0, Wandered = 0, Unpaired = 0;
	double WorstGap = 0.0, WorstOffLine = 0.0, WorstStray = 0.0;
	auto Fail = [this, &Failures](const FIntPoint& Seed, const TCHAR* What)
	{
		if (++Failures <= 10)
		{
			AddError(FString::Printf(TEXT("ravine [%d, %d]: %s"), Seed.X, Seed.Y, What));
		}
	};
	for (const FIntPoint& TileCoord : WindowTiles(*Still))
	{
		for (const FVoxelRavine& Ravine : Still->GetRavineTile(TileCoord)->Ravines)
		{
			const FIntPoint Seed = Ravine.Seed;
			++Kept;
			TArray<FVector> Points;
			TArray<double> PathGround, PathFloor;
			if (!Still->BuildRavinePathForTests(Seed, Points, PathGround, PathFloor) || Points.Num() < 2)
			{
				Fail(Seed, TEXT("its path is not given"));
				continue;
			}
			const TArray<FVector> Nodes = PathNodes(*Still, Seed);
			if (Points[0] != Nodes[0])
			{
				Fail(Seed, TEXT("its first point is not the seed node's position"));
			}
			// Untruncated, its last point is the last node; truncated, it stopped on a valley's floor
			const bool bWhole = Points.Last() == Nodes.Last();
			Untruncated += bWhole ? 1 : 0;
			if (!bWhole)
			{
				float Weight = 0.0f;
				CarvedGroundAt(*Still, Points.Last(), Nodes[0], Weight);
				if (Weight < 0.5f)
				{
					Fail(Seed, TEXT("its path ends short of its last node off a valley's floor"));
				}
			}

			// On the line, L / 24 of arc apart (the last gap of a whole path a quarter step to a step and a quarter)
			const FDenseLine Line = DrawLine(Nodes);
			double Before = 0.0;
			for (int32 K = 0; K < Points.Num(); ++K)
			{
				double Arc = 0.0;
				const double Off = Line.Project(Points[K], Arc);
				WorstOffLine = FMath::Max(WorstOffLine, Off);
				if (Off > 1.0)
				{
					Fail(Seed, TEXT("a point lies off the rule's line"));
					break;
				}
				if (K > 0)
				{
					const double Gap = Arc - Before;
					const bool bLastGap = bWhole && K == Points.Num() - 1;
					if (bLastGap ? (Gap < 0.25 * Step - GapTolerance || Gap > 1.25 * Step + GapTolerance) : FMath::Abs(Gap - Step) > GapTolerance)
					{
						Fail(Seed, TEXT("two samples are not L / 24 of arc apart"));
						break;
					}
					if (!bLastGap)
					{
						WorstGap = FMath::Max(WorstGap, FMath::Abs(Gap - Step));
					}
				}
				Before = Arc;
			}
			// The line is curved: some point lies off the straight polyline through the nodes (a straight line would not)
			FDenseLine Straight;
			for (int32 K = 0; K < Nodes.Num(); ++K)
			{
				Straight.Arc.Add(K == 0 ? 0.0 : Straight.Arc.Last() + FVector::Distance(Nodes[K - 1], Nodes[K]));
				Straight.Points.Add(Nodes[K]);
			}
			bool bCurved = false;
			for (const FVector& Point : Points)
			{
				double Unused = 0.0;
				bCurved |= Straight.Project(Point, Unused) > 100.0;
			}
			Curved += bCurved ? 1 : 0;

			// The wander: the same samples moved by at most RavineWander, not at the seed or the last node, and somewhere by more than 1 uu
			TArray<FVector> Moved;
			int32 MovedDrops = 0;
			if (!Wandering->BuildRavinePathForTests(Seed, Moved, PathGround, PathFloor, &MovedDrops) || Moved.Num() < 2)
			{
				Fail(Seed, TEXT("its path with the wander is not given"));
				continue;
			}
			if (Moved[0] != Points[0])
			{
				Fail(Seed, TEXT("the wander moves the seed"));
			}
			if (bWhole && Moved.Num() == Points.Num() && Moved.Last() != Points.Last())
			{
				Fail(Seed, TEXT("the wander moves the last node"));
			}
			// Sample for sample, when the wander left none out for the chord (else the samples no longer pair by index)
			if (MovedDrops > 0)
			{
				++Unpaired;
				continue;
			}
			double Most = 0.0;
			for (int32 K = 0; K < FMath::Min(Points.Num(), Moved.Num()); ++K)
			{
				Most = FMath::Max(Most, FVector2D::Distance(FVector2D(Points[K]), FVector2D(Moved[K])));
			}
			WorstStray = FMath::Max(WorstStray, Most);
			if (Most > Wander + 0.01)
			{
				Fail(Seed, TEXT("the wander moves a sample further than RavineWander"));
			}
			Wandered += Most > 1.0 ? 1 : 0;
		}
	}
	TestTrue(FString::Printf(TEXT("the window holds at least 20 kept ravines (%d)"), Kept), Kept >= 20);
	TestTrue(FString::Printf(TEXT("... at least 20 of them whole to their last node (%d)"), Untruncated), Untruncated >= 20);
	TestTrue(FString::Printf(TEXT("... at least 20 of them off the straight line through their nodes (%d)"), Curved), Curved >= 20);
	TestEqual(TEXT("every ravine's line is the rule's"), Failures, 0);
	TestEqual(TEXT("the wander moves every ravine it pairs with somewhere by more than 1 uu"), Wandered, Kept - Unpaired);
	TestTrue(FString::Printf(TEXT("... and it pairs with at least 20 (%d unpaired)"), Unpaired), Kept - Unpaired >= 20);
	AddInfo(FString::Printf(TEXT("[RavineShape] %d kept, %d whole, %d curved; worst off the line %.3f uu, worst gap error %.2f uu, the most the wander moved a sample %.0f uu (%d paths with samples left out, not paired)"),
		Kept, Untruncated, Curved, WorstOffLine, WorstGap, WorstStray, Unpaired));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineChordTest,
	"VoxelWorlds.Generation.Ravines.Chord",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineChordTest::RunTest(const FString& Parameters)
{
	// Samples along X (Y wanders to show the chord is read in XY and Z is not), the least chord 200
	auto Run = [this](const TCHAR* Case, const TArray<double>& Xs, const TArray<double>& ExpectedXs, int32 ExpectedDrops)
	{
		TArray<FVector> Points;
		TArray<double> Arcs;
		for (int32 K = 0; K < Xs.Num(); ++K)
		{
			Points.Add(FVector(Xs[K], 0.0, 5000.0 * K));
			Arcs.Add(1000.0 * K);
		}
		const TArray<FVector> Before = Points;
		int32 Drops = 0;
		VoxelRavinesPrivate::ThinSamples(200.0, Points, Arcs, Drops);
		TestEqual(FString::Printf(TEXT("%s: the samples left out"), Case), Drops, ExpectedDrops);
		bool bSame = Points.Num() == ExpectedXs.Num() && Arcs.Num() == Points.Num();
		for (int32 K = 0; bSame && K < Points.Num(); ++K)
		{
			// Each kept sample is one of the input's, with its own arc
			const int32 Index = Before.IndexOfByKey(Points[K]);
			bSame = Points[K].X == ExpectedXs[K] && Index != INDEX_NONE && Arcs[K] == 1000.0 * Index;
		}
		TestTrue(FString::Printf(TEXT("%s: the samples kept, each with its own arc"), Case), bSame);
		bool bApart = Points.Num() >= 2 && Points[0] == Before[0] && Points.Last() == Before.Last();
		for (int32 K = 1; bApart && K < Points.Num(); ++K)
		{
			bApart = FVector2D::Distance(FVector2D(Points[K - 1]), FVector2D(Points[K])) >= 200.0 || Points.Num() == 2;
		}
		TestTrue(FString::Printf(TEXT("%s: the first and the last kept, the rest at least the least chord apart"), Case), bApart);
	};
	Run(TEXT("nothing close"), { 0.0, 1000.0, 2000.0, 3000.0 }, { 0.0, 1000.0, 2000.0, 3000.0 }, 0);
	Run(TEXT("one close to the last kept"), { 0.0, 1000.0, 1100.0, 2000.0 }, { 0.0, 1000.0, 2000.0 }, 1);
	Run(TEXT("a fold: two close to the last kept, one back"), { 0.0, 1000.0, 1500.0, 1400.0, 1450.0, 2500.0 }, { 0.0, 1000.0, 1500.0, 2500.0 }, 2);
	Run(TEXT("the last node close to the last kept: that one left out"), { 0.0, 1000.0, 1300.0, 1400.0 }, { 0.0, 1000.0, 1400.0 }, 1);
	Run(TEXT("the last node close to two kept: both left out"), { 0.0, 1000.0, 1250.0, 1450.0, 1400.0 }, { 0.0, 1000.0, 1400.0 }, 2);
	Run(TEXT("the last node close to the seed: the seed kept"), { 0.0, 300.0, 150.0 }, { 0.0, 150.0 }, 1);
	return true;
}

namespace VoxelRavineTest
{
	/** The carve tests' chunks: 32 voxels along an edge */
	constexpr int32 CarveChunkSize = 32;

	/** @return Whether a cell comes first, by Y then X: the order the tests walk ravines in */
	bool SeedLess(const FIntPoint& A, const FIntPoint& B)
	{
		return A.Y != B.Y ? A.Y < B.Y : A.X < B.X;
	}

	/** A place the carve tests put a chunk at, and what kind of place it is */
	struct FCarveSite
	{
		FString Name;
		FVector2D At = FVector2D::ZeroVector;
	};

	/** @return Whether a ravine piece's outer half width reaches a point (XY), one uu of slack */
	bool AnyRavineReaches(const FVoxelValleyNetwork& Network, const FVector2D& P)
	{
		TArray<FVoxelValleySegment> Pieces;
		Network.GatherRavineSegments(FBox2D(P - FVector2D(1.0), P + FVector2D(1.0)), Pieces);
		for (const FVoxelValleySegment& Piece : Pieces)
		{
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(P, FVector2D(Piece.A), FVector2D(Piece.B));
			if (FVector2D::Distance(P, Closest) < Piece.ValleyHalfWidth + 1.0)
			{
				return true;
			}
		}
		return false;
	}

	/** @return The kept ravines of tiles, with their pieces, in the order of the tiles and their seeds */
	TArray<FKept> KeptIn(const FVoxelValleyNetwork& Network, const TArray<FIntPoint>& Tiles)
	{
		TArray<FKept> Out;
		for (const FIntPoint& TileCoord : Tiles)
		{
			const TSharedRef<const FVoxelRavineTile> Tile = Network.GetRavineTile(TileCoord);
			for (const FVoxelRavine& Ravine : Tile->Ravines)
			{
				FKept& Kept = Out.AddDefaulted_GetRef();
				Kept.Ravine = Ravine;
				for (int32 K = 0; K < Ravine.NumSegments; ++K)
				{
					Kept.Pieces.Add(Tile->Segments[Ravine.FirstSegment + K]);
				}
			}
		}
		return Out;
	}

	/** @return The tiles from a tile, Range on either side each way */
	TArray<FIntPoint> TilesAround(const FIntPoint& Middle, int32 Range)
	{
		TArray<FIntPoint> Out;
		for (int32 TY = -Range; TY <= Range; ++TY)
		{
			for (int32 TX = -Range; TX <= Range; ++TX)
			{
				Out.Add(Middle + FIntPoint(TX, TY));
			}
		}
		return Out;
	}

	/**
	 * The six kinds of place the carve tests read, the first of each over kept ravines: a floor's middle at full taper
	 * where the valleys' height stands 6 m or more over the floor (on land), a wall (halfway across it, off that piece's
	 * middle), a head inside its taper (the end of a first piece whose taper is under 1), an end (a last piece's end), a
	 * piece across a tile's border (where it crosses), a piece in a valley's side (its middle's valley weight in
	 * (0.05, 0.95)).
	 * @param Network The network with ravines
	 * @param Kept Its kept ravines
	 * @param Natural The natural height
	 * @param OutMissing The kinds not found
	 * @return The places found
	 */
	TArray<FCarveSite> CarveSites(const FVoxelValleyNetwork& Network, const TArray<FKept>& Kept, TFunctionRef<double(double, double)> Natural, TArray<FString>& OutMissing)
	{
		TArray<FCarveSite> Out;
		const FVoxelValleyGround& Ground = Network.GetGround();
		auto Add = [&Out](const TCHAR* Name, const FVector2D& At) { Out.Add({ Name, At }); };
		bool bFloor = false, bHead = false, bEnd = false, bBorder = false, bSide = false;
		const double TileSide = Network.GetSettings().TileCells * Network.GetLattice().GetCellSize();
		for (const FKept& Ravine : Kept)
		{
			for (int32 K = 0; K < Ravine.Pieces.Num(); ++K)
			{
				const FVoxelValleySegment& Piece = Ravine.Pieces[K];
				const FVector2D A(Piece.A), B(Piece.B);
				const FVector2D Middle = 0.5 * (A + B);
				if (!bFloor && Piece.TaperA >= 1.0f && Piece.TaperB >= 1.0f)
				{
					const double N = Natural(Middle.X, Middle.Y);
					const double Carved = Network.ApplyValleysToHeight(Middle.X, Middle.Y, N);
					if ((!Ground.bSea || N >= Ground.SeaLevel) && Carved - 0.5 * (Piece.FloorA + Piece.FloorB) >= 600.0)
					{
						bFloor = true;
						Add(TEXT("floor"), Middle);
						const FVector2D Across = (B - A).GetSafeNormal().GetRotated(90.0);
						Add(TEXT("wall"), Middle + Across * (0.5 * (Piece.FloorHalfWidth + Piece.ValleyHalfWidth)));
					}
				}
				if (!bHead && K == 0 && Piece.TaperB > 0.0f && Piece.TaperB < 1.0f)
				{
					bHead = true;
					Add(TEXT("head"), B);
				}
				if (!bEnd && K == Ravine.Pieces.Num() - 1)
				{
					bEnd = true;
					Add(TEXT("end"), B);
				}
				if (!bBorder)
				{
					// A tile border between A and B along X or along Y: the point where the piece crosses it
					for (int32 Axis = 0; Axis < 2 && !bBorder; ++Axis)
					{
						const double TA = FMath::FloorToDouble(A[Axis] / TileSide), TB = FMath::FloorToDouble(B[Axis] / TileSide);
						if (TA != TB)
						{
							const double Line = FMath::Max(TA, TB) * TileSide;
							const double F = (Line - A[Axis]) / (B[Axis] - A[Axis]);
							bBorder = true;
							Add(TEXT("border"), FMath::Lerp(A, B, F));
						}
					}
				}
				if (!bSide)
				{
					// The valleys' weight alone (the network's carve weight is the greater of the valleys' and the ravines')
					TArray<FVoxelValleySegment> Valleys;
					Network.GatherSegments(FBox2D(Middle - FVector2D(1.0), Middle + FVector2D(1.0)), Valleys);
					float Best = 0.0f;
					for (const FVoxelValleySegment& Valley : Valleys)
					{
						TArray<FVector4f> Rows;
						VoxelValleyCarve::AppendRows(Valley, FVector(Middle, 0.0), Rows);
						float Weight = 0.0f, Floor = 0.0f;
						VoxelValleyCarve::SegmentAt(FVector3f::ZeroVector, Rows[0], Rows[1], Rows[2], Weight, Floor);
						Best = FMath::Max(Best, Weight);
					}
					if (Best > 0.05f && Best < 0.95f)
					{
						bSide = true;
						Add(TEXT("valley side"), Middle);
					}
				}
			}
		}
		if (!bFloor) OutMissing.Add(TEXT("floor and wall"));
		if (!bHead) OutMissing.Add(TEXT("head"));
		if (!bEnd) OutMissing.Add(TEXT("end"));
		if (!bBorder) OutMissing.Add(TEXT("border"));
		if (!bSide) OutMissing.Add(TEXT("valley side"));
		return Out;
	}

	/**
	 * The CPU generator's surface in a column of a request's world: the three chunks about an expected height, read as
	 * HeightParity.Valleys reads them.
	 * @param Generator An initialised CPU generator
	 * @param Base A request of the world (its chunk is replaced)
	 * @param X, Y The column (on the request's voxel grid)
	 * @param Expected The height expected there
	 * @return The surface's height, or FLT_MAX when there is none
	 */
	float RealSurface(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base, double X, double Y, float Expected)
	{
		const double Size = Base.ChunkSize * Base.VoxelSize;
		const int32 CX = FMath::FloorToInt32((X - Base.WorldOrigin.X) / Size);
		const int32 CY = FMath::FloorToInt32((Y - Base.WorldOrigin.Y) / Size);
		const int32 CZ = FMath::FloorToInt32((Expected - Base.WorldOrigin.Z) / Size) - 1;
		const int32 Lx = FMath::Clamp(FMath::RoundToInt32((X - Base.WorldOrigin.X - CX * Size) / Base.VoxelSize), 0, Base.ChunkSize - 1);
		const int32 Ly = FMath::Clamp(FMath::RoundToInt32((Y - Base.WorldOrigin.Y - CY * Size) / Base.VoxelSize), 0, Base.ChunkSize - 1);
		TArray<FVoxelData> Column;
		for (int32 Z = 0; Z < 3; ++Z)
		{
			FVoxelNoiseGenerationRequest Request = Base;
			Request.ChunkCoord = FIntVector(CX, CY, CZ + Z);
			TArray<FVoxelData> Data;
			if (!Generator.GenerateChunkCPU(Request, Data))
			{
				return FLT_MAX;
			}
			for (int32 Lz = 0; Lz < Base.ChunkSize; ++Lz)
			{
				Column.Add(Data[Lx + Ly * Base.ChunkSize + Lz * Base.ChunkSize * Base.ChunkSize]);
			}
		}
		float Height = 0.0f;
		uint8 Material = 0, Biome = 0;
		return FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Column, Base.WorldOrigin.Z + CZ * Size, Base.VoxelSize, Height, Material, Biome) ? Height : FLT_MAX;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineCarveTest,
	"VoxelWorlds.Generation.Ravines.Carve",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineCarveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	TArray<FKept> Kept;
	for (const TPair<FIntPoint, FKept>& Pair : RavinesBySeed(*Network))
	{
		Kept.Add(Pair.Value);
	}
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), Kept.Num()), Kept.Num() >= 20))
	{
		return false;
	}
	Kept.Sort([](const FKept& P, const FKept& Q) { return SeedLess(P.Ravine.Seed, Q.Ravine.Seed); });
	TArray<FString> Missing;
	const TArray<FCarveSite> Sites = CarveSites(*Network, Kept, &Hills, Missing);
	TestEqual(FString::Printf(TEXT("the six kinds of site are found (missing: %s)"), *FString::Join(Missing, TEXT(", "))), Missing.Num(), 0);

	// The point query, the chunk's segment list and its columns, at every column of the sites' chunks
	double MostApart = 0.0, MostOver = 0.0, ChunkApart = 0.0, ValleysApart = 0.0;
	FString WorstAt;
	int32 Columns = 0, Cut = 0;
	for (const FCarveSite& Site : Sites)
	{
		for (const int32 LOD : { 0, 2 })
		{
			FVoxelNoiseGenerationRequest Request;
			Request.ChunkSize = CarveChunkSize;
			Request.VoxelSize = 75.0f * static_cast<float>(1 << LOD);
			Request.LODLevel = LOD;
			Request.WorldMode = EWorldMode::InfinitePlane;
			Request.Valleys = Network;
			const double ChunkWorldSize = Request.ChunkSize * Request.VoxelSize;
			Request.ChunkCoord = FIntVector(FMath::FloorToInt32(Site.At.X / ChunkWorldSize), FMath::FloorToInt32(Site.At.Y / ChunkWorldSize), 0);
			FVoxelChunkValleySegments Segments;
			FVoxelChunkValleySegments::Build(Request, Segments);
			FVoxelChunkValleyColumns ValleyColumns;
			Segments.EvaluateColumns(Request.ChunkSize, Request.VoxelSize, ValleyColumns);
			TestTrue(FString::Printf(TEXT("%s, LOD %d: the chunk's list holds ravine segments"), *Site.Name, LOD), Segments.NumRavines() > 0);
			FVoxelChunkValleySegments ValleysList = Segments;
			ValleysList.RavineData.Reset();
			const FVector Corner = Request.GetChunkWorldPosition();
			int32 SiteCut = 0;
			for (int32 Y = 0; Y < Request.ChunkSize; ++Y)
			{
				for (int32 X = 0; X < Request.ChunkSize; ++X)
				{
					const double WX = Corner.X + X * Request.VoxelSize, WY = Corner.Y + Y * Request.VoxelSize;
					const float Natural = static_cast<float>(Hills(WX, WY));
					const float FromColumns = ValleyColumns.IsEmpty() ? Natural : ValleyColumns.Apply(X + Y * Request.ChunkSize, Natural);
					const float FromList = Segments.Apply(FVector3f(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f), Natural);
					const double FromPoint = Network->ApplyToHeight(WX, WY, Natural);
					const double Valleys = Network->ApplyValleysToHeight(WX, WY, Natural);
					if (FMath::Abs(FromColumns - FromPoint) > MostApart)
					{
						WorstAt = FString::Printf(TEXT("(%.0f, %.0f): point %.4f, chunk %.4f, valleys %.4f, natural %.1f"), WX, WY, FromPoint, FromColumns, Valleys, Natural);
					}
					MostApart = FMath::Max(MostApart, FMath::Abs(FromColumns - FromPoint));
					ChunkApart = FMath::Max(ChunkApart, static_cast<double>(FMath::Abs(FromColumns - FromList)));
					ValleysApart = FMath::Max(ValleysApart, FMath::Abs(ValleysList.Apply(FVector3f(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f), Natural) - Valleys));
					MostOver = FMath::Max(MostOver, FromPoint - Valleys);
					++Columns;
					SiteCut += FromPoint < Valleys - 1.0 ? 1 : 0;
				}
			}
			AddInfo(FString::Printf(TEXT("%s, LOD %d: chunk (%d, %d), %d ravine segments, %d columns cut"), *Site.Name, LOD,
				Request.ChunkCoord.X, Request.ChunkCoord.Y, Segments.NumRavines(), SiteCut));
			Cut += SiteCut;
		}
	}
	AddInfo(FString::Printf(TEXT("%d columns, %d cut by a ravine, the point query and the chunk at most %.4f uu apart (worst %s); the list and the columns %.4f; the valleys alone, point and list, %.4f"),
		Columns, Cut, MostApart, *WorstAt, ChunkApart, ValleysApart));
	TestTrue(TEXT("the sites' chunks have columns the ravines cut"), Cut > Columns / 20);
	TestTrue(TEXT("the point query, the chunk's list and its columns agree within 0.05 uu"), MostApart < 0.05 && ChunkApart < 0.05);

	// A floor's middle past the taper: the floor, where the valleys' height stands over it (or deeper, where another
	// ravine cuts deeper); and three outer half widths to either side, where no ravine reaches, the valleys' height
	int32 OnFloor = 0, Deeper = 0, Unexplained = 0, Above = 0, Away = 0, AwayMoved = 0;
	for (const FKept& Ravine : Kept)
	{
		for (const FVoxelValleySegment& Piece : Ravine.Pieces)
		{
			const FVector2D A(Piece.A), B(Piece.B);
			const FVector2D Middle = 0.5 * (A + B);
			const double Natural = Hills(Middle.X, Middle.Y);
			const double Valleys = Network->ApplyValleysToHeight(Middle.X, Middle.Y, Natural);
			const double Height = Network->ApplyToHeight(Middle.X, Middle.Y, Natural);
			MostOver = FMath::Max(MostOver, Height - Valleys);
			const double Floor = 0.5 * (Piece.FloorA + Piece.FloorB);
			if (Piece.TaperA >= 1.0f && Piece.TaperB >= 1.0f && Natural >= 0.0 && Valleys > Floor + 1.0)
			{
				OnFloor += FMath::Abs(Height - Floor) < 1.0 ? 1 : 0;
				Above += Height >= Floor + 1.0 ? 1 : 0;
				if (Height <= Floor - 1.0)
				{
					// Deeper only where a piece of another ravine reaches the point with a floor at or under the height there,
					// or a piece of its own that counts there: one whose parameter at the point is 0 or more, or which lies
					// in the wedge past its predecessor's end (RavineSegmentAt's rule)
					++Deeper;
					TArray<FVoxelValleySegment> Others;
					Network->GatherRavineSegments(FBox2D(Middle - FVector2D(1.0), Middle + FVector2D(1.0)), Others);
					bool bExplained = false;
					for (const FVoxelValleySegment& Other : Others)
					{
						const FVector2D OA(Other.A), OB(Other.B);
						const double Length2 = FVector2D::DistSquared(OA, OB);
						const double Raw = Length2 > 0.0 ? FVector2D::DotProduct(Middle - OA, OB - OA) / Length2 : 0.0;
						const double T = FMath::Clamp(Raw, 0.0, 1.0);
						const double Distance = FVector2D::Distance(Middle, OA + (OB - OA) * T);
						const bool bHasPrevious = Other.RavinePreviousX != 0 || Other.RavinePreviousY != 0;
						const bool bCounts = Other.Link != Piece.Link || Raw >= 0.0 || !bHasPrevious
							|| FVector2D::DotProduct(Middle - OA, FVector2D(Other.RavinePreviousX, Other.RavinePreviousY)) > 0.0;
						bExplained |= !(Other.A == Piece.A && Other.B == Piece.B) && bCounts && Distance < Other.ValleyHalfWidth && FMath::Lerp(Other.FloorA, Other.FloorB, T) <= Height + 1.0;
					}
					Unexplained += bExplained ? 0 : 1;
				}
			}
			const FVector2D Across = (B - A).GetSafeNormal().GetRotated(90.0);
			for (const double Side : { -1.0, 1.0 })
			{
				const FVector2D P = Middle + Across * (Side * 3.0 * Piece.ValleyHalfWidth);
				if (AnyRavineReaches(*Network, P))
				{
					continue;
				}
				const double N = Hills(P.X, P.Y);
				++Away;
				AwayMoved += SameBits(Network->ApplyToHeight(P.X, P.Y, N), Network->ApplyValleysToHeight(P.X, P.Y, N)) ? 0 : 1;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("floor middles: %d on the floor, %d cut deeper by another ravine, %d over it; %d points three outer half widths off"),
		OnFloor, Deeper, Above, Away));
	TestTrue(TEXT("floor middles hold their floor (20 or more)"), OnFloor >= 20);
	TestEqual(TEXT("no floor middle stands over its floor"), Above, 0);
	TestEqual(TEXT("a floor middle under its floor lies where another piece's floor is as low"), Unexplained, 0);
	TestTrue(TEXT("points off the ravines were sampled (100 or more)"), Away >= 100);
	TestEqual(TEXT("three outer half widths off, where no ravine reaches, the height is the valleys'"), AwayMoved, 0);
	// The point query folds in float from a double natural height: 0.01 uu covers its rounding
	AddInfo(FString::Printf(TEXT("the most the height stands over the valleys' height: %.5f uu"), MostOver));
	TestTrue(TEXT("nowhere is the height over the valleys' height"), MostOver <= 0.01);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHeightRavineParityTest,
	"VoxelWorlds.Generation.HeightParity.Ravines",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHeightRavineParityTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using VoxelGenerationTestRequests::FValleyParityWorld;
	FValleyParityWorld World(nullptr);
	VoxelGenerationTestRequests::AddRavines(World);
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	// The island: a circle of the plane's noise about the plane origin's tile, its falloff (250 to 400 km from the
	// middle) down to 2,000 under a sea at 0; its network over that height with the sea, so its ravines meet the shore
	const double TileSide = World.Network->GetSettings().TileCells * World.Network->GetLattice().GetCellSize();
	const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
	FIslandBowlParams Island;
	Island.Shape = EIslandShape::Circular;
	Island.IslandRadius = 250000.0f;
	Island.SizeY = 250000.0f;
	Island.FalloffWidth = 150000.0f;
	Island.FalloffType = EIslandFalloffType::Smooth;
	Island.CenterX = static_cast<float>((OriginTile.X + 0.5) * TileSide);
	Island.CenterY = static_cast<float>((OriginTile.Y + 0.5) * TileSide);
	Island.EdgeHeight = -2000.0f;
	FVoxelValleyGround IslandGround = World.Ground;
	IslandGround.Height = [PlaneHeight = World.Ground.Height, Island](double X, double Y)
	{
		return static_cast<double>(FIslandBowlWorldMode::ComposeTerrainHeight(static_cast<float>(X), static_cast<float>(Y), static_cast<float>(PlaneHeight(X, Y)), Island));
	};
	IslandGround.bSea = true;
	IslandGround.SeaLevel = 0.0;
	const TSharedRef<FVoxelValleyNetwork> IslandNetwork = MakeShared<FVoxelValleyNetwork>(VoxelGenerationTestRequests::MakeRavineParitySettings(), IslandGround);

	struct FWorld
	{
		const TCHAR* Name;
		TSharedRef<FVoxelValleyNetwork> Network;
		TSharedRef<IVoxelWorldMode> Mode;
		FVoxelNoiseGenerationRequest Base;
	};
	TArray<FWorld> Worlds;
	{
		FVoxelNoiseGenerationRequest Base = World.MakeRequest(World.PlaneOrigin);
		Base.bEnableBiomes = false;
		Base.BiomeConfiguration = nullptr;
		Base.bEnableCaves = false;
		TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(World.Terrain);
		Mode->SetValleyNetwork(World.Network);
		Worlds.Add({ TEXT("plane"), World.Network.ToSharedRef(), Mode, Base });
	}
	{
		FVoxelNoiseGenerationRequest Base = World.MakeRequest(World.PlaneOrigin);
		Base.bEnableBiomes = false;
		Base.BiomeConfiguration = nullptr;
		Base.bEnableCaves = false;
		Base.WorldMode = EWorldMode::IslandBowl;
		Base.IslandParams = Island;
		Base.Valleys = IslandNetwork;
		TSharedRef<FIslandBowlWorldMode> Mode = MakeShared<FIslandBowlWorldMode>(World.Terrain, Island);
		Mode->SetValleyNetwork(IslandNetwork);
		Worlds.Add({ TEXT("island"), IslandNetwork, Mode, Base });
	}

	for (const FWorld& Each : Worlds)
	{
		const TArray<FKept> Kept = KeptIn(*Each.Network, TilesAround(OriginTile, 1));
		TestTrue(FString::Printf(TEXT("%s: 20 kept ravines or more about the origin's tile (%d)"), Each.Name, Kept.Num()), Kept.Num() >= 20);
		TArray<FString> Missing;
		const TArray<FCarveSite> Sites = CarveSites(*Each.Network, Kept, Each.Network->GetGround().Height, Missing);
		TestEqual(FString::Printf(TEXT("%s: the six kinds of site are found (missing: %s)"), Each.Name, *FString::Join(Missing, TEXT(", "))), Missing.Num(), 0);

		// Each site and four columns about it, on the chunks' voxel grid
		const double VoxelSize = Each.Base.VoxelSize;
		int32 Points = 0, Moved = 0;
		double Worst = 0.0;
		for (const FCarveSite& Site : Sites)
		{
			for (const FVector2D& Offset : { FVector2D(0, 0), FVector2D(-2, 0), FVector2D(2, 0), FVector2D(0, -2), FVector2D(0, 2) })
			{
				const FVector2D Raw = Site.At + Offset * VoxelSize;
				const FVector2D P(Each.Base.WorldOrigin.X + FMath::RoundToDouble((Raw.X - Each.Base.WorldOrigin.X) / VoxelSize) * VoxelSize,
					Each.Base.WorldOrigin.Y + FMath::RoundToDouble((Raw.Y - Each.Base.WorldOrigin.Y) / VoxelSize) * VoxelSize);
				// A heightmap mode's surface on the up-line: (X, Y, GetTerrainHeightAt)
				const float Analytic = static_cast<float>(Each.Mode->GetSurfaceOnUpLine(FVector(static_cast<float>(P.X), static_cast<float>(P.Y), 0.0), World.Noise).Position.Z);
				const double Natural = Each.Network->GetGround().Height(P.X, P.Y);
				Moved += Each.Network->ApplyValleysToHeight(P.X, P.Y, Natural) - Analytic >= VoxelSize ? 1 : 0;
				const float Real = RealSurface(Generator, Each.Base, P.X, P.Y, Analytic);
				++Points;
				if (!TestTrue(FString::Printf(TEXT("%s, %s: a surface near (%.0f, %.0f)"), Each.Name, *Site.Name, P.X, P.Y), Real != FLT_MAX))
				{
					continue;
				}
				Worst = FMath::Max(Worst, static_cast<double>(FMath::Abs(Analytic - Real)));
				TestTrue(FString::Printf(TEXT("%s, %s (%.0f, %.0f): analytic %.1f on the real surface %.1f within a voxel"), Each.Name, *Site.Name, P.X, P.Y, Analytic, Real),
					FMath::Abs(Analytic - Real) < VoxelSize);
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d points, %d cut a voxel or more under the valleys' height by a ravine, the worst |analytic - real| %.2f voxels"),
			Each.Name, Points, Moved, Worst / VoxelSize));
		TestTrue(FString::Printf(TEXT("%s: the ravines cut the ground at 8 points or more (non-vacuous)"), Each.Name), Moved >= 8);
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineSlabTest,
	"VoxelWorlds.Generation.Ravines.Slab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineSlabTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using VoxelGenerationTestRequests::FValleyParityWorld;
	FValleyParityWorld World(nullptr);
	VoxelGenerationTestRequests::AddRavines(World);
	FVoxelValleySettings OffSettings = VoxelGenerationTestRequests::MakeRavineParitySettings();
	OffSettings.bEnableRavines = false;
	FInfinitePlaneWorldMode Mode(World.Terrain);
	Mode.SetValleyNetwork(World.Network);
	FInfinitePlaneWorldMode ValleysMode(World.Terrain);
	ValleysMode.SetValleyNetwork(MakeShared<FVoxelValleyNetwork>(OffSettings, World.Ground));

	const FIntPoint OriginTile = World.Network->TileOf(World.Network->CellOf(FVector2D(World.PlaneOrigin)));
	const TArray<FKept> Kept = KeptIn(*World.Network, TilesAround(OriginTile, 1));
	TestTrue(FString::Printf(TEXT("20 kept ravines or more about the origin's tile (%d)"), Kept.Num()), Kept.Num() >= 20);
	TArray<FString> Missing;
	TArray<FVector2D> Places;
	for (const FCarveSite& Site : CarveSites(*World.Network, Kept, World.Ground.Height, Missing))
	{
		Places.Add(Site.At);
	}
	TestEqual(FString::Printf(TEXT("the six kinds of site are found (missing: %s)"), *FString::Join(Missing, TEXT(", "))), Missing.Num(), 0);
	// And a piece's middle of every ravine
	for (const FKept& Ravine : Kept)
	{
		const FVoxelValleySegment& Piece = Ravine.Pieces[Ravine.Pieces.Num() / 2];
		Places.Add(FVector2D(0.5 * (Piece.A + Piece.B)));
	}

	// Each place's footprint (a chunk's columns), its lowest height sampled every 75 uu, against its surface range
	const double Column = 32 * 75.0;
	int32 Footprints = 0, Under = 0, UnderValleysRange = 0;
	for (const FVector2D& Place : Places)
	{
		const FVector2D Min(World.PlaneOrigin.X + FMath::FloorToDouble((Place.X - World.PlaneOrigin.X) / Column) * Column,
			World.PlaneOrigin.Y + FMath::FloorToDouble((Place.Y - World.PlaneOrigin.Y) / Column) * Column);
		const FVector2D Max = Min + FVector2D(Column);
		const FFloatInterval Range = Mode.GetSurfaceRange(Min, Max, World.Noise);
		const FFloatInterval ValleysRange = ValleysMode.GetSurfaceRange(Min, Max, World.Noise);
		float Lowest = MAX_flt;
		for (double Y = Min.Y; Y <= Max.Y; Y += 75.0)
		{
			for (double X = Min.X; X <= Max.X; X += 75.0)
			{
				Lowest = FMath::Min(Lowest, Mode.GetTerrainHeightAt(static_cast<float>(X), static_cast<float>(Y), World.Noise));
			}
		}
		++Footprints;
		Under += Lowest < Range.Min - 1.0f ? 1 : 0;
		UnderValleysRange += Lowest < ValleysRange.Min - 1.0f ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d footprints over ravines; %d would lie under the range the valleys' floors alone widen"), Footprints, UnderValleysRange));
	TestTrue(TEXT("footprints over ravines were tried (20 or more)"), Footprints >= 20);
	TestTrue(TEXT("the valleys' floors alone leave some footprint's ground under its range (non-vacuous)"), UnderValleysRange > 0);
	TestEqual(TEXT("no footprint's ground lies under its surface range"), Under, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineNoNewPitTest,
	"VoxelWorlds.Generation.Ravines.NoNewPit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineNoNewPitTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	TArray<FKept> Kept;
	for (const TPair<FIntPoint, FKept>& Pair : RavinesBySeed(*Network))
	{
		Kept.Add(Pair.Value);
	}
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), Kept.Num()), Kept.Num() >= 20))
	{
		return false;
	}
	// The 8 longest, ties by the seed's cell
	Kept.Sort([](const FKept& P, const FKept& Q)
	{
		return P.Ravine.Length != Q.Ravine.Length ? P.Ravine.Length > Q.Ravine.Length : SeedLess(P.Ravine.Seed, Q.Ravine.Seed);
	});
	for (int32 K = 0; K < 8; ++K)
	{
		const FVoxelRavine& Ravine = Kept[K].Ravine;
		// The ravine cuts: some piece's middle lies 1 m or more under the valleys' height
		double MostCut = 0.0;
		for (const FVoxelValleySegment& Piece : Kept[K].Pieces)
		{
			const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
			const double Natural = Hills(Middle.X, Middle.Y);
			MostCut = FMath::Max(MostCut, Network->ApplyValleysToHeight(Middle.X, Middle.Y, Natural) - Network->ApplyToHeight(Middle.X, Middle.Y, Natural));
		}
		const double Flood = Network->MeasureRavineNewFlood(Ravine, 400.0);
		AddInfo(FString::Printf(TEXT("ravine at (%d, %d): %.0f uu long, its end %d, cut %.0f uu at most; new standing water %.2f uu"),
			Ravine.Seed.X, Ravine.Seed.Y, Ravine.Length, static_cast<int32>(Ravine.End), MostCut, Flood));
		TestTrue(FString::Printf(TEXT("ravine at (%d, %d) cuts the ground (non-vacuous)"), Ravine.Seed.X, Ravine.Seed.Y), MostCut >= 100.0);
		TestTrue(FString::Printf(TEXT("ravine at (%d, %d): at most 25 uu of standing water where there was none (%.2f)"), Ravine.Seed.X, Ravine.Seed.Y, Flood), Flood <= 25.0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineFloodMeasureTest,
	"VoxelWorlds.Generation.Ravines.FloodMeasure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineFloodMeasureTest::RunTest(const FString& Parameters)
{
	// A grid of 400 uu over [-6000, 6000]: 31 points each way, the disc of radius 2000 about the middle
	const FBox2D Box(FVector2D(-6000.0), FVector2D(6000.0));
	auto InDisc = [](double X, double Y) { return X * X + Y * Y < 2000.0 * 2000.0; };
	using VoxelRavinesPrivate::MeasureNewFlood;

	// A pit 100 deep in flat ground: water 100 deep where there was none
	const double Pit = MeasureNewFlood(Box, 400.0, [](double, double) { return 0.0; },
		[&InDisc](double X, double Y) { return InDisc(X, Y) ? -100.0 : 0.0; });
	TestEqual(TEXT("a pit 100 deep in flat ground: 100"), Pit, 100.0, 1e-9);

	// The same pit with a channel at its depth out to the grid's border: it drains
	const double Drained = MeasureNewFlood(Box, 400.0, [](double, double) { return 0.0; },
		[&InDisc](double X, double Y) { return InDisc(X, Y) || (X > 0.0 && FMath::Abs(Y) < 500.0) ? -100.0 : 0.0; });
	TestEqual(TEXT("the pit drained by a channel: 0"), Drained, 0.0, 1e-9);

	// A pit where there was one already: its water is not new, the dry ground about it gets none
	const double Old = MeasureNewFlood(Box, 400.0, [&InDisc](double X, double Y) { return InDisc(X, Y) ? -100.0 : 0.0; },
		[&InDisc](double X, double Y) { return InDisc(X, Y) ? -300.0 : 0.0; });
	TestEqual(TEXT("a pit deepened where there was water: 0"), Old, 0.0, 1e-9);

	// A pit 300 deep in ground falling 10 % toward -X: it fills to its lowest rim, the first point outside the disc on
	// the low side (-2000, 0) at -200; its deepest point (-1600, 0) lies at -460, under 260 of water
	const double Slope = MeasureNewFlood(Box, 400.0, [](double X, double) { return 0.1 * X; },
		[&InDisc](double X, double Y) { return 0.1 * X - (InDisc(X, Y) ? 300.0 : 0.0); });
	TestEqual(TEXT("a pit 300 deep in a slope: 260"), Slope, 260.0, 1e-6);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineReliefWeightTest,
	"VoxelWorlds.Generation.Ravines.ReliefWeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineReliefWeightTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;

	// The carve weight on the made hills: 1 on every floor's middle past the taper, the valleys' own (a network with
	// ravines off) three outer half widths off, where no ravine reaches
	{
		const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
		FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
		OffSettings.bEnableRavines = false;
		const FVoxelValleyNetwork Off(OffSettings, MakeHillsGround());
		int32 Middles = 0, NotWhole = 0, Away = 0, AwayDiffer = 0;
		for (const TPair<FIntPoint, FKept>& Pair : RavinesBySeed(*Network))
		{
			for (const FVoxelValleySegment& Piece : Pair.Value.Pieces)
			{
				const FVector2D A(Piece.A), B(Piece.B);
				const FVector2D Middle = 0.5 * (A + B);
				if (Piece.TaperA >= 1.0f && Piece.TaperB >= 1.0f)
				{
					++Middles;
					NotWhole += Network->GetCarveWeightAt(Middle.X, Middle.Y) == 1.0f ? 0 : 1;
				}
				const FVector2D Across = (B - A).GetSafeNormal().GetRotated(90.0);
				for (const double Side : { -1.0, 1.0 })
				{
					const FVector2D P = Middle + Across * (Side * 3.0 * Piece.ValleyHalfWidth);
					if (!AnyRavineReaches(*Network, P))
					{
						++Away;
						AwayDiffer += Network->GetCarveWeightAt(P.X, P.Y) == Off.GetCarveWeightAt(P.X, P.Y) ? 0 : 1;
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%d floor middles, %d points three outer half widths off"), Middles, Away));
		TestTrue(TEXT("floor middles past the taper were tried (100 or more)"), Middles >= 100);
		TestEqual(TEXT("the carve weight is 1 on every floor's middle past the taper"), NotWhole, 0);
		TestTrue(TEXT("points off the ravines were tried (100 or more)"), Away >= 100);
		TestEqual(TEXT("three outer half widths off, the carve weight is the valleys'"), AwayDiffer, 0);
	}

	// A chunk over a ravine's floor on the noise plane: its keep table is KeepAt at every column, 0 on the floor
	VoxelGenerationTestRequests::FHeldRequest Held;
	VoxelGenerationTestRequests::FValleyParityWorld World(Held.Hold(VoxelGenerationTestRequests::MakeDefaultParityBiomes()));
	VoxelGenerationTestRequests::AddRavines(World);
	FVoxelNoiseGenerationRequest Request;
	if (!TestTrue(TEXT("a ravine floor's chunk is found"), VoxelGenerationTestRequests::MakeRavineParityFloorRequest(World, Request)))
	{
		return false;
	}
	UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>();
	Shape->Settings.Relief3D.bEnabled = true;
	Shape->Settings.Relief3D.bRegionMask = false;
	Shape->Settings.Relief3D.bSlopeWeight = false;
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	Config->VoxelSize = 75.0f;
	Config->WorldSeed = 1234;
	Config->TerrainShapeConfiguration = Shape;
	Request.Relief3D = FVoxelRelief3D::MakeParams(*Config);
	TestTrue(TEXT("the relief is on"), Request.Relief3D.bEnabled);
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	FVoxelNoiseGenerationRequest ValleysOnly = Request;
	FVoxelValleySettings OffSettings = VoxelGenerationTestRequests::MakeRavineParitySettings();
	OffSettings.bEnableRavines = false;
	ValleysOnly.Valleys = MakeShared<FVoxelValleyNetwork>(OffSettings, World.Ground);
	FVoxelChunkReliefColumns ValleysTable;
	FVoxelChunkReliefColumns::Build(ValleysOnly, ValleysTable);

	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
	Mode->SetRelief3D(Request.Relief3D);
	Mode->SetValleyNetwork(Request.Valleys);
	const FVoxelWaterLevels Water;
	const int32 N = Request.ChunkSize;
	float Worst = 0.0f;
	int32 Gone = 0, ByRavine = 0;
	for (int32 Y = 0; Y < N; ++Y)
	{
		for (int32 X = 0; X < N; ++X)
		{
			const FVector P = Request.GetChunkWorldPosition() + FVector(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f);
			const float Keep = Table.Keep.Num() > 0 ? Table.Get(X + Y * N) : 1.0f;
			const float ValleysKeep = ValleysTable.Keep.Num() > 0 ? ValleysTable.Get(X + Y * N) : 1.0f;
			Worst = FMath::Max(Worst, FMath::Abs(Keep - FVoxelRelief3D::KeepAt(*Mode, P.X, P.Y, &Request.Conditioning, Water)));
			Gone += Keep <= 1e-3f ? 1 : 0;
			ByRavine += Keep < ValleysKeep - 1e-3f ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("the ravine's chunk: %d columns of keep 0, %d kept less than by the valleys alone; the table and KeepAt %g apart at most"), Gone, ByRavine, Worst));
	TestTrue(TEXT("the ravine's floor keeps the relief off some columns"), Gone > 0);
	TestTrue(TEXT("the ravine keeps the relief off columns the valleys alone do not (non-vacuous)"), ByRavine > 0);
	TestTrue(FString::Printf(TEXT("the table is KeepAt at every column (worst %g)"), Worst), Worst <= 1e-4f);
	return true;
}

namespace VoxelRavineTest
{
	/** A place on a ravine's centre line: the line through its pieces' ends, sampled by arc */
	struct FLineSample
	{
		/** The place, and the unit normal of its piece in XY */
		FVector2D At = FVector2D::ZeroVector;
		FVector2D Across = FVector2D::ZeroVector;

		/** Its arc from the seed along the pieces */
		double Arc = 0.0;

		/** The line's floor and taper there: the lerps of its piece's two ends' */
		double Floor = 0.0;
		float Taper = 0.0f;

		/** Its piece's index in the ravine, and its distance along the piece to the piece's end (the next joint) */
		int32 Piece = 0;
		double ToJoint = 0.0;
	};

	/**
	 * A ravine's centre line sampled every Step of arc along its pieces (the straight chords between its samples), from
	 * the seed to its end.
	 * @param Ravine The kept ravine
	 * @param Step The arc between two places
	 * @return The places
	 */
	TArray<FLineSample> SampleLine(const FKept& Ravine, double Step)
	{
		TArray<FLineSample> Out;
		double Start = 0.0, Next = 0.0;
		for (int32 K = 0; K < Ravine.Pieces.Num(); ++K)
		{
			const FVoxelValleySegment& Piece = Ravine.Pieces[K];
			const FVector2D A(Piece.A), B(Piece.B);
			const double Chord = FVector2D::Distance(A, B);
			const FVector2D Across = (B - A).GetSafeNormal().GetRotated(90.0);
			for (; Next <= Start + Chord; Next += Step)
			{
				const double F = Chord > 0.0 ? (Next - Start) / Chord : 0.0;
				FLineSample& Sample = Out.AddDefaulted_GetRef();
				Sample.At = FMath::Lerp(A, B, F);
				Sample.Across = Across;
				Sample.Arc = Next;
				Sample.Floor = FMath::Lerp(Piece.FloorA, Piece.FloorB, F);
				Sample.Taper = FMath::Lerp(Piece.TaperA, Piece.TaperB, static_cast<float>(F));
				Sample.Piece = K;
				Sample.ToJoint = (1.0 - F) * Chord;
			}
			Start += Chord;
		}
		return Out;
	}

	/** @return Whether a piece of a ravine other than the one seeded at a cell comes within its outer half width of a point (XY) */
	bool OtherRavineReaches(const FVoxelValleyNetwork& Network, const FVector2D& P, const FIntPoint& Seed)
	{
		TArray<FVoxelValleySegment> Pieces;
		Network.GatherRavineSegments(FBox2D(P - FVector2D(1.0), P + FVector2D(1.0)), Pieces);
		for (const FVoxelValleySegment& Piece : Pieces)
		{
			if (Piece.Link != Seed && FVector2D::Distance(P, FMath::ClosestPointOnSegment2D(P, FVector2D(Piece.A), FVector2D(Piece.B))) < Piece.ValleyHalfWidth)
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * Which of a ravine's own pieces decides the ravines' cut at a point, recomputed in double as the capsule step gives
	 * it (the distance to the piece clamped to its two ends): the piece whose weight times its floor under the valleys'
	 * height is the least, and its parameter along itself unclamped.
	 * @param Ravine The ravine
	 * @param P The point
	 * @param Valleys The valleys' height there
	 * @param OutT The deciding piece's unclamped parameter at the point
	 * @return The deciding piece's index, -1 when none of its pieces cuts there
	 */
	int32 DecidingOwnPiece(const FKept& Ravine, const FVector2D& P, double Valleys, double& OutT)
	{
		int32 Best = -1;
		double BestCut = 0.0;
		for (int32 K = 0; K < Ravine.Pieces.Num(); ++K)
		{
			const FVoxelValleySegment& Piece = Ravine.Pieces[K];
			const FVector2D A(Piece.A), AB = FVector2D(Piece.B) - A;
			const double Length2 = AB.SizeSquared();
			const double Raw = Length2 > 0.0 ? FVector2D::DotProduct(P - A, AB) / Length2 : 0.0;
			const double T = FMath::Clamp(Raw, 0.0, 1.0);
			const double D = FVector2D::Distance(P, A + AB * T);
			if (D >= Piece.ValleyHalfWidth)
			{
				continue;
			}
			const double U = FMath::Clamp((D - Piece.FloorHalfWidth) / FMath::Max(1.0, static_cast<double>(Piece.ValleyHalfWidth - Piece.FloorHalfWidth)), 0.0, 1.0);
			const double Weight = (1.0 - U * U * (3.0 - 2.0 * U)) * FMath::Lerp(static_cast<double>(Piece.TaperA), static_cast<double>(Piece.TaperB), T);
			const double Cut = Weight * FMath::Min(FMath::Lerp(Piece.FloorA, Piece.FloorB, T) - Valleys, 0.0);
			if (Cut < BestCut)
			{
				BestCut = Cut;
				Best = K;
				OutT = Raw;
			}
		}
		return Best;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineFloorFollowsLineTest,
	"VoxelWorlds.Generation.Ravines.FloorFollowsLine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineFloorFollowsLineTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
	OffSettings.bEnableRavines = false;
	const FVoxelValleyNetwork Off(OffSettings, MakeHillsGround());
	const FVoxelValleyGround& Ground = Network->GetGround();
	TArray<FKept> Kept;
	for (const TPair<FIntPoint, FKept>& Pair : RavinesBySeed(*Network))
	{
		Kept.Add(Pair.Value);
	}
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), Kept.Num()), Kept.Num() >= 20))
	{
		return false;
	}
	Kept.Sort([](const FKept& P, const FKept& Q) { return SeedLess(P.Ravine.Seed, Q.Ravine.Seed); });

	// The steepest ravine: the one with the greatest fall of its floor over one piece, ties by the seed's cell
	int32 Steepest = 0;
	double SteepestFall = -1.0;
	for (int32 Index = 0; Index < Kept.Num(); ++Index)
	{
		for (const FVoxelValleySegment& Piece : Kept[Index].Pieces)
		{
			if (Piece.FloorA - Piece.FloorB > SteepestFall)
			{
				SteepestFall = Piece.FloorA - Piece.FloorB;
				Steepest = Index;
			}
		}
	}

	// Every 25 uu of arc along each ravine's centre line and at half its floor half width to either side, where no other
	// ravine reaches, no valley does and the ground is land: the height against the line's floor there (or the valleys'
	// height, where that lies under the floor: nothing cuts the ground there)
	constexpr double Step = 25.0;
	int32 Checked = 0, OnSteep = 0, UnderCentre = 0, UnderSide = 0, Above = 0;
	double WorstCentre = 0.0, WorstSide = 0.0, WorstAbove = 0.0, WorstDrop = 0.0;
	FString WorstCentreAt, WorstSideAt, WorstAboveAt, WorstDropAt;
	// Where an under-floor sample on the centre line is decided: a later piece of its own ravine before that piece's start
	// (parameter under 0), a later piece's body, its own piece or an earlier one
	int32 ByLaterStartCap = 0, ByLaterBody = 0, ByOwnOrEarlier = 0, ByNone = 0;
	for (int32 Index = 0; Index < Kept.Num(); ++Index)
	{
		const FKept& Ravine = Kept[Index];
		const FIntPoint Seed = Ravine.Ravine.Seed;
		const double Half = 0.5 * Ravine.Ravine.FloorHalfWidth;
		const TArray<FLineSample> Samples = SampleLine(Ravine, Step);
		double LastHeight = 0.0;
		int32 LastChecked = -2;
		for (int32 S = 0; S < Samples.Num(); ++S)
		{
			const FLineSample& Sample = Samples[S];
			const FVoxelValleySegment& Piece = Ravine.Pieces[Sample.Piece];
			for (const double Side : { 0.0, -1.0, 1.0 })
			{
				const FVector2D Q = Sample.At + Sample.Across * (Side * Half);
				const double Natural = Hills(Q.X, Q.Y);
				if ((Ground.bSea && Natural < Ground.SeaLevel) || Off.GetCarveWeightAt(Q.X, Q.Y) > 0.0f || OtherRavineReaches(*Network, Q, Seed))
				{
					continue;
				}
				const double Valleys = Network->ApplyValleysToHeight(Q.X, Q.Y, Natural);
				const double Height = Network->ApplyToHeight(Q.X, Q.Y, Natural);
				const double Under = FMath::Min(Valleys, Sample.Floor) - Height;
				++Checked;
				OnSteep += Piece.FloorA - Piece.FloorB >= 100.0 ? 1 : 0;
				const FString Where = FString::Printf(TEXT("ravine [%d, %d] piece %d of %d, %.0f uu before its end, arc %.0f, side %+.0f: height %.1f, line floor %.1f, valleys %.1f"),
					Seed.X, Seed.Y, Sample.Piece, Ravine.Pieces.Num(), Sample.ToJoint, Sample.Arc, Side * Half, Height, Sample.Floor, Valleys);
				if (Side == 0.0)
				{
					if (Under > WorstCentre)
					{
						WorstCentre = Under;
						WorstCentreAt = Where;
					}
					if (Under > 2.0)
					{
						++UnderCentre;
						double T = 0.0;
						const int32 Decider = DecidingOwnPiece(Ravine, Q, Valleys, T);
						ByNone += Decider < 0 ? 1 : 0;
						ByLaterStartCap += Decider > Sample.Piece && T < 0.0 ? 1 : 0;
						ByLaterBody += Decider > Sample.Piece && T >= 0.0 ? 1 : 0;
						ByOwnOrEarlier += Decider >= 0 && Decider <= Sample.Piece ? 1 : 0;
					}
					// The largest drop between two neighbouring places on the centre line, both checked
					if (LastChecked == S - 1 && LastHeight - Height > WorstDrop)
					{
						WorstDrop = LastHeight - Height;
						WorstDropAt = Where;
					}
					LastHeight = Height;
					LastChecked = S;
					if (Index == Steepest)
					{
						UE_LOG(LogTemp, Display, TEXT("[RavineProfile] [%d, %d] arc %7.0f piece %3d before_joint %6.0f line_floor %8.1f valleys %8.1f height %8.1f under %7.1f"),
							Seed.X, Seed.Y, Sample.Arc, Sample.Piece, Sample.ToJoint, Sample.Floor, Valleys, Height, Under);
					}
				}
				else
				{
					if (Under > WorstSide)
					{
						WorstSide = Under;
						WorstSideAt = Where;
					}
					UnderSide += Under > 30.0 ? 1 : 0;
				}
				// Over the floor where the piece's weight is 1 and the ground stands over the floor
				if (Sample.Taper >= 1.0f && Valleys > Sample.Floor + 2.0)
				{
					const double Over = Height - Sample.Floor;
					if (Over > WorstAbove)
					{
						WorstAbove = Over;
						WorstAboveAt = Where;
					}
					Above += Over > 2.0 ? 1 : 0;
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] %d ravines, the steepest [%d, %d] (its floor falls %.1f uu over one piece); %d places checked, %d on pieces whose floor falls 100 uu or more"),
		Kept.Num(), Kept[Steepest].Ravine.Seed.X, Kept[Steepest].Ravine.Seed.Y, SteepestFall, Checked, OnSteep));
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] on the line: %d places more than 2 uu under the line's floor, the worst %.1f uu (%s)"), UnderCentre, WorstCentre, *WorstCentreAt));
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] under the line's floor on the line, decided by: a later piece of its own before that piece's start %d, a later piece's body %d, its own or an earlier piece %d, none of its own %d"),
		ByLaterStartCap, ByLaterBody, ByOwnOrEarlier, ByNone));
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] the largest drop between two places 25 uu apart on the line: %.1f uu (%s)"), WorstDrop, *WorstDropAt));
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] at half the floor half width to a side: %d places more than 30 uu under, the worst %.1f uu (%s)"), UnderSide, WorstSide, *WorstSideAt));
	AddInfo(FString::Printf(TEXT("[FloorFollowsLine] over the floor where the weight is 1: %d places more than 2 uu over, the worst %.2f uu (%s)"), Above, WorstAbove, *WorstAboveAt));
	TestTrue(FString::Printf(TEXT("1000 places or more checked (%d)"), Checked), Checked >= 1000);
	TestTrue(FString::Printf(TEXT("100 places or more on pieces whose floor falls 100 uu or more (%d)"), OnSteep), OnSteep >= 100);
	TestEqual(TEXT("on the line, no place lies more than 2 uu under the line's floor"), UnderCentre, 0);
	TestEqual(TEXT("at half the floor half width to a side, no place lies more than 30 uu under the line's floor"), UnderSide, 0);
	TestEqual(TEXT("where the weight is 1 and the ground stands over the floor, no place lies more than 2 uu over it"), Above, 0);
	return true;
}

namespace VoxelRavineTest
{
	/**
	 * A hand-made ravine: one piece between each two neighbouring points, a floor at each point, one floor half width and
	 * outer half width, a taper of 1, each piece's predecessor set as the tile build sets it.
	 * @param Points The line's vertices (XY, z 0)
	 * @param Floors The floor at each vertex
	 * @return The pieces, upper to lower
	 */
	TArray<FVoxelValleySegment> MakeChain(const TArray<FVector>& Points, const TArray<double>& Floors, float FloorHalfWidth, float OuterHalfWidth)
	{
		TArray<FVoxelValleySegment> Pieces;
		for (int32 K = 0; K + 1 < Points.Num(); ++K)
		{
			FVoxelValleySegment Piece;
			Piece.A = Points[K];
			Piece.B = Points[K + 1];
			Piece.FloorA = Floors[K];
			Piece.FloorB = Floors[K + 1];
			Piece.FloorHalfWidth = FloorHalfWidth;
			Piece.ValleyHalfWidth = OuterHalfWidth;
			Piece.TaperA = 1.0f;
			Piece.TaperB = 1.0f;
			VoxelValleyCarve::SetRavinePrevious(Piece, K > 0 ? &Pieces.Last() : nullptr);
			Pieces.Add(Piece);
		}
		return Pieces;
	}

	/** @return The pieces' rows as a chunk's list holds them, in the frame of the world's origin */
	TArray<FVector4f> ChainRows(const TArray<FVoxelValleySegment>& Pieces)
	{
		TArray<FVector4f> Rows;
		for (const FVoxelValleySegment& Piece : Pieces)
		{
			VoxelValleyCarve::AppendRavineRows(Piece, FVector::ZeroVector, Rows);
		}
		return Rows;
	}

	/**
	 * The height a list of ravine rows cuts into flat ground at a point, as a chunk's list folds them (RavineSegmentAt,
	 * FoldRavine); and the greatest of their weights there.
	 */
	float ChainHeight(const TArray<FVector4f>& Rows, const FVector2f& P, float Ground, float& OutWeight)
	{
		float RavineCut = 0.0f;
		OutWeight = 0.0f;
		for (int32 Row = 0; Row < Rows.Num(); Row += VoxelValleyCarve::SegmentStride)
		{
			float Weight = 0.0f, Floor = 0.0f;
			VoxelValleyCarve::RavineSegmentAt(P, Rows[Row], Rows[Row + 1], Rows[Row + 2], Weight, Floor);
			OutWeight = FMath::Max(OutWeight, Weight);
			if (Weight > 0.0f)
			{
				VoxelValleyCarve::FoldRavine(Weight, Floor, Ground, RavineCut);
			}
		}
		return Ground + RavineCut;
	}

	/** @return The place at an arc along a polyline, and through OutDirection its piece's unit direction */
	FVector2D AlongPolyline(const TArray<FVector>& Points, double Arc, FVector2D& OutDirection)
	{
		for (int32 K = 0; K + 1 < Points.Num(); ++K)
		{
			const FVector2D A(Points[K]), B(Points[K + 1]);
			const double Chord = FVector2D::Distance(A, B);
			OutDirection = (B - A) / Chord;
			if (Arc <= Chord || K + 2 == Points.Num())
			{
				return A + OutDirection * Arc;
			}
			Arc -= Chord;
		}
		OutDirection = FVector2D(1.0, 0.0);
		return FVector2D(Points[0]);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineStraightChainTest,
	"VoxelWorlds.Generation.Ravines.StraightChain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineStraightChainTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	// Three pieces of 1500 uu, the floor falling 300 uu a piece from 3000, a floor half width of 600 and an outer one of
	// 1100, over flat ground at 10000: the floor along the line is 3000 less a fifth of the arc
	constexpr float FloorHalfWidth = 600.0f, OuterHalfWidth = 1100.0f, Ground = 10000.0f;
	const TArray<double> Floors = { 3000.0, 2700.0, 2400.0, 2100.0 };
	auto LineFloor = [](double Arc) { return 3000.0 - 0.2 * Arc; };

	// Straight: along the axis and at half the floor half width to each side, the height is the line's floor
	{
		const TArray<FVector> Points = { FVector(0.0), FVector(1500.0, 0.0, 0.0), FVector(3000.0, 0.0, 0.0), FVector(4500.0, 0.0, 0.0) };
		const TArray<FVector4f> Rows = ChainRows(MakeChain(Points, Floors, FloorHalfWidth, OuterHalfWidth));
		double Worst = 0.0;
		FString WorstAt;
		int32 Places = 0;
		for (double Arc = 0.0; Arc <= 4500.0; Arc += 10.0)
		{
			for (const double Side : { 0.0, -0.5 * FloorHalfWidth, 0.5 * FloorHalfWidth })
			{
				float Weight = 0.0f;
				const float Height = ChainHeight(Rows, FVector2f(static_cast<float>(Arc), static_cast<float>(Side)), Ground, Weight);
				const double Off = FMath::Abs(Height - LineFloor(Arc));
				++Places;
				if (Off > Worst)
				{
					Worst = Off;
					WorstAt = FString::Printf(TEXT("arc %.0f, side %+.0f: height %.2f, line floor %.2f"), Arc, Side, Height, LineFloor(Arc));
				}
			}
		}
		AddInfo(FString::Printf(TEXT("[StraightChain] straight: %d places, the height at most %.3f uu off the line's floor (%s)"), Places, Worst, *WorstAt));
		TestTrue(FString::Printf(TEXT("straight: the height is linear in the arc within 0.5 uu, with no flat step before a joint (worst %.3f)"), Worst), Worst <= 0.5);
	}

	// Bent 30 degrees at each joint: along the axis the height is the line's floor; every point within the floor half
	// width of the line has a weight of 1, the wedge on the bend's outer side included
	{
		TArray<FVector> Points = { FVector(0.0) };
		for (int32 K = 0; K < 3; ++K)
		{
			const double Angle = FMath::DegreesToRadians(30.0 * K);
			Points.Add(Points.Last() + 1500.0 * FVector(FMath::Cos(Angle), FMath::Sin(Angle), 0.0));
		}
		const TArray<FVoxelValleySegment> Pieces = MakeChain(Points, Floors, FloorHalfWidth, OuterHalfWidth);
		const TArray<FVector4f> Rows = ChainRows(Pieces);
		double Worst = 0.0;
		FString WorstAt;
		for (double Arc = 0.0; Arc <= 4500.0; Arc += 10.0)
		{
			FVector2D Direction;
			const FVector2D At = AlongPolyline(Points, Arc, Direction);
			float Weight = 0.0f;
			const float Height = ChainHeight(Rows, FVector2f(At), Ground, Weight);
			const double Off = FMath::Abs(Height - LineFloor(Arc));
			if (Off > Worst)
			{
				Worst = Off;
				WorstAt = FString::Printf(TEXT("arc %.0f: height %.2f, line floor %.2f"), Arc, Height, LineFloor(Arc));
			}
		}
		AddInfo(FString::Printf(TEXT("[StraightChain] bent: along the axis the height at most %.3f uu off the line's floor (%s)"), Worst, *WorstAt));
		TestTrue(FString::Printf(TEXT("bent: along the axis the height is the line's floor within 0.5 uu (worst %.3f)"), Worst), Worst <= 0.5);

		// A grid over the line's box widened by the floor half width: each point within it of the line (1 uu of slack)
		int32 Within = 0, InWedge = 0, NotWhole = 0, WedgeNotWhole = 0;
		FBox2D Box(ForceInit);
		for (const FVector& Point : Points)
		{
			Box += FVector2D(Point);
		}
		Box = Box.ExpandBy(FloorHalfWidth);
		for (double Y = Box.Min.Y; Y <= Box.Max.Y; Y += 20.0)
		{
			for (double X = Box.Min.X; X <= Box.Max.X; X += 20.0)
			{
				const FVector2D P(X, Y);
				double Distance = MAX_dbl;
				for (const FVoxelValleySegment& Piece : Pieces)
				{
					Distance = FMath::Min(Distance, FVector2D::Distance(P, FMath::ClosestPointOnSegment2D(P, FVector2D(Piece.A), FVector2D(Piece.B))));
				}
				if (Distance >= FloorHalfWidth - 1.0)
				{
					continue;
				}
				float Weight = 0.0f;
				ChainHeight(Rows, FVector2f(P), Ground, Weight);
				++Within;
				NotWhole += Weight < 1.0f ? 1 : 0;
				// The wedge at a joint: before the later piece's start and past the earlier piece's end
				for (int32 K = 1; K < Pieces.Num(); ++K)
				{
					const FVector2D A(Pieces[K].A);
					if (FVector2D::DotProduct(P - A, FVector2D(Pieces[K].B) - A) < 0.0 && FVector2D::DotProduct(P - A, A - FVector2D(Pieces[K - 1].A)) > 0.0)
					{
						++InWedge;
						WedgeNotWhole += Weight < 1.0f ? 1 : 0;
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("[StraightChain] bent: %d points within the floor half width, %d of them in a joint's outer wedge; %d with a weight under 1"), Within, InWedge, NotWhole));
		TestTrue(TEXT("bent: points in the joints' outer wedges were tried (100 or more)"), InWedge >= 100);
		TestEqual(TEXT("bent: the outer wedge is cut: every point in it within the floor half width has a weight of 1"), WedgeNotWhole, 0);
		TestEqual(TEXT("bent: no uncut sliver: every point within the floor half width of the line has a weight of 1"), NotWhole, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineRowsNotValleysTest,
	"VoxelWorlds.Generation.Ravines.RowsNotValleys",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineRowsNotValleysTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	// A piece with a taper that varies along it, and a predecessor coming in at an angle; the same piece with none
	FVoxelValleySegment Before;
	Before.A = FVector(-900.0, -300.0, 0.0);
	Before.B = FVector(100.0, 200.0, 0.0);
	FVoxelValleySegment Piece;
	Piece.A = Before.B;
	Piece.B = FVector(1600.0, 700.0, 0.0);
	Piece.FloorA = 500.0;
	Piece.FloorB = 300.0;
	Piece.FloorHalfWidth = 400.0f;
	Piece.ValleyHalfWidth = 900.0f;
	Piece.TaperA = 0.3f;
	Piece.TaperB = 0.8f;
	FVoxelValleySegment Alone = Piece;
	VoxelValleyCarve::SetRavinePrevious(Piece, &Before);
	VoxelValleyCarve::SetRavinePrevious(Alone, nullptr);
	TestTrue(TEXT("the piece carries a predecessor"), Piece.RavinePreviousX != 0 || Piece.RavinePreviousY != 0);
	TestTrue(TEXT("the piece alone carries none"), Alone.RavinePreviousX == 0 && Alone.RavinePreviousY == 0);
	TArray<FVector4f> With, Without, Valley;
	const FVector Origin(-37.5, 112.5, 0.0);
	VoxelValleyCarve::AppendRavineRows(Piece, Origin, With);
	VoxelValleyCarve::AppendRavineRows(Alone, Origin, Without);
	VoxelValleyCarve::AppendRows(Alone, Origin, Valley);
	TestTrue(TEXT("the ravine rows carry the predecessor's direction in their z slots"), With[0].Z != 0.0f || With[1].Z != 0.0f);

	int32 Ahead = 0, AheadDiffer = 0, Wedge = 0, WedgeDiffer = 0, Behind = 0, BehindCounted = 0, AloneDiffer = 0, ValleyStepDiffers = 0;
	for (float Y = -1200.0f; Y <= 2000.0f; Y += 13.0f)
	{
		for (float X = -1200.0f; X <= 2900.0f; X += 13.0f)
		{
			const FVector2f P(X, Y);
			float W1 = 0.0f, F1 = 0.0f, W0 = 0.0f, F0 = 0.0f, WV = 0.0f, FV = 0.0f, WZ = 0.0f, FZ = 0.0f;
			VoxelValleyCarve::RavineSegmentAt(P, With[0], With[1], With[2], W1, F1);
			VoxelValleyCarve::RavineSegmentAt(P, Without[0], Without[1], Without[2], W0, F0);
			VoxelValleyCarve::SegmentAt(FVector3f(X, Y, 0.0f), Valley[0], Valley[1], Valley[2], WV, FV);
			// The valleys' step on the ravine rows reads the direction as a height: where it differs, a reader that passed
			// a ravine row to it would be wrong (the test can tell the two apart)
			VoxelValleyCarve::SegmentAt(FVector3f(X, Y, 0.0f), With[0], With[1], With[2], WZ, FZ);
			ValleyStepDiffers += WZ != W1 && W1 > 0.0f ? 1 : 0;
			// With no predecessor the ravines' step is the valleys' on the same piece, bit for bit
			AloneDiffer += W0 != WV || F0 != FV ? 1 : 0;
			if (W0 <= 0.0f)
			{
				continue;
			}
			// The parameter along the piece and the side of the predecessor's end, as the step forms them
			const float PAx = X - With[0].X, PAy = Y - With[0].Y;
			const float Along = PAx * (With[1].X - With[0].X) + PAy * (With[1].Y - With[0].Y);
			const float Past = PAx * With[0].Z + PAy * With[1].Z;
			if (Along >= 0.0f)
			{
				++Ahead;
				AheadDiffer += W1 != W0 || F1 != F0 ? 1 : 0;
			}
			else if (Past > 0.0f)
			{
				++Wedge;
				WedgeDiffer += W1 != W0 || F1 != F0 ? 1 : 0;
			}
			else
			{
				++Behind;
				BehindCounted += W1 > 0.0f ? 1 : 0;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[RowsNotValleys] places the piece reaches: %d at a parameter of 0 or more, %d in the wedge past its predecessor's end, %d behind it; the valleys' step on the ravine rows differs at %d"),
		Ahead, Wedge, Behind, ValleyStepDiffers));
	TestTrue(TEXT("places at a parameter of 0 or more were tried (1000 or more)"), Ahead >= 1000);
	TestTrue(TEXT("places in the wedge were tried (100 or more)"), Wedge >= 100);
	TestTrue(TEXT("places behind the predecessor's end were tried (100 or more)"), Behind >= 100);
	TestEqual(TEXT("with no predecessor the ravines' step is the valleys' step on the same piece, bit for bit"), AloneDiffer, 0);
	TestEqual(TEXT("at a parameter of 0 or more the predecessor changes nothing: the direction is never read as a coordinate"), AheadDiffer, 0);
	TestEqual(TEXT("in the wedge past the predecessor's end the cap is the piece's as with no predecessor"), WedgeDiffer, 0);
	TestEqual(TEXT("before the start and not past the predecessor's end the piece does not count"), BehindCounted, 0);
	TestTrue(TEXT("the valleys' step would read the direction as a height (non-vacuous)"), ValleyStepDiffers > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineTimingTest,
	"VoxelWorlds.Generation.Ravines.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	namespace Requests = VoxelGenerationTestRequests;
	constexpr int32 ChunkCount = 64;
	constexpr int32 Passes = 5;

	// The noise plane with its biomes, its valleys and set B's ravines at set B's density (D237), and the same valleys
	// with ravines off over the same ground
	Requests::FHeldRequest Held;
	Requests::FValleyParityWorld World(Held.Hold(Requests::MakeDefaultParityBiomes()));
	FVoxelValleySettings OnSettings = Requests::MakeRavineParitySettings();
	OnSettings.RavineDensity = 0.15f;
	FVoxelValleySettings OffSettings = OnSettings;
	OffSettings.bEnableRavines = false;
	const TSharedRef<FVoxelValleyNetwork> On = MakeShared<FVoxelValleyNetwork>(OnSettings, World.Ground);
	const TSharedRef<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, World.Ground);

	// The chunks: each kept ravine's pieces in turn (the first piece of every ravine, then the second, ...), the chunk
	// that holds a piece's middle at its floor, until 64 different chunks
	const FIntPoint OriginTile = On->TileOf(On->CellOf(FVector2D(World.PlaneOrigin)));
	TArray<FKept> Kept = KeptIn(*On, TilesAround(OriginTile, 1));
	Kept.Sort([](const FKept& P, const FKept& Q) { return SeedLess(P.Ravine.Seed, Q.Ravine.Seed); });
	if (!TestTrue(FString::Printf(TEXT("20 kept ravines or more about the origin's tile (%d)"), Kept.Num()), Kept.Num() >= 20))
	{
		return false;
	}
	TArray<FIntVector> Chunks;
	for (int32 K = 0; Chunks.Num() < ChunkCount; ++K)
	{
		bool bAny = false;
		for (const FKept& Ravine : Kept)
		{
			if (K >= Ravine.Pieces.Num() || Chunks.Num() >= ChunkCount)
			{
				continue;
			}
			bAny = true;
			const FVoxelValleySegment& Piece = Ravine.Pieces[K];
			const FVector Middle = 0.5 * (Piece.A + Piece.B);
			Chunks.AddUnique(World.MakeRequest(FVector(Middle.X, Middle.Y, 0.5 * (Piece.FloorA + Piece.FloorB))).ChunkCoord);
		}
		if (!bAny)
		{
			break;
		}
	}
	TestEqual(TEXT("64 chunks along the ravines"), Chunks.Num(), ChunkCount);

	// The requests: the world's own, with the steep face's density, on each network
	FVoxelNoiseGenerationRequest Base = World.MakeRequest(World.PlaneOrigin);
	Base.bSlopeCorrectedDensity = true;
	Base.LODLevel = 0;
	FVoxelNoiseGenerationRequest OnBase = Base;
	OnBase.Valleys = On;
	FVoxelNoiseGenerationRequest OffBase = Base;
	OffBase.Valleys = Off;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	bool bGenerated = true;

	/** Generates one chunk of a request's world; the milliseconds it took, and its voxels if asked */
	auto Generate = [&](const FVoxelNoiseGenerationRequest& Which, int32 Index, TArray<FVoxelData>* OutVoxels)
	{
		FVoxelNoiseGenerationRequest Request = Which;
		Request.ChunkCoord = Chunks[Index];
		TArray<FVoxelData> Voxels;
		const double Start = FPlatformTime::Seconds();
		bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
		if (OutVoxels)
		{
			*OutVoxels = MoveTemp(Voxels);
		}
		return Ms;
	};

	/**
	 * One pass over every chunk, each chunk generated off and on in turn, the even chunks off first and the odd ones on
	 * first, so neither configuration always follows the other; the milliseconds a chunk of each, and the voxels if asked
	 */
	auto Pass = [&](double& OutOffMs, double& OutOnMs, TArray<TArray<FVoxelData>>* OutOff, TArray<TArray<FVoxelData>>* OutOn)
	{
		double OffTotal = 0.0, OnTotal = 0.0;
		for (int32 Index = 0; Index < Chunks.Num(); ++Index)
		{
			TArray<FVoxelData>* OffVoxels = OutOff ? &(*OutOff)[Index] : nullptr;
			TArray<FVoxelData>* OnVoxels = OutOn ? &(*OutOn)[Index] : nullptr;
			if (Index % 2 == 0)
			{
				OffTotal += Generate(OffBase, Index, OffVoxels);
				OnTotal += Generate(OnBase, Index, OnVoxels);
			}
			else
			{
				OnTotal += Generate(OnBase, Index, OnVoxels);
				OffTotal += Generate(OffBase, Index, OffVoxels);
			}
		}
		OutOffMs = OffTotal / FMath::Max(Chunks.Num(), 1);
		OutOnMs = OnTotal / FMath::Max(Chunks.Num(), 1);
	};

	// A first pass, untimed (the tiles, the reaches, the ravine tiles built and kept), which keeps the voxels
	TArray<TArray<FVoxelData>> OffVoxels, OnVoxels;
	OffVoxels.SetNum(Chunks.Num());
	OnVoxels.SetNum(Chunks.Num());
	double Unused = 0.0;
	Pass(Unused, Unused, &OffVoxels, &OnVoxels);

	// The timed passes
	TArray<double> OffMs, OnMs;
	for (int32 Index = 0; Index < Passes; ++Index)
	{
		double PassOff = 0.0, PassOn = 0.0;
		Pass(PassOff, PassOn, nullptr, nullptr);
		OffMs.Add(PassOff);
		OnMs.Add(PassOn);
	}
	Generator.Shutdown();
	TestTrue(TEXT("every chunk generated"), bGenerated);
	OffMs.Sort();
	OnMs.Sort();
	const double OffMedian = OffMs[Passes / 2];
	const double OnMedian = OnMs[Passes / 2];
	int32 Changed = 0;
	for (int32 Index = 0; Index < Chunks.Num(); ++Index)
	{
		Changed += OffVoxels[Index].Num() != OnVoxels[Index].Num()
			|| FMemory::Memcmp(OffVoxels[Index].GetData(), OnVoxels[Index].GetData(), OffVoxels[Index].Num() * sizeof(FVoxelData)) != 0 ? 1 : 0;
	}
	const FString Line = FString::Printf(TEXT("[RavineTiming] chunks=%d passes=%d off_ms=%.3f on_ms=%.3f change=%+.1f%% changed_chunks=%d"),
		Chunks.Num(), Passes, OffMedian, OnMedian, OffMedian > 0.0 ? 100.0 * (OnMedian - OffMedian) / OffMedian : 0.0, Changed);
	UE_LOG(LogTemp, Display, TEXT("%s"), *Line);
	AddInfo(Line);
	TestTrue(TEXT("the ravines change the chunks' voxels"), Changed > 0);
	return true;
}

namespace VoxelRavineReadTest
{
	using namespace VoxelRavineTest;

	/** @return The distance in XY from a point to a ravine's pieces (the nearest place on the pieces) */
	double DistanceToRavine(const FKept& Kept, const FVector2D& P)
	{
		double Nearest = TNumericLimits<double>::Max();
		for (const FVoxelValleySegment& Piece : Kept.Pieces)
		{
			const FVector2D Closest = FMath::ClosestPointOnSegment2D(P, FVector2D(Piece.A), FVector2D(Piece.B));
			Nearest = FMath::Min(Nearest, FVector2D::Distance(P, Closest));
		}
		return Nearest;
	}

	/** @return The point a distance to the left of a piece's middle, in XY (left of A to B); zero vector for a piece with no length */
	FVector SideOfMiddle(const FVoxelValleySegment& Piece, double Distance)
	{
		const FVector2D Along = FVector2D(Piece.B - Piece.A).GetSafeNormal();
		const FVector2D Middle = 0.5 * FVector2D(Piece.A + Piece.B);
		const FVector2D Side = Middle + FVector2D(-Along.Y, Along.X) * Distance;
		return Along.IsNearlyZero() ? FVector::ZeroVector : FVector(Side.X, Side.Y, 0.0);
	}

	/** @return Whether a point lies in the window's inner part, clear of the ravines seeded outside the window that could reach it */
	bool InInterior(const FVoxelValleyNetwork& Network, const FVector& P)
	{
		const double Limit = (WindowCells - 8) * Network.GetLattice().GetCellSize();
		return FMath::Abs(P.X) < Limit && FMath::Abs(P.Y) < Limit;
	}

	/** @return Whether two answers are the same ravine and place, to a micro-unit */
	bool SameAnswer(const FVoxelRavineAt& A, const FVoxelRavineAt& B)
	{
		return A.Seed == B.Seed && A.Place == B.Place && FMath::IsNearlyEqual(A.Arc, B.Arc, 1e-6) && FMath::IsNearlyEqual(A.Offset, B.Offset, 1e-6)
			&& FMath::IsNearlyEqual(A.Floor, B.Floor, 1e-6) && FMath::IsNearlyEqual(A.Length, B.Length, 1e-6);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineFindAtTest,
	"VoxelWorlds.Generation.Ravines.FindAt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineFindAtTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using namespace VoxelRavineReadTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	const TSharedRef<FVoxelValleyNetwork> Four = MakeRavineNetwork(4);
	FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
	OffSettings.bEnableRavines = false;
	const TSharedRef<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, MakeHillsGround());
	const TMap<FIntPoint, FKept> All = RavinesBySeed(*Network);
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), All.Num()), All.Num() >= 20))
	{
		return false;
	}
	TArray<const FKept*> Ordered;
	for (const TPair<FIntPoint, FKept>& Pair : All)
	{
		Ordered.Add(&Pair.Value);
	}
	Ordered.Sort([](const FKept& P, const FKept& Q) { return SeedLess(P.Ravine.Seed, Q.Ravine.Seed); });

	int32 Middles = 0, Walls = 0, Outside = 0, Tilings = 0, Wrong = 0;
	auto Report = [&](const FString& What)
	{
		if (++Wrong <= 5)
		{
			AddError(What);
		}
	};
	for (const FKept* Kept : Ordered)
	{
		const FVoxelRavine& Ravine = Kept->Ravine;
		for (int32 K = 0; K < Kept->Pieces.Num(); K += 10)
		{
			const FVoxelValleySegment& Piece = Kept->Pieces[K];
			const FVector Middle = 0.5 * (Piece.A + Piece.B);
			const double MiddleArc = 0.5 * (Piece.LinkA + Piece.LinkB) * Ravine.Length;
			const double PieceLength = (Piece.LinkB - Piece.LinkA) * Ravine.Length;
			const double MiddleFloor = 0.5 * (Piece.FloorA + Piece.FloorB);
			const FString Name = FString::Printf(TEXT("ravine [%d, %d] piece %d"), Ravine.Seed.X, Ravine.Seed.Y, K);

			FVoxelRavineAt At;
			if (!Network->FindRavineAt(Middle, At))
			{
				Report(Name + TEXT(": its middle is not found"));
				continue;
			}
			if (At.Seed != Ravine.Seed)
			{
				// Another ravine lies over this one there: it must have the lower floor
				if (At.Floor > MiddleFloor)
				{
					Report(Name + TEXT(": its middle answers a ravine with a higher floor"));
				}
			}
			else
			{
				++Middles;
				if (At.Place != EVoxelRavinePlace::Floor || At.Offset >= 1.0 || FMath::Abs(At.Arc - MiddleArc) >= 1.0 || FMath::Abs(At.Floor - MiddleFloor) >= 0.5
					|| At.Length != Ravine.Length || At.FloorHalfWidth != Ravine.FloorHalfWidth || At.OuterHalfWidth != Ravine.OuterHalfWidth || At.End != Ravine.End)
				{
					Report(FString::Printf(TEXT("%s: middle place=%d offset=%.3f arc=%.3f (want %.3f) floor=%.3f (want %.3f)"), *Name, static_cast<int32>(At.Place), At.Offset, At.Arc, MiddleArc, At.Floor, MiddleFloor));
				}
			}
			FVoxelRavineAt AtFour;
			if (!Four->FindRavineAt(Middle, AtFour) || !SameAnswer(At, AtFour))
			{
				Report(Name + TEXT(": tiles of 4 and of 8 answer differently at its middle"));
			}
			++Tilings;

			// The wall: half a wall width past the floor
			const FVector OnWall = SideOfMiddle(Piece, Ravine.FloorHalfWidth + 0.5 * 500.0);
			if (!OnWall.IsZero() && InInterior(*Network, OnWall))
			{
				FVoxelRavineAt WallAt;
				const bool bFound = Network->FindRavineAt(OnWall, WallAt);
				if (!bFound)
				{
					Report(Name + TEXT(": its wall is not found"));
				}
				else if (WallAt.Seed == Ravine.Seed && FMath::Abs(DistanceToRavine(*Kept, FVector2D(OnWall)) - (Ravine.FloorHalfWidth + 250.0)) < 1.0)
				{
					++Walls;
					if (WallAt.Place != EVoxelRavinePlace::Wall || WallAt.Offset <= Ravine.FloorHalfWidth || WallAt.Offset >= Ravine.OuterHalfWidth || FMath::Abs(WallAt.Arc - MiddleArc) > PieceLength)
					{
						Report(FString::Printf(TEXT("%s: wall place=%d offset=%.3f arc=%.3f (middle %.3f)"), *Name, static_cast<int32>(WallAt.Place), WallAt.Offset, WallAt.Arc, MiddleArc));
					}
				}
				FVoxelRavineAt WallFour;
				if (!Four->FindRavineAt(OnWall, WallFour) || !SameAnswer(WallAt, WallFour))
				{
					Report(Name + TEXT(": tiles of 4 and of 8 answer differently on its wall"));
				}
				++Tilings;
			}

			// Past the wall: not found when no ravine at all covers the point
			const FVector Past = SideOfMiddle(Piece, Ravine.OuterHalfWidth + 200.0);
			if (!Past.IsZero() && InInterior(*Network, Past))
			{
				bool bCovered = false;
				for (const FKept* Other : Ordered)
				{
					bCovered |= DistanceToRavine(*Other, FVector2D(Past)) < Other->Ravine.OuterHalfWidth + 1.0;
				}
				FVoxelRavineAt PastAt;
				const bool bFound = Network->FindRavineAt(Past, PastAt);
				if (!bCovered)
				{
					++Outside;
					if (bFound)
					{
						Report(Name + TEXT(": a point past its wall is found"));
					}
				}
				if (bFound != Four->FindRavineAt(Past, AtFour) || (bFound && !SameAnswer(PastAt, AtFour)))
				{
					Report(Name + TEXT(": tiles of 4 and of 8 answer differently past its wall"));
				}
				++Tilings;
			}

			// With ravines off: never found
			FVoxelRavineAt OffAt;
			if (Off->FindRavineAt(Middle, OffAt))
			{
				Report(Name + TEXT(": found with ravines off"));
			}
		}
	}
	TestEqual(TEXT("no wrong answer"), Wrong, 0);
	TestTrue(FString::Printf(TEXT("20 middles checked in full (%d)"), Middles), Middles >= 20);
	TestTrue(FString::Printf(TEXT("20 walls checked in full (%d)"), Walls), Walls >= 20);
	TestTrue(FString::Printf(TEXT("5 points past a wall checked (%d)"), Outside), Outside >= 5);
	AddInfo(FString::Printf(TEXT("[RavineFindAt] ravines=%d middles=%d walls=%d outside=%d tilings=%d"), All.Num(), Middles, Walls, Outside, Tilings));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineLineTest,
	"VoxelWorlds.Generation.Ravines.Line",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineLineTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using namespace VoxelRavineReadTest;
	constexpr double Spacing = 150.0;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	const TMap<FIntPoint, FKept> All = RavinesBySeed(*Network);
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), All.Num()), All.Num() >= 20))
	{
		return false;
	}
	int32 Lines = 0, Halves = 0, Wrong = 0;
	auto Report = [&](const FString& What)
	{
		if (++Wrong <= 5)
		{
			AddError(What);
		}
	};
	for (const TPair<FIntPoint, FKept>& Pair : All)
	{
		const FVoxelRavine& Ravine = Pair.Value.Ravine;
		const FString Name = FString::Printf(TEXT("ravine [%d, %d]"), Ravine.Seed.X, Ravine.Seed.Y);
		TArray<FVector> Line;
		if (!Network->GetRavineLine(Ravine.Seed, 0.0, Spacing, Line) || Line.Num() < 2)
		{
			Report(Name + TEXT(": no line"));
			continue;
		}
		++Lines;
		const FVoxelValleySegment& First = Pair.Value.Pieces[0];
		const FVoxelValleySegment& Last = Pair.Value.Pieces.Last();
		if (!FMath::IsNearlyEqual(Line[0].X, First.A.X, 1e-6) || !FMath::IsNearlyEqual(Line[0].Y, First.A.Y, 1e-6) || !FMath::IsNearlyEqual(Line[0].Z, First.FloorA, 1e-6))
		{
			Report(Name + TEXT(": the line does not start at the seed's place"));
		}
		if (!FMath::IsNearlyEqual(Line.Last().X, Last.B.X, 1e-6) || !FMath::IsNearlyEqual(Line.Last().Y, Last.B.Y, 1e-6) || !FMath::IsNearlyEqual(Line.Last().Z, Last.FloorB, 1e-6))
		{
			Report(Name + TEXT(": the line does not end at the last piece's end"));
		}
		for (int32 K = 1; K < Line.Num(); ++K)
		{
			if (FVector2D::Distance(FVector2D(Line[K]), FVector2D(Line[K - 1])) > Spacing + 1e-6)
			{
				Report(FString::Printf(TEXT("%s: vertices %d and %d lie more than %.0f apart"), *Name, K - 1, K, Spacing));
			}
			if (Line[K].Z > Line[K - 1].Z + 1e-6)
			{
				Report(FString::Printf(TEXT("%s: the line rises at vertex %d"), *Name, K));
			}
		}

		// From half its length: the first vertex is the point FindRavineAt places at that arc
		TArray<FVector> Half;
		if (!Network->GetRavineLine(Ravine.Seed, 0.5 * Ravine.Length, Spacing, Half) || Half.IsEmpty())
		{
			Report(Name + TEXT(": no line from half its length"));
			continue;
		}
		FVoxelRavineAt At;
		if (Network->FindRavineAt(Half[0], At) && At.Seed == Ravine.Seed)
		{
			++Halves;
			if (FMath::Abs(At.Arc - 0.5 * Ravine.Length) >= 1.0 || FMath::Abs(At.Floor - Half[0].Z) >= 0.5 || At.Offset >= 1.0)
			{
				Report(FString::Printf(TEXT("%s: from half its length the first vertex is at arc %.3f, floor %.3f (line z %.3f)"), *Name, At.Arc, At.Floor, Half[0].Z));
			}
		}
	}
	TArray<FVector> None;
	None.Add(FVector::OneVector);
	TestFalse(TEXT("an unknown seed has no line"), Network->GetRavineLine(FIntPoint(100000, 100000), 0.0, Spacing, None));
	TestEqual(TEXT("... and the points are left empty"), None.Num(), 0);
	FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
	OffSettings.bEnableRavines = false;
	const TSharedRef<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, MakeHillsGround());
	TestFalse(TEXT("with ravines off a seed has no line"), Off->GetRavineLine(All.begin()->Key, 0.0, Spacing, None));
	TestEqual(TEXT("no wrong answer"), Wrong, 0);
	TestEqual(TEXT("every ravine's line was read"), Lines, All.Num());
	TestTrue(FString::Printf(TEXT("20 half lines checked (%d)"), Halves), Halves >= 20);
	AddInfo(FString::Printf(TEXT("[RavineLine] ravines=%d lines=%d halves=%d"), All.Num(), Lines, Halves));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineMeetsTest,
	"VoxelWorlds.Generation.Ravines.Meets",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineMeetsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using namespace VoxelRavineReadTest;
	const TSharedRef<FVoxelValleyNetwork> Network = MakeRavineNetwork(8);
	FVoxelValleySettings OffSettings = MakeRavineSettings(8, 0.5f);
	OffSettings.bEnableRavines = false;
	const TSharedRef<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, MakeHillsGround());
	const TMap<FIntPoint, FKept> All = RavinesBySeed(*Network);
	if (!TestTrue(FString::Printf(TEXT("the window holds 20 kept ravines or more (%d)"), All.Num()), All.Num() >= 20))
	{
		return false;
	}
	int32 Middles = 0, Apart = 0, Near = 0, Wrong = 0;
	auto Report = [&](const FString& What)
	{
		if (++Wrong <= 5)
		{
			AddError(What);
		}
	};
	for (const TPair<FIntPoint, FKept>& Pair : All)
	{
		const FKept& Kept = Pair.Value;
		const FVoxelRavine& Ravine = Kept.Ravine;
		const FVoxelValleySegment& Piece = Kept.Pieces[Kept.Pieces.Num() / 2];
		const FString Name = FString::Printf(TEXT("ravine [%d, %d]"), Ravine.Seed.X, Ravine.Seed.Y);
		const FVector2D Middle = 0.5 * FVector2D(Piece.A + Piece.B);
		++Middles;
		if (!Network->MeetsRavine(Middle, 100.0))
		{
			Report(Name + TEXT(": a disc on its middle does not meet it"));
		}
		if (Off->MeetsRavine(Middle, 100.0))
		{
			Report(Name + TEXT(": a disc meets a ravine with ravines off"));
		}
		const FVector Side = SideOfMiddle(Piece, Ravine.OuterHalfWidth + 150.0);
		if (Side.IsZero())
		{
			continue;
		}
		const FVector2D SideAt(Side.X, Side.Y);
		if (!Network->MeetsRavine(SideAt, 300.0))
		{
			Report(Name + TEXT(": a disc of 300 centred 150 past its wall does not meet it"));
		}
		if (InInterior(*Network, Side))
		{
			bool bCovered = false;
			for (const TPair<FIntPoint, FKept>& Other : All)
			{
				bCovered |= DistanceToRavine(Other.Value, SideAt) < 100.0 + Other.Value.Ravine.OuterHalfWidth + 1.0;
			}
			if (!bCovered)
			{
				++Apart;
				if (Network->MeetsRavine(SideAt, 100.0))
				{
					Report(Name + TEXT(": a disc of 100 centred 150 past its wall meets a ravine"));
				}
			}
			else
			{
				++Near;
			}
		}
	}
	TestEqual(TEXT("no wrong answer"), Wrong, 0);
	TestTrue(FString::Printf(TEXT("5 discs apart from every ravine (%d)"), Apart), Apart >= 5);
	AddInfo(FString::Printf(TEXT("[RavineMeets] ravines=%d middles=%d apart=%d near=%d"), All.Num(), Middles, Apart, Near));
	return true;
}

// ---------------------------------------------------------------------------
// The wall's material (D240): a ravine's wall reads the depth under the ground it was cut from.
//
// - Generation.Ravines.WallShift: the wall's share is 1 on the wall, 0 on the floor and between at the foot; the shift is
//   the cut still open at the final height, none where a pad filled it, no more than the ravine's own cut where a bed
//   cut further.
// - Generation.Ravines.WallMaterial: on the noise plane with ravines and one biome (grass to 1 voxel, dirt to 4, stone
//   under), at a ravine cut more than 1500 uu deep, the CPU chunks' wall voxels 5 voxels or more under the ground before
//   the ravine read stone, the floor's top voxels grass, the top voxels under a zone that fills the ravine back to the
//   ground grass; a chunk no ravine piece reaches keeps no shift and the voxels it has with ravines off.
// - Generation.Ravines.WallMaterialQuery: at 200 surface points over the same ravine (walls and floor) the surface query's
//   material (SampleSurfacePoint, QuerySurfaceConditionsAt, QueryMapSurfaceMaterial) is the chunk's top voxel's.
// ---------------------------------------------------------------------------

namespace VoxelRavineTest
{
	// The wall material tests' biome, piece and stacks of chunks, shared with the readers' test (VoxelGenerationTestRequests.h)
	using VoxelGenerationTestRequests::WallSurfaceDepth;
	using VoxelGenerationTestRequests::WallSubsurfaceDepth;
	using VoxelGenerationTestRequests::MakeLayeredBiomes;
	using VoxelGenerationTestRequests::FindDeepRavinePiece;
	using VoxelGenerationTestRequests::FChunkStack;
	using VoxelGenerationTestRequests::GenerateStack;
	using VoxelGenerationTestRequests::ChunkOf;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineWallShiftTest,
	"VoxelWorlds.Generation.Ravines.WallShift",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineWallShiftTest::RunTest(const FString& Parameters)
{
	using namespace VoxelValleyCarve;
	TestEqual(TEXT("the share on the wall (weight 0.5): 1"), RavineWallShare(0.5f), 1.0f);
	TestEqual(TEXT("the share at the wall's foot's top (weight 0.75): 1"), RavineWallShare(0.75f), 1.0f);
	TestEqual(TEXT("the share on the floor (weight 1): 0"), RavineWallShare(1.0f), 0.0f);
	const float Foot = RavineWallShare(0.9f);
	TestTrue(FString::Printf(TEXT("the share on the foot (weight 0.9) lies between (%g)"), Foot), Foot > 0.0f && Foot < 1.0f);
	TestEqual(TEXT("a wall cut 2000 uu, open to 1000 uu under the ground: 2000"), RavineMaterialShift(0.5f, -2000.0f, 1000.0f, -1000.0f), 2000.0f);
	TestEqual(TEXT("a pad that filled it to the ground: 0"), RavineMaterialShift(0.5f, -2000.0f, 1000.0f, 1000.0f), 0.0f);
	TestEqual(TEXT("a pad that filled it over the ground: 0"), RavineMaterialShift(0.5f, -2000.0f, 1000.0f, 1200.0f), 0.0f);
	TestEqual(TEXT("a bed cut further: no more than the ravine's cut, 2000"), RavineMaterialShift(0.5f, -2000.0f, 1000.0f, -1500.0f), 2000.0f);
	TestEqual(TEXT("on the floor (weight 1): 0"), RavineMaterialShift(1.0f, -2000.0f, 1000.0f, -1000.0f), 0.0f);

	// The fold with the weight: the cut is FoldRavine's, the weight the deepest piece's
	float Cut = 0.0f, Weight = 0.0f, PlainCut = 0.0f;
	const float Pieces[3][2] = { { 0.4f, 500.0f }, { 0.9f, 200.0f }, { 1.0f, 800.0f } };
	for (const auto& Piece : Pieces)
	{
		FoldRavine(Piece[0], Piece[1], 1000.0f, Cut, Weight);
		FoldRavine(Piece[0], Piece[1], 1000.0f, PlainCut);
	}
	TestEqual(TEXT("the fold with the weight cuts as FoldRavine"), Cut, PlainCut);
	TestEqual(TEXT("the fold keeps the deepest piece's weight (0.9: 720 uu against 200 and 200)"), Weight, 0.9f);
	float NoCut = 0.0f, NoWeight = 0.0f;
	FoldRavine(0.6f, 1200.0f, 1000.0f, NoCut, NoWeight);
	TestTrue(TEXT("a piece whose floor stands over the ground cuts nothing and keeps weight 0"), NoCut == 0.0f && NoWeight == 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineWallMaterialTest,
	"VoxelWorlds.Generation.Ravines.WallMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineWallMaterialTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using VoxelGenerationTestRequests::FValleyParityWorld;
	VoxelGenerationTestRequests::FHeldRequest Held;
	FValleyParityWorld World(Held.Hold(MakeLayeredBiomes()));
	VoxelGenerationTestRequests::AddRavines(World);
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), FindDeepRavinePiece(World, 1500.0, Piece)))
	{
		return false;
	}
	const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
	AddInfo(FString::Printf(TEXT("the piece at (%.0f, %.0f): floor %.0f, floor half width %.0f, outer %.0f"), Middle.X, Middle.Y,
		0.5 * (Piece.FloorA + Piece.FloorB), Piece.FloorHalfWidth, Piece.ValleyHalfWidth));
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	const FInfinitePlaneWorldMode Mode(World.Terrain);
	const FVoxelNoiseGenerationRequest Base = World.MakeRequest(FVector(Middle, 0.0));
	const int32 N = Base.ChunkSize;
	const float VoxelSize = Base.VoxelSize;
	const FIntPoint MiddleChunk = ChunkOf(World, Middle);

	// The wall and the floor, over the 3 x 3 chunks about the piece's middle
	int32 WallVoxels = 0, WallWrong = 0, FloorColumns = 0, FloorWrong = 0;
	TArray<FString> Wrong;
	for (int32 DY = -1; DY <= 1; ++DY)
	{
		for (int32 DX = -1; DX <= 1; ++DX)
		{
			FChunkStack Stack;
			if (!TestTrue(TEXT("a stack of chunks generates"), GenerateStack(Generator, Base, Mode, MiddleChunk + FIntPoint(DX, DY), Stack)))
			{
				continue;
			}
			for (int32 Y = 1; Y < N - 1; ++Y)
			{
				for (int32 X = 1; X < N - 1; ++X)
				{
					const int32 Column = X + Y * N;
					const float Weight = Stack.RavineWeight(Column);
					const float Height = Stack.Columns.Heights[Column];
					const FVector P = Stack.PositionOf(X, Y, 0);
					if (Weight >= 1.0f)
					{
						// The floor: the top voxel reads the surface material
						const int32 Top = Stack.TopOf(X, Y);
						if (Top < 0)
						{
							continue;
						}
						++FloorColumns;
						if (Stack.At(X, Y, Top).MaterialID != EVoxelMaterial::Grass)
						{
							++FloorWrong;
							Wrong.Add(FString::Printf(TEXT("floor (%.0f, %.0f) top material %d"), P.X, P.Y, Stack.At(X, Y, Top).MaterialID));
						}
						continue;
					}
					const double Carved = World.Network->ApplyValleysToHeight(P.X, P.Y, World.Ground.Height(P.X, P.Y));
					if (Weight < 0.05f || Weight > 0.75f || Carved - Height <= 5.0 * VoxelSize)
					{
						continue;
					}
					// The wall: every solid voxel with air beside it reads the deep material
					for (int32 Z = 0; Z < Stack.Height; ++Z)
					{
						if (!Stack.At(X, Y, Z).IsSolid())
						{
							continue;
						}
						if (!(Stack.IsAirAt(X - 1, Y, Z) || Stack.IsAirAt(X + 1, Y, Z) || Stack.IsAirAt(X, Y - 1, Z) || Stack.IsAirAt(X, Y + 1, Z)
							|| Stack.IsAirAt(X, Y, Z - 1) || Stack.IsAirAt(X, Y, Z + 1)))
						{
							continue;
						}
						++WallVoxels;
						if (Stack.At(X, Y, Z).MaterialID != EVoxelMaterial::Stone)
						{
							++WallWrong;
							Wrong.Add(FString::Printf(TEXT("wall (%.0f, %.0f, %.0f) weight %.3f, %.1f voxels under the ground before the ravine: material %d"),
								P.X, P.Y, Stack.PositionOf(X, Y, Z).Z, Weight, (Carved - Stack.PositionOf(X, Y, Z).Z) / VoxelSize, Stack.At(X, Y, Z).MaterialID));
						}
					}
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[WallMaterial] %d wall voxels checked (%d not stone), %d floor columns (%d top voxels not grass)"),
		WallVoxels, WallWrong, FloorColumns, FloorWrong));
	for (int32 K = 0; K < FMath::Min(Wrong.Num(), 8); ++K)
	{
		AddInfo(Wrong[K]);
	}
	TestTrue(FString::Printf(TEXT("200 wall voxels or more are checked (%d)"), WallVoxels), WallVoxels >= 200);
	TestEqual(TEXT("every wall voxel more than 5 voxels under the ground before the ravine reads the deep material"), WallWrong, 0);
	TestTrue(FString::Printf(TEXT("floor columns are checked (%d)"), FloorColumns), FloorColumns >= 20);
	TestEqual(TEXT("every floor column's top voxel reads the surface material"), FloorWrong, 0);

	// A zone that fills the ravine back over the ground's level on a disc as wide as the ravine, over both its walls: the
	// wall's shift is worked out from the column's height after the zones, so inside the disc the wall columns' top voxels
	// read the surface material; without the zone the same columns' top voxels read the deep material
	{
		const double Inner = Piece.ValleyHalfWidth;
		const FVector2D Centre = Middle;
		float Target = -MAX_flt;
		for (double Y = -Inner; Y <= Inner; Y += 25.0)
		{
			for (double X = -Inner; X <= Inner; X += 25.0)
			{
				if (X * X + Y * Y <= Inner * Inner)
				{
					const FVector2D P = Centre + FVector2D(X, Y);
					Target = FMath::Max(Target, static_cast<float>(World.Network->ApplyValleysToHeight(P.X, P.Y, World.Ground.Height(P.X, P.Y))));
				}
			}
		}
		Target += 1.0f;
		FVoxelNoiseGenerationRequest Zoned = Base;
		Zoned.Conditioning = FVoxelConditioning::OfZones({ FVoxelConditioningZone(Centre, static_cast<float>(Inner), 300.0f, Target) });
		int32 WallColumns = 0, FilledWrong = 0, OpenWrong = 0;
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				const FIntPoint Chunk = MiddleChunk + FIntPoint(DX, DY);
				const FVector2D Corner(World.PlaneOrigin.X + Chunk.X * World.ChunkWorldSize, World.PlaneOrigin.Y + Chunk.Y * World.ChunkWorldSize);
				if (!FBox2D(Corner, Corner + FVector2D(World.ChunkWorldSize)).Intersect(FBox2D(Centre - FVector2D(Inner), Centre + FVector2D(Inner))))
				{
					continue;
				}
				FChunkStack Open, Filled;
				if (!TestTrue(TEXT("a stack of chunks generates with the zone and without"), GenerateStack(Generator, Base, Mode, Chunk, Open)
					&& GenerateStack(Generator, Zoned, Mode, Chunk, Filled)))
				{
					continue;
				}
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const int32 Column = X + Y * N;
						const FVector P = Open.PositionOf(X, Y, 0);
						if (FVector2D::DistSquared(FVector2D(P), Centre) >= FMath::Square(Inner - 1.0))
						{
							continue;
						}
						// A wall column, as the wall's check above takes one, in the ravine without the zone
						const float Weight = Open.RavineWeight(Column);
						const double Carved = World.Network->ApplyValleysToHeight(P.X, P.Y, World.Ground.Height(P.X, P.Y));
						if (Weight < 0.05f || Weight > 0.75f || Carved - Open.Columns.Heights[Column] <= 5.0 * VoxelSize)
						{
							continue;
						}
						const int32 OpenTop = Open.TopOf(X, Y);
						const int32 FilledTop = Filled.TopOf(X, Y);
						if (OpenTop < 0 || FilledTop < 0)
						{
							continue;
						}
						++WallColumns;
						const uint8 FilledMaterial = Filled.At(X, Y, FilledTop).MaterialID;
						const uint8 OpenMaterial = Open.At(X, Y, OpenTop).MaterialID;
						FilledWrong += FilledMaterial != EVoxelMaterial::Grass ? 1 : 0;
						OpenWrong += OpenMaterial != EVoxelMaterial::Stone ? 1 : 0;
						if ((FilledMaterial != EVoxelMaterial::Grass || OpenMaterial != EVoxelMaterial::Stone) && FilledWrong + OpenWrong <= 8)
						{
							AddInfo(FString::Printf(TEXT("wall (%.0f, %.0f) weight %.3f: filled to %.1f, top material %d; open at %.1f (%.1f voxels under the ground before the ravine), top material %d"),
								P.X, P.Y, Weight, Filled.Columns.Heights[Column], FilledMaterial, Open.Columns.Heights[Column],
								(Carved - Open.Columns.Heights[Column]) / VoxelSize, OpenMaterial));
						}
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("[WallMaterial] a zone fills a wall to %.0f over a disc of %.0f uu at (%.0f, %.0f): %d wall columns, %d top voxels not grass with it, %d not stone without it"),
			Target, Inner, Centre.X, Centre.Y, WallColumns, FilledWrong, OpenWrong));
		TestTrue(FString::Printf(TEXT("50 wall columns or more lie in the filled disc (%d)"), WallColumns), WallColumns >= 50);
		TestEqual(TEXT("the top voxels the zone filled over the ground read the surface material"), FilledWrong, 0);
		TestEqual(TEXT("the same columns' top voxels without the zone read the deep material"), OpenWrong, 0);
	}

	// A chunk no ravine piece reaches: no shift, and the voxels it has with ravines off; the ravine's own chunk keeps a
	// shift with ravines on and none with them off
	{
		FVoxelValleySettings OffSettings = VoxelGenerationTestRequests::MakeRavineParitySettings();
		OffSettings.bEnableRavines = false;
		const TSharedPtr<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, World.Ground);
		FVoxelColumnHeights MiddleColumns;
		FVoxelNoiseGenerationRequest MiddleRequest = Base;
		MiddleRequest.ChunkCoord = FIntVector(MiddleChunk.X, MiddleChunk.Y, 0);
		FVoxelColumnHeights::Build(MiddleRequest, Mode, FVoxelBiomeSnapshot::FromConfig(MiddleRequest.BiomeConfiguration), MiddleColumns);
		TestEqual(TEXT("the ravine's chunk keeps a shift a column"), MiddleColumns.RavineMaterialShift.Num(), N * N);
		MiddleRequest.Valleys = Off;
		FVoxelColumnHeights::Build(MiddleRequest, Mode, FVoxelBiomeSnapshot::FromConfig(MiddleRequest.BiomeConfiguration), MiddleColumns);
		TestEqual(TEXT("the ravine's chunk with ravines off keeps no shift"), MiddleColumns.RavineMaterialShift.Num(), 0);

		bool bFound = false;
		FVoxelNoiseGenerationRequest Away = Base;
		for (int32 K = 2; K < 64 && !bFound; ++K)
		{
			for (const FIntPoint& Step : { FIntPoint(1, 0), FIntPoint(0, 1), FIntPoint(-1, 0), FIntPoint(0, -1) })
			{
				Away.ChunkCoord = FIntVector(MiddleChunk.X + Step.X * K, MiddleChunk.Y + Step.Y * K, 0);
				FVoxelChunkValleySegments Segments;
				FVoxelChunkValleySegments::Build(Away, Segments);
				if (Segments.NumRavines() == 0)
				{
					bFound = true;
					break;
				}
			}
		}
		if (TestTrue(TEXT("a chunk no ravine piece reaches is found"), bFound))
		{
			FVoxelColumnHeights AwayColumns;
			FVoxelColumnHeights::Build(Away, Mode, FVoxelBiomeSnapshot::FromConfig(Away.BiomeConfiguration), AwayColumns);
			TestEqual(TEXT("a chunk no ravine piece reaches keeps no shift"), AwayColumns.RavineMaterialShift.Num(), 0);
			Away.ChunkCoord.Z = FMath::FloorToInt32((AwayColumns.Heights[N / 2 + (N / 2) * N] - Away.WorldOrigin.Z) / World.ChunkWorldSize);
			FVoxelNoiseGenerationRequest AwayOff = Away;
			AwayOff.Valleys = Off;
			TArray<FVoxelData> OnData, OffData;
			if (TestTrue(TEXT("the chunk generates with ravines on and off"), Generator.GenerateChunkCPU(Away, OnData) && Generator.GenerateChunkCPU(AwayOff, OffData))
				&& TestEqual(TEXT("... with as many voxels"), OnData.Num(), OffData.Num()))
			{
				int32 Differ = 0, Solid = 0, Air = 0;
				for (int32 I = 0; I < OnData.Num(); ++I)
				{
					Differ += OnData[I].Density != OffData[I].Density || OnData[I].MaterialID != OffData[I].MaterialID || OnData[I].BiomeID != OffData[I].BiomeID ? 1 : 0;
					Solid += OnData[I].IsSolid() ? 1 : 0;
					Air += OnData[I].IsAir() ? 1 : 0;
				}
				AddInfo(FString::Printf(TEXT("[WallMaterial] the chunk with no ravine piece (%d, %d, %d): %d solid voxels, %d air, %d differ from ravines off"),
					Away.ChunkCoord.X, Away.ChunkCoord.Y, Away.ChunkCoord.Z, Solid, Air, Differ));
				TestTrue(TEXT("the chunk holds the surface (solid and air voxels)"), Solid > 0 && Air > 0);
				TestEqual(TEXT("its voxels (density, material, biome) are the ones with ravines off"), Differ, 0);
			}
		}
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineWallMaterialQueryTest,
	"VoxelWorlds.Generation.Ravines.WallMaterialQuery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineWallMaterialQueryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using VoxelGenerationTestRequests::FValleyParityWorld;
	VoxelGenerationTestRequests::FHeldRequest Held;
	FValleyParityWorld World(Held.Hold(MakeLayeredBiomes()));
	VoxelGenerationTestRequests::AddRavines(World);
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), FindDeepRavinePiece(World, 1500.0, Piece)))
	{
		return false;
	}
	const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	FInfinitePlaneWorldMode Mode(World.Terrain);
	Mode.SetValleyNetwork(World.Network);
	const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(World.BiomeConfig);
	const FVoxelWaterLevels Water;
	const FVoxelNoiseGenerationRequest Base = World.MakeRequest(FVector(Middle, 0.0));
	const int32 N = Base.ChunkSize;
	const float VoxelSize = Base.VoxelSize;
	const FIntPoint MiddleChunk = ChunkOf(World, Middle);

	// Every column a ravine reaches over the 3 x 3 chunks about the piece's middle, with its stack
	TArray<FChunkStack> Stacks;
	TArray<FIntVector> Candidates; // (stack, X, Y)
	for (int32 DY = -1; DY <= 1; ++DY)
	{
		for (int32 DX = -1; DX <= 1; ++DX)
		{
			FChunkStack& Stack = Stacks.AddDefaulted_GetRef();
			if (!TestTrue(TEXT("a stack of chunks generates"), GenerateStack(Generator, Base, Mode, MiddleChunk + FIntPoint(DX, DY), Stack)))
			{
				Stacks.Pop();
				continue;
			}
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					if (Stack.RavineWeight(X + Y * N) > 0.0f)
					{
						Candidates.Add(FIntVector(Stacks.Num() - 1, X, Y));
					}
				}
			}
		}
	}
	Generator.Shutdown();

	// 200 of them, evenly through the list. The query reads its surface's material at depth 0 and the top voxel at its own
	// depth under the surface (under a voxel): a point where a layer's boundary falls between the two, after the wall's
	// shift, is left out.
	constexpr int32 Wanted = 200;
	const int32 Stride = FMath::Max(1, Candidates.Num() / (2 * Wanted));
	int32 Compared = 0, Differ = 0, Under = 0, Straddle = 0, OnWall = 0;
	for (int32 Index = 0; Index < Candidates.Num() && Compared < Wanted; Index += Stride)
	{
		const FChunkStack& Stack = Stacks[Candidates[Index].X];
		const int32 X = Candidates[Index].Y, Y = Candidates[Index].Z;
		const int32 Top = Stack.TopOf(X, Y);
		if (Top < 0)
		{
			continue;
		}
		const FVector P = Stack.PositionOf(X, Y, Top);
		const FVoxelSurfaceSample Sample = FVoxelSurfaceQuery::SampleSurfacePoint(Mode, FVector(P.X, P.Y, 0.0), VoxelSize, World.Noise, Snapshot, Water);
		const float Depth = (Stack.Columns.Heights[X + Y * N] - static_cast<float>(P.Z)) / VoxelSize;
		const float Shift = World.Network->GetRavineMaterialShiftAt(P.X, P.Y, World.Ground.Height(P.X, P.Y), Sample.Position.Z) / VoxelSize;
		bool bStraddles = false;
		for (const float Boundary : { WallSurfaceDepth, WallSubsurfaceDepth })
		{
			bStraddles |= (Shift <= Boundary) != (Shift + Depth <= Boundary);
		}
		if (bStraddles)
		{
			++Straddle;
			continue;
		}
		++Compared;
		const uint8 Voxel = Stack.At(X, Y, Top).MaterialID;
		Under += Voxel != EVoxelMaterial::Grass ? 1 : 0;
		OnWall += Stack.RavineWeight(X + Y * N) < 1.0f ? 1 : 0;
		// The same surface through the conditions' query and the map's
		FVoxelTerrainSurfacePoint Surface;
		Surface.Position = Sample.Position;
		Surface.Altitude = Mode.GetAltitude(Sample.Position);
		uint8 AtMaterial = 0, AtBiome = 0;
		FVoxelSurfaceQuery::QuerySurfaceConditionsAt(Mode, Surface, 0.0f, VoxelSize, World.Noise, Snapshot, Water, AtMaterial, AtBiome);
		const uint8 MapMaterial = FVoxelSurfaceQuery::QueryMapSurfaceMaterial(Mode, Sample.Position, FVector::UpVector, Surface.Altitude, VoxelSize,
			World.Noise, Snapshot, true, Water, nullptr, FVoxelNoiseParams(), FVoxelNoiseParams());
		if (Sample.MaterialID != Voxel || AtMaterial != Voxel || MapMaterial != Voxel)
		{
			++Differ;
			if (Differ <= 8)
			{
				AddInfo(FString::Printf(TEXT("(%.0f, %.0f): sample %d, conditions %d, map %d, voxel %d (shift %.2f voxels, the voxel %.2f under the surface)"), P.X, P.Y,
					Sample.MaterialID, AtMaterial, MapMaterial, Voxel, Shift, Depth));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("[WallMaterialQuery] %d columns a ravine reaches; %d points compared (%d on a wall, %d read under the surface material), %d differ; %d left out across a layer's boundary"),
		Candidates.Num(), Compared, OnWall, Under, Differ, Straddle));
	TestEqual(FString::Printf(TEXT("%d surface points are compared"), Wanted), Compared, Wanted);
	TestTrue(FString::Printf(TEXT("points on a wall read a layer under the surface material (40 or more: %d)"), Under), Under >= 40);
	TestEqual(TEXT("the surface query's material (the sample, the conditions, the map) is the chunk's voxel's at that surface"), Differ, 0);
	return true;
}

// ---------------------------------------------------------------------------
// The ravine readers' check (G380): a point reader of a wall's shift asks whether a ravine piece reaches the point
// before it evaluates the natural height and the valleys' carve there.
//
// - Generation.Ravines.ReaderCheck: on the noise plane with ravines, a network made with the check and one made without
//   (voxel.World.Valleys.RavineReaderCheck 0), read in turn sample by sample, at a jittered 192 x 192 grid over the
//   2 x 2 valley tiles FindDeepRavinePiece searches, every column of the 3 x 3 chunks about the deep piece, and every
//   bucket corner of those tiles with the points 1 uu either side of it on X and on Y: the shift
//   (GetRavineLayerShiftVoxels, GetRavineMaterialShiftAt) is the same bits on the two, and exactly 0 wherever the
//   predicate (RavineReachesAt) is false. A ravines-off network reaches nowhere and its mode reports no ravine network.
// ---------------------------------------------------------------------------

namespace VoxelRavineTest
{
	/** @return A float's bits */
	inline uint32 FloatBits(float Value)
	{
		uint32 Bits = 0;
		FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
		return Bits;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRavineReaderCheckTest,
	"VoxelWorlds.Generation.Ravines.ReaderCheck",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRavineReaderCheckTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRavineTest;
	using VoxelGenerationTestRequests::FValleyParityWorld;
	FValleyParityWorld World(nullptr);
	VoxelGenerationTestRequests::AddRavines(World);
	const TSharedPtr<FVoxelValleyNetwork> Checked = World.Network;
	TSharedPtr<FVoxelValleyNetwork> Full;
	{
		const VoxelGenerationTestRequests::FScopedRavineReaderCheck Off(0);
		Full = MakeShared<FVoxelValleyNetwork>(VoxelGenerationTestRequests::MakeRavineParitySettings(), World.Ground);
	}
	TestTrue(TEXT("the network made with the cvar at its default checks the reach"), Checked->ChecksRavineReach());
	TestFalse(TEXT("the network made with voxel.World.Valleys.RavineReaderCheck 0 does not"), Full->ChecksRavineReach());
	FVoxelValleySegment Piece;
	if (!TestTrue(TEXT("a ravine cut more than 1500 uu deep is found"), FindDeepRavinePiece(World, 1500.0, Piece)))
	{
		return false;
	}
	const FVector2D Middle = FVector2D(0.5 * (Piece.A + Piece.B));
	FInfinitePlaneWorldMode Mode(World.Terrain);
	Mode.SetValleyNetwork(Checked);
	const float VoxelSize = World.VoxelSize;
	const int32 N = World.ChunkSize;

	// The samples: the grid over the 2 x 2 tiles, the columns about the deep piece, the bucket corners and their sides
	const FVoxelValleySettings& Settings = Checked->GetSettings();
	const double Side = static_cast<double>(Settings.TileCells) * Settings.CellSize;
	const double BucketSize = Side / 8.0;
	const FIntPoint OriginTile = Checked->TileOf(Checked->CellOf(FVector2D(World.PlaneOrigin)));
	const FVector2D Low(OriginTile.X * Side, OriginTile.Y * Side);
	TArray<FVector2D> Samples;
	{
		constexpr int32 Grid = 192;
		const double Step = 2.0 * Side / Grid;
		FRandomStream Random(380);
		for (int32 J = 0; J < Grid; ++J)
		{
			for (int32 I = 0; I < Grid; ++I)
			{
				Samples.Add(Low + FVector2D((I + Random.FRand()) * Step, (J + Random.FRand()) * Step));
			}
		}
	}
	const int32 GridSamples = Samples.Num();
	const FIntPoint MiddleChunk = ChunkOf(World, Middle);
	for (int32 DY = -1; DY <= 1; ++DY)
	{
		for (int32 DX = -1; DX <= 1; ++DX)
		{
			const FIntPoint Chunk = MiddleChunk + FIntPoint(DX, DY);
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					Samples.Add(FVector2D(World.PlaneOrigin.X + Chunk.X * World.ChunkWorldSize + X * VoxelSize,
						World.PlaneOrigin.Y + Chunk.Y * World.ChunkWorldSize + Y * VoxelSize));
				}
			}
		}
	}
	const int32 ColumnSamples = Samples.Num() - GridSamples;
	for (int32 J = 0; J <= 16; ++J)
	{
		for (int32 I = 0; I <= 16; ++I)
		{
			const FVector2D Corner = Low + FVector2D(I * BucketSize, J * BucketSize);
			for (const FVector2D& Offset : { FVector2D(0.0, 0.0), FVector2D(-1.0, 0.0), FVector2D(1.0, 0.0), FVector2D(0.0, -1.0), FVector2D(0.0, 1.0) })
			{
				Samples.Add(Corner + Offset);
			}
		}
	}
	const int32 CornerSamples = Samples.Num() - GridSamples - ColumnSamples;

	// At each sample, the two networks read in turn (which goes first alternates)
	TArray<float> Heights;
	Heights.SetNumUninitialized(Samples.Num());
	int32 Reached = 0, NotReached = 0, Shifted = 0, UnderSea = 0, LayerDiffer = 0, ShiftDiffer = 0, MissedLayer = 0, MissedShift = 0;
	TArray<FString> Wrong;
	for (int32 Index = 0; Index < Samples.Num(); ++Index)
	{
		const double X = Samples[Index].X, Y = Samples[Index].Y;
		const float FX = static_cast<float>(X), FY = static_cast<float>(Y);
		const float H = FVoxelSurfaceQuery::GetSurfaceHeight(Mode, FX, FY, World.Noise);
		Heights[Index] = H;
		const double Natural = World.Ground.Height(X, Y);
		UnderSea += World.Ground.bSea && Natural < World.Ground.SeaLevel ? 1 : 0;
		float LayerChecked = 0.0f, LayerFull = 0.0f, ShiftChecked = 0.0f, ShiftFull = 0.0f;
		if (Index % 2 == 0)
		{
			LayerChecked = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Checked, FX, FY, H, VoxelSize);
			LayerFull = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Full, FX, FY, H, VoxelSize);
			ShiftChecked = Checked->GetRavineMaterialShiftAt(X, Y, Natural, H);
			ShiftFull = Full->GetRavineMaterialShiftAt(X, Y, Natural, H);
		}
		else
		{
			LayerFull = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Full, FX, FY, H, VoxelSize);
			LayerChecked = FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(*Checked, FX, FY, H, VoxelSize);
			ShiftFull = Full->GetRavineMaterialShiftAt(X, Y, Natural, H);
			ShiftChecked = Checked->GetRavineMaterialShiftAt(X, Y, Natural, H);
		}
		// The predicate at the point each form reads: the layer's shift takes the float column
		const bool bReaches = Checked->RavineReachesAt(X, Y);
		const bool bReachesColumn = Checked->RavineReachesAt(FX, FY);
		Reached += bReaches ? 1 : 0;
		NotReached += bReaches ? 0 : 1;
		Shifted += LayerFull != 0.0f ? 1 : 0;
		const bool bLayerDiffers = FloatBits(LayerChecked) != FloatBits(LayerFull);
		const bool bShiftDiffers = FloatBits(ShiftChecked) != FloatBits(ShiftFull);
		const bool bMissedLayer = !bReachesColumn && LayerFull != 0.0f;
		const bool bMissedShift = !bReaches && ShiftFull != 0.0f;
		LayerDiffer += bLayerDiffers ? 1 : 0;
		ShiftDiffer += bShiftDiffers ? 1 : 0;
		MissedLayer += bMissedLayer ? 1 : 0;
		MissedShift += bMissedShift ? 1 : 0;
		if ((bLayerDiffers || bShiftDiffers || bMissedLayer || bMissedShift) && Wrong.Num() < 8)
		{
			Wrong.Add(FString::Printf(TEXT("(%.3f, %.3f): layer shift %.9g checked, %.9g full; shift %.9g checked, %.9g full; reaches %d (column %d)"),
				X, Y, LayerChecked, LayerFull, ShiftChecked, ShiftFull, bReaches ? 1 : 0, bReachesColumn ? 1 : 0));
		}
	}

	// The two times: the shift over every sample on each network, the median of five passes (logged, not asserted)
	auto TimePass = [&Samples, &Heights, VoxelSize](const FVoxelValleyNetwork& Network)
	{
		double Sum = 0.0;
		const double Start = FPlatformTime::Seconds();
		for (int32 Index = 0; Index < Samples.Num(); ++Index)
		{
			Sum += FVoxelSurfaceQuery::GetRavineLayerShiftVoxels(Network, static_cast<float>(Samples[Index].X), static_cast<float>(Samples[Index].Y), Heights[Index], VoxelSize);
		}
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
		return TPair<double, double>(Ms, Sum);
	};
	TArray<double> FullMs, CheckedMs;
	for (int32 Pass = 0; Pass < 5; ++Pass)
	{
		const TPair<double, double> F = TimePass(*Full);
		const TPair<double, double> C = TimePass(*Checked);
		FullMs.Add(F.Key);
		CheckedMs.Add(C.Key);
		TestEqual(TEXT("a timing pass sums the same shift on both networks"), C.Value, F.Value);
	}
	FullMs.Sort();
	CheckedMs.Sort();

	AddInfo(FString::Printf(TEXT("[ReaderCheck] samples=%d reached=%d shifted=%d under_sea=%d full_ms=%.3f checked_ms=%.3f"),
		Samples.Num(), Reached, Shifted, UnderSea, FullMs[2], CheckedMs[2]));
	AddInfo(FString::Printf(TEXT("the samples: %d on the grid, %d columns, %d at the bucket corners; %d not reached"), GridSamples, ColumnSamples, CornerSamples, NotReached));
	for (const FString& Line : Wrong)
	{
		AddInfo(Line);
	}
	TestEqual(TEXT("the layer shift (GetRavineLayerShiftVoxels) is the same bits with the check and without"), LayerDiffer, 0);
	TestEqual(TEXT("the shift (GetRavineMaterialShiftAt) is the same bits with the check and without"), ShiftDiffer, 0);
	TestEqual(TEXT("where the predicate is false the full layer shift is 0"), MissedLayer, 0);
	TestEqual(TEXT("where the predicate is false the full shift is 0"), MissedShift, 0);
	TestTrue(FString::Printf(TEXT("1000 samples or more are reached (%d)"), Reached), Reached >= 1000);
	TestTrue(FString::Printf(TEXT("1000 samples or more are not reached (%d)"), NotReached), NotReached >= 1000);
	TestTrue(FString::Printf(TEXT("100 samples or more have a shift (%d)"), Shifted), Shifted >= 100);

	// The ravines-off twin: no piece reaches anywhere, and a mode holding it reports no ravine network
	{
		FVoxelValleySettings OffSettings = VoxelGenerationTestRequests::MakeRavineParitySettings();
		OffSettings.bEnableRavines = false;
		const TSharedPtr<FVoxelValleyNetwork> Off = MakeShared<FVoxelValleyNetwork>(OffSettings, World.Ground);
		int32 OffReached = 0;
		for (const FVector2D& Sample : Samples)
		{
			OffReached += Off->RavineReachesAt(Sample.X, Sample.Y) ? 1 : 0;
		}
		TestEqual(TEXT("a network with ravines off reaches no sample"), OffReached, 0);
		FInfinitePlaneWorldMode OffMode(World.Terrain);
		OffMode.SetValleyNetwork(Off);
		TestFalse(TEXT("a mode holding a network with ravines off reports no ravine network"), FVoxelSurfaceQuery::GetRavineNetwork(OffMode).IsValid());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
