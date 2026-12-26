// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelColumnHeights.h"
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelSurfaceQuery.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelTerrainShape.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelChunkLineSegments.h"
#include "VoxelChunkValleySegments.h"
#include "VoxelConditioningLine.h"
#include "VoxelRelief3D.h"
#include "VoxelValleyNetwork.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A chunk's heights worked out once per column (FVoxelColumnHeights; the terrain variety plan's T1).
//
// - Generation.ColumnHeights.Layout: one height and one continentalness a column, no slope divisor and no margin without the steep-face density's flag.
// - Generation.ColumnHeights.MatchesGeneratedSurface: every column's height is the generated surface the analytic query
//   gives at the column (FVoxelSurfaceQuery::GetGeneratedSurface), within 1 uu, on the steep plane, the island, the
//   valleys, the lines and the zones.
// - Generation.ColumnHeights.Divisors: with the steep-face density's flag, a slope divisor a column, each in [1, sqrt(65)],
//   every column's the divisor of its four neighbours' heights (Heights inside the chunk, MarginHeights at its border); on
//   the steep plane and the island.
// - Generation.ColumnHeights.MarginMatchesNeighbour: with the flag, the height a chunk works out for each column one
//   voxel outside it (the margin its border columns' divisors read) is, bit for bit, the height the neighbouring chunk's
//   Build stores for that column: on the steep plane at the origin, far from it (chunks in the hundreds), at a voxel size
//   whose multiples round in float, with a zone that reaches only the margin, and with the valleys; with a line (whose
//   segment list is in each chunk's own frame) within 0.001 uu. The zone, the line and the valleys each move some
//   margin column, so each case compares columns they reach.
// - Generation.Relief3D.BlockColumns: on the block relief plane (the 3D relief, no steep-face density) Build fills the
//   margin heights, the gradients and the amplitudes, the same as the smooth relief plane's, and no slope divisor; with
//   the relief off it fills none of them. A line and a valley that reach only the margin columns are in the chunk's
//   segment lists with the relief and not without.
// ---------------------------------------------------------------------------

namespace VoxelColumnHeightsTest
{
	using VoxelGenerationTestRequests::FHeldRequest;

	/**
	 * The world mode GenerateChunkCPU makes for a heightmap request, with the request's valley network and biomes on it
	 * (as the world's factory sets them), so its analytic surface is the one generation makes.
	 * @param Request The request (InfinitePlane or IslandBowl)
	 * @return The mode
	 */
	static TUniquePtr<IVoxelWorldMode> MakeMode(const FVoxelNoiseGenerationRequest& Request)
	{
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		TUniquePtr<IVoxelWorldMode> Mode;
		if (Request.WorldMode == EWorldMode::IslandBowl)
		{
			Mode = MakeUnique<FIslandBowlWorldMode>(TerrainParams, Request.IslandParams);
		}
		else
		{
			Mode = MakeUnique<FInfinitePlaneWorldMode>(TerrainParams);
		}
		Mode->SetBiomeContext(Request.BiomeConfiguration);
		Mode->SetValleyNetwork(Request.Valleys);
		return Mode;
	}

	/**
	 * Builds a request's column heights with the snapshot the generator takes.
	 * @param Request The request
	 * @param Out The heights
	 */
	static void BuildFor(const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const TUniquePtr<IVoxelWorldMode> Mode = MakeMode(Request);
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
		FVoxelColumnHeights::Build(Request, *Mode, Snapshot, Out);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelColumnHeightsLayoutTest, "VoxelWorlds.Generation.ColumnHeights.Layout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelColumnHeightsLayoutTest::RunTest(const FString& Parameters)
{
	using namespace VoxelColumnHeightsTest;
	namespace Requests = VoxelGenerationTestRequests;

	auto Check = [this](const TCHAR* Case, const FVoxelNoiseGenerationRequest& Request)
	{
		FVoxelColumnHeights Columns;
		BuildFor(Request, Columns);
		const int32 NumColumns = Request.ChunkSize * Request.ChunkSize;
		TestEqual(FString::Printf(TEXT("%s: the chunk size"), Case), Columns.ChunkSize, Request.ChunkSize);
		TestEqual(FString::Printf(TEXT("%s: a height a column"), Case), Columns.Heights.Num(), NumColumns);
		TestEqual(FString::Printf(TEXT("%s: a continentalness a column"), Case), Columns.Continentalness.Num(), NumColumns);
		TestEqual(FString::Printf(TEXT("%s: no slope divisor"), Case), Columns.SlopeDivisors.Num(), 0);
	};

	Check(TEXT("steep"), Requests::MakeSteepPlane());
	{
		const FHeldRequest Held = Requests::MakeIsland();
		Check(TEXT("island"), Held.Request);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelColumnHeightsSurfaceTest, "VoxelWorlds.Generation.ColumnHeights.MatchesGeneratedSurface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelColumnHeightsSurfaceTest::RunTest(const FString& Parameters)
{
	using namespace VoxelColumnHeightsTest;
	namespace Requests = VoxelGenerationTestRequests;
	constexpr double Tolerance = 1.0;

	auto Check = [this, Tolerance](const TCHAR* Case, const FVoxelNoiseGenerationRequest& Request)
	{
		const TUniquePtr<IVoxelWorldMode> Mode = MakeMode(Request);
		FVoxelColumnHeights Columns;
		FVoxelColumnHeights::Build(Request, *Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
		const int32 ChunkSize = Request.ChunkSize;
		if (!TestEqual(FString::Printf(TEXT("%s: a height a column"), Case), Columns.Heights.Num(), ChunkSize * ChunkSize))
		{
			return;
		}
		const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
		double Worst = 0.0;
		FIntPoint WorstColumn(0, 0);
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const FVector ColumnPosition = ChunkWorldPos + FVector(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f);
				const double Surface = FVoxelSurfaceQuery::GetGeneratedSurface(*Mode, ColumnPosition, Request.NoiseParams, &Request.Conditioning).Position.Z;
				const double Gap = FMath::Abs(static_cast<double>(Columns.Heights[X + Y * ChunkSize]) - Surface);
				if (Gap > Worst)
				{
					Worst = Gap;
					WorstColumn = FIntPoint(X, Y);
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: the worst column (%d, %d) is %.4f uu from the generated surface"), Case, WorstColumn.X, WorstColumn.Y, Worst));
		TestTrue(FString::Printf(TEXT("%s: every column within %.1f uu of the generated surface (worst %.4f at (%d, %d))"),
			Case, Tolerance, Worst, WorstColumn.X, WorstColumn.Y), Worst <= Tolerance);
	};

	Check(TEXT("steep"), Requests::MakeSteepPlane());
	{
		const FHeldRequest Held = Requests::MakeIsland();
		Check(TEXT("island"), Held.Request);
	}
	{
		bool bFound = false;
		const FHeldRequest Held = Requests::MakeValleys(bFound);
		TestTrue(TEXT("valleys: the parity test's first valley floor site is found"), bFound);
		if (bFound)
		{
			Check(TEXT("valleys"), Held.Request);
		}
	}
	{
		const FHeldRequest Held = Requests::MakeLines();
		Check(TEXT("lines"), Held.Request);
	}
	{
		const FHeldRequest Held = Requests::MakeZones();
		Check(TEXT("zones"), Held.Request);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelColumnHeightsDivisorsTest, "VoxelWorlds.Generation.ColumnHeights.Divisors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelColumnHeightsDivisorsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelColumnHeightsTest;
	namespace Requests = VoxelGenerationTestRequests;

	auto Check = [this](const TCHAR* Case, FVoxelNoiseGenerationRequest Request)
	{
		Request.bSlopeCorrectedDensity = true;
		FVoxelColumnHeights Columns;
		BuildFor(Request, Columns);
		const int32 ChunkSize = Request.ChunkSize;
		if (!TestEqual(FString::Printf(TEXT("%s: a divisor a column"), Case), Columns.SlopeDivisors.Num(), ChunkSize * ChunkSize))
		{
			return;
		}
		if (!TestEqual(FString::Printf(TEXT("%s: four sides of margin columns"), Case), Columns.MarginHeights.Num(), 4 * ChunkSize))
		{
			return;
		}
		using EMargin = FVoxelColumnHeights::EMargin;
		float Least = MAX_flt;
		float Most = -MAX_flt;
		int32 OutOfRange = 0;
		int32 Border = 0;
		int32 Mismatched = 0;
		for (int32 Y = 0; Y < ChunkSize; ++Y)
		{
			for (int32 X = 0; X < ChunkSize; ++X)
			{
				const int32 Column = X + Y * ChunkSize;
				const float Divisor = Columns.SlopeDivisors[Column];
				Least = FMath::Min(Least, Divisor);
				Most = FMath::Max(Most, Divisor);
				if (!(Divisor >= 1.0f && Divisor <= 8.0624f))
				{
					++OutOfRange;
				}
				// Each neighbour from Heights inside the chunk, from MarginHeights outside it
				const float XMinus = X > 0 ? Columns.Heights[Column - 1] : Columns.MarginHeights[Columns.MarginIndex(EMargin::XMinus, Y)];
				const float XPlus = X < ChunkSize - 1 ? Columns.Heights[Column + 1] : Columns.MarginHeights[Columns.MarginIndex(EMargin::XPlus, Y)];
				const float YMinus = Y > 0 ? Columns.Heights[Column - ChunkSize] : Columns.MarginHeights[Columns.MarginIndex(EMargin::YMinus, X)];
				const float YPlus = Y < ChunkSize - 1 ? Columns.Heights[Column + ChunkSize] : Columns.MarginHeights[Columns.MarginIndex(EMargin::YPlus, X)];
				Border += (X == 0 || Y == 0 || X == ChunkSize - 1 || Y == ChunkSize - 1) ? 1 : 0;
				if (Divisor != FVoxelTerrainShape::SlopeDivisor(XMinus, XPlus, YMinus, YPlus, Request.VoxelSize))
				{
					++Mismatched;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: divisors %.5f to %.5f"), Case, Least, Most));
		TestEqual(FString::Printf(TEXT("%s: every divisor in [1, 8.0624]"), Case), OutOfRange, 0);
		TestEqual(FString::Printf(TEXT("%s: the border columns checked"), Case), Border, 4 * ChunkSize - 4);
		TestEqual(FString::Printf(TEXT("%s: every column's divisor is its neighbours' heights' (the margin's at the border)"), Case), Mismatched, 0);
	};

	Check(TEXT("steep"), Requests::MakeSteepPlane());
	{
		const FHeldRequest Held = Requests::MakeIsland();
		Check(TEXT("island"), Held.Request);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelColumnHeightsBlockReliefTest, "VoxelWorlds.Generation.Relief3D.BlockColumns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelColumnHeightsBlockReliefTest::RunTest(const FString& Parameters)
{
	using namespace VoxelColumnHeightsTest;
	namespace Requests = VoxelGenerationTestRequests;

	const FVoxelNoiseGenerationRequest Block = Requests::MakeReliefBlockPlane();
	const int32 N = Block.ChunkSize;

	// With the relief: the margin, the gradients and the amplitudes, no slope divisor, and the smooth plane's own values
	FVoxelColumnHeights Columns, Smooth;
	BuildFor(Block, Columns);
	BuildFor(Requests::MakeReliefPlane(), Smooth);
	TestEqual(TEXT("relief: four sides of margin columns"), Columns.MarginHeights.Num(), 4 * N);
	TestEqual(TEXT("relief: a gradient a column"), Columns.HeightGradients.Num(), N * N);
	TestEqual(TEXT("relief: an amplitude a column"), Columns.ReliefAmplitudes.Num(), N * N);
	TestEqual(TEXT("relief: no slope divisor"), Columns.SlopeDivisors.Num(), 0);
	TestTrue(TEXT("relief: the margin's heights are the smooth relief plane's"), Columns.MarginHeights == Smooth.MarginHeights);
	TestTrue(TEXT("relief: the gradients are the smooth relief plane's"), Columns.HeightGradients == Smooth.HeightGradients);
	TestTrue(TEXT("relief: the amplitudes are the smooth relief plane's"), Columns.ReliefAmplitudes == Smooth.ReliefAmplitudes);

	// With the relief off: what a block world had
	FVoxelNoiseGenerationRequest Off = Block;
	Off.Relief3D = FVoxelRelief3DParams();
	FVoxelColumnHeights Plain;
	BuildFor(Off, Plain);
	TestEqual(TEXT("off: a height a column"), Plain.Heights.Num(), N * N);
	TestEqual(TEXT("off: no margin column"), Plain.MarginHeights.Num(), 0);
	TestEqual(TEXT("off: no gradient"), Plain.HeightGradients.Num(), 0);
	TestEqual(TEXT("off: no amplitude"), Plain.ReliefAmplitudes.Num(), 0);
	TestEqual(TEXT("off: no slope divisor"), Plain.SlopeDivisors.Num(), 0);

	// A line that reaches the margin column at X = -1 (x = -75) and no column of the chunk: from x = -230 to -30
	{
		FVoxelNoiseGenerationRequest Lined = Block;
		FVoxelConditioningLineParams Params;
		Params.FalloffWidth = 50.0f;
		Params.Blend = EVoxelConditioningLineBlend::Level;
		Params.Id = 1;
		for (int32 Step = -2; Step <= 14; ++Step)
		{
			Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(-130.0, Step * 200.0, 0.0), 900.0f, 50.0f));
		}
		Lined.Conditioning.Lines.Add(FVoxelConditioningLine::Make(Params));

		FVoxelChunkLineSegments With;
		FVoxelChunkLineSegments::Build(Lined, With);
		TestTrue(TEXT("line: the relief's list holds what reaches the margin"), With.Num() > 0);
		FVoxelNoiseGenerationRequest LinedOff = Lined;
		LinedOff.Relief3D = FVoxelRelief3DParams();
		FVoxelChunkLineSegments Without;
		FVoxelChunkLineSegments::Build(LinedOff, Without);
		TestEqual(TEXT("line: without the relief the list is the chunk's own"), Without.Num(), 0);

		FVoxelColumnHeights LinedColumns;
		BuildFor(Lined, LinedColumns);
		TestTrue(TEXT("line: it moves no column of the chunk"), LinedColumns.Heights == Columns.Heights);
		TestTrue(TEXT("line: it moves a margin column"), LinedColumns.MarginHeights != Columns.MarginHeights);
	}

	// A valley that reaches only past the chunk: the first chunk beside a valley floor whose list is longer with the
	// relief than without it
	{
		UVoxelBiomeConfiguration* Biomes = Requests::MakeDefaultParityBiomes();
		const Requests::FValleyParityWorld World(Biomes);
		FVoxelNoiseGenerationRequest Floor;
		const bool bFloor = Requests::MakeValleyParityFloorRequest(World, Floor);
		TestTrue(TEXT("valley: a floor was found"), bFloor);
		bool bWider = false;
		for (int32 DY = -40; DY <= 40 && bFloor && !bWider; ++DY)
		{
			for (int32 DX = -40; DX <= 40 && !bWider; ++DX)
			{
				FVoxelNoiseGenerationRequest Request = Floor;
				Request.ChunkCoord += FIntVector(DX, DY, 0);
				FVoxelChunkValleySegments Without, With;
				FVoxelChunkValleySegments::Build(Request, Without);
				Request.Relief3D = Block.Relief3D;
				FVoxelChunkValleySegments::Build(Request, With);
				bWider = With.Num() > Without.Num();
			}
		}
		TestTrue(TEXT("valley: the relief's list holds what reaches the margin"), bWider);
		Biomes->RemoveFromRoot();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelColumnHeightsMarginTest, "VoxelWorlds.Generation.ColumnHeights.MarginMatchesNeighbour",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelColumnHeightsMarginTest::RunTest(const FString& Parameters)
{
	using namespace VoxelColumnHeightsTest;
	namespace Requests = VoxelGenerationTestRequests;
	using EMargin = FVoxelColumnHeights::EMargin;

	// Each margin column against the neighbour's own column: the neighbour's request is the same request at the next
	// chunk, built from its own side.
	auto Compare = [this](const TCHAR* Case, FVoxelNoiseGenerationRequest Request, double Tolerance)
	{
		Request.bSlopeCorrectedDensity = true;
		const int32 ChunkSize = Request.ChunkSize;
		FVoxelColumnHeights Centre;
		BuildFor(Request, Centre);
		if (!TestEqual(FString::Printf(TEXT("%s: four sides of margin columns"), Case), Centre.MarginHeights.Num(), 4 * ChunkSize))
		{
			return;
		}
		struct FSide
		{
			EMargin Side;
			FIntVector Offset;
		};
		const FSide Sides[] = {
			{ EMargin::XMinus, FIntVector(-1, 0, 0) },
			{ EMargin::XPlus, FIntVector(1, 0, 0) },
			{ EMargin::YMinus, FIntVector(0, -1, 0) },
			{ EMargin::YPlus, FIntVector(0, 1, 0) },
		};
		int32 Compared = 0;
		int32 Differ = 0;
		double Worst = 0.0;
		for (const FSide& Side : Sides)
		{
			FVoxelNoiseGenerationRequest NeighbourRequest = Request;
			NeighbourRequest.ChunkCoord = Request.ChunkCoord + Side.Offset;
			FVoxelColumnHeights Neighbour;
			BuildFor(NeighbourRequest, Neighbour);
			for (int32 I = 0; I < ChunkSize; ++I)
			{
				// The neighbour's column that is this chunk's margin column I on the side
				const int32 NX = Side.Side == EMargin::XMinus ? ChunkSize - 1 : (Side.Side == EMargin::XPlus ? 0 : I);
				const int32 NY = Side.Side == EMargin::YMinus ? ChunkSize - 1 : (Side.Side == EMargin::YPlus ? 0 : I);
				const float Mine = Centre.MarginHeights[Centre.MarginIndex(Side.Side, I)];
				const float Theirs = Neighbour.Heights[NX + NY * ChunkSize];
				++Compared;
				if (Mine != Theirs)
				{
					++Differ;
					Worst = FMath::Max(Worst, FMath::Abs(static_cast<double>(Mine) - static_cast<double>(Theirs)));
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d margin columns, %d differ from the neighbour's, the largest by %.6f uu"), Case, Compared, Differ, Worst));
		if (Tolerance == 0.0)
		{
			TestEqual(FString::Printf(TEXT("%s: every margin column is the neighbour's height, bit for bit"), Case), Differ, 0);
		}
		else
		{
			TestTrue(FString::Printf(TEXT("%s: every margin column within %.2f uu of the neighbour's height (worst %.6f)"), Case, Tolerance, Worst),
				Worst <= Tolerance);
		}
	};

	// How many margin columns a feature moves: the request's margin against the same request without the feature
	auto CountReached = [](FVoxelNoiseGenerationRequest With, FVoxelNoiseGenerationRequest Without) -> int32
	{
		With.bSlopeCorrectedDensity = true;
		Without.bSlopeCorrectedDensity = true;
		FVoxelColumnHeights A;
		FVoxelColumnHeights B;
		BuildFor(With, A);
		BuildFor(Without, B);
		int32 Reached = 0;
		for (int32 Index = 0; Index < A.MarginHeights.Num() && Index < B.MarginHeights.Num(); ++Index)
		{
			Reached += A.MarginHeights[Index] != B.MarginHeights[Index] ? 1 : 0;
		}
		return Reached;
	};

	Compare(TEXT("steep"), Requests::MakeSteepPlane(), 0.0);
	{
		// Far from the origin: the parity cases' grid origin and chunks in the hundreds
		FVoxelNoiseGenerationRequest Request = Requests::MakeSteepPlane();
		Request.WorldOrigin = FVector(1000037.5, -1999887.5, 0.0);
		Request.ChunkCoord = FIntVector(300, -200, 0);
		Compare(TEXT("far"), Request, 0.0);
	}
	{
		// A voxel size whose multiples round in float (31 x 37.7 is not a float), far from the origin
		FVoxelNoiseGenerationRequest Request = Requests::MakeSteepPlane();
		Request.WorldOrigin = FVector(1000037.5, -1999887.5, 0.0);
		Request.VoxelSize = 37.7f;
		Request.ChunkCoord = FIntVector(-123, 457, 0);
		Compare(TEXT("voxel size 37.7"), Request, 0.0);
	}
	{
		// A zone that reaches column X = -1 of chunk (0, 0, 0) and no column of the chunk: centred 1,050 uu off the -X
		// face, 975 uu from X = -75 (inside its falloff, 900 to 1,000) and 1,050 from X = 0.
		FVoxelNoiseGenerationRequest Request = Requests::MakeSteepPlane();
		Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(-1050.0, 1200.0), 900.0f, 100.0f, 2500.0f, 1.0f));
		Compare(TEXT("zone at the margin"), Request, 0.0);

		FVoxelNoiseGenerationRequest Plain = Requests::MakeSteepPlane();
		Plain.bSlopeCorrectedDensity = true;
		Request.bSlopeCorrectedDensity = true;
		FVoxelColumnHeights PlainColumns;
		FVoxelColumnHeights ZonedColumns;
		BuildFor(Plain, PlainColumns);
		BuildFor(Request, ZonedColumns);
		int32 Moved = 0;
		for (int32 I = 0; I < Request.ChunkSize; ++I)
		{
			const int32 Index = ZonedColumns.MarginIndex(EMargin::XMinus, I);
			Moved += (ZonedColumns.MarginHeights.IsValidIndex(Index) && PlainColumns.MarginHeights.IsValidIndex(Index)
				&& ZonedColumns.MarginHeights[Index] != PlainColumns.MarginHeights[Index]) ? 1 : 0;
		}
		TestTrue(TEXT("zone at the margin: the zone moves some margin columns"), Moved > 0);
		TestTrue(TEXT("zone at the margin: the zone moves no column of the chunk"), ZonedColumns.Heights == PlainColumns.Heights);
	}
	{
		const FHeldRequest Held = Requests::MakeLines();
		FVoxelNoiseGenerationRequest NoLines = Held.Request;
		NoLines.Conditioning.Lines.Reset();
		const int32 Reached = CountReached(Held.Request, NoLines);
		AddInfo(FString::Printf(TEXT("lines: the line moves %d of %d margin columns"), Reached, 4 * Held.Request.ChunkSize));
		TestTrue(TEXT("lines: the line reaches some margin column"), Reached > 0);
		Compare(TEXT("lines"), Held.Request, 0.001);
	}
	{
		bool bFound = false;
		const FHeldRequest Held = Requests::MakeValleys(bFound);
		TestTrue(TEXT("valleys: the parity test's first valley floor site is found"), bFound);
		if (bFound)
		{
			FVoxelNoiseGenerationRequest NoValleys = Held.Request;
			NoValleys.Valleys.Reset();
			const int32 Reached = CountReached(Held.Request, NoValleys);
			AddInfo(FString::Printf(TEXT("valleys: the valleys move %d of %d margin columns"), Reached, 4 * Held.Request.ChunkSize));
			TestTrue(TEXT("valleys: a valley reaches some margin column"), Reached > 0);
			Compare(TEXT("valleys"), Held.Request, 0.0);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
