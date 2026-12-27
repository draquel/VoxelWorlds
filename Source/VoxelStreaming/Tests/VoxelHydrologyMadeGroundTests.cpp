// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Dom/JsonObject.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelChunkManager.h"
#include "VoxelHydrologyNetwork.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

// ---------------------------------------------------------------------------
// Streaming.Hydrology.MadeGround (D435): voxel.Water.Hydrology.Survey's count of the brooks' edge points against the
// made ground, run on the console over a block world of 50 uu voxels with generated brooks and the 3D relief
// (amplitude 300), counting points over 60 uu.
// - Over 600 m with the relief's water margin at 0 the relief lowers banks beside the water: more points stand over the
//   made ground (edges_over_made) than over the height (edge_over), and all of them are listed, over 20, with their places.
// - Over a 300 m window of it, more stand over the made ground than over the height at a margin of 0, and as many at the
//   settings' margin of 800, which holds the relief off the banks. The made ground has the brooks' beds in it, which the
//   height does not, so the two counts are equal only where no bed lowers the ground at an edge past the threshold, as in
//   this window.
// - On the same world with no relief, and with voxel.Relief.ReadersOnHeight at 1, the survey writes nothing about the
//   made ground.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyMadeGroundTest
{
	/** How far the surface must stand over the ground for a point to count: more than one block, so a block's rounding does not */
	constexpr double EdgeThreshold = 60.0;

	/** The survey's windows (its x, y and half): 600 m about the origin, and 300 m of it where no bed lowers an edge */
	const TCHAR* const WholeWindow = TEXT("0 0 30000");
	const TCHAR* const BankWindow = TEXT("-2000 20000 15000");

	/** What one run of the survey wrote */
	struct FSurvey
	{
		bool bRead = false;
		/** Whether the numbers hold anything about the made ground */
		bool bMade = false;
		int32 EdgePoints = 0;
		int32 EdgeOver = 0;
		int32 EdgesOverMade = 0;
		int32 MadeListed = 0;
		/** Whether every listed point has a place and stands over the made ground by more than the threshold */
		bool bListSound = true;
	};

	/**
	 * A block world with brooks, surveyed by the console command.
	 * @param Test The test (reports what fails)
	 * @param Tag The survey's tag, which names its files
	 * @param WaterMargin The relief's water margin; negative for a world with no relief
	 * @param Window The survey's window
	 * @return What the survey wrote
	 */
	FSurvey Run(FAutomationTestBase& Test, const TCHAR* Tag, float WaterMargin, const TCHAR* Window = WholeWindow)
	{
		FSurvey Out;
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelHydrologyMadeGround"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = EMeshingMode::Cubic;
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -300.0f;
		if (WaterMargin >= 0.0f)
		{
			UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>(W.Config);
			FVoxelRelief3DSettings& S = Shape->Settings.Relief3D;
			S.bEnabled = true;
			S.Amplitude = 300.0f;
			S.Wavelength = 1000.0f;
			S.Octaves = 2;
			S.Bias = 0.0f;
			S.bRegionMask = false;
			S.bSlopeWeight = false;
			S.bSuppressUnderSea = false;
			S.WaterMargin = WaterMargin;
			W.Config->TerrainShapeConfiguration = Shape;
		}
		// The brooks of Streaming.Hydrology.World: the test plane's hills are low, so springs close together and short rivers
		UVoxelHydrologyConfiguration* Hydrology = NewObject<UVoxelHydrologyConfiguration>(W.Config);
		Hydrology->Settings.SpringSpacingCells = 6;
		Hydrology->Settings.MinSpringHeight = 150.0f;
		Hydrology->Settings.MinRiverLength = 2500.0f;
		Hydrology->Settings.MaxRiverLength = 20000.0f;
		Hydrology->Settings.MaxMeanGrade = 0.6f;
		Hydrology->Settings.MinLakeDepthVoxels = 1.5f;
		Hydrology->Settings.MinLakeArea = 2.0e5f;
		Hydrology->Settings.HeadLength = 400.0f;
		W.Config->HydrologyConfiguration = Hydrology;
		W.StartManager();

		const FString Name = FString::Printf(TEXT("%s_%s_Standalone.json"), *W.Config->GetName(), Tag);
		const FString File = FPaths::ProjectSavedDir() / TEXT("Hydro") / Name;
		IFileManager::Get().Delete(*File);
		const FString Command = FString::Printf(TEXT("voxel.Water.Hydrology.Survey %s %s edge=%.0f"), Window, Tag, EdgeThreshold);
		IConsoleManager::Get().ProcessUserConsoleInput(*Command, *GLog, W.World);

		FString Text;
		TSharedPtr<FJsonObject> Json;
		if (FFileHelper::LoadFileToString(Text, *File))
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json);
		}
		if (Test.TestTrue(FString::Printf(TEXT("%s: the survey wrote its numbers"), Tag), Json.IsValid()))
		{
			Out.bRead = true;
			Out.EdgePoints = Json->GetIntegerField(TEXT("edge_points"));
			Out.EdgeOver = Json->GetIntegerField(TEXT("edge_over"));
			Out.bMade = Json->HasField(TEXT("edges_over_made")) || Json->HasField(TEXT("edge_made_list"));
			const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
			if (Json->TryGetNumberField(TEXT("edges_over_made"), Out.EdgesOverMade) && Json->TryGetArrayField(TEXT("edge_made_list"), List))
			{
				Out.MadeListed = List->Num();
				for (const TSharedPtr<FJsonValue>& Value : *List)
				{
					const TSharedPtr<FJsonObject> Point = Value->AsObject();
					Out.bListSound &= Point->HasField(TEXT("world")) && Point->HasField(TEXT("at")) && Point->GetNumberField(TEXT("made_excess")) > EdgeThreshold
						// each number is written to a tenth
						&& FMath::IsNearlyEqual(Point->GetNumberField(TEXT("made_excess")), Point->GetNumberField(TEXT("surface"))
							- FMath::Max(Point->GetNumberField(TEXT("made_ground")), Point->HasTypedField<EJson::Number>(TEXT("made_other")) ? Point->GetNumberField(TEXT("made_other")) : -1.0e30), 0.2);
				}
			}
			Test.AddInfo(FString::Printf(TEXT("%s: %d edge point(s), %d over the height, %d over the made ground (%d listed)"),
				Tag, Out.EdgePoints, Out.EdgeOver, Out.EdgesOverMade, Out.MadeListed));
		}
		W.Stop();
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyMadeGroundTest,
	"VoxelWorlds.Streaming.Hydrology.MadeGround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyMadeGroundTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyMadeGroundTest;

	const FSurvey AtWater = Run(*this, TEXT("made_margin0"), 0.0f);
	TestTrue(TEXT("margin 0: the brooks have edge points (non-vacuous)"), AtWater.EdgePoints > 0);
	TestTrue(TEXT("margin 0: the relief lowered a bank: more edge points stand over the made ground than over the height"), AtWater.EdgesOverMade > AtWater.EdgeOver);
	TestEqual(TEXT("margin 0: every point over the made ground is listed, not the worst 20"), AtWater.MadeListed, AtWater.EdgesOverMade);
	TestTrue(TEXT("margin 0: more than 20 are listed (non-vacuous)"), AtWater.MadeListed > 20);
	TestTrue(TEXT("margin 0: each listed point has its place and its water over the made ground"), AtWater.bListSound);

	const FSurvey Bank = Run(*this, TEXT("made_bank0"), 0.0f, BankWindow);
	TestTrue(TEXT("the window, margin 0: the relief lowered a bank there too"), Bank.EdgesOverMade > Bank.EdgeOver);
	const FSurvey Held = Run(*this, TEXT("made_bank800"), 800.0f, BankWindow);
	TestTrue(TEXT("the window, margin 800: the made ground is counted, and points stand over it (non-vacuous)"), Held.bMade && Held.EdgeOver > 0);
	TestEqual(TEXT("the window, margin 800: as many edge points stand over the made ground as over the height"), Held.EdgesOverMade, Held.EdgeOver);

	const FSurvey None = Run(*this, TEXT("made_norelief"), -1.0f);
	TestTrue(TEXT("no relief: nothing about the made ground"), None.bRead && !None.bMade);

	const VoxelTesting::FScopedCVar OnHeight(TEXT("voxel.Relief.ReadersOnHeight"), TEXT("1"));
	const FSurvey Switched = Run(*this, TEXT("made_onheight"), 0.0f);
	TestTrue(TEXT("readers on the height: nothing about the made ground"), Switched.bRead && !Switched.bMade);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
