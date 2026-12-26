// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveEntrances.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include "Misc/ScopeExit.h"
#include <cmath>
#include "IVoxelWorldMode.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelConditioningLine.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"

// ---------------------------------------------------------------------------
// Cave entrances (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6; D227, D241).
// - Generation.CaveEntrances.Settings: the defaults, Sanitized holding each value in its range, Describe empty when off
//   and the same for two settings that sanitise alike.
// - Generation.CaveEntrances.Fingerprint: the save fingerprint's term and the settings warnings.
// - Generation.CaveEntrances.Carve: with the store on the request the CPU generator's chunks along 20 tunnels are air
//   well inside the tube, the chunk without the store in all four bytes well outside it, and open at the mouth.
// - Generation.CaveEntrances.Dry: under a sea level the test chooses (the most tunnels partly under it) the tube's voxels
//   carry no water after the fill, and the chunks without the store hold the water they held; on the smooth world and on
//   its block world twin, where the tube is the one the headroom raises (D435).
// - Generation.CaveEntrances.WallMaterial: with the cave wall override every solid voxel within 1.5 voxels of the tube
//   takes the wall material, at the mouth too, except an ore voxel, which keeps its ore; a solid voxel past the band keeps
//   its own; without it no material moves.
// - Generation.CaveEntrances.WallOres: an ore is never replaced by the wall material: with an ore configured, a voxel of the
//   tube's wall band that is the ore with the override off keeps the ore with it on, every other solid one takes the wall.
// - Generation.Caves.WallOres: the noise caves' twin, a pin of the order (the ores run after the caves' wall override).
// - Generation.CaveEntrances.Border: at 10 segments crossing a chunk's face each chunk's facing layer is carved by the
//   tube's formula, and voxels well inside the tube are air on both sides.
// - Generation.CaveEntrances.Reader: the single-voxel reader with the store is solid where the chunk is, near 10 tunnels,
//   on the smooth world and on its block world twin, at voxels only the headroom opens too (D435).
// - Generation.CaveEntrances.HeadroomRows: a smooth world's store has no headroom and its rows are the segments' own, bit
//   for bit; a block world's (D435) are each segment's and its copies raised a voxel at a time, over chunks the tunnels
//   cross and over a box above a tube's reach; the raise in voxels at voxel sizes of 50 to 1000 stays under ShallowCover.
// - Generation.CaveEntrances.Off: a store whose cells in reach hold no site changes no byte of a chunk.
// - Generation.CaveEntrances.Timing: a measure, no time asserted. "[EntranceTiming] <case> ..." lines: the CPU generator's
//   milliseconds a chunk without and with the store on 64 chunks tunnels cross and on 64 surface chunks no tunnel reaches
//   (five passes, the median pass), ComputeCell's milliseconds over 100 cells (and over the same cells without the pocket
//   refusal and with it, alternated in pairs, the first discarded and eight kept: pockets=0|1, D247), and the single-voxel reader's
//   microseconds a call without and with the store near tunnels and far from them, and on the block world twin the crossed
//   chunks without a store, with the tubes alone and with the headroom (crossed_blocks, D435). It asserts that the crossed chunks
//   generated with the store differ from those without (the measure is not of a store that carves nothing).
// - Generation.CaveEntrances.ChunkHash: on the timing fixture's 64 crossed chunks and 8 chunks no tunnel reaches, one
//   "[EntranceHash] ..." line with the CRC32 over every chunk's voxel bytes generated with the store (a change to the
//   carve's code that changes no voxel leaves it as it was); every crossed chunk has rows and generates the same bytes twice.
// - Generation.CaveEntrances.RowBoxes: DistanceAt with its per-segment boxes gives the carve's values (the distance under
//   two voxels) of every row's distance, exactly: over 200000 seeded points about the fixture's chunks, at every box's
//   faces and corners, at a segment of zero length and at two segments whose radii differ; rows without boxes give
//   every row's distance unclamped. "[EntranceRowBoxes] ..." logs the share of (point, segment) pairs the boxes skip.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceSettingsTest,
	"VoxelWorlds.Generation.CaveEntrances.Settings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceSettingsTest::RunTest(const FString& Parameters)
{
	const FVoxelCaveEntranceSettings Defaults;
	TestFalse(TEXT("entrances are off by default"), Defaults.bEnableEntrances);
	TestEqual(TEXT("CellSize"), Defaults.CellSize, 30000.0f);
	TestEqual(TEXT("Candidates"), Defaults.Candidates, 32);
	TestEqual(TEXT("Probability"), Defaults.Probability, 1.0f);
	TestEqual(TEXT("DescentAngle"), Defaults.DescentAngle, 30.0f);
	TestEqual(TEXT("MaxLength"), Defaults.MaxLength, 20000.0f);
	TestEqual(TEXT("Width"), Defaults.Width, 350.0f);
	TestEqual(TEXT("SlopeMin"), Defaults.SlopeMin, 0.0f);
	TestEqual(TEXT("SlopeMax"), Defaults.SlopeMax, 90.0f);
	TestEqual(TEXT("IntoSlopeMinAngle"), Defaults.IntoSlopeMinAngle, 10.0f);
	TestEqual(TEXT("ArrivalDrop"), Defaults.ArrivalDrop, 100.0f);
	TestEqual(TEXT("Headings"), Defaults.Headings, 8);
	TestEqual(TEXT("the defaults' ArrivalDrop is inside its range"), Defaults.Sanitized(75.0f).ArrivalDrop, 100.0f);
	TestEqual(TEXT("the defaults' Headings is inside its range"), Defaults.Sanitized(75.0f).Headings, 8);
	TestTrue(TEXT("a default struct is already inside its ranges"), Defaults.Sanitized(75.0f).Describe().IsEmpty());
	{
		// The decided defaults (D246): a 3.5 m tube walked on 8 headings from 32 candidates, the bound and the ring as they
		// were, each held by Sanitized as it is
		const FVoxelCaveEntranceSettings Held = Defaults.Sanitized(75.0f);
		TestEqual(TEXT("the decided default Width"), Defaults.Width, 350.0f);
		TestEqual(TEXT("the decided default Headings"), Defaults.Headings, 8);
		TestEqual(TEXT("the decided default Candidates"), Defaults.Candidates, 32);
		TestEqual(TEXT("the default ArrivalDrop"), Defaults.ArrivalDrop, 100.0f);
		TestEqual(TEXT("the default ClearRadius"), Defaults.ClearRadius, 600.0f);
		TestTrue(TEXT("Sanitized keeps the five defaults (Width, Headings, Candidates, ArrivalDrop, ClearRadius)"),
			Held.Width == Defaults.Width && Held.Headings == Defaults.Headings && Held.Candidates == Defaults.Candidates
			&& Held.ArrivalDrop == Defaults.ArrivalDrop && Held.ClearRadius == Defaults.ClearRadius);
	}

	// Each setting at its edges, with a voxel of 75
	FVoxelCaveEntranceSettings Low;
	Low.Candidates = 0;
	Low.Probability = 2.0f;
	Low.CellSize = 10.0f;
	Low.Width = 10.0f;
	Low.DescentAngle = 0.0f;
	Low.MaxLength = 0.0f;
	Low.SlopeMin = 60.0f;
	Low.SlopeMax = 20.0f;
	Low.IntoSlopeMinAngle = -5.0f;
	Low.ArrivalDrop = 0.0f;
	Low.Headings = 0;
	const FVoxelCaveEntranceSettings HeldLow = Low.Sanitized(75.0f);
	TestEqual(TEXT("ArrivalDrop 0 is held to half a voxel"), HeldLow.ArrivalDrop, 37.5f);
	TestEqual(TEXT("Headings 0 is held to 1"), HeldLow.Headings, 1);
	TestEqual(TEXT("Candidates 0 is held to 1"), HeldLow.Candidates, 1);
	TestEqual(TEXT("Probability 2 is held to 1"), HeldLow.Probability, 1.0f);
	TestEqual(TEXT("CellSize 10 is held to 5000"), HeldLow.CellSize, 5000.0f);
	TestEqual(TEXT("Width 10 is held to two voxels"), HeldLow.Width, 150.0f);
	TestEqual(TEXT("DescentAngle 0 is held to 10"), HeldLow.DescentAngle, 10.0f);
	TestEqual(TEXT("MaxLength 0 is held to 600"), HeldLow.MaxLength, 600.0f);
	TestEqual(TEXT("the slope range given upside down is swapped (min)"), HeldLow.SlopeMin, 20.0f);
	TestEqual(TEXT("... (max)"), HeldLow.SlopeMax, 60.0f);
	TestEqual(TEXT("IntoSlopeMinAngle -5 is held to 0"), HeldLow.IntoSlopeMinAngle, 0.0f);

	FVoxelCaveEntranceSettings High;
	High.Candidates = 64;
	High.Probability = -1.0f;
	High.CellSize = 1.0e7f;
	High.Width = 100000.0f;
	High.DescentAngle = 90.0f;
	High.MaxLength = 1.0e7f;
	High.SlopeMin = -10.0f;
	High.SlopeMax = 200.0f;
	High.IntoSlopeMinAngle = 400.0f;
	High.ArrivalDrop = 1000.0f;
	High.Headings = 20;
	const FVoxelCaveEntranceSettings HeldHigh = High.Sanitized(75.0f);
	TestEqual(TEXT("ArrivalDrop 1000 is held to 400"), HeldHigh.ArrivalDrop, 400.0f);
	TestEqual(TEXT("Headings 20 is held to 8"), HeldHigh.Headings, 8);
	TestEqual(TEXT("Candidates 64 is held to 32"), HeldHigh.Candidates, 32);
	TestEqual(TEXT("Probability -1 is held to 0"), HeldHigh.Probability, 0.0f);
	TestEqual(TEXT("CellSize is held to 400000"), HeldHigh.CellSize, 400000.0f);
	TestEqual(TEXT("Width 100000 is held to 1600"), HeldHigh.Width, 1600.0f);
	TestEqual(TEXT("DescentAngle 90 is held to 60"), HeldHigh.DescentAngle, 60.0f);
	TestEqual(TEXT("MaxLength is held to 60000"), HeldHigh.MaxLength, 60000.0f);
	TestEqual(TEXT("SlopeMin -10 is held to 0"), HeldHigh.SlopeMin, 0.0f);
	TestEqual(TEXT("SlopeMax 200 is held to 90"), HeldHigh.SlopeMax, 90.0f);
	TestEqual(TEXT("IntoSlopeMinAngle is held to 90"), HeldHigh.IntoSlopeMinAngle, 90.0f);

	// A coarse voxel raises the least width, and the range stays whole
	FVoxelCaveEntranceSettings Narrow;
	Narrow.Width = 100.0f;
	TestEqual(TEXT("a voxel of 400 holds the width to 800"), Narrow.Sanitized(400.0f).Width, 800.0f);

	// The description: empty when off, and one text for settings that sanitise alike
	FVoxelCaveEntranceSettings A;
	TestTrue(TEXT("Describe is empty when entrances are off"), A.Describe().IsEmpty());
	A.bEnableEntrances = true;
	TestEqual(TEXT("the format with the defaults on"), A.Describe(),
		FString(TEXT("Cell=30000.0;Candidates=32;Probability=1.0000;Angle=30.00;Length=20000.0;Width=350.0;Slope=0.00-90.00;Into=10.00;Drop=100.0;Headings=8")));
	{
		// The drop and the headings each move the description
		FVoxelCaveEntranceSettings Deeper = A;
		Deeper.ArrivalDrop = 150.0f;
		TestNotEqual(TEXT("a different ArrivalDrop describes differently"), Deeper.Sanitized(75.0f).Describe(), A.Sanitized(75.0f).Describe());
		FVoxelCaveEntranceSettings Fewer = A;
		Fewer.Headings = 3;
		TestNotEqual(TEXT("a different Headings describes differently"), Fewer.Sanitized(75.0f).Describe(), A.Sanitized(75.0f).Describe());
		FVoxelCaveEntranceSettings Many = A;
		Many.Headings = 9;
		FVoxelCaveEntranceSettings Eight = A;
		Eight.Headings = 8;
		TestEqual(TEXT("two Headings held alike describe alike"), Many.Sanitized(75.0f).Describe(), Eight.Sanitized(75.0f).Describe());
	}
	FVoxelCaveEntranceSettings B;
	B.bEnableEntrances = true;
	B.Candidates = 100;
	B.Probability = 5.0f;
	FVoxelCaveEntranceSettings C;
	C.bEnableEntrances = true;
	C.Candidates = 32;
	TestEqual(TEXT("two settings that sanitise alike describe alike"), B.Sanitized(75.0f).Describe(), C.Sanitized(75.0f).Describe());
	C.Candidates = 31;
	TestNotEqual(TEXT("... and a setting that sanitises differently does not"), B.Sanitized(75.0f).Describe(), C.Sanitized(75.0f).Describe());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceFingerprintTest,
	"VoxelWorlds.Generation.CaveEntrances.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceFingerprintTest::RunTest(const FString& Parameters)
{
	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::DualContouring;
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Config->CaveConfiguration = Caves;
	Config->bEnableCaves = true;

	auto CountWarnings = [Config](const TCHAR* Text)
	{
		int32 Count = 0;
		for (const FString& Warning : Config->GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("cave entrances")) && Warning.Contains(Text) ? 1 : 0;
		}
		return Count;
	};

	// Off (the default): no term, no warning, and the string is the one a world with no cave configuration has
	const FString Bare = [Config]()
	{
		UVoxelCaveConfiguration* Saved = Config->CaveConfiguration;
		const bool bSavedCaves = Config->bEnableCaves;
		Config->CaveConfiguration = nullptr;
		Config->bEnableCaves = false;
		const FString Shape = FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape;
		Config->CaveConfiguration = Saved;
		Config->bEnableCaves = bSavedCaves;
		return Shape;
	}();
	const FVoxelWorldFingerprint Off = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("a world that never touched Entrances has no entrance term"), !Off.Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("... and the string a world without caves has"), Off.Shape, Bare);
	TestTrue(TEXT("... and the term is empty"), FVoxelCaveEntrances::GetFingerprintTerm(*Config).IsEmpty());
	TestEqual(TEXT("... and there is no warning"), CountWarnings(TEXT("")), 0);
	// The string this world had at version 2: no version of the rule moves a world without entrances
	TestEqual(TEXT("... and the string it had before version 3"), Off.Shape, FString(TEXT("VoxelSize=100.0;ChunkSize=32;WorldOrigin=(0.0,0.0,0.0);MeshingMode=DualContouring;NoiseSeed=0")));

	// On: the off string plus one term, after every other (version 3: G425, G426)
	TestEqual(TEXT("the term's version"), FVoxelCaveEntrances::Version, 3);
	Caves->Entrances.bEnableEntrances = true;
	TestTrue(TEXT("a plane with caves applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("the shape is the off shape plus the term"), On.Shape.StartsWith(Off.Shape + TEXT(";CaveEntrances=3:")));
	const FString Digits = On.Shape.Mid(Off.Shape.Len() + FString(TEXT(";CaveEntrances=3:")).Len());
	TestEqual(TEXT("... and eight hex digits end it"), Digits.Len(), 8);
	bool bHex = true;
	for (const TCHAR Char : Digits)
	{
		bHex &= FChar::IsHexDigit(Char) && !FChar::IsLower(Char);
	}
	TestTrue(TEXT("... upper-case hex"), bHex);
	TestEqual(TEXT("the term is the one the world's own accessor gives"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=3:")) + Digits);
	TestFalse(TEXT("a save made without entrances is refused"), On.Matches(Off));
	TestEqual(TEXT("the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);
	TestEqual(TEXT("an applicable world has no warning"), CountWarnings(TEXT("")), 0);

	// A setting moves the digits; two settings that sanitise alike do not
	Caves->Entrances.Width = 800.0f;
	const FString Wider = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	TestNotEqual(TEXT("changing Width changes the digits"), Wider, FString(TEXT("CaveEntrances=3:")) + Digits);
	Caves->Entrances.Width = FVoxelCaveEntranceSettings().Width;
	Caves->Entrances.ArrivalDrop = 200.0f;
	TestNotEqual(TEXT("changing ArrivalDrop changes the digits"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=3:")) + Digits);
	Caves->Entrances.ArrivalDrop = FVoxelCaveEntranceSettings().ArrivalDrop;
	Caves->Entrances.Headings = 3;
	TestNotEqual(TEXT("changing Headings changes the digits"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=3:")) + Digits);
	Caves->Entrances.Headings = FVoxelCaveEntranceSettings().Headings;
	TestEqual(TEXT("... and restored, the term is back"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=3:")) + Digits);
	Caves->Entrances.Candidates = 99;
	const FString Many = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	Caves->Entrances.Candidates = 32;
	TestEqual(TEXT("a setting held to the same value gives the same term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), Many);
	Caves->Entrances.Candidates = FVoxelCaveEntranceSettings().Candidates;

	// A planet ignores them: no term, one warning
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestFalse(TEXT("a planet does not apply"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("a planet has no term"), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("a planet has one warning"), CountWarnings(TEXT("a planet ignores them")), 1);
	TestEqual(TEXT("... and no other entrance warning"), CountWarnings(TEXT("")), 1);

	// A block world (cubic meshing) takes them as a smooth world does (D435): the smooth world's term for the same
	// settings and its headroom in voxels after it, and no warning while the caves have an enabled layer
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::Cubic;
	TestTrue(TEXT("a block world applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	const float OwnVoxelSize = Config->VoxelSize;
	Config->VoxelSize = 75.0f;
	TestEqual(TEXT("a block world's term is the smooth world's and the headroom"), FVoxelCaveEntrances::GetFingerprintTerm(*Config),
		FString(TEXT("CaveEntrances=3:")) + Digits + TEXT(":L2"));
	TestTrue(TEXT("... and its fingerprint ends with it"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.EndsWith(TEXT(";CaveEntrances=3:") + Digits + TEXT(":L2")));
	Config->VoxelSize = 50.0f;
	TestTrue(TEXT("... of its own voxel size"), FVoxelCaveEntrances::GetFingerprintTerm(*Config).EndsWith(TEXT(":L3")));
	Config->MeshingMode = EMeshingMode::DualContouring;
	Config->VoxelSize = 75.0f;
	TestEqual(TEXT("the smooth world at that voxel size has no headroom in its term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=3:")) + Digits);
	Config->MeshingMode = EMeshingMode::Cubic;
	Config->VoxelSize = OwnVoxelSize;
	TestEqual(TEXT("a block world has no entrance warning"), CountWarnings(TEXT("")), 0);
	Caves->Entrances.bEnableEntrances = false;
	TestTrue(TEXT("a block world with entrances off has no term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config).IsEmpty()
		&& !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("... and no warning"), CountWarnings(TEXT("")), 0);
	Caves->Entrances.bEnableEntrances = true;

	// An island with smooth meshing applies
	Config->WorldMode = EWorldMode::IslandBowl;
	Config->MeshingMode = EMeshingMode::DualContouring;
	TestTrue(TEXT("an island applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("... and has the term"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances=3:")));
	Config->WorldMode = EWorldMode::InfinitePlane;

	// No enabled layer, caves off in the world, caves off in the asset: no term, the second warning, on a smooth world and
	// on a block world
	for (const EMeshingMode Meshing : { EMeshingMode::DualContouring, EMeshingMode::Cubic })
	{
		Config->MeshingMode = Meshing;
		const TCHAR* World = Meshing == EMeshingMode::Cubic ? TEXT("block world") : TEXT("smooth world");
		for (int32 Case = 0; Case < 3; ++Case)
		{
			TArray<FCaveLayerConfig> Layers = Caves->CaveLayers;
			if (Case == 0)
			{
				for (FCaveLayerConfig& Layer : Caves->CaveLayers)
				{
					Layer.bEnabled = false;
				}
			}
			else if (Case == 1)
			{
				Config->bEnableCaves = false;
			}
			else
			{
				Caves->bEnableCaves = false;
			}
			TestFalse(FString::Printf(TEXT("%s case %d does not apply"), World, Case), FVoxelCaveEntrances::AppliesToWorld(*Config));
			TestTrue(FString::Printf(TEXT("%s case %d has no term"), World, Case), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
			TestEqual(FString::Printf(TEXT("%s case %d has the warning"), World, Case), CountWarnings(TEXT("no tunnel can reach a cave")), 1);
			Caves->CaveLayers = Layers;
			Config->bEnableCaves = true;
			Caves->bEnableCaves = true;
		}
	}
	TestEqual(TEXT("the warning goes with the setting restored"), CountWarnings(TEXT("")), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceCarveTest,
	"VoxelWorlds.Generation.CaveEntrances.Carve",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceCarveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
	StoreAll(*S.Store, Cells);
	TestEqual(TEXT("the store holds the window's cells"), S.Store->NumCells(), Cells.Num());
	TestTrue(TEXT("the store's size counts its cells"), S.Store->GetAllocatedSize() > static_cast<SIZE_T>(Cells.Num()) * sizeof(FVoxelCaveEntranceCell));

	// A cell computed again and stored is not kept: the first is returned
	{
		const TSharedRef<const FVoxelCaveEntranceCell> Again = FVoxelCaveEntrances::ComputeCell(S.Context, Cells[0]->Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Kept = S.Store->StoreCell(Again);
		TestTrue(TEXT("storing a cell twice keeps the first"), &Kept.Get() == Cells[0].Get());
		TestEqual(TEXT("... and adds no cell"), S.Store->NumCells(), Cells.Num());
	}

	const FSiteList Sites = FirstSites(Cells, MinSites);
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	const FGrid Grid(S.Config());
	const double R = S.R();
	const double V = S.V();
	FFailures Failures(*this);
	int64 Inner = 0;
	int64 Outer = 0;
	int64 Carved = 0;
	int32 Chunks = 0;
	for (const FVoxelCaveEntranceSite* Site : Sites)
	{
		TSet<FIntVector> Set;
		AddChunksAlong(*Site, Grid, R + 2.0 * V, Set);
		const TArray<FIntVector> Coords = Set.Array();
		FChunks With;
		FChunks Without;
		GeneratePairs(S, S.Store, S.Context, Coords, With, Without);
		const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
		Chunks += Coords.Num();
		const FString Label = FString::Printf(TEXT("site of cell (%d, %d)"), Site->Cell.X, Site->Cell.Y);
		for (const FIntVector& Coord : Coords)
		{
			const TArray<FVoxelData>& A = With[Coord];
			const TArray<FVoxelData>& B = Without[Coord];
			const FSiteList Near = SitesNear(All, Grid.ChunkBox(Coord), 3.0 * V);
			for (int32 Z = 0; Z < Grid.ChunkSize; ++Z)
			{
				for (int32 Y = 0; Y < Grid.ChunkSize; ++Y)
				{
					for (int32 X = 0; X < Grid.ChunkSize; ++X)
					{
						const FIntVector Local(X, Y, Z);
						const int32 Index = Grid.Index(Local);
						const FVector P = Grid.Position(Coord, Local);
						const double D = AxisDistance(Near, P, 3.0 * V);
						if (D < R - V)
						{
							++Inner;
							if (A[Index].IsSolid())
							{
								Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.1f from the axis, is solid (density %d)"), *Label,
									*Coord.ToString(), *Local.ToString(), D, A[Index].Density));
							}
						}
						else if (D > R + 2.0 * V)
						{
							++Outer;
							if (FMemory::Memcmp(&A[Index], &B[Index], sizeof(FVoxelData)) != 0)
							{
								Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.1f from the axis, differs from the chunk without the store (%d %d %d %d against %d %d %d %d)"),
									*Label, *Coord.ToString(), *Local.ToString(), D, A[Index].MaterialID, A[Index].Density, A[Index].BiomeID, A[Index].Metadata,
									B[Index].MaterialID, B[Index].Density, B[Index].BiomeID, B[Index].Metadata));
							}
						}
						Carved += (B[Index].IsSolid() && !A[Index].IsSolid()) ? 1 : 0;
					}
				}
			}
		}

		// The mouth is open: the voxel at the first point and the one a voxel above it
		const FIntVector Mouth = Grid.Nearest(Site->Points[0]);
		for (const FIntVector& Global : { Mouth, Mouth + FIntVector(0, 0, 1) })
		{
			const FVoxelData* Voxel = VoxelAt(With, Grid, Global);
			Failures.Expect(Voxel && !Voxel->IsSolid(), FString::Printf(TEXT("%s: the mouth's voxel %s is not open"), *Label, *Global.ToString()));
		}
	}
	AddInfo(FString::Printf(TEXT("Carve: %d sites, %d chunks; %lld voxels within R - V of an axis, %lld farther than R + 2V; %lld voxels carved by the tubes"),
		Sites.Num(), Chunks, Inner, Outer, Carved));
	TestTrue(TEXT("voxels well inside the tubes were looked at"), Inner > 0);
	TestTrue(TEXT("the tubes carve rock"), Carved > 0);
	TestEqual(TEXT("voxels off the carve's rule"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceDryTest,
	"VoxelWorlds.Generation.CaveEntrances.Dry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceDryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	for (const EMeshingMode Meshing : BothMeshings)
	{
		PushContext(MeshingName(Meshing));
		ON_SCOPE_EXIT { PopContext(); };
		FStoreWorld S(MakeMeshedEntranceWorld(Meshing));
		if (!S.Store.IsValid())
		{
			AddError(TEXT("the entrance world makes no store"));
			return false;
		}
		const double R = S.R();
		const double V = S.V();
		const int32 Raise = S.Store->GetHeadroomVoxels();

		// The sea level that puts the most tunnels of the window (at the world's own sea) partly under it with their mouths
		// over it by the margin: each site allows the levels from its arrival plus two radii to its mouth less 400. The level
		// is chosen, not raised: it may lie under the world's own
		const TArray<FCellRef> Natural = MainWindowCells(*this, S.Context);
		TArray<TPair<double, int32>> Events;
		for (const FCellRef& Cell : Natural)
		{
			if (Cell->bHasSite && Cell->Site.Arrival.Z + 2.0 * R < Cell->Site.Mouth.Z - 400.0)
			{
				Events.Add({ Cell->Site.Arrival.Z + 2.0 * R, 1 });
				Events.Add({ Cell->Site.Mouth.Z - 400.0, -1 });
			}
		}
		Events.Sort([](const TPair<double, int32>& A, const TPair<double, int32>& B) { return A.Key < B.Key || (A.Key == B.Key && A.Value > B.Value); });
		double Level = 0.0;
		int32 Best = 0;
		int32 Running = 0;
		for (const TPair<double, int32>& Event : Events)
		{
			Running += Event.Value;
			if (Running > Best)
			{
				Best = Running;
				Level = Event.Key;
			}
		}

		// The cells computed again under the chosen sea, the chunks made with it. The requests carry no water bodies
		// (FillGenerationRequest attaches none), so the water fill uses the request's one level, this one
		const FVoxelCaveEntranceContext Chosen = MakeEntranceContext(S.Config(), FVoxelConditioning(), FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(Level)));
		const TSharedPtr<FVoxelCaveEntrances> Store = FVoxelCaveEntrances::Create(S.Config());
		const TArray<FCellRef> Cells = ComputeWindow(Chosen, WindowMin, WindowCells, WindowCells);
		StoreAll(*Store, Cells);
		const float WaterLevel = static_cast<float>(Level);
		std::atomic<int32> WithBodies{0};
		std::atomic<int32> Requests{0};
		const TFunction<void(FVoxelNoiseGenerationRequest&)> Sea = [WaterLevel, &WithBodies, &Requests](FVoxelNoiseGenerationRequest& Request)
		{
			Request.bEnableWaterLevel = true;
			Request.WaterLevel = WaterLevel;
			++Requests;
			WithBodies += Request.WaterBodies.IsValid() ? 1 : 0;
		};

		const FGrid Grid(S.Config());
		FFailures Failures(*this);
		int32 SitesUnder = 0;
		int32 ChunksUnder = 0;
		int64 TubeUnder = 0;
		int64 RaisedUnder = 0;
		int64 WaterWithout = 0;
		int64 Compared = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (!Cell->bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceSite& Site = Cell->Site;
			Failures.Expect(Site.Mouth.Z >= Level + VoxelCaveEntranceRules::WaterMargin, FString::Printf(TEXT("cell (%d, %d): the mouth %.0f is not over the chosen sea %.0f"),
				Site.Cell.X, Site.Cell.Y, Site.Mouth.Z, Level));
			if (Site.Bounds.Min.Z + R >= Level)
			{
				continue;
			}
			// The chunks the tube reaches that lie at or under the water level
			TSet<FIntVector> Set;
			AddChunksAlong(Site, Grid, R + 2.0 * V, Set);
			TArray<FIntVector> Coords;
			for (const FIntVector& Coord : Set)
			{
				if (Grid.ChunkOrigin(Coord).Z <= Level)
				{
					Coords.Add(Coord);
				}
			}
			FChunks With;
			FChunks Without;
			GeneratePairs(S, Store, Chosen, Coords, With, Without, Sea);
			const TArray<FVoxelCaveEntranceSite> All = AllSites(*Store);
			int64 SiteUnder = 0;
			for (const FIntVector& Coord : Coords)
			{
				const TArray<FVoxelData>& A = With[Coord];
				const TArray<FVoxelData>& B = Without[Coord];
				const FSiteList Near = SitesNear(All, Grid.ChunkBox(Coord), (3.0 + Raise) * V);
				int64 ChunkUnder = 0;
				for (int32 Z = 0; Z < Grid.ChunkSize; ++Z)
				{
					for (int32 Y = 0; Y < Grid.ChunkSize; ++Y)
					{
						for (int32 X = 0; X < Grid.ChunkSize; ++X)
						{
							const FIntVector Local(X, Y, Z);
							const int32 Index = Grid.Index(Local);
							const FVector P = Grid.Position(Coord, Local);
							const double D = RaisedAxisDistance(Near, P, 3.0 * V, Raise, V);
							WaterWithout += B[Index].HasWaterFlag() ? 1 : 0;
							if (D < R)
							{
								ChunkUnder += P.Z < Level ? 1 : 0;
								RaisedUnder += Raise > 0 && P.Z < Level && B[Index].IsSolid() && !A[Index].IsSolid() && AxisDistance(Near, P, 3.0 * V) > R + V ? 1 : 0;
								if (A[Index].HasWaterFlag())
								{
									Failures.Add(FString::Printf(TEXT("cell (%d, %d): chunk %s voxel %s, %.1f from the axis, holds water"),
										Site.Cell.X, Site.Cell.Y, *Coord.ToString(), *Local.ToString(), D));
								}
							}
							else if (D > R + 2.0 * V)
							{
								++Compared;
								if (A[Index].HasWaterFlag() != B[Index].HasWaterFlag())
								{
									Failures.Add(FString::Printf(TEXT("cell (%d, %d): chunk %s voxel %s, %.1f from the axis, has water %d with the store and %d without"),
										Site.Cell.X, Site.Cell.Y, *Coord.ToString(), *Local.ToString(), D, A[Index].HasWaterFlag(), B[Index].HasWaterFlag()));
								}
							}
						}
					}
				}
				ChunksUnder += ChunkUnder > 0 ? 1 : 0;
				SiteUnder += ChunkUnder;
			}
			SitesUnder += SiteUnder > 0 ? 1 : 0;
			TubeUnder += SiteUnder;
		}
		AddInfo(FString::Printf(TEXT("Dry: the sea set to %.0f, the level the water fill used (the world's own at %.0f; %d sites of the window at the world's sea fit it); %d of %d requests carried water bodies; %d sites' tubes cross %d chunks under the level (%lld tube voxels under it, %lld of them opened by the headroom alone); %lld voxels compared away from the tubes, %lld with water without the store"),
			Level, S.Config().WaterLevel, Best, WithBodies.load(), Requests.load(), SitesUnder, ChunksUnder, TubeUnder, RaisedUnder, Compared, WaterWithout));
		TestEqual(TEXT("requests carrying water bodies (the fill would use their levels, not the one set)"), WithBodies.load(), 0);
		TestTrue(TEXT("at least 3 sites' tunnels cross chunks under the water level"), SitesUnder >= 3);
		TestEqual(TEXT("the headroom opens voxels under the water level on a block world alone"), RaisedUnder > 0, Meshing == EMeshingMode::Cubic);
		TestEqual(TEXT("tube voxels holding water, or water moved away from the tubes"), Failures.Count, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceWallMaterialTest,
	"VoxelWorlds.Generation.CaveEntrances.WallMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceWallMaterialTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
	StoreAll(*S.Store, Cells);
	const FSiteList Sites = FirstSites(Cells, MinSites);
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	UVoxelCaveConfiguration* Caves = S.World.Config->CaveConfiguration;
	const uint8 WallID = 201;
	// The world's three default ores take materials of their own (10, 11, 12; free IDs, as the deep rock tests' ores), so an
	// ore voxel is known by its material: an ore is never replaced by the wall material (CaveEntrances.WallOres)
	UVoxelBiomeConfiguration* Biomes = S.World.Config->BiomeConfiguration;
	if (!Biomes || Biomes->GlobalOreVeins.Num() != 3)
	{
		AddError(TEXT("the entrance world's biomes do not hold the three default ores"));
		return false;
	}
	const uint8 OreIDs[3] = { 10, 11, 12 };
	for (int32 Ore = 0; Ore < 3; ++Ore)
	{
		Biomes->GlobalOreVeins[Ore].MaterialID = OreIDs[Ore];
	}
	Biomes->RebuildCaches();
	auto IsOre = [&OreIDs](uint8 Material) { return Material == OreIDs[0] || Material == OreIDs[1] || Material == OreIDs[2]; };
	const FGrid Grid(S.Config());
	const double R = S.R();
	const double V = S.V();
	FFailures Failures(*this);
	int64 Wall = 0;
	int64 WallOres = 0;
	int64 WallAtMouths = 0;
	int32 MouthsWithWall = 0;
	int64 OffCompared = 0;
	int64 Kept = 0;
	for (const FVoxelCaveEntranceSite* Site : Sites)
	{
		TSet<FIntVector> Set;
		AddChunksAlong(*Site, Grid, R + 2.0 * V, Set);
		const TArray<FIntVector> Coords = Set.Array();
		const FString Label = FString::Printf(TEXT("site of cell (%d, %d)"), Site->Cell.X, Site->Cell.Y);

		// Off: no material differs from the chunk without the store
		Caves->bOverrideCaveWallMaterial = false;
		FChunks OffWith;
		{
			FChunks& With = OffWith;
			FChunks Without;
			GeneratePairs(S, S.Store, S.Context, Coords, With, Without);
			for (const FIntVector& Coord : Coords)
			{
				const TArray<FVoxelData>& A = With[Coord];
				const TArray<FVoxelData>& B = Without[Coord];
				for (int32 Index = 0; Index < A.Num(); ++Index)
				{
					++OffCompared;
					if (A[Index].MaterialID != B[Index].MaterialID)
					{
						Failures.Add(FString::Printf(TEXT("%s: off, chunk %s voxel %d's material %d is not %d"), *Label, *Coord.ToString(), Index,
							A[Index].MaterialID, B[Index].MaterialID));
					}
				}
			}
		}

		// On: every solid voxel within 1.5 voxels of the tube takes the wall material, and a solid voxel between 1.5 and 2
		// voxels of it keeps the material it has in the chunk without the store (the band ends at 1.5 voxels, not at the carve's 2)
		Caves->bOverrideCaveWallMaterial = true;
		Caves->CaveWallMaterialID = WallID;
		{
			FChunks With;
			FChunks Without;
			GeneratePairs(S, S.Store, S.Context, Coords, With, Without);
			const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
			int64 SiteMouth = 0;
			for (const FIntVector& Coord : Coords)
			{
				const TArray<FVoxelData>& A = With[Coord];
				const TArray<FVoxelData>& B = Without[Coord];
				const FSiteList Near = SitesNear(All, Grid.ChunkBox(Coord), 3.0 * V);
				for (int32 Z = 0; Z < Grid.ChunkSize; ++Z)
				{
					for (int32 Y = 0; Y < Grid.ChunkSize; ++Y)
					{
						for (int32 X = 0; X < Grid.ChunkSize; ++X)
						{
							const FIntVector Local(X, Y, Z);
							const int32 Index = Grid.Index(Local);
							const FVector P = Grid.Position(Coord, Local);
							const double D = AxisDistance(Near, P, 3.0 * V);
							// Half a unit off the band's edge: the carve's single precision distance and this double one agree to far less
							if (!A[Index].IsSolid())
							{
								continue;
							}
							if (D - R >= 1.5 * V + 0.5 && D - R <= 2.0 * V)
							{
								++Kept;
								if (A[Index].MaterialID != B[Index].MaterialID)
								{
									Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.1f from the tube (past the band), has material %d, not its own %d"), *Label,
										*Coord.ToString(), *Local.ToString(), D - R, A[Index].MaterialID, B[Index].MaterialID));
								}
								continue;
							}
							if (D - R >= 1.5 * V - 0.5)
							{
								continue;
							}
							++Wall;
							const bool bMouth = FVector::Distance(P, Site->Points[0]) < R + 2.0 * V;
							SiteMouth += bMouth ? 1 : 0;
							// The exception: a voxel that is an ore with the override off keeps that ore, and only that ore
							const uint8 OffMaterial = OffWith[Coord][Index].MaterialID;
							if (IsOre(OffMaterial))
							{
								++WallOres;
								if (A[Index].MaterialID != OffMaterial)
								{
									Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.1f from the tube, the ore %d with the override off, has material %d"), *Label,
										*Coord.ToString(), *Local.ToString(), D - R, OffMaterial, A[Index].MaterialID));
								}
							}
							else if (A[Index].MaterialID != WallID)
							{
								Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.1f from the tube%s, has material %d"), *Label,
									*Coord.ToString(), *Local.ToString(), D - R, bMouth ? TEXT(" at the mouth") : TEXT(""), A[Index].MaterialID));
							}
						}
					}
				}
			}
			WallAtMouths += SiteMouth;
			MouthsWithWall += SiteMouth > 0 ? 1 : 0;
		}
	}
	Caves->bOverrideCaveWallMaterial = false;
	AddInfo(FString::Printf(TEXT("WallMaterial: %d sites; %lld solid voxels within 1.5 voxels of a tube, %lld of them at %d mouths; %lld solid voxels between 1.5 and 2 voxels of a tube kept their material; %lld voxels compared with the override off; %lld of the band's voxels ores with the override off"),
		Sites.Num(), Wall, WallAtMouths, MouthsWithWall, Kept, OffCompared, WallOres));
	TestTrue(TEXT("solid voxels lie in the wall band"), Wall > 0);
	TestTrue(TEXT("solid voxels lie past the wall band within the carve"), Kept > 0);
	TestTrue(TEXT("the wall band reaches the mouths"), MouthsWithWall > 0);
	TestEqual(TEXT("voxels off the wall material's rule"), Failures.Count, 0);
	return true;
}

namespace VoxelCaveWallOresTestUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** The ore's material in the wall ore tests (a free ID: no biome, rule or other ore of the world gives it) */
	constexpr uint8 OreID = 10;
	/** The cave wall material of the wall ore tests */
	constexpr uint8 WallID = 201;
	/** The sites whose tubes' chunks are generated */
	constexpr int32 SiteCount = 5;

	/**
	 * Configures the world's ores explicitly, so the tests do not rest on the defaults: one blob ore of its own material
	 * from 12 voxels down with no lower limit (the parity fixture's Iron: frequency 0.02, threshold 0.55, rarity 1), or no ore.
	 * @param Biomes The world's biomes
	 * @param bEnable Whether the ore is there
	 */
	inline void SetWallOres(UVoxelBiomeConfiguration* Biomes, bool bEnable)
	{
		Biomes->bEnableOreVeins = bEnable;
		Biomes->GlobalOreVeins.Empty();
		FOreVeinConfig Ore;
		Ore.Name = TEXT("WallOre"); Ore.MaterialID = OreID; Ore.MinDepth = 12.0f; Ore.MaxDepth = 0.0f;
		Ore.Shape = EOreVeinShape::Blob; Ore.Frequency = 0.02f; Ore.Threshold = 0.55f;
		Ore.SeedOffset = 111; Ore.Rarity = 1.0f; Ore.Priority = 0;
		Biomes->GlobalOreVeins.Add(Ore);
		Biomes->RebuildCaches();
	}

	/** The entrance world with its store and the chunks the first sites' tubes reach */
	struct FWallOresWorld
	{
		FStoreWorld S;
		TArray<FIntVector> Coords;
		bool bReady = false;

		explicit FWallOresWorld(FAutomationTestBase& Test)
			: S(MakeEntranceWorld())
		{
			if (!S.Store.IsValid() || !S.World.Config->BiomeConfiguration || !S.World.Config->CaveConfiguration)
			{
				Test.AddError(TEXT("the entrance world makes no store, or has no biomes or caves"));
				return;
			}
			const TArray<FCellRef> Cells = MainWindowCells(Test, S.Context);
			StoreAll(*S.Store, Cells);
			const FSiteList Sites = FirstSites(Cells, SiteCount, 6);
			if (Sites.Num() < SiteCount)
			{
				Test.AddError(FString::Printf(TEXT("vacuous: %d sites of 6 points or more in the window"), Sites.Num()));
				return;
			}
			const FGrid Grid(S.Config());
			TSet<FIntVector> Set;
			for (const FVoxelCaveEntranceSite* Site : Sites)
			{
				AddChunksAlong(*Site, Grid, S.R() + 2.0 * S.V(), Set);
			}
			Coords = Set.Array();
			Coords.Sort([](const FIntVector& A, const FIntVector& B)
			{
				return A.Z != B.Z ? A.Z < B.Z : (A.Y != B.Y ? A.Y < B.Y : A.X < B.X);
			});
			bReady = Coords.Num() > 0;
		}

		/**
		 * Generates the chunks with the ore on or off and the cave wall override on or off
		 * @param bStore Whether the requests carry the store (the tubes) or not (the noise caves alone)
		 */
		FChunks Generate(bool bOres, bool bOverride, bool bStore)
		{
			SetWallOres(S.World.Config->BiomeConfiguration, bOres);
			UVoxelCaveConfiguration* Caves = S.World.Config->CaveConfiguration;
			Caves->bOverrideCaveWallMaterial = bOverride;
			Caves->CaveWallMaterialID = WallID;
			FChunks With;
			FChunks Unused;
			const TFunction<void(FVoxelNoiseGenerationRequest&)> Modify = bStore
				? TFunction<void(FVoxelNoiseGenerationRequest&)>()
				: TFunction<void(FVoxelNoiseGenerationRequest&)>([](FVoxelNoiseGenerationRequest& Request) { Request.CaveEntrances.Reset(); });
			GeneratePairs(S, S.Store, S.Context, Coords, With, Unused, Modify, false);
			Caves->bOverrideCaveWallMaterial = false;
			return With;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceWallOresTest,
	"VoxelWorlds.Generation.CaveEntrances.WallOres",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceWallOresTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveWallOresTestUtil;
	// An ore is never replaced by a cave wall material: in the tube's wall band (the solid voxels within 1.5 voxels of the
	// tube) a voxel that is the ore with the override off keeps the ore with the override on, and every other solid voxel of
	// the band takes the wall material. The ore is configured here (SetWallOres), the deep rock is off.
	FWallOresWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	const FChunks Off = W.Generate(true, false, true);
	const FChunks On = W.Generate(true, true, true);
	const FGrid Grid(W.S.Config());
	const double R = W.S.R();
	const double V = W.S.V();
	const TArray<FVoxelCaveEntranceSite> All = AllSites(*W.S.Store);
	FFailures Failures(*this);
	int64 BandOres = 0;
	int64 BandOther = 0;
	int64 OresOff = 0;
	for (const FIntVector& Coord : W.Coords)
	{
		const TArray<FVoxelData>& A = On[Coord];
		const TArray<FVoxelData>& B = Off[Coord];
		const FSiteList Near = SitesNear(All, Grid.ChunkBox(Coord), 3.0 * V);
		for (int32 Index = 0; Index < B.Num(); ++Index)
		{
			OresOff += B[Index].MaterialID == OreID ? 1 : 0;
		}
		for (int32 Z = 0; Z < Grid.ChunkSize; ++Z)
		{
			for (int32 Y = 0; Y < Grid.ChunkSize; ++Y)
			{
				for (int32 X = 0; X < Grid.ChunkSize; ++X)
				{
					const FIntVector Local(X, Y, Z);
					const int32 Index = Grid.Index(Local);
					if (!A[Index].IsSolid())
					{
						continue;
					}
					// Half a unit inside the band's edge: the carve's single precision distance and this double one agree to far less
					const double D = AxisDistance(Near, Grid.Position(Coord, Local), 3.0 * V);
					if (D - R >= 1.5 * V - 0.5)
					{
						continue;
					}
					if (B[Index].MaterialID == OreID)
					{
						++BandOres;
						Failures.Expect(A[Index].MaterialID == OreID, FString::Printf(TEXT("chunk %s voxel %s, %.1f from the tube, the ore with the override off, has material %d with it on"),
							*Coord.ToString(), *Local.ToString(), D - R, A[Index].MaterialID));
					}
					else
					{
						++BandOther;
						Failures.Expect(A[Index].MaterialID == WallID, FString::Printf(TEXT("chunk %s voxel %s, %.1f from the tube, not an ore, has material %d"),
							*Coord.ToString(), *Local.ToString(), D - R, A[Index].MaterialID));
					}
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("WallOres: %d chunks; %lld ore voxels with the override off; in the tubes' wall band %lld solid voxels of the ore and %lld of other materials"),
		W.Coords.Num(), OresOff, BandOres, BandOther));
	TestTrue(TEXT("ore voxels in the tubes' wall band (non-vacuous)"), BandOres > 0);
	TestTrue(TEXT("other solid voxels in the tubes' wall band (non-vacuous)"), BandOther > 0);
	TestEqual(TEXT("voxels of the band off the rule (an ore keeps its ore, every other solid voxel the wall material)"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCavesWallOresTest,
	"VoxelWorlds.Generation.Caves.WallOres",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCavesWallOresTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveWallOresTestUtil;
	// The noise caves' twin of CaveEntrances.WallOres, a pin of the order (the ores run after the cave wall override): in
	// the chunks without the store, a noise cave's wall voxel (the wall material with the override on and the ore off) that
	// is the ore with the override off keeps the ore with the override on, and every other wall voxel takes the wall material.
	FWallOresWorld W(*this);
	if (!W.bReady)
	{
		return false;
	}
	const FChunks Off = W.Generate(true, false, false);
	const FChunks On = W.Generate(true, true, false);
	const FChunks WallOnly = W.Generate(false, true, false);
	FFailures Failures(*this);
	int64 WallOres = 0;
	int64 WallOther = 0;
	int64 OreWithoutOres = 0;
	for (const FIntVector& Coord : W.Coords)
	{
		const TArray<FVoxelData>& A = On[Coord];
		const TArray<FVoxelData>& B = Off[Coord];
		const TArray<FVoxelData>& C = WallOnly[Coord];
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			// The ore's ID is free: without the ore no voxel has it
			OreWithoutOres += C[Index].MaterialID == OreID ? 1 : 0;
			if (!A[Index].IsSolid() || C[Index].MaterialID != WallID)
			{
				continue;
			}
			if (B[Index].MaterialID == OreID)
			{
				++WallOres;
				Failures.Expect(A[Index].MaterialID == OreID, FString::Printf(TEXT("chunk %s voxel %d, a cave wall and the ore with the override off, has material %d with it on"),
					*Coord.ToString(), Index, A[Index].MaterialID));
			}
			else
			{
				++WallOther;
				Failures.Expect(A[Index].MaterialID == WallID, FString::Printf(TEXT("chunk %s voxel %d, a cave wall not an ore, has material %d"),
					*Coord.ToString(), Index, A[Index].MaterialID));
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Caves.WallOres: %d chunks; the noise caves' walls hold %lld voxels of the ore and %lld of the wall material"),
		W.Coords.Num(), WallOres, WallOther));
	TestEqual(TEXT("voxels of the ore's material with the ore off"), OreWithoutOres, int64(0));
	TestTrue(TEXT("ore voxels in the noise caves' walls (non-vacuous)"), WallOres > 0);
	TestTrue(TEXT("wall material voxels in the noise caves' walls (non-vacuous)"), WallOther > 0);
	TestEqual(TEXT("cave wall voxels off the rule (an ore keeps its ore, every other wall voxel the wall material)"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceBorderTest,
	"VoxelWorlds.Generation.CaveEntrances.Border",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceBorderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
	StoreAll(*S.Store, Cells);
	const FGrid Grid(S.Config());
	const double R = S.R();
	const double V = S.V();

	// Segments whose two points lie in chunks that share a face: one segment a site, the first in its walk, 10 in all
	struct FCrossing
	{
		const FVoxelCaveEntranceSite* Site;
		FIntVector Low;
		int32 Axis;
	};
	TArray<FCrossing> Crossings;
	for (const FCellRef& Cell : Cells)
	{
		if (Crossings.Num() >= 10)
		{
			break;
		}
		if (!Cell->bHasSite)
		{
			continue;
		}
		const TArray<FVector>& P = Cell->Site.Points;
		for (int32 Index = 1; Index + 1 < P.Num(); ++Index)
		{
			const FIntVector A = Grid.ChunkOfPosition(P[Index]);
			const FIntVector B = Grid.ChunkOfPosition(P[Index + 1]);
			const FIntVector Delta = B - A;
			const int32 Moved = (Delta.X != 0) + (Delta.Y != 0) + (Delta.Z != 0);
			if (Moved == 1 && FMath::Abs(Delta.X + Delta.Y + Delta.Z) == 1)
			{
				const int32 Axis = Delta.X != 0 ? 0 : (Delta.Y != 0 ? 1 : 2);
				Crossings.Add({ &Cell->Site, (Delta.X + Delta.Y + Delta.Z) > 0 ? A : B, Axis });
				break;
			}
		}
	}
	if (Crossings.Num() < 10)
	{
		AddError(FString::Printf(TEXT("vacuous: %d segments crossing a chunk's face"), Crossings.Num()));
		return false;
	}

	FFailures Failures(*this);
	int64 Checked = 0;
	int64 PairsInside = 0;
	int64 Carved = 0;
	for (const FCrossing& Crossing : Crossings)
	{
		FIntVector Step(0, 0, 0);
		Step[Crossing.Axis] = 1;
		const FIntVector High = Crossing.Low + Step;
		FChunks With;
		FChunks Without;
		GeneratePairs(S, S.Store, S.Context, { Crossing.Low, High }, With, Without);
		const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
		const FSiteList Near = SitesNear(All, Grid.ChunkBox(Crossing.Low) + Grid.ChunkBox(High), 3.0 * V);
		const FString Label = FString::Printf(TEXT("site of cell (%d, %d), face %s / %s"), Crossing.Site->Cell.X, Crossing.Site->Cell.Y, *Crossing.Low.ToString(), *High.ToString());
		const int32 U = (Crossing.Axis + 1) % 3;
		const int32 W = (Crossing.Axis + 2) % 3;
		for (int32 J = 0; J < Grid.ChunkSize; ++J)
		{
			for (int32 I = 0; I < Grid.ChunkSize; ++I)
			{
				// The low chunk's last layer and the high chunk's first, facing each other
				FIntVector LowLocal(0, 0, 0);
				LowLocal[Crossing.Axis] = Grid.ChunkSize - 1;
				LowLocal[U] = I;
				LowLocal[W] = J;
				FIntVector HighLocal = LowLocal;
				HighLocal[Crossing.Axis] = 0;
				double Distances[2];
				bool bAir[2];
				const FIntVector Chunks[2] = { Crossing.Low, High };
				const FIntVector Locals[2] = { LowLocal, HighLocal };
				for (int32 Side = 0; Side < 2; ++Side)
				{
					const int32 Index = Grid.Index(Locals[Side]);
					const FVoxelData& A = With[Chunks[Side]][Index];
					const FVoxelData& B = Without[Chunks[Side]][Index];
					const double D = AxisDistance(Near, Grid.Position(Chunks[Side], Locals[Side]), 3.0 * V);
					Distances[Side] = D;
					bAir[Side] = !A.IsSolid();
					if (D > R + 2.0 * V)
					{
						continue;
					}
					// The tube's formula from the axis' distance: the lesser of the density without the store and the tube's within two voxels
					++Checked;
					const double Distance = D - R;
					const int32 Expected = Distance < 2.0 * V
						? FMath::Min(static_cast<int32>(B.Density), static_cast<int32>(FInfinitePlaneWorldMode::SignedDistanceToDensity(static_cast<float>(Distance), S.V())))
						: static_cast<int32>(B.Density);
					Carved += A.Density < B.Density ? 1 : 0;
					if (FMath::Abs(static_cast<int32>(A.Density) - Expected) > 1)
					{
						Failures.Add(FString::Printf(TEXT("%s: chunk %s voxel %s, %.2f from the tube, density %d where the tube gives %d"),
							*Label, *Chunks[Side].ToString(), *Locals[Side].ToString(), Distance, A.Density, Expected));
					}
				}
				if (Distances[0] < R - V && Distances[1] < R - V)
				{
					++PairsInside;
					if (!bAir[0] || !bAir[1])
					{
						Failures.Add(FString::Printf(TEXT("%s: at (%d, %d) a voxel well inside the tube is solid across the face (%d, %d)"), *Label, I, J,
							bAir[0], bAir[1]));
					}
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("Border: %d segments crossing a face; %lld facing voxels within R + 2V of an axis checked, %lld carved; %lld facing pairs well inside a tube"),
		Crossings.Num(), Checked, Carved, PairsInside));
	TestTrue(TEXT("pairs well inside a tube were looked at"), PairsInside > 0);
	TestEqual(TEXT("facing voxels off the tube's formula"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceReaderTest,
	"VoxelWorlds.Generation.CaveEntrances.Reader",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceReaderTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	for (const EMeshingMode Meshing : BothMeshings)
	{
		PushContext(MeshingName(Meshing));
		ON_SCOPE_EXIT { PopContext(); };
		FStoreWorld S(MakeMeshedEntranceWorld(Meshing));
		if (!S.Store.IsValid())
		{
			AddError(TEXT("the entrance world makes no store"));
			return false;
		}
		const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
		StoreAll(*S.Store, Cells);
		const FSiteList Tunnels = FirstSites(Cells, 10);
		if (Tunnels.Num() < 10)
		{
			AddError(FString::Printf(TEXT("vacuous: %d tunnels in the window"), Tunnels.Num()));
			return false;
		}
		const FGrid Grid(S.Config());
		const double R = S.R();
		const double V = S.V();
		const int32 Raise = S.Store->GetHeadroomVoxels();

		// 2,000 points within R + 3V of the tunnels' axes, seeded; each read at its nearest voxel
		FRandomStream Random(9182);
		TArray<FIntVector> Points;
		TSet<FIntVector> Set;
		for (int32 Index = 0; Index < 2000; ++Index)
		{
			const FVoxelCaveEntranceSite& Site = *Tunnels[Index % Tunnels.Num()];
			const int32 Segment = Random.RandRange(0, Site.Points.Num() - 2);
			const FVector OnAxis = FMath::Lerp(Site.Points[Segment], Site.Points[Segment + 1], static_cast<double>(Random.FRand()));
			const FVector Point = OnAxis + Random.GetUnitVector() * (Random.FRand() * (R + 3.0 * V));
			const FIntVector Global = Grid.Nearest(Point);
			Points.Add(Global);
			Set.Add(Grid.ChunkOfVoxel(Global));
		}
		FChunks With;
		FChunks Without;
		GeneratePairs(S, S.Store, S.Context, Set.Array(), With, Without);
		const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
		const IVoxelWorldMode& Mode = *S.Context.WorldMode;
		const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(S.Config());

		FFailures Failures(*this);
		int32 Compared = 0;
		int32 NearWall = 0;
		int32 NearThreshold = 0;
		int32 InTube = 0;
		int32 RaisedOnly = 0;
		int32 Today = 0;
		for (const FIntVector& Global : Points)
		{
			const FIntVector Chunk = Grid.ChunkOfVoxel(Global);
			const FIntVector Local = Global - Chunk * Grid.ChunkSize;
			const FVector P = Grid.Position(Chunk, Local);
			const FVoxelData& A = With[Chunk][Grid.Index(Local)];
			const FVoxelData& B = Without[Chunk][Grid.Index(Local)];

			// Without the store: the function as it was (the argument left out), solid where the chunk without the store is
			const FVoxelData Plain = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, S.V(), S.Context.Noise, nullptr, S.Context.Caves, Water, S.Context.bEnableBiomes, 0);
			const FVoxelData NoStore = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, S.V(), S.Context.Noise, nullptr, S.Context.Caves, Water, S.Context.bEnableBiomes, 0,
				nullptr, 0.0f, nullptr);
			Today += FMemory::Memcmp(&Plain, &NoStore, sizeof(FVoxelData)) == 0 ? 1 : 0;

			const FSiteList Near = SitesNear(All, FBox(P, P), (3.0 + Raise) * V);
			const double Distance = RaisedAxisDistance(Near, P, 3.0 * V, Raise, V) - R;
			if (FMath::Abs(Distance) < 0.5 * V)
			{
				++NearWall;
				continue;
			}
			// Away from the threshold's own rounding, as the other readers' tests compare
			if (FMath::Abs(static_cast<int32>(A.Density) - static_cast<int32>(VOXEL_SURFACE_THRESHOLD)) <= 6
				|| FMath::Abs(static_cast<int32>(B.Density) - static_cast<int32>(VOXEL_SURFACE_THRESHOLD)) <= 6)
			{
				++NearThreshold;
				continue;
			}
			++Compared;
			InTube += Distance < 0.0 ? 1 : 0;
			// Open in the chunk by the headroom alone: rock without the tunnels, air with them, half a voxel or more off the tube
			RaisedOnly += B.IsSolid() && !A.IsSolid() && AxisDistance(Near, P, 3.0 * V) - R > 0.5 * V ? 1 : 0;
			const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, S.V(), S.Context.Noise, nullptr, S.Context.Caves, Water, S.Context.bEnableBiomes, 0,
				nullptr, 0.0f, S.Store.Get());
			Failures.Expect(Read.IsSolid() == A.IsSolid(), FString::Printf(TEXT("voxel %s, %.1f from the tube: the reader with the store is solid %d, the chunk %d"),
				*Global.ToString(), Distance, Read.IsSolid(), A.IsSolid()));
			Failures.Expect(NoStore.IsSolid() == B.IsSolid(), FString::Printf(TEXT("voxel %s, %.1f from the tube: the reader without the store is solid %d, the chunk without it %d"),
				*Global.ToString(), Distance, NoStore.IsSolid(), B.IsSolid()));
		}
		AddInfo(FString::Printf(TEXT("Reader: %d points near %d tunnels; %d compared (%d inside a tube, %d opened by the headroom alone), %d within half a voxel of a wall and %d at the threshold left out; %d of %d read without the store as the function's own default"),
			Points.Num(), Tunnels.Num(), Compared, InTube, RaisedOnly, NearWall, NearThreshold, Today, Points.Num()));
		TestTrue(TEXT("points inside the tubes were compared"), InTube > 0);
		TestEqual(TEXT("the headroom opens points over the tubes on a block world alone"), RaisedOnly > 0, Meshing == EMeshingMode::Cubic);
		TestEqual(TEXT("without the store the reader is the function as it was"), Today, Points.Num());
		TestEqual(TEXT("points where the reader and the chunk differ"), Failures.Count, 0);
	}
	return true;
}

namespace VoxelCaveEntranceHeadroomRowsUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/**
	 * The rows as the store's rule gives them, written apart from FVoxelChunkEntranceSegments: with no raise, what every
	 * world's rows were before a block world had headroom.
	 * @param Raise The voxels each segment is copied upward
	 */
	TArray<FVector4f> ExpectedRows(const FVoxelCaveEntrances& Store, const FVector& Origin, const FBox& Box, int32 Raise)
	{
		TArray<FVector4f> Rows;
		TArray<FIntPoint> InReach;
		Store.GetCellsInReach(Box, InReach);
		const double V = Store.GetVoxelSize();
		const double R = 0.5 * Store.GetSettings().Width;
		for (const FIntPoint& Coord : InReach)
		{
			const TSharedPtr<const FVoxelCaveEntranceCell> Cell = Store.FindCell(Coord);
			for (int32 Index = 0; Cell.IsValid() && Cell->bHasSite && Index + 1 < Cell->Site.Points.Num(); ++Index)
			{
				const FVector& A = Cell->Site.Points[Index];
				const FVector& B = Cell->Site.Points[Index + 1];
				FBox Segment = FBox(A.ComponentMin(B), A.ComponentMax(B)).ExpandBy(R + 2.0 * V);
				Segment.Max.Z += Raise * V;
				if (!Segment.Intersect(Box))
				{
					continue;
				}
				for (int32 Copy = 0; Copy <= Raise; ++Copy)
				{
					const FVector Up(0.0, 0.0, Copy * V);
					Rows.Add(FVector4f(FVector3f(A + Up - Origin), static_cast<float>(R)));
					Rows.Add(FVector4f(FVector3f(B + Up - Origin), 0.0f));
				}
			}
		}
		return Rows;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceHeadroomRowsTest,
	"VoxelWorlds.Generation.CaveEntrances.HeadroomRows",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceHeadroomRowsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceHeadroomRowsUtil;

	// The raise in voxels, and its bound: under the cover the rule tests a step's column with
	const TPair<float, int32> Raises[] = { { 50.0f, 3 }, { 75.0f, 2 }, { 100.0f, 2 }, { 200.0f, 1 }, { 500.0f, 1 }, { 600.0f, 0 }, { 1000.0f, 0 },
		{ 0.0f, 0 }, { -75.0f, 0 } };
	for (const TPair<float, int32>& Raise : Raises)
	{
		const int32 Voxels = VoxelCaveEntranceRules::BlockHeadroomVoxels(Raise.Key);
		TestEqual(FString::Printf(TEXT("the headroom at a voxel of %.0f"), Raise.Key), Voxels, Raise.Value);
		TestTrue(FString::Printf(TEXT("... is at most ShallowCover at %.0f"), Raise.Key), Voxels * Raise.Key <= VoxelCaveEntranceRules::ShallowCover);
	}

	FStoreWorld Smooth(MakeMeshedEntranceWorld(EMeshingMode::DualContouring));
	FStoreWorld Block(MakeMeshedEntranceWorld(EMeshingMode::Cubic));
	if (!Smooth.Store.IsValid() || !Block.Store.IsValid())
	{
		AddError(TEXT("an entrance world makes no store"));
		return false;
	}
	const TSharedPtr<FVoxelCaveEntrances> Tube = FVoxelCaveEntrances::Create(Block.Config(), 0);
	constexpr int32 K = 2;
	TestEqual(TEXT("a smooth world's store has no headroom"), Smooth.Store->GetHeadroomVoxels(), 0);
	TestEqual(TEXT("a block world's store has its voxel size's"), Block.Store->GetHeadroomVoxels(), K);
	TestEqual(TEXT("a store made with no headroom has none"), Tube->GetHeadroomVoxels(), 0);
	TestEqual(TEXT("a headroom under 0 is none"), FVoxelCaveEntrances::Create(Block.Config(), -3)->GetHeadroomVoxels(), 0);

	// The same cells in the three stores
	const TArray<FCellRef> Cells = MainWindowCells(*this, Smooth.Context);
	for (const FVoxelCaveEntrances* Store : { Smooth.Store.Get(), Block.Store.Get(), Tube.Get() })
	{
		StoreAll(*Store, Cells);
	}
	const FSiteList Sites = FirstSites(Cells, MinSites);
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}

	// The chunks along the tunnels and over them: the smooth rows are the segments' own, the block rows those with the copies
	const FGrid Grid(Smooth.Config());
	const double V = Smooth.V();
	const double R = Smooth.R();
	TSet<FIntVector> Chunks;
	for (const FVoxelCaveEntranceSite* Site : Sites)
	{
		AddChunksAlong(*Site, Grid, R + (2.0 + K) * V, Chunks);
	}
	int32 SmoothSegments = 0;
	int32 BlockSegments = 0;
	int32 SmoothDiffer = 0;
	int32 TubeDiffer = 0;
	int32 BlockDiffer = 0;
	for (const FIntVector& Chunk : Chunks)
	{
		const FBox Box = Grid.ChunkBox(Chunk);
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::BuildForBox(*Smooth.Store, Box.Min, Box, Rows);
		SmoothSegments += Rows.Num();
		SmoothDiffer += Rows.Data == ExpectedRows(*Smooth.Store, Box.Min, Box, 0) ? 0 : 1;
		FVoxelChunkEntranceSegments TubeRows;
		FVoxelChunkEntranceSegments::BuildForBox(*Tube, Box.Min, Box, TubeRows);
		TubeDiffer += TubeRows.Data == Rows.Data ? 0 : 1;
		FVoxelChunkEntranceSegments BlockRows;
		FVoxelChunkEntranceSegments::BuildForBox(*Block.Store, Box.Min, Box, BlockRows);
		BlockSegments += BlockRows.Num();
		BlockDiffer += BlockRows.Data == ExpectedRows(*Block.Store, Box.Min, Box, K) ? 0 : 1;
	}
	TestTrue(TEXT("the chunks have rows"), SmoothSegments > 0);
	TestEqual(TEXT("chunks whose smooth rows are not the segments' own, bit for bit"), SmoothDiffer, 0);
	TestEqual(TEXT("chunks whose block rows with no headroom are not the smooth world's"), TubeDiffer, 0);
	TestEqual(TEXT("chunks whose block rows are not the segments and their raised copies"), BlockDiffer, 0);

	// A box about a whole tunnel keeps the same segments with the headroom and without it: k + 1 times the rows. A box a
	// voxel past the tube's own reach (its top and two voxels) has rows with the headroom alone, and one past the raised
	// reach has none
	int32 CountDiffer = 0;
	int32 OverMissing = 0;
	int32 OverWithout = 0;
	int32 Past = 0;
	for (const FVoxelCaveEntranceSite* Site : Sites)
	{
		const FBox Whole = Site->Bounds.ExpandBy(FVector(0.0, 0.0, 10.0 * V));
		FVoxelChunkEntranceSegments Rows;
		FVoxelChunkEntranceSegments::BuildForBox(*Smooth.Store, Whole.Min, Whole, Rows);
		FVoxelChunkEntranceSegments BlockRows;
		FVoxelChunkEntranceSegments::BuildForBox(*Block.Store, Whole.Min, Whole, BlockRows);
		CountDiffer += Rows.Num() > 0 && BlockRows.Num() == (K + 1) * Rows.Num() ? 0 : 1;

		const FVector Top(Site->Bounds.GetCenter().X, Site->Bounds.GetCenter().Y, Site->Bounds.Max.Z);
		const FVector Half(0.5 * Site->Bounds.GetSize().X, 0.5 * Site->Bounds.GetSize().Y, 0.1 * V);
		const FBox Over = FBox::BuildAABB(Top + FVector(0.0, 0.0, 3.0 * V), Half);
		const FBox PastRaised = FBox::BuildAABB(Top + FVector(0.0, 0.0, (3.0 + K) * V), Half);
		FVoxelChunkEntranceSegments::BuildForBox(*Smooth.Store, Over.Min, Over, Rows);
		OverWithout += Rows.Num();
		FVoxelChunkEntranceSegments::BuildForBox(*Block.Store, Over.Min, Over, BlockRows);
		OverMissing += BlockRows.Num() > 0 ? 0 : 1;
		FVoxelChunkEntranceSegments::BuildForBox(*Block.Store, PastRaised.Min, PastRaised, BlockRows);
		Past += BlockRows.Num();
	}
	AddInfo(FString::Printf(TEXT("HeadroomRows: %d sites, %d chunks; %d smooth segments, %d block segments"), Sites.Num(), Chunks.Num(), SmoothSegments, BlockSegments));
	TestEqual(TEXT("tunnels whose block rows are not k + 1 times the smooth rows"), CountDiffer, 0);
	TestEqual(TEXT("smooth rows a voxel past a tube's reach"), OverWithout, 0);
	TestEqual(TEXT("tunnels with no block row there"), OverMissing, 0);
	TestEqual(TEXT("block rows a voxel past the raised reach"), Past, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceOffTest,
	"VoxelWorlds.Generation.CaveEntrances.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	// The chunks along three tunnels of the window, where a store with sites would carve
	const TArray<FCellRef> Cells = MainWindowCells(*this, S.Context);
	const FSiteList Sites = FirstSites(Cells, 3);
	if (Sites.Num() < 3)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	const FGrid Grid(S.Config());
	TSet<FIntVector> Set;
	for (const FVoxelCaveEntranceSite* Site : Sites)
	{
		AddChunksAlong(*Site, Grid, S.R() + 2.0 * S.V(), Set);
	}
	const TArray<FIntVector> Coords = Set.Array();

	// A store whose cells come from a probability of 0: every cell in reach stored, none with a site
	FVoxelCaveEntranceContext Empty = S.Context;
	Empty.Settings.Probability = 0.0f;
	FChunks With;
	FChunks Without;
	GeneratePairs(S, S.Store, Empty, Coords, With, Without);
	int32 Differ = 0;
	int32 Rows = 0;
	for (const FIntVector& Coord : Coords)
	{
		FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coord);
		Request.CaveEntrances = S.Store;
		TestTrue(FString::Printf(TEXT("chunk %s: its cells are stored"), *Coord.ToString()), S.Store->AreCellsReady(Grid.ChunkBox(Coord)));
		FVoxelChunkEntranceSegments Segments;
		FVoxelChunkEntranceSegments::Build(Request, Segments);
		Rows += Segments.Num();
		const TArray<FVoxelData>& A = With[Coord];
		const TArray<FVoxelData>& B = Without[Coord];
		Differ += (A.Num() != B.Num() || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) != 0) ? 1 : 0;
	}
	TArray<FVoxelCaveEntranceSite> Listed;
	S.Store->ListSites(FBox2D(FVector2D(-1.0e12), FVector2D(1.0e12)), Listed);
	AddInfo(FString::Printf(TEXT("Off: %d chunks along %d tunnels; %d cells stored, %d sites, %d rows; %d chunks differ"), Coords.Num(), Sites.Num(), S.Store->NumCells(),
		Listed.Num(), Rows, Differ));
	TestTrue(TEXT("cells were stored"), S.Store->NumCells() > 0);
	TestEqual(TEXT("no stored cell has a site"), Listed.Num(), 0);
	TestEqual(TEXT("no chunk has a row"), Rows, 0);
	TestEqual(TEXT("chunks that differ from the chunk with no store, in any byte"), Differ, 0);

	// A request with no store builds no row
	FVoxelChunkEntranceSegments None;
	FVoxelChunkEntranceSegments::Build(MakeWorldRequest(S.Config(), Coords[0]), None);
	TestEqual(TEXT("a request with no store has no row"), None.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceTimingTest,
	"VoxelWorlds.Generation.CaveEntrances.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	constexpr int32 ChunkCount = 64;
	constexpr int32 Passes = 5;
	constexpr int32 ReaderPoints = 10000;

	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const FGrid Grid(S.Config());
	const double R = S.R();
	const double V = S.V();

	/** The median of a list of values (the upper middle for an even count) */
	auto Median = [](TArray<double> Values)
	{
		Values.Sort();
		return Values.Num() > 0 ? Values[Values.Num() / 2] : 0.0;
	};

	// The window's cells, stored (the rule's caches of the world warm as they are computed)
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
	StoreAll(*S.Store, Cells);
	const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
	if (All.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), All.Num()));
		return false;
	}

	// ComputeCell over 100 cells of the window's middle, one at a time on this thread, computed again (the rule is pure); at
	// the settings' headings, then at 1 and 3 (D246's cost)
	for (const int32 Headings : { S.Context.Settings.Headings, 1, 3 })
	{
		FVoxelCaveEntranceContext Timed = S.Context;
		Timed.Settings.Headings = Headings;
		TArray<double> CellMs;
		int32 WithSite = 0;
		for (int32 Index = 0; Index < 100; ++Index)
		{
			const FIntPoint Cell(-5 + Index % 10, -5 + Index / 10);
			const double Start = FPlatformTime::Seconds();
			const TSharedRef<const FVoxelCaveEntranceCell> Result = FVoxelCaveEntrances::ComputeCell(Timed, Cell);
			CellMs.Add(1000.0 * (FPlatformTime::Seconds() - Start));
			WithSite += Result->bHasSite ? 1 : 0;
		}
		CellMs.Sort();
		AddInfo(FString::Printf(TEXT("[EntranceTiming] compute_cell cells=100 sites=%d candidates=%d median_ms=%.3f p90_ms=%.3f max_ms=%.3f headings=%d"),
			WithSite, Timed.Settings.Candidates, CellMs[50], CellMs[90], CellMs.Last(), Headings));
	}

	// The pocket refusal's cost (D247): the same 100 cells without it (pockets=0) and with it (pockets=1), alternated in
	// pairs in this process with the flag set on every run, the order flipped each pair; the first pair discarded, eight kept
	{
		constexpr int32 Pairs = 9;
		const auto TimeCells = [&S](bool bRefuse, TArray<double>& OutMs)
		{
			FVoxelCaveEntranceContext Timed = S.Context;
			Timed.bRefusePockets = bRefuse;
			OutMs.Reset();
			int32 WithSite = 0;
			for (int32 Index = 0; Index < 100; ++Index)
			{
				const FIntPoint Cell(-5 + Index % 10, -5 + Index / 10);
				const double Start = FPlatformTime::Seconds();
				const TSharedRef<const FVoxelCaveEntranceCell> Result = FVoxelCaveEntrances::ComputeCell(Timed, Cell);
				OutMs.Add(1000.0 * (FPlatformTime::Seconds() - Start));
				WithSite += Result->bHasSite ? 1 : 0;
			}
			return WithSite;
		};
		TArray<double> AllMs[2];
		TArray<double> PairMedians[2];
		int32 SitesBy[2] = {};
		for (int32 Pair = 0; Pair < Pairs; ++Pair)
		{
			double Medians[2] = {};
			for (int32 Run = 0; Run < 2; ++Run)
			{
				const int32 Arm = (Pair % 2 == 0) ? Run : 1 - Run;
				TArray<double> Ms;
				SitesBy[Arm] = TimeCells(Arm == 1, Ms);
				Medians[Arm] = Median(Ms);
				if (Pair > 0)
				{
					AllMs[Arm].Append(Ms);
				}
			}
			if (Pair > 0)
			{
				PairMedians[0].Add(Medians[0]);
				PairMedians[1].Add(Medians[1]);
				AddInfo(FString::Printf(TEXT("[EntranceTiming] compute_cell_pair pair=%d first=pockets=%d median_ms_pockets0=%.3f median_ms_pockets1=%.3f"), Pair,
					Pair % 2 == 0 ? 0 : 1, Medians[0], Medians[1]));
			}
		}
		// The cells whose site's candidate needed more than one pocket check: its deepest arrival is a pocket
		FVoxelCaveEntranceContext On = S.Context;
		On.bRefusePockets = true;
		int32 MultiCheck = 0;
		for (int32 Index = 0; Index < 100; ++Index)
		{
			const FIntPoint Cell(-5 + Index % 10, -5 + Index / 10);
			const TSharedRef<const FVoxelCaveEntranceCell> Result = FVoxelCaveEntrances::ComputeCell(On, Cell);
			if (!Result->bHasSite)
			{
				continue;
			}
			bool bAny = false;
			FVoxelCaveEntranceSite Deepest;
			for (int32 Heading = 0; Heading < FMath::Max(On.Settings.Headings, 1); ++Heading)
			{
				FVoxelCaveEntranceSite Tried;
				if (FVoxelCaveEntrances::WalkCandidate(On, Cell, Result->Site.Candidate, Heading, Tried) == EVoxelCaveEntranceReject::None
					&& (!bAny || Tried.ArrivalDepth > Deepest.ArrivalDepth))
				{
					Deepest = Tried;
					bAny = true;
				}
			}
			MultiCheck += bAny && FVoxelCaveEntrances::IsPocket(On, Deepest) == EVoxelCaveEntrancePocket::Pocket ? 1 : 0;
		}
		for (int32 Arm = 0; Arm < 2; ++Arm)
		{
			AllMs[Arm].Sort();
			AddInfo(FString::Printf(TEXT("[EntranceTiming] compute_cell cells=100 sites=%d candidates=%d pockets=%d pairs=%d median_ms=%.3f p90_ms=%.3f max_ms=%.3f pooled_median_ms=%.3f headings=%d"),
				SitesBy[Arm], S.Context.Settings.Candidates, Arm, PairMedians[Arm].Num(), Median(PairMedians[Arm]), AllMs[Arm][(AllMs[Arm].Num() * 9) / 10], AllMs[Arm].Last(),
				Median(AllMs[Arm]), S.Context.Settings.Headings));
		}
		const double Base = Median(PairMedians[0]);
		AddInfo(FString::Printf(TEXT("[EntranceTiming] compute_cell_pockets ratio=%.3f multi_check_sites=%d"), Base > 0.0 ? Median(PairMedians[1]) / Base : 0.0, MultiCheck));
	}

	// 64 chunks a tunnel's axis passes through and 64 surface chunks no tunnel reaches (MakeTimingChunks)
	TArray<FIntVector> Crossed;
	TArray<FIntVector> Unreached;
	if (!MakeTimingChunks(S, All, ChunkCount, ChunkCount, Crossed, Unreached))
	{
		AddError(FString::Printf(TEXT("vacuous: %d crossed chunks and %d chunks no tunnel reaches, %d of each wanted"), Crossed.Num(), Unreached.Num(), ChunkCount));
		return false;
	}

	// A set's chunks: generated once without and with the store (the warm pass, whose voxels are compared), then
	// Passes timed passes on this thread, each chunk without and with the store in turn (the first of the two
	// alternating by chunk); a pass's milliseconds a chunk, the median pass logged with the passes' spread
	auto TimeSet = [&](const TCHAR* Label, const TArray<FIntVector>& Coords, int32& OutDiffer, int32& OutRows)
	{
		OutDiffer = 0;
		OutRows = 0;
		bool bGenerated = true;
		for (const FIntVector& Coord : Coords)
		{
			EnsureCells(S.Context, *S.Store, Grid.ChunkBox(Coord));
			FVoxelNoiseGenerationRequest Without = MakeWorldRequest(S.Config(), Coord);
			FVoxelNoiseGenerationRequest With = Without;
			With.CaveEntrances = S.Store;
			FVoxelChunkEntranceSegments Segments;
			FVoxelChunkEntranceSegments::Build(With, Segments);
			OutRows += Segments.Num();
			TArray<FVoxelData> A;
			TArray<FVoxelData> B;
			bGenerated &= S.Generator.GenerateChunkCPU(Without, A);
			bGenerated &= S.Generator.GenerateChunkCPU(With, B);
			OutDiffer += (A.Num() != B.Num() || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) != 0) ? 1 : 0;
		}
		TArray<double> PassWithout;
		TArray<double> PassWith;
		for (int32 Pass = 0; Pass < Passes; ++Pass)
		{
			double SecondsWithout = 0.0;
			double SecondsWith = 0.0;
			for (int32 Index = 0; Index < Coords.Num(); ++Index)
			{
				FVoxelNoiseGenerationRequest Without = MakeWorldRequest(S.Config(), Coords[Index]);
				FVoxelNoiseGenerationRequest With = Without;
				With.CaveEntrances = S.Store;
				for (int32 Turn = 0; Turn < 2; ++Turn)
				{
					const bool bWith = ((Index + Pass) & 1) == Turn;
					TArray<FVoxelData> Voxels;
					const double Start = FPlatformTime::Seconds();
					bGenerated &= S.Generator.GenerateChunkCPU(bWith ? With : Without, Voxels);
					(bWith ? SecondsWith : SecondsWithout) += FPlatformTime::Seconds() - Start;
				}
			}
			PassWithout.Add(1000.0 * SecondsWithout / Coords.Num());
			PassWith.Add(1000.0 * SecondsWith / Coords.Num());
		}
		TestTrue(FString::Printf(TEXT("%s: every chunk generated"), Label), bGenerated);
		const double MedianWithout = Median(PassWithout);
		const double MedianWith = Median(PassWith);
		auto JoinPasses = [](const TArray<double>& Values)
		{
			FString Out;
			for (const double Value : Values)
			{
				Out += FString::Printf(TEXT("%s%.3f"), Out.IsEmpty() ? TEXT("") : TEXT("/"), Value);
			}
			return Out;
		};
		AddInfo(FString::Printf(TEXT("[EntranceTiming] %s chunks=%d rows=%d differ=%d without_ms=%.3f with_ms=%.3f change=%+.2f%% passes_without=%s passes_with=%s"),
			Label, Coords.Num(), OutRows, OutDiffer, MedianWithout, MedianWith, MedianWithout > 0.0 ? 100.0 * (MedianWith / MedianWithout - 1.0) : 0.0,
			*JoinPasses(PassWithout), *JoinPasses(PassWith)));
	};
	int32 CrossedDiffer = 0;
	int32 CrossedRows = 0;
	TimeSet(TEXT("crossed"), Crossed, CrossedDiffer, CrossedRows);
	int32 UnreachedDiffer = 0;
	int32 UnreachedRows = 0;
	TimeSet(TEXT("unreached"), Unreached, UnreachedDiffer, UnreachedRows);

	// The block world twin's headroom (D435): the same crossed chunks with no store, with the tubes alone and with the
	// headroom, the same cells in both stores, the three arms' order turned by chunk and pass; the median pass's
	// milliseconds a chunk
	{
		FStoreWorld Blocks(MakeMeshedEntranceWorld(EMeshingMode::Cubic));
		const TSharedPtr<FVoxelCaveEntrances> Stores[3] = { nullptr, FVoxelCaveEntrances::Create(Blocks.Config(), 0), Blocks.Store };
		int32 Rows[3] = {};
		TArray<double> PassMs[3];
		bool bGenerated = true;
		for (const FIntVector& Coord : Crossed)
		{
			for (int32 Arm = 0; Arm < 3; ++Arm)
			{
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Blocks.Config(), Coord);
				Request.CaveEntrances = Stores[Arm];
				if (Stores[Arm].IsValid())
				{
					EnsureCells(Blocks.Context, *Stores[Arm], Grid.ChunkBox(Coord));
				}
				FVoxelChunkEntranceSegments Segments;
				FVoxelChunkEntranceSegments::Build(Request, Segments);
				Rows[Arm] += Segments.Num();
				TArray<FVoxelData> Voxels;
				bGenerated &= Blocks.Generator.GenerateChunkCPU(Request, Voxels);
			}
		}
		for (int32 Pass = 0; Pass < Passes; ++Pass)
		{
			double Seconds[3] = {};
			for (int32 Index = 0; Index < Crossed.Num(); ++Index)
			{
				for (int32 Turn = 0; Turn < 3; ++Turn)
				{
					const int32 Arm = (Index + Pass + Turn) % 3;
					FVoxelNoiseGenerationRequest Request = MakeWorldRequest(Blocks.Config(), Crossed[Index]);
					Request.CaveEntrances = Stores[Arm];
					TArray<FVoxelData> Voxels;
					const double Start = FPlatformTime::Seconds();
					bGenerated &= Blocks.Generator.GenerateChunkCPU(Request, Voxels);
					Seconds[Arm] += FPlatformTime::Seconds() - Start;
				}
			}
			for (int32 Arm = 0; Arm < 3; ++Arm)
			{
				PassMs[Arm].Add(1000.0 * Seconds[Arm] / Crossed.Num());
			}
		}
		TestTrue(TEXT("crossed_blocks: every chunk generated"), bGenerated);
		TestTrue(TEXT("crossed_blocks: the headroom adds rows"), Rows[2] > Rows[1] && Rows[1] > 0);
		const double Tube = Median(PassMs[1]);
		const double Raised = Median(PassMs[2]);
		AddInfo(FString::Printf(TEXT("[EntranceTiming] crossed_blocks chunks=%d headroom=%d rows_tube=%d rows_headroom=%d without_ms=%.3f tube_ms=%.3f headroom_ms=%.3f change=%+.2f%%"),
			Crossed.Num(), Blocks.Store->GetHeadroomVoxels(), Rows[1], Rows[2], Median(PassMs[0]), Tube, Raised, Tube > 0.0 ? 100.0 * (Raised / Tube - 1.0) : 0.0));
	}

	// The single-voxel reader (GenerateVoxelAt, as IsUnderGeneratedGround and scatter call it) a call, in microseconds:
	// ReaderPoints points within R + 3V of the tunnels' axes and as many far from every tunnel (no row in reach),
	// each read without and with the store in turn
	{
		const IVoxelWorldMode& Mode = *S.Context.WorldMode;
		const FVoxelWaterLevels Water = FVoxelWaterLevels::FromConfig(S.Config());
		const UVoxelCaveConfiguration* Caves = S.Context.Caves;
		FRandomStream Random(4417);
		TArray<const FVoxelCaveEntranceSite*> Tunnels;
		for (const FVoxelCaveEntranceSite& Site : All)
		{
			if (Site.Points.Num() >= 2)
			{
				Tunnels.Add(&Site);
			}
		}
		TArray<FVector> Near;
		for (int32 Index = 0; Index < ReaderPoints; ++Index)
		{
			const FVoxelCaveEntranceSite& Site = *Tunnels[Index % Tunnels.Num()];
			const int32 Segment = Random.RandRange(0, Site.Points.Num() - 2);
			const FVector OnAxis = FMath::Lerp(Site.Points[Segment], Site.Points[Segment + 1], static_cast<double>(Random.FRand()));
			Near.Add(OnAxis + Random.GetUnitVector() * (Random.FRand() * (R + 3.0 * V)));
		}
		TArray<FVector> Far;
		int32 Tries = 0;
		while (Far.Num() < ReaderPoints && Tries++ < 50 * ReaderPoints)
		{
			const double X = Random.FRandRange(-250000.0f, 250000.0f);
			const double Y = Random.FRandRange(-250000.0f, 250000.0f);
			const FVector P(X, Y, HeightAt(S.Context, X, Y) + Random.FRandRange(-3000.0f, 1000.0f));
			bool bNear = false;
			for (const FVoxelCaveEntranceSite& Site : All)
			{
				if (Site.Bounds.ExpandBy(3.0 * V).IsInsideOrOn(P))
				{
					bNear = true;
					break;
				}
			}
			if (!bNear)
			{
				Far.Add(P);
			}
		}
		auto TimeReader = [&](const TCHAR* Label, const TArray<FVector>& Points)
		{
			TArray<double> Without;
			TArray<double> With;
			int32 Differ = 0;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				bool bSolid[2] = {};
				for (int32 Turn = 0; Turn < 2; ++Turn)
				{
					const bool bWith = (Index & 1) == Turn;
					const uint64 Start = FPlatformTime::Cycles64();
					const FVoxelData Voxel = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, Points[Index], S.V(), S.Context.Noise, nullptr, Caves, Water,
						S.Context.bEnableBiomes, -1, nullptr, 0.0f, bWith ? S.Store.Get() : nullptr);
					const double Us = 1.0e6 * FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Start);
					(bWith ? With : Without).Add(Us);
					bSolid[bWith ? 1 : 0] = Voxel.IsSolid();
				}
				Differ += bSolid[0] != bSolid[1] ? 1 : 0;
			}
			// The median is read at the timer's resolution (a tenth of a microsecond here); the mean is not
			auto Mean = [](const TArray<double>& Values)
			{
				double Sum = 0.0;
				for (const double Value : Values)
				{
					Sum += Value;
				}
				return Values.Num() > 0 ? Sum / Values.Num() : 0.0;
			};
			const double MedianWithout = Median(Without);
			const double MedianWith = Median(With);
			const double MeanWithout = Mean(Without);
			const double MeanWith = Mean(With);
			AddInfo(FString::Printf(TEXT("[EntranceTiming] reader_%s points=%d solid_differ=%d without_us=%.3f with_us=%.3f mean_without_us=%.3f mean_with_us=%.3f mean_change=%+.2f%%"),
				Label, Points.Num(), Differ, MedianWithout, MedianWith, MeanWithout, MeanWith, MeanWithout > 0.0 ? 100.0 * (MeanWith / MeanWithout - 1.0) : 0.0));
		};
		TimeReader(TEXT("near"), Near);
		TimeReader(TEXT("far"), Far);
		TestEqual(TEXT("points far from every tunnel found"), Far.Num(), ReaderPoints);
	}

	TestTrue(FString::Printf(TEXT("the crossed chunks with the store differ from those without (%d of %d differ)"), CrossedDiffer, Crossed.Num()), CrossedDiffer > 0);
	TestEqual(TEXT("chunks no tunnel reaches that differ with the store"), UnreachedDiffer, 0);
	TestEqual(TEXT("rows in the chunks no tunnel reaches"), UnreachedRows, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceChunkHashTest,
	"VoxelWorlds.Generation.CaveEntrances.ChunkHash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceChunkHashTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	constexpr int32 CrossedCount = 64;
	constexpr int32 UnreachedCount = 8;

	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	// The timing fixture: the window's cells stored, its crossed chunks and the first of its chunks no tunnel reaches
	StoreAll(*S.Store, MainWindowCells(*this, S.Context));
	const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
	if (All.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), All.Num()));
		return false;
	}
	TArray<FIntVector> Crossed;
	TArray<FIntVector> Unreached;
	if (!MakeTimingChunks(S, All, CrossedCount, UnreachedCount, Crossed, Unreached))
	{
		AddError(FString::Printf(TEXT("vacuous: %d crossed chunks and %d chunks no tunnel reaches, %d and %d wanted"), Crossed.Num(), Unreached.Num(),
			CrossedCount, UnreachedCount));
		return false;
	}
	TArray<FIntVector> Coords = Crossed;
	Coords.Append(Unreached);

	// Each chunk with the store, in parallel; the crossed chunks a second time, to compare
	auto Generate = [&S](const TArray<FIntVector>& List, TArray<TArray<FVoxelData>>& Out)
	{
		Out.Reset();
		Out.SetNum(List.Num());
		TArray<bool> Generated;
		Generated.Init(false, List.Num());
		ParallelFor(List.Num(), [&](int32 Index)
		{
			FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), List[Index]);
			Request.CaveEntrances = S.Store;
			Generated[Index] = S.Generator.GenerateChunkCPU(Request, Out[Index]);
		}, EParallelForFlags::Unbalanced);
		return !Generated.Contains(false);
	};
	TArray<TArray<FVoxelData>> First;
	TArray<TArray<FVoxelData>> Second;
	TestTrue(TEXT("every chunk generated"), Generate(Coords, First));
	TestTrue(TEXT("every crossed chunk generated again"), Generate(Crossed, Second));

	// The CRC32 over every chunk's voxel bytes in the list's order, and the rows each chunk's request builds
	uint32 Crc = 0;
	int32 Rows = 0;
	int32 CrossedWithoutRows = 0;
	for (int32 Index = 0; Index < Coords.Num(); ++Index)
	{
		Crc = FCrc::MemCrc32(First[Index].GetData(), First[Index].Num() * sizeof(FVoxelData), Crc);
		FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coords[Index]);
		Request.CaveEntrances = S.Store;
		FVoxelChunkEntranceSegments Segments;
		FVoxelChunkEntranceSegments::Build(Request, Segments);
		Rows += Segments.Num();
		CrossedWithoutRows += (Index < Crossed.Num() && Segments.Num() == 0) ? 1 : 0;
	}
	int32 Differ = 0;
	for (int32 Index = 0; Index < Crossed.Num(); ++Index)
	{
		const TArray<FVoxelData>& A = First[Index];
		const TArray<FVoxelData>& B = Second[Index];
		Differ += (A.Num() != B.Num() || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FVoxelData)) != 0) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("[EntranceHash] chunks=%d crossed=%d unreached=%d rows=%d crc=%08x"), Coords.Num(), Crossed.Num(), Unreached.Num(), Rows, Crc));
	TestEqual(TEXT("crossed chunks with no row"), CrossedWithoutRows, 0);
	TestEqual(TEXT("crossed chunks whose second generation differs from the first, in any byte"), Differ, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRowBoxesTest,
	"VoxelWorlds.Generation.CaveEntrances.RowBoxes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRowBoxesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	constexpr int32 CrossedCount = 64;
	constexpr int32 UnreachedCount = 8;
	constexpr int32 PointCount = 200000;

	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	StoreAll(*S.Store, MainWindowCells(*this, S.Context));
	const TArray<FVoxelCaveEntranceSite> All = AllSites(*S.Store);
	TArray<FIntVector> Crossed;
	TArray<FIntVector> Unreached;
	if (All.Num() < MinSites || !MakeTimingChunks(S, All, CrossedCount, UnreachedCount, Crossed, Unreached))
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites, %d crossed chunks, %d chunks no tunnel reaches"), All.Num(), Crossed.Num(), Unreached.Num()));
		return false;
	}
	TArray<FIntVector> Coords = Crossed;
	Coords.Append(Unreached);

	const float V = S.V();
	const float Cap = 2.0f * V;
	FFailures Failures(*this);
	int64 Pairs = 0;
	int64 Skipped = 0;
	int32 Compared = 0;
	int32 Near = 0;

	// The carve's values (the distance under two voxels) of DistanceAt against every row's; the pairs the boxes skip counted
	auto Check = [&](const FVoxelChunkEntranceSegments& Rows, const FVector3f& P, const TCHAR* Label)
	{
		const float Fast = FMath::Min(Rows.DistanceAt(P), Cap);
		const float Slow = FMath::Min(Rows.DistanceAtAllRows(P), Cap);
		++Compared;
		Near += Slow < Cap ? 1 : 0;
		if (Fast != Slow)
		{
			Failures.Add(FString::Printf(TEXT("%s: point %s, DistanceAt %.6f, every row %.6f"), Label, *P.ToString(), Fast, Slow));
		}
		if (Rows.Boxes.Num() == Rows.Num())
		{
			for (const FBox3f& Box : Rows.Boxes)
			{
				++Pairs;
				Skipped += Box.IsInsideOrOn(P) ? 0 : 1;
			}
		}
	};

	// A box's 8 corners and 6 face centres, each exactly there and one float step either way on every axis
	auto CheckBoxEdges = [&](const FVoxelChunkEntranceSegments& Rows, const FBox3f& Box, const TCHAR* Label)
	{
		const FVector3f Centre = Box.GetCenter();
		TArray<FVector3f> Points;
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			Points.Add(FVector3f((Corner & 1) ? Box.Max.X : Box.Min.X, (Corner & 2) ? Box.Max.Y : Box.Min.Y, (Corner & 4) ? Box.Max.Z : Box.Min.Z));
		}
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			FVector3f Low = Centre;
			FVector3f High = Centre;
			Low[Axis] = Box.Min[Axis];
			High[Axis] = Box.Max[Axis];
			Points.Add(Low);
			Points.Add(High);
		}
		for (const FVector3f& P : Points)
		{
			Check(Rows, P, Label);
			for (int32 Sign = 0; Sign < 2; ++Sign)
			{
				const float Toward = Sign == 0 ? -MAX_flt : MAX_flt;
				Check(Rows, FVector3f(std::nextafter(P.X, Toward), std::nextafter(P.Y, Toward), std::nextafter(P.Z, Toward)), Label);
			}
		}
	};

	// A chunk's rows built by Build from the fixture's store: one box a segment
	TArray<FVoxelChunkEntranceSegments> ChunkRows;
	ChunkRows.SetNum(Coords.Num());
	int32 WithoutBoxes = 0;
	for (int32 Index = 0; Index < Coords.Num(); ++Index)
	{
		FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coords[Index]);
		Request.CaveEntrances = S.Store;
		FVoxelChunkEntranceSegments::Build(Request, ChunkRows[Index]);
		WithoutBoxes += ChunkRows[Index].Boxes.Num() == ChunkRows[Index].Num() ? 0 : 1;
	}
	TestEqual(TEXT("built rows without one box a segment"), WithoutBoxes, 0);

	// PointCount seeded points in the chunks' boxes grown by 4 voxels, relative to each chunk's origin
	{
		FRandomStream Random(9311);
		const float Low = -4.0f * V;
		const float High = static_cast<float>(FGrid(S.Config()).ChunkWorldSize()) + 4.0f * V;
		for (int32 Index = 0; Index < PointCount; ++Index)
		{
			const FVoxelChunkEntranceSegments& Rows = ChunkRows[Index % ChunkRows.Num()];
			Check(Rows, FVector3f(Random.FRandRange(Low, High), Random.FRandRange(Low, High), Random.FRandRange(Low, High)), TEXT("random"));
		}
	}
	// Every box's faces and corners in the first 8 crossed chunks
	for (int32 Index = 0; Index < 8; ++Index)
	{
		for (const FBox3f& Box : ChunkRows[Index].Boxes)
		{
			CheckBoxEdges(ChunkRows[Index], Box, TEXT("box edge"));
		}
	}

	// Hand-built rows: a segment of zero length and a pair of segments whose radii differ, with boxes filled and without
	{
		FVoxelChunkEntranceSegments Zero;
		Zero.Data = { FVector4f(100.0f, 200.0f, 300.0f, 150.0f), FVector4f(100.0f, 200.0f, 300.0f, 0.0f) };
		FVoxelChunkEntranceSegments Pair;
		Pair.Data = { FVector4f(0.0f, 0.0f, 0.0f, 250.0f), FVector4f(1000.0f, 0.0f, 0.0f, 0.0f),
			FVector4f(1000.0f, 0.0f, 0.0f, 60.0f), FVector4f(1500.0f, 600.0f, -200.0f, 0.0f) };
		FRandomStream Random(1723);
		for (FVoxelChunkEntranceSegments* Rows : { &Zero, &Pair })
		{
			// Without boxes DistanceAt is every row's distance, unclamped
			int32 Unequal = 0;
			TestEqual(TEXT("rows built by hand have no box"), Rows->Boxes.Num(), 0);
			for (int32 Index = 0; Index < 5000; ++Index)
			{
				const FVector3f P(Random.FRandRange(-800.0f, 2200.0f), Random.FRandRange(-800.0f, 1400.0f), Random.FRandRange(-1000.0f, 1100.0f));
				Unequal += Rows->DistanceAt(P) == Rows->DistanceAtAllRows(P) ? 0 : 1;
			}
			TestEqual(TEXT("rows without boxes: points where DistanceAt is not every row's distance"), Unequal, 0);

			Rows->FillBoxes(V);
			TestEqual(TEXT("filled boxes: one a segment"), Rows->Boxes.Num(), Rows->Num());
			for (int32 Index = 0; Index < 20000; ++Index)
			{
				const FVector3f P(Random.FRandRange(-800.0f, 2200.0f), Random.FRandRange(-800.0f, 1400.0f), Random.FRandRange(-1000.0f, 1100.0f));
				Check(*Rows, P, Rows == &Zero ? TEXT("zero length") : TEXT("radii differ"));
			}
			const TArray<FBox3f> Boxes = Rows->Boxes;
			for (const FBox3f& Box : Boxes)
			{
				CheckBoxEdges(*Rows, Box, Rows == &Zero ? TEXT("zero length edge") : TEXT("radii differ edge"));
			}
		}
		TestTrue(TEXT("a point inside the zero-length tube is inside"), Zero.DistanceAt(FVector3f(100.0f, 200.0f, 300.0f)) < 0.0f);
	}

	const double Share = Pairs > 0 ? 100.0 * static_cast<double>(Skipped) / static_cast<double>(Pairs) : 0.0;
	AddInfo(FString::Printf(TEXT("[EntranceRowBoxes] points=%d near=%d pairs=%lld skipped=%lld share=%.2f%% differ=%d"), Compared, Near, Pairs, Skipped, Share,
		Failures.Count));
	TestTrue(TEXT("points within two voxels of a tube were compared"), Near > 0);
	TestTrue(TEXT("the boxes skip some (point, segment) pairs"), Skipped > 0);
	TestEqual(TEXT("points where DistanceAt's carve value differs from every row's"), Failures.Count, 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
