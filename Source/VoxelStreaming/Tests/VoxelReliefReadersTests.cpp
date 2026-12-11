// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Math/RandomStream.h"
#include "HAL/IConsoleManager.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelChunkManager.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWaterLevels.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelCPUNoiseGenerator.h"
#include "IVoxelWorldMode.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelConditioningLine.h"
#include "VoxelTreeTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The chunk manager's readers of the generated ground on a world with the 3D relief (the terrain variety plan, T2b):
// GetGeneratedSurfacePoint answers with the relief's top (GetGeneratedReliefTop, FVoxelSurfaceQuery::GetReliefTop with
// the conditioning and the water the manager gathers for the column), GetGeneratedHeightPoint with the height, and
// IsUnderGeneratedGround with the voxel generation makes at a point. The relief world of these tests: the small plane of
// FTestChunkWorld (chunks of 32 voxels of 50 uu) with a sea at -3000 under its land and the relief at amplitude 300,
// wavelength 1000, 2 octaves, bias 0, the region mask off, the slope weight off, no suppression under the sea and a
// water margin of 800 (Streaming.Relief3D.ReaderWaterNearLake's world).
//
// - Streaming.Relief3D.Readers.OffIsFree: on a plane with no relief, a block world and a planet (both with the relief's
//   asset named, which neither applies), GetGeneratedSurfacePoint is GetGeneratedHeightPoint bit for bit at 1,000
//   positions each, HasGeneratedRelief is false and GetGeneratedReliefTop is the height with amplitude 0. On the relief
//   world with voxel.Relief.ReadersOnHeight at 1 the same holds (restored on every exit path); at 0 the relief is read.
// - Streaming.Relief3D.Readers.TopThroughManager: on the relief world with a lake, at 1,000 columns,
//   GetGeneratedSurfacePoint's Z is GetGeneratedReliefTop's, which is FVoxelSurfaceQuery::GetReliefTop with the water the
//   manager gathers for the column (GatherWaterLevelsForChunkReader of the point) bit for bit; its height is
//   GetGeneratedHeightPoint's; at least 100 columns have their top off the height. The world holds no conditioning.
// - Streaming.Relief3D.Readers.TopNearLake: a lake 300 uu past a chunk's +X face; at the columns of a strip 1,000 uu
//   outside the shore to 250 uu inside it, the manager's top against the topmost crossing of the generated chunks there:
//   within one voxel on all. Control: GetReliefTop with a water gather over the point grown by two voxels alone (no
//   margin) disagrees with the manager's top beside the lake.
// - Streaming.Relief3D.Readers.UnderGround: at 4,096 voxel sample positions through a chunk-sized box around the relief
//   world's ground, IsUnderGeneratedGround is "the generated chunk's voxel is solid" on every one; a point in a hollow
//   under the height (false) and a point in a knoll over the height (true) are named. On a block world, at 512 block
//   centres, it is the solidity of the block holding the point.
// - Streaming.Relief3D.Readers.TopAtZoneEdge: the relief world with the slope weight on (floor 0.5), a flatten zone and a
//   conditioning line added through the manager (their outer edges half a voxel off the grid); on strips from inside each
//   one's core to 6 voxels past its outer edge, the manager's top against the topmost crossing of the chunks generated from the manager's requests: within one voxel
//   on all, columns with amplitude 0 and over 0 both present; at amplitude 0 the top is the height point bit for bit and
//   its normal is the same with voxel.Relief.ReadersOnHeight at 0 and at 1 (within 1e-4). Control: the top with the
//   conditioning gathered at the column alone (a zone or a line whose bounds miss it left out) moves the normal past
//   1e-4 on each strip.
// - Streaming.Relief3D.Readers.DescentGround: the ground the descent prefetch stops over (GetDescentPrefetchGround) on the
//   relief world is the generated height plus the relief's reach above (never under the relief's top, at 500 columns); on a
//   world with no relief it is the height as before.
// - Streaming.Relief3D.Readers.LayerGenerated: on the relief world with a lake, at 500 columns, QuerySurfacePoint(Generated)
//   is at GetGeneratedReliefTop's Z with its normal (within 1e-6) and a slope of acos(Normal.Z) (within 0.01 degrees) and
//   QuerySurfacePoint(Natural) at the height (GetGeneratedHeightPoint's Z within 0.01); on the slope-weighted world with a
//   flatten zone, along a strip from the zone's core to 6 voxels past its outer edge (the columns whose neighbours lie in
//   the zone's falloff but whose own bounds miss it), QuerySurfacePoint(Generated) is GetGeneratedReliefTop's on every
//   column; with voxel.Relief.ReadersOnHeight at 1 it is at the height (restored on every exit path); on a world with no
//   relief the Generated and Natural samples are the same.
// - Streaming.Relief3D.Readers.TreesAndReliefExclusive: on every world mode (plane, island, planet) and meshing mode, each
//   with the relief's asset and voxel trees configured, a manager never has both HasVoxelTrees and HasGeneratedRelief
//   (voxel trees are block-world only and the relief applies off block worlds, D220: the tree injector roots its trees at
//   the generated height and GatherTreeWater gathers without the relief's water margin); at least one has each.
// - Streaming.Relief3D.Readers.SurfaceOrSea: on the relief world with its sea at the median of the height over a 8,000 uu
//   square (the settings of the world above, no suppression under the sea), found by search over the columns of a 50 uu
//   grid: the columns the relief carved under the sea's level where the height is over it answer GetSurfaceOrSeaLevel with
//   the level and bOutSea true; the columns it raised over the level where the height is under it answer with the top and
//   bOutSea false; the test names the sea's level and the two counts and fails if either kind is not found. Control: with
//   voxel.Relief.ReadersOnHeight at 1 (restored on every exit path) a carved column answers with the height and no sea.
// - Streaming.Relief3D.Readers.PadIsHeight: on the slope-weighted relief world with a flatten zone (core 500, falloff 325)
//   added through the manager, at least 200 columns inside the zone's core have GetGeneratedSurfacePoint equal to
//   GetGeneratedHeightPoint bit for bit (the relief's amplitude is 0 on a pad, so the entrance shaft's surface height,
//   UDungeonEntranceStitcher::DetectSurfaceHeight, and the spawn's, FVCTerrainQueryHelper::FindSpawnablePosition, end where
//   they did); columns 1,500 uu out, past the falloff, include some with the top off the height (the relief is live).
// OffIsFree also checks the height form's normal: central differences of the generated heights one voxel either way on a
// smooth plane, up on a block world, the local up on a planet (within 1e-4).
// ---------------------------------------------------------------------------

namespace VoxelReliefReadersTest
{
	/** The development switch the readers ask through HasGeneratedRelief */
	const TCHAR* const ReadersOnHeightCVar = TEXT("voxel.Relief.ReadersOnHeight");

	/** The lake's gap from the chunk's +X face, its width and the relief's water margin */
	constexpr double LakeGap = 300.0;
	constexpr double LakeWidth = 300.0;
	constexpr float Margin = 800.0f;

	/**
	 * A terrain shape asset with the relief on: amplitude 300, wavelength 1000, 2 octaves, bias 0, no mask; the slope weight
	 * off, or with bSlopeWeight on with its floor at 0.5 (the default's) and its default start and full slopes
	 */
	UVoxelTerrainShapeConfiguration* MakeReliefAsset(UVoxelWorldConfiguration& Config, bool bSlopeWeight = false)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(&Config);
		FVoxelRelief3DSettings& S = Asset->Settings.Relief3D;
		S.bEnabled = true;
		S.Amplitude = 300.0f;
		S.Wavelength = 1000.0f;
		S.Octaves = 2;
		S.Bias = 0.0f;
		S.bRegionMask = false;
		S.bSlopeWeight = bSlopeWeight;
		S.MinSlopeWeight = bSlopeWeight ? 0.5f : 0.25f;
		S.bSuppressUnderSea = false;
		S.WaterMargin = Margin;
		return Asset;
	}

	/** The relief world: the small plane with a sea far under its land and the relief (MakeReliefAsset) */
	void ConfigureReliefPlane(VoxelTesting::FTestChunkWorld& W, bool bSlopeWeight = false)
	{
		W.ConfigureSmallPlane();
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -3000.0f;
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config, bSlopeWeight);
	}

	/** A chunk's world box */
	FBox ChunkBox(const UVoxelWorldConfiguration& Config, const FIntVector& Coord)
	{
		const double Size = Config.GetChunkWorldSize();
		const FVector Min = Config.WorldOrigin + FVector(Coord) * Size;
		return FBox(Min, Min + FVector(Size));
	}

	/** A lake LakeGap past a box's +X face, LakeWidth wide and the box's length in Y, 100 over the height at its centre */
	void AddLake(UVoxelChunkManager& Manager, const FBox& Box)
	{
		const double Cell = 100.0;
		const FIntPoint Cells(FMath::RoundToInt32(LakeWidth / Cell), FMath::RoundToInt32((Box.Max.Y - Box.Min.Y) / Cell));
		const FVector Centre(Box.Max.X + LakeGap + 0.5 * LakeWidth, 0.5 * (Box.Min.Y + Box.Max.Y), 0.0);
		const double Level = Manager.GetGeneratedHeightPoint(Centre).Z + 100.0;
		const TSharedRef<const FVoxelWaterLake> Lake = FVoxelWaterLake::Make(FVector2D(Box.Max.X + LakeGap, Box.Min.Y), Cell, Cells,
			TBitArray<>(true, Cells.X * Cells.Y));
		Manager.AddWaterBody(FVoxelWaterBody::MakeLake(31, Level, Lake, Manager.GetWaterLevels().GetFrame(), 400.0));
	}

	/** The chunk layer holding a world Z */
	int32 LayerOf(const UVoxelWorldConfiguration& Config, double Z)
	{
		return FMath::FloorToInt32((Z - Config.WorldOrigin.Z) / Config.GetChunkWorldSize());
	}

	/** Chunks generated on the CPU from the manager's own requests, read by a voxel's index on the world's grid */
	struct FGeneratedVoxels
	{
		int32 N = 0;
		float VoxelSize = 0.0f;
		TMap<FIntVector, TArray<FVoxelData>> Chunks;
		TMap<FIntVector, FVector> ChunkOrigins;

		/**
		 * Generates the chunks.
		 * @param Manager The manager whose requests are used
		 * @param Coords The chunks
		 * @return Whether every chunk generated
		 */
		bool Generate(UVoxelChunkManager& Manager, const TArray<FIntVector>& Coords)
		{
			FVoxelCPUNoiseGenerator Generator;
			Generator.Initialize();
			bool bGenerated = true;
			for (const FIntVector& Coord : Coords)
			{
				FVoxelNoiseGenerationRequest Request;
				Manager.GetGenerationRequestForChunk(Coord, Request);
				N = Request.ChunkSize;
				VoxelSize = Request.VoxelSize;
				TArray<FVoxelData> Voxels;
				bGenerated &= Generator.GenerateChunkCPU(Request, Voxels) && Voxels.Num() == N * N * N;
				ChunkOrigins.Add(Coord, Request.GetChunkWorldPosition());
				Chunks.Add(Coord, MoveTemp(Voxels));
			}
			Generator.Shutdown();
			return bGenerated;
		}

		/** @return The chunk holding a grid voxel and the voxel's index in it */
		FIntVector ChunkOf(const FIntVector& Voxel, FIntVector& OutLocal) const
		{
			const FIntVector Chunk(FMath::FloorToInt32(static_cast<float>(Voxel.X) / N), FMath::FloorToInt32(static_cast<float>(Voxel.Y) / N),
				FMath::FloorToInt32(static_cast<float>(Voxel.Z) / N));
			OutLocal = Voxel - Chunk * N;
			return Chunk;
		}

		/** @return A grid voxel, or null when its chunk was not generated */
		const FVoxelData* Find(const FIntVector& Voxel) const
		{
			FIntVector Local;
			const TArray<FVoxelData>* Voxels = Chunks.Find(ChunkOf(Voxel, Local));
			return Voxels && Voxels->Num() == N * N * N ? &(*Voxels)[Local.X + Local.Y * N + Local.Z * N * N] : nullptr;
		}

		/** @return A grid voxel's sample position, as its chunk forms it (the chunk's origin plus the index times the voxel size) */
		FVector PositionOf(const FIntVector& Voxel) const
		{
			FIntVector Local;
			const FVector* Origin = ChunkOrigins.Find(ChunkOf(Voxel, Local));
			return Origin ? *Origin + FVector(Local) * VoxelSize : FVector::ZeroVector;
		}
	};

	/** What OffIsFree counts on one world */
	struct FOffCounts
	{
		int32 Positions = 0;
		int32 SurfaceNotHeight = 0;
		int32 TopNotHeight = 0;
		/** The worst component of the top's normal off the height's normal */
		float WorstNormal = 0.0f;
	};

	/** The kinds of world OffIsFree reads, for the height's normal each has */
	enum class EOffWorld : uint8 { Smooth, Blocks, Planet };

	/**
	 * Compares the readers at 1,000 positions: the surface with the height, bit for bit, and the top's height form (Z and
	 * Height the height point's Z, amplitude 0, the height's normal: central differences of the generated heights one
	 * voxel either way on a smooth heightmap world, up on a block world, the local up on a planet).
	 */
	FOffCounts CompareOff(UVoxelChunkManager& Manager, EOffWorld Kind, int32 Seed)
	{
		FOffCounts Out;
		FRandomStream Rng(Seed);
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const double Step = Config.VoxelSize;
		auto HeightAt = [&Manager](double X, double Y) { return static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)).Z); };
		for (int32 Index = 0; Index < 1000; ++Index)
		{
			const FVector P = Kind == EOffWorld::Planet
				? Config.WorldOrigin + Rng.GetUnitVector() * (Config.WorldRadius + Rng.FRandRange(-500.0f, 500.0f))
				: FVector(Rng.FRandRange(-5000.0f, 5000.0f), Rng.FRandRange(-5000.0f, 5000.0f), Rng.FRandRange(-1000.0f, 1000.0f));
			const FVector Surface = Manager.GetGeneratedSurfacePoint(P);
			const FVector Height = Manager.GetGeneratedHeightPoint(P);
			++Out.Positions;
			Out.SurfaceNotHeight += Surface == Height ? 0 : 1;

			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(P.X, P.Y);
			const FVector HeightPoint = Manager.GetGeneratedHeightPoint(FVector(P.X, P.Y, 0.0));
			const float HeightZ = static_cast<float>(HeightPoint.Z);
			Out.TopNotHeight += (Top.Z == HeightZ && Top.Height == HeightZ && Top.Amplitude == 0.0f) ? 0 : 1;
			FVector3f Expected = FVector3f::UpVector;
			if (Kind == EOffWorld::Smooth)
			{
				const float DHDX = (HeightAt(P.X + Step, P.Y) - HeightAt(P.X - Step, P.Y)) / static_cast<float>(2.0 * Step);
				const float DHDY = (HeightAt(P.X, P.Y + Step) - HeightAt(P.X, P.Y - Step)) / static_cast<float>(2.0 * Step);
				Expected = FVector3f(-DHDX, -DHDY, 1.0f).GetSafeNormal();
			}
			else if (Kind == EOffWorld::Planet)
			{
				Expected = FVector3f(Manager.GetUpVectorAt(HeightPoint));
			}
			Out.WorstNormal = FMath::Max(Out.WorstNormal, (Top.Normal - Expected).GetAbsMax());
		}
		return Out;
	}

	/** Reports and asserts one OffIsFree case */
	void CheckOff(FAutomationTestBase& Test, const TCHAR* Case, const UVoxelChunkManager& Manager, const FOffCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: %d positions; the surface not the height at %d; the top not the height's form at %d; worst normal component off the height's %g"),
			Case, C.Positions, C.SurfaceNotHeight, C.TopNotHeight, C.WorstNormal));
		Test.TestTrue(FString::Printf(TEXT("%s: the top's normal is the height's within 1e-4 (worst %g)"), Case, C.WorstNormal), C.WorstNormal <= 1e-4f);
		Test.TestFalse(FString::Printf(TEXT("%s: the generated rung does not read the relief"), Case), Manager.HasGeneratedRelief());
		Test.TestEqual(FString::Printf(TEXT("%s: 1,000 positions"), Case), C.Positions, 1000);
		Test.TestEqual(FString::Printf(TEXT("%s: GetGeneratedSurfacePoint is GetGeneratedHeightPoint, bit for bit"), Case), C.SurfaceNotHeight, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: GetGeneratedReliefTop is the height with amplitude 0"), Case), C.TopNotHeight, 0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersOffIsFreeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.OffIsFree",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersOffIsFreeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// ---- A plane with no relief
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffPlane"));
		W.ConfigureSmallPlane();
		W.StartManager();
		CheckOff(*this, TEXT("plane, no relief"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Smooth, 101));
		W.Stop();
	}
	// ---- A block world naming the relief's asset (the relief is not read on a block world, D220)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffBlocks"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
		W.StartManager();
		TestTrue(TEXT("block world: a block surface"), W.Manager->IsBlockSurface());
		CheckOff(*this, TEXT("block world"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Blocks, 202));
		W.Stop();
	}
	// ---- A planet naming the relief's asset (a planet has no relief)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOffPlanet"));
		W.ConfigureSmallPlanet();
		W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
		W.StartManager();
		CheckOff(*this, TEXT("planet"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Planet, 303));
		W.Stop();
	}
	// ---- The relief world: read at 0, the height at 1 (the scoped value is restored on every exit path)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersOnHeight"));
		ConfigureReliefPlane(W);
		W.StartManager();
		if (!TestNotNull(TEXT("the switch exists"), IConsoleManager::Get().FindConsoleVariable(ReadersOnHeightCVar)))
		{
			return false;
		}
		{
			VoxelTesting::FScopedCVar Off(ReadersOnHeightCVar, 0);
			TestTrue(TEXT("relief world, the switch at 0: the generated rung reads the relief"), W.Manager->HasGeneratedRelief());
		}
		{
			VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
			CheckOff(*this, TEXT("relief world, the switch at 1"), *W.Manager, CompareOff(*W.Manager, EOffWorld::Smooth, 404));
		}
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopThroughManagerTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopThroughManager",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopThroughManagerTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersTopWorld"));
	ConfigureReliefPlane(W);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr))
	{
		return false;
	}
	TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief());
	AddLake(Manager, ChunkBox(*W.Config, FIntVector(0, 0, 0)));
	const float VoxelSize = W.Config->VoxelSize;

	FRandomStream Rng(505);
	int32 Columns = 0, SurfaceNotTop = 0, TopNotDirect = 0, HeightNotHeightPoint = 0, OffHeight = 0, Live = 0, BesideLake = 0;
	for (int32 Index = 0; Index < 1000; ++Index)
	{
		const double X = Rng.FRandRange(-2000.0f, 4000.0f);
		const double Y = Rng.FRandRange(-2000.0f, 4000.0f);
		const FVector Surface = Manager.GetGeneratedSurfacePoint(FVector(X, Y, 123.0));
		const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
		const FVector P(X, Y, 0.0);
		const FVoxelWaterLevels Water = Manager.GatherWaterLevelsForChunkReader(FBox(P, P));
		const FVoxelReliefTop Direct = FVoxelSurfaceQuery::GetReliefTop(*Mode, X, Y, VoxelSize, W.Config->GetNoiseParams(), nullptr, Water,
			W.Config->WorldOrigin.Z);
		++Columns;
		SurfaceNotTop += (Surface.X == X && Surface.Y == Y && Surface.Z == static_cast<double>(Top.Z)) ? 0 : 1;
		TopNotDirect += (Top.Z == Direct.Z && Top.Height == Direct.Height && Top.Amplitude == Direct.Amplitude && Top.Normal == Direct.Normal) ? 0 : 1;
		HeightNotHeightPoint += Top.Height == static_cast<float>(Manager.GetGeneratedHeightPoint(P).Z) ? 0 : 1;
		OffHeight += Top.Z != Top.Height ? 1 : 0;
		Live += Top.Amplitude > 0.0f ? 1 : 0;
		BesideLake += Water.GetBodies().Num() > 0 ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d columns (%d with the lake in their water, %d with the relief); the surface not the top %d; the top not GetReliefTop's %d; the height not GetGeneratedHeightPoint's %d; the top off the height %d"),
		Columns, BesideLake, Live, SurfaceNotTop, TopNotDirect, HeightNotHeightPoint, OffHeight));
	TestEqual(TEXT("GetGeneratedSurfacePoint is (X, Y, the top's Z)"), SurfaceNotTop, 0);
	TestEqual(TEXT("GetGeneratedReliefTop is FVoxelSurfaceQuery::GetReliefTop with the manager's water, bit for bit"), TopNotDirect, 0);
	TestEqual(TEXT("the top's height is GetGeneratedHeightPoint's"), HeightNotHeightPoint, 0);
	TestTrue(FString::Printf(TEXT("at least 100 columns have their top off the height (%d)"), OffHeight), OffHeight >= 100);
	TestTrue(FString::Printf(TEXT("some columns gather the lake (%d)"), BesideLake), BesideLake > 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopNearLakeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopNearLake",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopNearLakeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersNearLakeWorld"));
	ConfigureReliefPlane(W);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	const FVoxelRelief3DParams* Relief = Mode ? Mode->GetRelief3D() : nullptr;
	if (!TestNotNull(TEXT("the world mode has the relief"), Relief))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const double ChunkWorldSize = W.Config->GetChunkWorldSize();
	const int32 N = W.Config->ChunkSize;

	// The lake past the +X face of chunk (0, 0) at the layer the ground crosses there (Streaming.Relief3D.ReaderWaterNearLake's)
	const double FaceHeight = Manager.GetGeneratedHeightPoint(FVector(ChunkWorldSize, 0.5 * ChunkWorldSize, 0.0)).Z;
	const FBox LakeChunk = ChunkBox(*W.Config, FIntVector(0, 0, LayerOf(*W.Config, FaceHeight)));
	AddLake(Manager, LakeChunk);
	const double Shore = LakeChunk.Max.X + LakeGap;

	// The strip's columns: on the voxel grid from 1,000 uu outside the shore to 250 uu inside it, every other voxel row in Y
	const int32 FirstX = FMath::FloorToInt32((Shore - 1000.0 - W.Config->WorldOrigin.X) / V);
	const int32 LastX = FMath::FloorToInt32((Shore + 250.0 - W.Config->WorldOrigin.X) / V);
	TArray<FIntPoint> Strip;
	for (int32 GY = 1; GY < N; GY += 2)
	{
		for (int32 GX = FirstX; GX <= LastX; ++GX)
		{
			Strip.Add(FIntPoint(GX, GY));
		}
	}
	// The chunks the strip's columns cross, through every layer the relief reaches
	double Low = TNumericLimits<double>::Max();
	double High = TNumericLimits<double>::Lowest();
	for (const FIntPoint& Column : Strip)
	{
		const double H = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(Column.X * V, Column.Y * V, 0.0)).Z;
		Low = FMath::Min(Low, H);
		High = FMath::Max(High, H);
	}
	const int32 MinLayer = LayerOf(*W.Config, Low - Relief->ReachBelow() - 2.0 * V);
	const int32 MaxLayer = LayerOf(*W.Config, High + Relief->ReachAbove() + 2.0 * V);
	TArray<FIntVector> Coords;
	for (int32 CX = FMath::FloorToInt32(static_cast<float>(FirstX) / N); CX <= FMath::FloorToInt32(static_cast<float>(LastX) / N); ++CX)
	{
		for (int32 CZ = MinLayer; CZ <= MaxLayer; ++CZ)
		{
			Coords.Add(FIntVector(CX, 0, CZ));
		}
	}
	FGeneratedVoxels Generated;
	if (!TestTrue(TEXT("the chunks generate"), Generated.Generate(Manager, Coords)))
	{
		return false;
	}

	int32 Columns = 0, NoCrossing = 0, WithinOne = 0, Inside = 0, Lowered = 0, NarrowDiffers = 0;
	float Worst = 0.0f, NarrowWorst = 0.0f;
	FString WorstWhere;
	const int32 Layers = (MaxLayer - MinLayer + 1) * N;
	for (const FIntPoint& Column : Strip)
	{
		TArray<FVoxelData> Voxels;
		Voxels.SetNumUninitialized(Layers);
		for (int32 Z = 0; Z < Layers; ++Z)
		{
			const FVoxelData* Voxel = Generated.Find(FIntVector(Column.X, Column.Y, MinLayer * N + Z));
			Voxels[Z] = Voxel ? *Voxel : FVoxelData();
		}
		const FVector Base = Generated.PositionOf(FIntVector(Column.X, Column.Y, MinLayer * N));
		float ChunkTop = 0.0f;
		uint8 Material = 0, Biome = 0;
		++Columns;
		if (!FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Voxels, static_cast<float>(Base.Z), V, ChunkTop, Material, Biome))
		{
			++NoCrossing;
			continue;
		}
		const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
		const float Difference = FMath::Abs(Top.Z - ChunkTop);
		WithinOne += Difference <= V ? 1 : 0;
		Inside += Base.X >= Shore ? 1 : 0;
		Lowered += Top.Amplitude < Relief->Amplitude - 1.0f ? 1 : 0;
		if (Difference > Worst)
		{
			Worst = Difference;
			WorstWhere = FString::Printf(TEXT("(%.1f, %.1f): chunk %.2f, top %.2f, height %.2f, amplitude %.1f"), Base.X, Base.Y, ChunkTop, Top.Z, Top.Height, Top.Amplitude);
		}
		// Control: the water gathered over the point grown by two voxels alone, without the relief's margin
		const FVector P(Base.X, Base.Y, 0.0);
		const FVoxelWaterLevels Narrow = Manager.GatherWaterLevels(FBox(P, P).ExpandBy(2.0 * V), EVoxelConditioningGather::Complete);
		const FVoxelReliefTop NarrowTop = FVoxelSurfaceQuery::GetReliefTop(*Mode, Base.X, Base.Y, V, W.Config->GetNoiseParams(), nullptr, Narrow,
			W.Config->WorldOrigin.Z);
		NarrowDiffers += FMath::Abs(NarrowTop.Z - Top.Z) > 1.0f ? 1 : 0;
		NarrowWorst = FMath::Max(NarrowWorst, FMath::Abs(NarrowTop.Z - ChunkTop));
	}
	AddInfo(FString::Printf(TEXT("shore at X %.0f; layers %d..%d; %d columns (%d in the lake, %d with a lowered amplitude), no crossing %d; within one voxel %d; worst %.2f uu at %s"),
		Shore, MinLayer, MaxLayer, Columns, Inside, Lowered, NoCrossing, WithinOne, Worst, *WorstWhere));
	AddInfo(FString::Printf(TEXT("control (no water margin): the top differs from the manager's on %d columns, worst %.2f uu from the chunk"), NarrowDiffers, NarrowWorst));
	TestTrue(FString::Printf(TEXT("at least 300 columns (%d)"), Columns), Columns >= 300);
	TestTrue(FString::Printf(TEXT("columns in the lake (%d)"), Inside), Inside > 0);
	TestTrue(FString::Printf(TEXT("at least 64 columns with a lowered amplitude (%d)"), Lowered), Lowered >= 64);
	TestEqual(TEXT("every column has a crossing in the chunks"), NoCrossing, 0);
	TestEqual(TEXT("the manager's top is within one voxel of the chunks' topmost crossing on every column"), WithinOne, Columns);
	TestTrue(FString::Printf(TEXT("control: without the margin the top differs beside the lake (%d columns)"), NarrowDiffers), NarrowDiffers > 0);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersUnderGroundTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.UnderGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersUnderGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// ---- The relief world: a chunk-sized box (32 voxels each way) of chunk (0, 0)'s columns, 16 voxels under the height at
	// its centre to 16 over it, every other voxel: 16 x 16 x 16 sample positions
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersUnderGroundWorld"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const int32 N = W.Config->ChunkSize;
		const double CentreHeight = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(0.5 * N * V, 0.5 * N * V, 0.0)).Z;
		const int32 BaseK = FMath::FloorToInt32((CentreHeight - W.Config->WorldOrigin.Z) / V) - N / 2;
		TArray<FIntVector> Coords;
		for (int32 CZ = FMath::FloorToInt32(static_cast<float>(BaseK) / N); CZ <= FMath::FloorToInt32(static_cast<float>(BaseK + N - 1) / N); ++CZ)
		{
			Coords.Add(FIntVector(0, 0, CZ));
		}
		FGeneratedVoxels Generated;
		if (!TestTrue(TEXT("relief: the chunks generate"), Generated.Generate(Manager, Coords)))
		{
			return false;
		}
		int32 Points = 0, Agree = 0, Solid = 0;
		bool bHollow = false, bKnoll = false;
		FString HollowWhere, KnollWhere, FirstDisagreement;
		for (int32 K = 0; K < N; K += 2)
		{
			for (int32 J = 0; J < N; J += 2)
			{
				for (int32 I = 0; I < N; I += 2)
				{
					const FIntVector Voxel(I, J, BaseK + K);
					const FVoxelData* Chunk = Generated.Find(Voxel);
					if (!Chunk)
					{
						continue;
					}
					const FVector P = Generated.PositionOf(Voxel);
					const bool bUnder = Manager.IsUnderGeneratedGround(P);
					++Points;
					Solid += Chunk->IsSolid() ? 1 : 0;
					if (bUnder == Chunk->IsSolid())
					{
						++Agree;
					}
					else if (FirstDisagreement.IsEmpty())
					{
						FirstDisagreement = FString::Printf(TEXT("(%.1f, %.1f, %.1f): the reader %d, the chunk's density %d"), P.X, P.Y, P.Z, bUnder ? 1 : 0, Chunk->Density);
					}
					const double Height = Manager.GetGeneratedHeightPoint(P).Z;
					if (!bHollow && P.Z < Height - V && !bUnder && !Chunk->IsSolid())
					{
						bHollow = true;
						HollowWhere = FString::Printf(TEXT("(%.1f, %.1f, %.1f), %.1f uu under the height"), P.X, P.Y, P.Z, Height - P.Z);
					}
					if (!bKnoll && P.Z > Height + V && bUnder && Chunk->IsSolid())
					{
						bKnoll = true;
						KnollWhere = FString::Printf(TEXT("(%.1f, %.1f, %.1f), %.1f uu over the height"), P.X, P.Y, P.Z, P.Z - Height);
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("relief: voxel layers %d..%d; %d points (%d solid), the reader agrees on %d; a hollow under the height at %s; a knoll over the height at %s; first disagreement %s"),
			BaseK, BaseK + N - 1, Points, Solid, Agree, *HollowWhere, *KnollWhere, FirstDisagreement.IsEmpty() ? TEXT("none") : *FirstDisagreement));
		TestEqual(TEXT("relief: 4,096 points"), Points, 4096);
		TestTrue(TEXT("relief: both solid and air among them"), Solid > 0 && Solid < Points);
		TestEqual(TEXT("relief: IsUnderGeneratedGround is the generated voxel's solidity on every point"), Agree, Points);
		TestTrue(TEXT("relief: a point in a hollow under the height is not under the ground"), bHollow);
		TestTrue(TEXT("relief: a point in a knoll over the height is under the ground"), bKnoll);
		W.Stop();
	}

	// ---- A block world: a point anywhere in a block reads the block's voxel (its lower corner on the grid)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersUnderGroundBlocks"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const int32 N = W.Config->ChunkSize;
		const double CentreHeight = Manager.GetGeneratedHeightPoint(W.Config->WorldOrigin + FVector(0.5 * N * V, 0.5 * N * V, 0.0)).Z;
		const int32 BaseK = FMath::FloorToInt32((CentreHeight - W.Config->WorldOrigin.Z) / V) - N / 2;
		TArray<FIntVector> Coords;
		for (int32 CZ = FMath::FloorToInt32(static_cast<float>(BaseK) / N); CZ <= FMath::FloorToInt32(static_cast<float>(BaseK + N - 1) / N); ++CZ)
		{
			Coords.Add(FIntVector(0, 0, CZ));
		}
		FGeneratedVoxels Generated;
		if (!TestTrue(TEXT("blocks: the chunks generate"), Generated.Generate(Manager, Coords)))
		{
			return false;
		}
		int32 Points = 0, Agree = 0, Solid = 0;
		for (int32 K = 0; K < N; K += 4)
		{
			for (int32 J = 0; J < N; J += 4)
			{
				for (int32 I = 0; I < N; I += 4)
				{
					const FIntVector Voxel(I, J, BaseK + K);
					const FVoxelData* Chunk = Generated.Find(Voxel);
					if (!Chunk)
					{
						continue;
					}
					// Inside the block, off its corner: 0.5, 0.25 and 0.75 of a voxel along X, Y and Z
					const FVector P = Generated.PositionOf(Voxel) + FVector(0.5 * V, 0.25 * V, 0.75 * V);
					++Points;
					Solid += Chunk->IsSolid() ? 1 : 0;
					Agree += Manager.IsUnderGeneratedGround(P) == Chunk->IsSolid() ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("blocks: %d points (%d solid), the reader agrees on %d"), Points, Solid, Agree));
		TestEqual(TEXT("blocks: 512 points"), Points, 512);
		TestTrue(TEXT("blocks: both solid and air among them"), Solid > 0 && Solid < Points);
		TestEqual(TEXT("blocks: IsUnderGeneratedGround is the solidity of the block holding the point"), Agree, Points);
		W.Stop();
	}
	return true;
}

namespace VoxelReliefReadersTest
{
	/** What TopAtZoneEdge counts over one strip */
	struct FEdgeCounts
	{
		int32 Columns = 0;
		int32 NoCrossing = 0;
		int32 WithinOne = 0;
		int32 Zero = 0;
		int32 Live = 0;
		/** Columns of amplitude 0 whose top is not the height point bit for bit */
		int32 ZeroNotHeight = 0;
		float Worst = 0.0f;
		FString WorstWhere;
		/** The worst normal component between the switch at 0 and at 1, at amplitude 0 */
		float WorstNormal = 0.0f;
		/** The control (the conditioning at the column alone): columns whose top differs from the manager's, the worst */
		int32 PointDiffers = 0;
		float PointWorstFromTop = 0.0f;
		float PointWorstFromChunk = 0.0f;
		float PointWorstNormal = 0.0f;
	};

	/**
	 * Compares the manager's top on a strip of grid columns with the chunks the manager's requests generate, with
	 * voxel.Relief.ReadersOnHeight at 0 (at 1 for the height form's normal at amplitude 0).
	 * @param Manager The manager
	 * @param Strip The columns, as grid indices in X and Y
	 * @param PointConditioning The conditioning at a column alone, for the control
	 * @return The counts; Columns 0 when the chunks did not generate
	 */
	FEdgeCounts CompareStrip(UVoxelChunkManager& Manager, const TArray<FIntPoint>& Strip,
		TFunctionRef<FVoxelConditioning(double X, double Y)> PointConditioning)
	{
		FEdgeCounts Out;
		const UVoxelWorldConfiguration& Config = *Manager.GetConfiguration();
		const IVoxelWorldMode& Mode = *Manager.GetWorldMode();
		const FVoxelRelief3DParams& Relief = *Mode.GetRelief3D();
		const float V = Config.VoxelSize;
		const int32 N = Config.ChunkSize;
		double Low = TNumericLimits<double>::Max();
		double High = TNumericLimits<double>::Lowest();
		TSet<FIntPoint> ChunkColumns;
		for (const FIntPoint& Column : Strip)
		{
			const double H = Manager.GetGeneratedHeightPoint(Config.WorldOrigin + FVector(Column.X * V, Column.Y * V, 0.0)).Z;
			Low = FMath::Min(Low, H);
			High = FMath::Max(High, H);
			ChunkColumns.Add(FIntPoint(FMath::FloorToInt32(static_cast<float>(Column.X) / N), FMath::FloorToInt32(static_cast<float>(Column.Y) / N)));
		}
		const int32 MinLayer = LayerOf(Config, Low - Relief.ReachBelow() - 2.0 * V);
		const int32 MaxLayer = LayerOf(Config, High + Relief.ReachAbove() + 2.0 * V);
		TArray<FIntVector> Coords;
		for (const FIntPoint& C : ChunkColumns)
		{
			for (int32 CZ = MinLayer; CZ <= MaxLayer; ++CZ)
			{
				Coords.Add(FIntVector(C.X, C.Y, CZ));
			}
		}
		FGeneratedVoxels Generated;
		if (!Generated.Generate(Manager, Coords))
		{
			return Out;
		}
		const int32 Layers = (MaxLayer - MinLayer + 1) * N;
		VoxelTesting::FScopedCVar ReadRelief(ReadersOnHeightCVar, 0);
		for (const FIntPoint& Column : Strip)
		{
			TArray<FVoxelData> Voxels;
			Voxels.SetNumUninitialized(Layers);
			for (int32 Z = 0; Z < Layers; ++Z)
			{
				const FVoxelData* Voxel = Generated.Find(FIntVector(Column.X, Column.Y, MinLayer * N + Z));
				Voxels[Z] = Voxel ? *Voxel : FVoxelData();
			}
			const FVector Base = Generated.PositionOf(FIntVector(Column.X, Column.Y, MinLayer * N));
			float ChunkTop = 0.0f;
			uint8 Material = 0, Biome = 0;
			++Out.Columns;
			if (!FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Voxels, static_cast<float>(Base.Z), V, ChunkTop, Material, Biome))
			{
				++Out.NoCrossing;
				continue;
			}
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
			const float Difference = FMath::Abs(Top.Z - ChunkTop);
			Out.WithinOne += Difference <= V ? 1 : 0;
			if (Difference > Out.Worst)
			{
				Out.Worst = Difference;
				Out.WorstWhere = FString::Printf(TEXT("(%.1f, %.1f): chunk %.2f, top %.2f, height %.2f, amplitude %.1f"), Base.X, Base.Y, ChunkTop, Top.Z, Top.Height, Top.Amplitude);
			}
			if (Top.Amplitude == 0.0f)
			{
				++Out.Zero;
				const float HeightZ = static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(Base.X, Base.Y, 0.0)).Z);
				Out.ZeroNotHeight += (Top.Z == HeightZ && Top.Height == HeightZ) ? 0 : 1;
				// The height's normal, whichever branch answers
				VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
				const FVoxelReliefTop HeightForm = Manager.GetGeneratedReliefTop(Base.X, Base.Y);
				Out.WorstNormal = FMath::Max(Out.WorstNormal, (HeightForm.Normal - Top.Normal).GetAbsMax());
			}
			else
			{
				++Out.Live;
			}
			// Control: the conditioning at the column alone
			const FVector P(Base.X, Base.Y, 0.0);
			const FVoxelConditioning Point = PointConditioning(Base.X, Base.Y);
			const FVoxelReliefTop PointTop = FVoxelSurfaceQuery::GetReliefTop(Mode, Base.X, Base.Y, V, Config.GetNoiseParams(),
				Point.IsEmpty() ? nullptr : &Point, Manager.GatherWaterLevelsForChunkReader(FBox(P, P)), Config.WorldOrigin.Z);
			Out.PointDiffers += PointTop.Z != Top.Z ? 1 : 0;
			Out.PointWorstFromTop = FMath::Max(Out.PointWorstFromTop, FMath::Abs(PointTop.Z - Top.Z));
			Out.PointWorstFromChunk = FMath::Max(Out.PointWorstFromChunk, FMath::Abs(PointTop.Z - ChunkTop));
			Out.PointWorstNormal = FMath::Max(Out.PointWorstNormal, (PointTop.Normal - Top.Normal).GetAbsMax());
		}
		return Out;
	}

	/** Reports and asserts one strip of TopAtZoneEdge */
	void CheckStrip(FAutomationTestBase& Test, const TCHAR* Case, const FEdgeCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: %d columns (%d at amplitude 0, %d over 0), no crossing %d; within one voxel %d; worst %.2f uu at %s; at amplitude 0 not the height %d, the normal's worst component between the switch at 0 and 1 %g"),
			Case, C.Columns, C.Zero, C.Live, C.NoCrossing, C.WithinOne, C.Worst, *C.WorstWhere, C.ZeroNotHeight, C.WorstNormal));
		Test.AddInfo(FString::Printf(TEXT("%s: control (the conditioning at the column alone): the top differs on %d columns, worst %g uu from the manager's top, %g uu from the chunk; normal worst component %g"),
			Case, C.PointDiffers, C.PointWorstFromTop, C.PointWorstFromChunk, C.PointWorstNormal));
		Test.TestTrue(FString::Printf(TEXT("%s: the chunks generate and the strip has columns (%d)"), Case, C.Columns), C.Columns >= 100);
		Test.TestEqual(FString::Printf(TEXT("%s: every column has a crossing in the chunks"), Case), C.NoCrossing, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: the manager's top is within one voxel of the chunks' topmost crossing on every column"), Case), C.WithinOne, C.Columns);
		Test.TestTrue(FString::Printf(TEXT("%s: columns at amplitude 0 (%d) and over 0 (%d)"), Case, C.Zero, C.Live), C.Zero > 0 && C.Live > 0);
		Test.TestEqual(FString::Printf(TEXT("%s: at amplitude 0 the top is the height point, bit for bit"), Case), C.ZeroNotHeight, 0);
		Test.TestTrue(FString::Printf(TEXT("%s: at amplitude 0 the normal is the height's with the switch at 0 and 1 (worst %g)"), Case, C.WorstNormal), C.WorstNormal <= 1e-4f);
		// The control: a gather at the column alone leaves out a source that shapes a neighbour column, and the normal shows it
		Test.TestTrue(FString::Printf(TEXT("%s: control: the conditioning at the column alone moves the normal (worst %g)"), Case, C.PointWorstNormal), C.PointWorstNormal > 1e-4f);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTopAtZoneEdgeTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TopAtZoneEdge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTopAtZoneEdgeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersZoneEdgeWorld"));
	ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr)
		|| !TestTrue(TEXT("the relief's slope weight is on"), Mode->GetRelief3D()->bSlopeWeight))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const FVector& Origin = W.Config->WorldOrigin;

	// A flatten zone at (800, 800): core 300, falloff 325 (outer edge 625, half a voxel off the grid, so a grid column
	// just outside the zone's bounds has a neighbour column inside its falloff), 120 over the height at its centre
	const FVector2D ZoneCentre(800.0, 800.0);
	const FVoxelConditioningZone Zone(ZoneCentre, 300.0f, 325.0f,
		static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(ZoneCentre.X, ZoneCentre.Y, 0.0)).Z) + 120.0f, 1.0f);
	// A straight line along Y at X -1500: half width 150, falloff 325 (outer edge 475 from its axis, off the grid as the
	// zone's), 100 over the height there
	const double LineX = -1500.0;
	FVoxelConditioningLineParams Params;
	Params.FalloffWidth = 325.0f;
	Params.Id = 41;
	const float LineTarget = static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(LineX, 0.0, 0.0)).Z) + 100.0f;
	for (int32 Index = -15; Index <= 15; ++Index)
	{
		Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(LineX, Index * 100.0, 0.0), LineTarget, 150.0f));
	}
	const FVoxelConditioningLineRef Line = FVoxelConditioningLine::Make(Params);
	Manager.AddConditioningZone(Zone);
	Manager.AddConditioningLine(Line);

	// The conditioning a gather at the column alone takes: each source whose bounds hold the column
	auto PointConditioning = [&Zone, &Line](double X, double Y)
	{
		FVoxelConditioning Out;
		const FBox2D Point(FVector2D(X, Y), FVector2D(X, Y));
		if (Zone.GetBounds2D().Intersect(Point))
		{
			Out.Zones.Add(Zone);
		}
		if (Line->GetBounds2D().Intersect(Point))
		{
			Out.Lines.Add(Line);
		}
		return Out;
	};

	// The zone's strip: from its centre out to 6 voxels past its outer edge along +X, over 9 rows 200 either side of it
	TArray<FIntPoint> ZoneStrip;
	for (int32 GY = FMath::RoundToInt32((ZoneCentre.Y - 200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((ZoneCentre.Y + 200.0 - Origin.Y) / V); ++GY)
	{
		for (int32 GX = FMath::RoundToInt32((ZoneCentre.X - Origin.X) / V); GX <= FMath::RoundToInt32((ZoneCentre.X + 625.0 + 6.0 * V - Origin.X) / V); ++GX)
		{
			ZoneStrip.Add(FIntPoint(GX, GY));
		}
	}
	// The line's strip: from its axis out to 6 voxels past its outer edge along +X, over 9 rows across Y 0
	TArray<FIntPoint> LineStrip;
	for (int32 GY = FMath::RoundToInt32((-200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((200.0 - Origin.Y) / V); ++GY)
	{
		for (int32 GX = FMath::RoundToInt32((LineX - Origin.X) / V); GX <= FMath::RoundToInt32((LineX + 475.0 + 6.0 * V - Origin.X) / V); ++GX)
		{
			LineStrip.Add(FIntPoint(GX, GY));
		}
	}

	CheckStrip(*this, TEXT("zone"), CompareStrip(Manager, ZoneStrip, PointConditioning));
	CheckStrip(*this, TEXT("line"), CompareStrip(Manager, LineStrip, PointConditioning));
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersDescentGroundTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.DescentGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersDescentGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// The descent prefetch's ground is the generated height plus the relief's reach above (D233, 1), the water over it
	// where that lies higher, on a relief world; on a world with no relief the old answer (the height, or the water).
	auto Expected = [](const UVoxelChunkManager& Manager, const FVector& Camera, double Raise)
	{
		double Ground = Manager.GetGeneratedHeightPoint(FVector(Camera.X, Camera.Y, 0.0)).Z + Raise;
		FVoxelWaterSample Water;
		if (Manager.SampleWater(Camera, Water))
		{
			Ground = FMath::Max(Ground, static_cast<double>(Water.SurfaceLevel));
		}
		return Ground;
	};

	// ---- The relief world: the height raised by the reach above, never under the relief's top
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersDescentRelief"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const IVoxelWorldMode* Mode = Manager.GetWorldMode();
		if (!TestNotNull(TEXT("the world mode has the relief"), Mode ? Mode->GetRelief3D() : nullptr))
		{
			return false;
		}
		float ReachBelow = 0.0f, ReachAbove = 0.0f;
		Mode->GetReliefReach(ReachBelow, ReachAbove);
		TestTrue(TEXT("the reach above is over 0"), ReachAbove > 0.0f);
		FRandomStream Rng(606);
		int32 NotHeightPlusReach = 0, UnderTop = 0, TopOverHeight = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			const double X = Rng.FRandRange(-4000.0f, 4000.0f);
			const double Y = Rng.FRandRange(-4000.0f, 4000.0f);
			const FVector Camera(X, Y, 5000.0);
			const double Ground = Manager.GetDescentPrefetchGround(FVector::UpVector, Camera);
			NotHeightPlusReach += Ground == Expected(Manager, Camera, ReachAbove) ? 0 : 1;
			UnderTop += Ground >= Manager.GetGeneratedReliefTop(X, Y).Z ? 0 : 1;
			TopOverHeight += Manager.GetGeneratedReliefTop(X, Y).Z > Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)).Z ? 1 : 0;
		}
		AddInfo(FString::Printf(TEXT("relief world, 500 columns: reach above %g; ground not the height plus the reach %d; ground under the relief's top %d; columns with the top over the height %d"),
			ReachAbove, NotHeightPlusReach, UnderTop, TopOverHeight));
		TestEqual(TEXT("the ground is the height plus the reach above"), NotHeightPlusReach, 0);
		TestEqual(TEXT("the ground is never under the relief's top"), UnderTop, 0);
		TestTrue(TEXT("some columns have the top over the height"), TopOverHeight > 0);
		W.Stop();
	}
	// ---- A world with no relief: the old value, the height
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersDescentPlain"));
		W.ConfigureSmallPlane();
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		FRandomStream Rng(707);
		int32 NotOld = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			const FVector Camera(Rng.FRandRange(-4000.0f, 4000.0f), Rng.FRandRange(-4000.0f, 4000.0f), 5000.0);
			NotOld += Manager.GetDescentPrefetchGround(FVector::UpVector, Camera) == Expected(Manager, Camera, 0.0) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("plain world, 500 columns: ground not the old value %d"), NotOld));
		TestEqual(TEXT("with no relief the ground is the height as before"), NotOld, 0);
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersLayerGeneratedTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.LayerGenerated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersLayerGeneratedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// Whether a Generated sample is the top's: its position's Z, its normal and its slope
	auto SampleIsTop = [](const FVoxelSurfaceSample& Sample, const FVoxelReliefTop& Top)
	{
		const float ExpectedSlope = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)));
		return Sample.Position.Z == static_cast<double>(Top.Z)
			&& (FVector3f(Sample.Normal) - Top.Normal).GetAbsMax() <= 1e-6f
			&& FMath::Abs(Sample.SlopeDegrees - ExpectedSlope) <= 0.01f;
	};

	// ---- The relief world with a lake: the Generated layer is the top, the Natural layer the height
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerWorld"));
		ConfigureReliefPlane(W);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
		{
			return false;
		}
		AddLake(Manager, ChunkBox(*W.Config, FIntVector(0, 0, 0)));
		FRandomStream Rng(808);
		int32 Columns = 0, NotTop = 0, NaturalNotHeight = 0, OffHeight = 0, HeightWhenSwitched = 0;
		for (int32 Index = 0; Index < 500; ++Index)
		{
			// Columns a float holds: SampleSurface takes its X and Y as floats, as every column of a chunk's grid is
			const double X = Rng.FRandRange(-2000.0f, 4000.0f);
			const double Y = Rng.FRandRange(-2000.0f, 4000.0f);
			const FVector At(static_cast<float>(X), static_cast<float>(Y), 123.0);
			FVoxelSurfaceSample Generated, Natural;
			TestTrue(TEXT("QuerySurfacePoint(Generated) answers"), Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Generated));
			TestTrue(TEXT("QuerySurfacePoint(Natural) answers"), Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Natural, Natural));
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(At.X, At.Y);
			++Columns;
			NotTop += SampleIsTop(Generated, Top) ? 0 : 1;
			NaturalNotHeight += FMath::Abs(Natural.Position.Z - Manager.GetGeneratedHeightPoint(At).Z) <= 0.01 ? 0 : 1;
			OffHeight += FMath::Abs(Generated.Position.Z - Natural.Position.Z) > 1.0 ? 1 : 0;
			{
				VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
				FVoxelSurfaceSample Switched;
				Manager.QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Switched);
				HeightWhenSwitched += FMath::Abs(Switched.Position.Z - Natural.Position.Z) <= 0.01 ? 0 : 1;
			}
		}
		AddInfo(FString::Printf(TEXT("relief world with a lake, %d columns: the Generated sample not the top %d; the Natural sample not the height %d; the Generated sample off the Natural one %d; with the switch at 1 not at the height %d"),
			Columns, NotTop, NaturalNotHeight, OffHeight, HeightWhenSwitched));
		TestEqual(TEXT("QuerySurfacePoint(Generated) is the relief's top"), NotTop, 0);
		TestEqual(TEXT("QuerySurfacePoint(Natural) is the height"), NaturalNotHeight, 0);
		TestTrue(FString::Printf(TEXT("the top lies off the height on some columns (%d)"), OffHeight), OffHeight >= 100);
		TestEqual(TEXT("with voxel.Relief.ReadersOnHeight at 1 QuerySurfacePoint(Generated) is at the height"), HeightWhenSwitched, 0);
		W.Stop();
	}

	// ---- The slope-weighted relief world with a flatten zone: the conditioning one voxel either way of the column
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerZoneWorld"));
		ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
		W.StartManager();
		UVoxelChunkManager& Manager = *W.Manager;
		const float V = W.Config->VoxelSize;
		const FVector& Origin = W.Config->WorldOrigin;
		// The zone of TopAtZoneEdge: core 300, falloff 325 (its outer edge half a voxel off the grid)
		const FVector2D ZoneCentre(800.0, 800.0);
		Manager.AddConditioningZone(FVoxelConditioningZone(ZoneCentre, 300.0f, 325.0f,
			static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(ZoneCentre.X, ZoneCentre.Y, 0.0)).Z) + 120.0f, 1.0f));
		int32 Columns = 0, NotTop = 0, Live = 0, Dead = 0;
		for (int32 GY = FMath::RoundToInt32((ZoneCentre.Y - 200.0 - Origin.Y) / V); GY <= FMath::RoundToInt32((ZoneCentre.Y + 200.0 - Origin.Y) / V); ++GY)
		{
			for (int32 GX = FMath::RoundToInt32((ZoneCentre.X - Origin.X) / V); GX <= FMath::RoundToInt32((ZoneCentre.X + 625.0 + 6.0 * V - Origin.X) / V); ++GX)
			{
				const double X = Origin.X + GX * V;
				const double Y = Origin.Y + GY * V;
				FVoxelSurfaceSample Generated;
				Manager.QuerySurfacePoint(FVector(X, Y, 0.0), EVoxelSurfaceLayer::Generated, Generated);
				const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
				++Columns;
				NotTop += SampleIsTop(Generated, Top) ? 0 : 1;
				Live += Top.Amplitude > 0.0f ? 1 : 0;
				Dead += Top.Amplitude <= 0.0f ? 1 : 0;
			}
		}
		AddInfo(FString::Printf(TEXT("zone strip, %d columns (%d with the relief, %d without): the Generated sample not the top %d"), Columns, Live, Dead, NotTop));
		TestTrue(TEXT("the strip has columns with and without the relief"), Live > 0 && Dead > 0);
		TestEqual(TEXT("QuerySurfacePoint(Generated) is the relief's top along the zone's edge"), NotTop, 0);
		W.Stop();
	}

	// ---- A world with no relief: the layers agree
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReadersLayerPlain"));
		W.ConfigureSmallPlane();
		W.StartManager();
		FRandomStream Rng(909);
		int32 Differs = 0;
		for (int32 Index = 0; Index < 200; ++Index)
		{
			const FVector At(Rng.FRandRange(-2000.0f, 4000.0f), Rng.FRandRange(-2000.0f, 4000.0f), 123.0);
			FVoxelSurfaceSample Generated, Natural;
			W.Manager->QuerySurfacePoint(At, EVoxelSurfaceLayer::Generated, Generated);
			W.Manager->QuerySurfacePoint(At, EVoxelSurfaceLayer::Natural, Natural);
			Differs += (Generated.Position == Natural.Position && Generated.Normal == Natural.Normal && Generated.MaterialID == Natural.MaterialID) ? 0 : 1;
		}
		TestEqual(TEXT("with no relief the Generated and Natural samples are the same"), Differs, 0);
		W.Stop();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersTreesAndReliefExclusiveTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.TreesAndReliefExclusive",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersTreesAndReliefExclusiveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	// The tree injector roots a voxel tree at the generated height (FVoxelTreeInjector::ComputeTreePositionsForChunk) and
	// the tree readers gather their water without the relief's margin (UVoxelChunkManager::GatherTreeWater). That is right
	// only while no world has both voxel trees and the 3D relief: trees are injected on block worlds alone and the relief
	// applies off them (D220). Every world mode and meshing mode, each with the relief's asset and voxel trees configured.
	VoxelTesting::FScopedCVar ReliefRead(ReadersOnHeightCVar, 0);
	const EWorldMode WorldModes[] = { EWorldMode::InfinitePlane, EWorldMode::IslandBowl, EWorldMode::SphericalPlanet };
	const EMeshingMode MeshingModes[] = { EMeshingMode::Cubic, EMeshingMode::MarchingCubes, EMeshingMode::DualContouring };
	int32 WithTrees = 0;
	int32 WithRelief = 0;
	int32 WithBoth = 0;
	for (const EWorldMode Mode : WorldModes)
	{
		for (const EMeshingMode Meshing : MeshingModes)
		{
			const FString Case = FString::Printf(TEXT("world mode %d, meshing mode %d"), static_cast<int32>(Mode), static_cast<int32>(Meshing));
			VoxelTesting::FTestChunkWorld W;
			W.Create(*FString::Printf(TEXT("VoxelReliefTreesExclusive_%d_%d"), static_cast<int32>(Mode), static_cast<int32>(Meshing)));
			if (Mode == EWorldMode::SphericalPlanet)
			{
				W.ConfigureSmallPlanet();
			}
			else
			{
				W.ConfigureSmallPlane();
			}
			if (Mode == EWorldMode::IslandBowl)
			{
				W.Config->WorldMode = EWorldMode::IslandBowl;
				W.Config->IslandRadius = 20000.0f;
				W.Config->IslandFalloffWidth = 5000.0f;
				W.Config->IslandEdgeHeight = -1200.0f;
				W.Config->IslandSeabedDepth = 1500.0f;
				W.Config->IslandSeabedSlopeWidth = 4000.0f;
				W.Config->IslandFarOceanDistance = 200000.0f;
			}
			W.Config->MeshingMode = Meshing;
			W.Config->TerrainShapeConfiguration = MakeReliefAsset(*W.Config);
			FVoxelTreeTemplate Oak;
			Oak.TemplateID = 0;
			Oak.TrunkHeight = 5;
			Oak.CanopyRadius = 2;
			W.Config->TreeTemplates = { Oak };
			W.Config->TreeDensity = 1.5f;
			W.Config->TreeMode = EVoxelTreeMode::VoxelData;
			W.StartManager();

			const bool bTrees = W.Manager->HasVoxelTrees();
			const bool bRelief = W.Manager->HasGeneratedRelief();
			AddInfo(FString::Printf(TEXT("%s: voxel trees %d, the relief %d"), *Case, bTrees ? 1 : 0, bRelief ? 1 : 0));
			WithTrees += bTrees ? 1 : 0;
			WithRelief += bRelief ? 1 : 0;
			if (bTrees && bRelief)
			{
				++WithBoth;
				AddError(FString::Printf(TEXT("%s has both voxel trees and the 3D relief. The tree injector roots trees at the generated height ")
					TEXT("(FVoxelTreeInjector::ComputeTreePositionsForChunk): a world with both must root them at FVoxelSurfaceQuery::GetReliefTop ")
					TEXT("(its slope from the top's normal, the same root from every caller: the injector and FVoxelTreeQuery) and grow ")
					TEXT("UVoxelChunkManager::GatherTreeWater by the relief's water margin (FVoxelRelief3D::GrowWaterGatherBox)"), *Case));
			}
			W.Stop();
		}
	}
	TestEqual(TEXT("no world has both voxel trees and the 3D relief"), WithBoth, 0);
	// Not vacuous: the fixtures do turn each feature on somewhere
	TestTrue(TEXT("at least one combination has voxel trees"), WithTrees > 0);
	TestTrue(TEXT("at least one combination reads the 3D relief"), WithRelief > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersSurfaceOrSeaTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.SurfaceOrSea",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersSurfaceOrSeaTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	constexpr double Reach = 4000.0;
	constexpr double Step = 50.0;
	const int32 Count = FMath::RoundToInt32(2.0 * Reach / Step) + 1;

	// A probe world on the fixture's far sea gives the heights; the test world's sea sits at their median, where the relief
	// (amplitude 300, no suppression under the sea) both carves land under the level and raises sea floor over it.
	float Level = 0.0f;
	{
		VoxelTesting::FTestChunkWorld Probe;
		Probe.Create(TEXT("VoxelReliefReadersSeaProbe"));
		ConfigureReliefPlane(Probe);
		Probe.StartManager();
		TArray<float> Heights;
		for (int32 J = 0; J < Count; ++J)
		{
			for (int32 I = 0; I < Count; ++I)
			{
				Heights.Add(static_cast<float>(Probe.Manager->GetGeneratedHeightPoint(FVector(-Reach + I * Step, -Reach + J * Step, 0.0)).Z));
			}
		}
		Heights.Sort();
		Level = Heights[Heights.Num() / 2];
		Probe.Stop();
	}

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersSeaWorld"));
	ConfigureReliefPlane(W);
	W.Config->WaterLevel = Level;
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
	{
		return false;
	}
	const double SeaLevel = Manager.GetWaterLevels().GetSea().PlaneZ;

	int32 Carved = 0, CarvedWrong = 0, Raised = 0, RaisedWrong = 0, CarvedHeightRung = 0;
	FString FirstCarved, FirstRaised, FirstWrong;
	for (int32 J = 0; J < Count; ++J)
	{
		for (int32 I = 0; I < Count; ++I)
		{
			const double X = -Reach + I * Step;
			const double Y = -Reach + J * Step;
			const FVoxelReliefTop Top = Manager.GetGeneratedReliefTop(X, Y);
			const bool bCarved = static_cast<double>(Top.Height) > SeaLevel && static_cast<double>(Top.Z) < SeaLevel;
			const bool bRaised = static_cast<double>(Top.Height) < SeaLevel && static_cast<double>(Top.Z) > SeaLevel;
			if (!bCarved && !bRaised)
			{
				continue;
			}
			bool bSea = false;
			const double Answer = Manager.GetSurfaceOrSeaLevel(FVector(X, Y, 777.0), bSea);
			if (bCarved)
			{
				++Carved;
				const bool bRight = bSea && Answer == SeaLevel;
				CarvedWrong += bRight ? 0 : 1;
				if (FirstCarved.IsEmpty())
				{
					FirstCarved = FString::Printf(TEXT("(%.0f, %.0f): height %.1f over the level, top %.1f under it"), X, Y, Top.Height, Top.Z);
				}
				if (!bRight && FirstWrong.IsEmpty())
				{
					FirstWrong = FString::Printf(TEXT("carved (%.0f, %.0f): sea %d, level %.2f (the sea's %.2f)"), X, Y, bSea ? 1 : 0, Answer, SeaLevel);
				}
				// The control: the readers on the height see land over the level there
				VoxelTesting::FScopedCVar OnHeight(ReadersOnHeightCVar, 1);
				bool bHeightSea = true;
				const double HeightAnswer = Manager.GetSurfaceOrSeaLevel(FVector(X, Y, 777.0), bHeightSea);
				CarvedHeightRung += (!bHeightSea && HeightAnswer == static_cast<double>(Top.Height)) ? 1 : 0;
			}
			else
			{
				++Raised;
				const bool bRight = !bSea && Answer == static_cast<double>(Top.Z);
				RaisedWrong += bRight ? 0 : 1;
				if (FirstRaised.IsEmpty())
				{
					FirstRaised = FString::Printf(TEXT("(%.0f, %.0f): height %.1f under the level, top %.1f over it"), X, Y, Top.Height, Top.Z);
				}
				if (!bRight && FirstWrong.IsEmpty())
				{
					FirstWrong = FString::Printf(TEXT("raised (%.0f, %.0f): sea %d, level %.2f (the top %.2f)"), X, Y, bSea ? 1 : 0, Answer, static_cast<double>(Top.Z));
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("the sea at %.2f; relief amplitude 300, wavelength 1000, 2 octaves, no suppression under the sea; %d x %d columns of %.0f uu from %.0f: %d carved under the level (first %s), %d raised over it (first %s); wrong %d and %d; at the height %d of %d carved"),
		SeaLevel, Count, Count, Step, -Reach, Carved, *FirstCarved, Raised, *FirstRaised, CarvedWrong, RaisedWrong, CarvedHeightRung, Carved));
	if (!FirstWrong.IsEmpty())
	{
		AddError(FString::Printf(TEXT("first wrong answer: %s"), *FirstWrong));
	}
	if (!TestTrue(TEXT("found columns the relief carved under the sea's level"), Carved > 0)
		| !TestTrue(TEXT("found columns the relief raised over the sea's level"), Raised > 0))
	{
		return false;
	}
	TestEqual(TEXT("a carved column answers with the sea's level and bOutSea"), CarvedWrong, 0);
	TestEqual(TEXT("a raised column answers with the top and no sea"), RaisedWrong, 0);
	TestEqual(TEXT("control: at the height rung a carved column answers with the height and no sea"), CarvedHeightRung, Carved);
	W.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReadersPadIsHeightTest,
	"VoxelWorlds.Streaming.Relief3D.Readers.PadIsHeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReadersPadIsHeightTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReadersTest;

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReadersPadWorld"));
	ConfigureReliefPlane(W, /*bSlopeWeight=*/true);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	if (!TestTrue(TEXT("the generated rung reads the relief"), Manager.HasGeneratedRelief()))
	{
		return false;
	}
	const float V = W.Config->VoxelSize;
	const FVector& Origin = W.Config->WorldOrigin;

	// A pad's zone: core 500, falloff 325, 120 over the height at its centre
	const FVector2D Centre(800.0, 800.0);
	constexpr float Core = 500.0f;
	Manager.AddConditioningZone(FVoxelConditioningZone(Centre, Core, 325.0f,
		static_cast<float>(Manager.GetGeneratedHeightPoint(FVector(Centre.X, Centre.Y, 0.0)).Z) + 120.0f, 1.0f));

	int32 Inside = 0, NotHeight = 0, AmplitudeOverZero = 0;
	FString First;
	const int32 Span = FMath::CeilToInt32(Core / V);
	for (int32 DY = -Span; DY <= Span; ++DY)
	{
		for (int32 DX = -Span; DX <= Span; ++DX)
		{
			const double X = Origin.X + FMath::RoundToInt32((Centre.X - Origin.X) / V) * V + DX * V;
			const double Y = Origin.Y + FMath::RoundToInt32((Centre.Y - Origin.Y) / V) * V + DY * V;
			if (FVector2D::Distance(FVector2D(X, Y), Centre) > Core - V)
			{
				continue;
			}
			const FVector P(X, Y, 321.0);
			const FVector Surface = Manager.GetGeneratedSurfacePoint(P);
			const FVector Height = Manager.GetGeneratedHeightPoint(P);
			++Inside;
			AmplitudeOverZero += Manager.GetGeneratedReliefTop(X, Y).Amplitude > 0.0f ? 1 : 0;
			if (Surface != Height)
			{
				++NotHeight;
				if (First.IsEmpty())
				{
					First = FString::Printf(TEXT("(%.0f, %.0f): surface Z %.17g, height Z %.17g"), X, Y, Surface.Z, Height.Z);
				}
			}
		}
	}

	// The relief is live past the pad: columns 1,500 uu out (past the falloff) with the top off the height
	int32 Outside = 0, OutsideOffHeight = 0;
	for (int32 Index = 0; Index < 400; ++Index)
	{
		const double Angle = Index * 0.7;
		const double X = Centre.X + 1500.0 * FMath::Cos(Angle) + (Index % 7) * V;
		const double Y = Centre.Y + 1500.0 * FMath::Sin(Angle) + (Index % 5) * V;
		++Outside;
		OutsideOffHeight += Manager.GetGeneratedSurfacePoint(FVector(X, Y, 0.0)) != Manager.GetGeneratedHeightPoint(FVector(X, Y, 0.0)) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("pad: flatten zone at (%.0f, %.0f), core %.0f, falloff 325; %d columns inside the core, surface not the height at %d, relief amplitude over 0 at %d; %d columns 1,500 uu out, %d of them off the height"),
		Centre.X, Centre.Y, Core, Inside, NotHeight, AmplitudeOverZero, Outside, OutsideOffHeight));
	TestTrue(FString::Printf(TEXT("at least 200 columns inside the pad's core (%d)"), Inside), Inside >= 200);
	TestEqual(TEXT("the relief's amplitude is 0 inside the pad's core"), AmplitudeOverZero, 0);
	TestEqual(FString::Printf(TEXT("GetGeneratedSurfacePoint is GetGeneratedHeightPoint bit for bit inside the pad (first: %s)"), *First), NotHeight, 0);
	TestTrue(FString::Printf(TEXT("control: the relief is live past the pad (%d columns off the height)"), OutsideOffHeight), OutsideOffHeight > 20);
	W.Stop();
	return true;
}


#endif // WITH_DEV_AUTOMATION_TESTS
