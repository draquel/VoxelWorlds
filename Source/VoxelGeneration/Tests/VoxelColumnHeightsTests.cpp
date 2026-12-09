// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelColumnHeights.h"
#include "VoxelNoiseTypes.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelSurfaceQuery.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A chunk's heights worked out once per column (FVoxelColumnHeights; the terrain variety plan, task 3).
//
// - Generation.ColumnHeights.Layout: one height and one continentalness a column, no slope divisor (task 5 fills them).
// - Generation.ColumnHeights.MatchesGeneratedSurface: every column's height is the generated surface the analytic query
//   gives at the column (FVoxelSurfaceQuery::GetGeneratedSurface), within 1 uu, on the steep plane, the island, the
//   valleys, the lines and the zones.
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

#endif // WITH_DEV_AUTOMATION_TESTS
