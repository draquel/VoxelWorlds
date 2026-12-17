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
#include <cmath>
#include "IVoxelWorldMode.h"
#include "VoxelConditioningLine.h"
#include "VoxelGenerationTestRequests.h"
#include "VoxelCaveEntranceTestHelpers.h"
#include "VoxelRelief3D.h"
#include "VoxelSurfaceQuery.h"

// ---------------------------------------------------------------------------
// Cave entrances (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.6; D227, D241).
//
// - Generation.CaveEntrances.Settings: the defaults, Sanitized holding each value in its range, Describe empty when off
//   and the same for two settings that sanitise alike.
// - Generation.CaveEntrances.Fingerprint: the save fingerprint's term and the settings warnings.
// - Generation.CaveEntrances.Rules: every site of a window keeps the rule's invariants (its mouth's column, its walk's
//   geometry, its arrival in a cave, its place in the order); a lake, a line, a zone and a raised sea each drop a site's
//   candidate for their reason; a dense lattice and a relief world keep the invariants too.
// - Generation.CaveEntrances.ShallowSteps: every step of every site with less than 500 of cover passes the column rules,
//   probed on a 100 uu grid, beside a road and a lake.
// - Generation.CaveEntrances.Regions: a cell computed alone, after its neighbours, twice, on a worker and from a wider
//   gather gives the same result bit for bit.
// - Generation.CaveEntrances.Steepest: eight candidates put more sites on ground of 15 degrees or more than one, and a
//   site is the steepest valid candidate whose walk reached.
// - Generation.CaveEntrances.Candidate0: with one candidate a site's mouth is the first candidate's hashed point.
// - Generation.CaveEntrances.Floor: every site of the window, of the same window with the tube's sides probed and of the
//   relief world's, read again by FVoxelCaveEntrances::ProbeFloor (the single-voxel reader alone, a voxel of tolerance):
//   no opening in the tube's floor over the drop, no cave floor over the tube's by more than the drop and a voxel at a
//   centre arrival; the window holds sites that arrive through their floor and sites that arrive at their centre (D245).
//   "[EntranceFloor] ..." lines count them by kind and by heading, and the sites by what the reader's pocket fill found
//   (FVoxelCaveEntrances::IsPocket, as the survey counts them; logged, not failed: see ReachesCave): into a pocket, of each
//   kind; open; capped; and not_cave, those whose arrival's nearest voxel, where that fill starts, is not cave air (the
//   test's own read of that voxel must agree).
// - Generation.CaveEntrances.Headings: every cell of the window recomputed from FVoxelCaveEntrances::WalkCandidate on each
//   heading: the site is the deepest arriving heading of the first candidate in the order with any, the lower heading on
//   a tie, and the candidates before it carry NoFloor or their first heading's reject; the window computed again in the
//   reverse order gives the same cells; with one heading every site takes heading 0 (D246). Some site keeps a deeper
//   heading than its candidate's first arriving one (deeper_than_first in the line), so keeping the first would fail.
// - Generation.CaveEntrances.Carve: with the store on the request the CPU generator's chunks along 20 tunnels are air
//   well inside the tube, the chunk without the store in all four bytes well outside it, and open at the mouth.
// - Generation.CaveEntrances.ReachesCave: in the main window and the relief world's, every site's arrival (through the
//   floor, the cave's point under the opening) is cave air (the underground flag) without the tunnel, and with it a fill
//   from the arrival through the tube's air reaches cave air beyond the tube. Through the floor the arrival must also be
//   rock without the caves and air with them by the reader. A site of either kind whose fill finds no cave air beyond
//   R + 2V of the axis (a pocket) is counted and logged ([EntrancePockets], with FVoxelCaveEntrances::IsPocket's pockets of
//   each kind and its other states beside it), not failed: the drop's bound keeps a cave straight under an opening inside the tube's
//   footprint, a centre arrival can end in a cave no wider than the tube, and the design asks for a floor, not for a cave
//   that goes on. The pockets of both kinds stay under 5 % of each window's sites.
// - Generation.CaveEntrances.PocketStates: FVoxelCaveEntrances::IsPocket's four answers. The main window's open sites
//   asked again at a width of 1200 mostly stay open and none holds the cap (it grows with the tube); each pocket, filled
//   again by the test with no cap, reaches no cave air past R + 2V; an arrival in the open air over a mouth and one in
//   rock are not cave air; and an open site's arrival given a raster of lines filling a cube about it as its axis
//   reports capped.
// - Generation.CaveEntrances.Dry: under a sea level the test chooses (the most tunnels partly under it) the tube's voxels
//   carry no water after the fill, and the chunks without the store hold the water they held.
// - Generation.CaveEntrances.WallMaterial: with the cave wall override every solid voxel within 1.5 voxels of the tube
//   takes the wall material, at the mouth too, and a solid voxel past the band keeps its own; without it no material moves.
// - Generation.CaveEntrances.Border: at 10 segments crossing a chunk's face each chunk's facing layer is carved by the
//   tube's formula, and voxels well inside the tube are air on both sides.
// - Generation.CaveEntrances.Reader: the single-voxel reader with the store is solid where the chunk is, near 10 tunnels.
// - Generation.CaveEntrances.Off: a store whose cells in reach hold no site changes no byte of a chunk.
// - Generation.CaveEntrances.Timing: a measure, no time asserted. "[EntranceTiming] <case> ..." lines: the CPU generator's
//   milliseconds a chunk without and with the store on 64 chunks tunnels cross and on 64 surface chunks no tunnel reaches
//   (five passes, the median pass), ComputeCell's milliseconds over 100 cells, and the single-voxel reader's
//   microseconds a call without and with the store near tunnels and far from them. It asserts that the crossed chunks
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

	// On: the off string plus one term, after every other
	Caves->Entrances.bEnableEntrances = true;
	TestTrue(TEXT("a plane with caves applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	const FVoxelWorldFingerprint On = FVoxelWorldModeFactory::MakeFingerprint(*Config);
	TestTrue(TEXT("the shape is the off shape plus the term"), On.Shape.StartsWith(Off.Shape + TEXT(";CaveEntrances=2:")));
	const FString Digits = On.Shape.Mid(Off.Shape.Len() + FString(TEXT(";CaveEntrances=2:")).Len());
	TestEqual(TEXT("... and eight hex digits end it"), Digits.Len(), 8);
	bool bHex = true;
	for (const TCHAR Char : Digits)
	{
		bHex &= FChar::IsHexDigit(Char) && !FChar::IsLower(Char);
	}
	TestTrue(TEXT("... upper-case hex"), bHex);
	TestEqual(TEXT("the term is the one the world's own accessor gives"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=2:")) + Digits);
	TestFalse(TEXT("a save made without entrances is refused"), On.Matches(Off));
	TestEqual(TEXT("the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);
	TestEqual(TEXT("an applicable world has no warning"), CountWarnings(TEXT("")), 0);

	// A setting moves the digits; two settings that sanitise alike do not
	Caves->Entrances.Width = 800.0f;
	const FString Wider = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	TestNotEqual(TEXT("changing Width changes the digits"), Wider, FString(TEXT("CaveEntrances=2:")) + Digits);
	Caves->Entrances.Width = FVoxelCaveEntranceSettings().Width;
	Caves->Entrances.ArrivalDrop = 200.0f;
	TestNotEqual(TEXT("changing ArrivalDrop changes the digits"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=2:")) + Digits);
	Caves->Entrances.ArrivalDrop = FVoxelCaveEntranceSettings().ArrivalDrop;
	Caves->Entrances.Headings = 3;
	TestNotEqual(TEXT("changing Headings changes the digits"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=2:")) + Digits);
	Caves->Entrances.Headings = FVoxelCaveEntranceSettings().Headings;
	TestEqual(TEXT("... and restored, the term is back"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=2:")) + Digits);
	Caves->Entrances.Candidates = 99;
	const FString Many = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	Caves->Entrances.Candidates = 32;
	TestEqual(TEXT("a setting held to the same value gives the same term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), Many);
	Caves->Entrances.Candidates = FVoxelCaveEntranceSettings().Candidates;

	// A planet and a block world ignore them: no term, one warning each
	Config->WorldMode = EWorldMode::SphericalPlanet;
	TestFalse(TEXT("a planet does not apply"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("a planet has no term"), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("a planet has one warning"), CountWarnings(TEXT("a planet ignores them")), 1);
	TestEqual(TEXT("... and no other entrance warning"), CountWarnings(TEXT("")), 1);

	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::Cubic;
	TestFalse(TEXT("a block world does not apply"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("a block world has no term"), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
	TestEqual(TEXT("a block world has one warning"), CountWarnings(TEXT("a block world")), 1);
	TestEqual(TEXT("... and no other entrance warning"), CountWarnings(TEXT("")), 1);

	// An island with smooth meshing applies
	Config->WorldMode = EWorldMode::IslandBowl;
	Config->MeshingMode = EMeshingMode::DualContouring;
	TestTrue(TEXT("an island applies"), FVoxelCaveEntrances::AppliesToWorld(*Config));
	TestTrue(TEXT("... and has the term"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances=2:")));
	Config->WorldMode = EWorldMode::InfinitePlane;

	// No enabled layer, caves off in the world, caves off in the asset: no term, the second warning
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
		TestFalse(FString::Printf(TEXT("case %d does not apply"), Case), FVoxelCaveEntrances::AppliesToWorld(*Config));
		TestTrue(FString::Printf(TEXT("case %d has no term"), Case), !FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances")));
		TestEqual(FString::Printf(TEXT("case %d has the warning"), Case), CountWarnings(TEXT("no tunnel can reach a cave")), 1);
		Caves->CaveLayers = Layers;
		Config->bEnableCaves = true;
		Caves->bEnableCaves = true;
	}
	TestEqual(TEXT("the warning goes with the setting restored"), CountWarnings(TEXT("")), 0);
	return true;
}

namespace VoxelCaveEntranceTestUtil
{
	// The rule's hash as the plan writes it, kept apart from the implementation's so that each checks the other
	uint32 Mix(uint32 H)
	{
		H ^= H >> 16;
		H *= 0x7feb352du;
		H ^= H >> 15;
		H *= 0x846ca68bu;
		H ^= H >> 16;
		return H;
	}

	uint32 CellHash(int32 Seed, int32 CX, int32 CY, uint32 Salt)
	{
		return Mix(Mix(Mix(static_cast<uint32>(Seed) ^ (Salt * 0x9E3779B9u)) ^ (static_cast<uint32>(CX) * 0x85EBCA6Bu)) ^ (static_cast<uint32>(CY) * 0xC2B2AE35u));
	}

	float U01(uint32 H)
	{
		return static_cast<float>(H >> 8) * (1.0f / 16777216.0f);
	}

	/** A candidate's place in its cell, from the plan's formula */
	FVector2D CandidatePoint(int32 Seed, const FIntPoint& Cell, int32 K, double CellSize)
	{
		const uint32 H = CellHash(Seed, Cell.X, Cell.Y, 11u + 101u * static_cast<uint32>(K));
		return FVector2D((Cell.X + 0.1 + 0.8 * U01(Mix(H ^ 0x3C6EF372u))) * CellSize, (Cell.Y + 0.1 + 0.8 * U01(Mix(H ^ 0xA54FF53Au))) * CellSize);
	}

	/** The rejects of a candidate's column or of the cell's probability, given before any walk */
	bool IsColumnReject(EReject Reject)
	{
		return Reject == EReject::Probability || Reject == EReject::UnderWater || Reject == EReject::WaterBody
			|| Reject == EReject::Conditioning || Reject == EReject::Slope;
	}

	/** The rejects of a walk */
	bool IsWalkReject(EReject Reject)
	{
		return Reject == EReject::Surfaced || Reject == EReject::TooLong || Reject == EReject::Floor || Reject == EReject::ShallowStep
			|| Reject == EReject::NoFloor;
	}

	/** How many rejects there are */
	constexpr int32 NumRejects = static_cast<int32>(EReject::NoFloor) + 1;

	const TCHAR* RejectName(EReject Reject)
	{
		static const TCHAR* Names[] = { TEXT("None"), TEXT("Probability"), TEXT("UnderWater"), TEXT("WaterBody"), TEXT("Conditioning"),
			TEXT("Slope"), TEXT("Surfaced"), TEXT("TooLong"), TEXT("Floor"), TEXT("ShallowStep"), TEXT("NoFloor") };
		static_assert(UE_ARRAY_COUNT(Names) == NumRejects, "a name for every reject");
		const int32 Index = static_cast<int32>(Reject);
		return Index < UE_ARRAY_COUNT(Names) ? Names[Index] : TEXT("?");
	}

	const FVoxelConditioning* ConditioningOf(const FVoxelCaveEntranceContext& Context)
	{
		return Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
	}

	/** A column's ground as the rule defines it: the relief's top where the world has the relief, the generated height elsewhere */
	double GroundAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		const IVoxelWorldMode& Mode = *Context.WorldMode;
		if (Mode.GetRelief3D())
		{
			return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Context.VoxelSize, Context.Noise, ConditioningOf(Context), Context.Water, Context.GridOrigin.Z).Z;
		}
		return FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(X, Y, 0.0), Context.Noise, ConditioningOf(Context)).Position.Z;
	}

	/** The generated height of a column */
	double HeightAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		return FVoxelSurfaceQuery::GetGeneratedSurface(*Context.WorldMode, FVector(X, Y, 0.0), Context.Noise, ConditioningOf(Context)).Position.Z;
	}

	/** Whether a position is solid, without the caves or with them */
	bool IsSolidAt(const FVoxelCaveEntranceContext& Context, const FVector& Position, bool bCaves)
	{
		return FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, Position, Context.VoxelSize, Context.Noise, ConditioningOf(Context),
			bCaves ? Context.Caves : nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
	}

	/** The ground's slope at a column as the rule takes it: central differences two voxels either way */
	float SlopeAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		const double D = 2.0 * Context.VoxelSize;
		const FVector2D Grad((GroundAt(Context, X + D, Y) - GroundAt(Context, X - D, Y)) / (2.0 * D),
			(GroundAt(Context, X, Y + D) - GroundAt(Context, X, Y - D)) / (2.0 * D));
		return FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Grad.Size())));
	}

	/** How many candidates of a window ended with each reject, as a line for the log */
	FString DescribeRejects(const TArray<FCellRef>& Cells)
	{
		int32 Counts[NumRejects] = {};
		for (const FCellRef& Cell : Cells)
		{
			for (const EReject Reject : Cell->CandidateRejects)
			{
				++Counts[FMath::Min(static_cast<int32>(Reject), NumRejects - 1)];
			}
		}
		FString Out;
		for (int32 Index = 0; Index < NumRejects; ++Index)
		{
			Out += FString::Printf(TEXT("%s%s %d"), Index ? TEXT(", ") : TEXT(""), RejectName(static_cast<EReject>(Index)), Counts[Index]);
		}
		return Out;
	}

	/** The sites' lengths and arrival depths (median, 90th percentile, most) and their candidates, as a line for the log */
	FString DescribeSites(const TArray<FCellRef>& Cells)
	{
		TArray<float> Lengths;
		TArray<float> Depths;
		int32 FirstCandidate = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (Cell->bHasSite)
			{
				Lengths.Add(Cell->Site.Length);
				Depths.Add(Cell->Site.ArrivalDepth);
				FirstCandidate += Cell->Site.Candidate == 0 ? 1 : 0;
			}
		}
		if (Lengths.Num() == 0)
		{
			return TEXT("no site");
		}
		Lengths.Sort();
		Depths.Sort();
		auto At = [](const TArray<float>& Values, double Share) { return Values[FMath::Min(Values.Num() - 1, FMath::FloorToInt32(Share * Values.Num()))]; };
		return FString::Printf(TEXT("length median %.1f, P90 %.1f, most %.1f; arrival depth median %.1f, P90 %.1f, most %.1f; %d sites at candidate 0"),
			At(Lengths, 0.5), At(Lengths, 0.9), Lengths.Last(), At(Depths, 0.5), At(Depths, 0.9), Depths.Last(), FirstCandidate);
	}

	/**
	 * The site is the first in the rule's order whose walk reached: the valid candidates (no column, probability or slope
	 * reject) from the steepest down, ties by the lower k, recomputed from the cell's slopes and rejects. Those before the
	 * site were walked and failed; those after were not walked.
	 */
	void CheckOrder(FFailures& Failures, const FVoxelCaveEntranceCell& Cell, int32 Candidates, const FString& Label)
	{
		if (Cell.CandidateRejects.Num() != Candidates || Cell.CandidateSlopes.Num() != Candidates)
		{
			Failures.Add(FString::Printf(TEXT("%s: %d rejects and %d slopes for %d candidates"), *Label, Cell.CandidateRejects.Num(), Cell.CandidateSlopes.Num(), Candidates));
			return;
		}
		TArray<int32> Valid;
		for (int32 K = 0; K < Candidates; ++K)
		{
			if (!IsColumnReject(Cell.CandidateRejects[K]))
			{
				Valid.Add(K);
			}
		}
		Valid.Sort([&Cell](int32 A, int32 B)
		{
			return Cell.CandidateSlopes[A] > Cell.CandidateSlopes[B] || (Cell.CandidateSlopes[A] == Cell.CandidateSlopes[B] && A < B);
		});
		bool bReached = false;
		for (const int32 K : Valid)
		{
			const EReject Reject = Cell.CandidateRejects[K];
			if (bReached)
			{
				Failures.Expect(Reject == EReject::None, FString::Printf(TEXT("%s: candidate %d after the site is %s, not None"), *Label, K, RejectName(Reject)));
			}
			else if (Reject == EReject::None)
			{
				bReached = true;
				Failures.Expect(Cell.bHasSite && Cell.Site.Candidate == K,
					FString::Printf(TEXT("%s: candidate %d is the first in order not dropped, the site is %d (has site %d)"), *Label, K, Cell.Site.Candidate, Cell.bHasSite));
			}
			else
			{
				Failures.Expect(IsWalkReject(Reject), FString::Printf(TEXT("%s: candidate %d before the site is %s"), *Label, K, RejectName(Reject)));
			}
		}
		Failures.Expect(bReached == Cell.bHasSite, FString::Printf(TEXT("%s: a site %d against a candidate in order that reached %d"), *Label, Cell.bHasSite, bReached));
		if (Cell.bHasSite)
		{
			Failures.Expect(Cell.CandidateSlopes.IsValidIndex(Cell.Site.Candidate) && Cell.CandidateSlopes[Cell.Site.Candidate] == Cell.Site.SlopeDegrees,
				FString::Printf(TEXT("%s: the site's slope %.4f is not its candidate's"), *Label, Cell.Site.SlopeDegrees));
		}
	}

	/** The world position of the grid voxel nearest a position (VoxelCaveEntranceLattice) */
	FVector LatticePoint(const FVoxelCaveEntranceContext& Context, const FVector& Position)
	{
		return VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize,
			VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Position));
	}

	/** Every invariant of the rule on one cell (its order, and its site's mouth, walk and arrival) */
	void CheckCell(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceCell& Cell, const FString& Prefix)
	{
		const FVoxelCaveEntranceSettings& S = Context.Settings;
		const FString Label = FString::Printf(TEXT("%s cell (%d, %d)"), *Prefix, Cell.Cell.X, Cell.Cell.Y);
		CheckOrder(Failures, Cell, S.Candidates, Label);
		if (!Cell.bHasSite)
		{
			return;
		}
		const FVoxelCaveEntranceSite& Site = Cell.Site;
		const double R = 0.5 * S.Width;
		Failures.Expect(Site.Cell == Cell.Cell, FString::Printf(TEXT("%s: the site's cell differs"), *Label));
		Failures.Expect(FVoxelCaveEntrances::CellAt(S, Site.Mouth.X, Site.Mouth.Y) == Cell.Cell, FString::Printf(TEXT("%s: the mouth lies outside the cell"), *Label));

		// The mouth: on the ground, its column passing the rules, its slope in the range
		const double Ground = GroundAt(Context, Site.Mouth.X, Site.Mouth.Y);
		Failures.Expect(FMath::Abs(Ground - Site.Mouth.Z) < 1.0e-3, FString::Printf(TEXT("%s: the mouth's Z %.3f is not the ground %.3f"), *Label, Site.Mouth.Z, Ground));
		const FString Column = FVoxelCaveEntrances::ProbeColumn(Context, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z);
		Failures.Expect(Column.IsEmpty(), FString::Printf(TEXT("%s: the mouth's column fails: %s"), *Label, *Column));
		const float Slope = SlopeAt(Context, Site.Mouth.X, Site.Mouth.Y);
		Failures.Expect(FMath::Abs(Slope - Site.SlopeDegrees) < 1.0e-3f, FString::Printf(TEXT("%s: the slope %.4f is not the ground's %.4f"), *Label, Site.SlopeDegrees, Slope));
		Failures.Expect(Site.SlopeDegrees >= S.SlopeMin && Site.SlopeDegrees <= S.SlopeMax, FString::Printf(TEXT("%s: the slope %.2f is outside the range"), *Label, Site.SlopeDegrees));
		Failures.Expect(Site.HeadingDegrees >= 0.0f && Site.HeadingDegrees < 360.0f, FString::Printf(TEXT("%s: the heading %.2f is outside [0, 360)"), *Label, Site.HeadingDegrees));

		// The walk's geometry: the lifted mouth, then steps of 150 descending at the set angle
		const TArray<FVector>& P = Site.Points;
		if (P.Num() < 2)
		{
			Failures.Add(FString::Printf(TEXT("%s: %d points"), *Label, P.Num()));
			return;
		}
		Failures.Expect(P[0].Equals(Site.Mouth + FVector(0.0, 0.0, R), 1.0e-6), FString::Printf(TEXT("%s: the first point is not the mouth lifted by the radius"), *Label));
		for (int32 Index = 1; Index < P.Num(); ++Index)
		{
			const FVector From = Index == 1 ? Site.Mouth : P[Index - 1];
			const FVector Delta = P[Index] - From;
			const double Length = Delta.Size();
			const double Angle = FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(-Delta.Z / FMath::Max(Length, 1.0e-9), -1.0, 1.0)));
			Failures.Expect(FMath::Abs(Length - VoxelCaveEntranceRules::StepLength) < 0.01,
				FString::Printf(TEXT("%s: step %d is %.4f long"), *Label, Index, Length));
			Failures.Expect(FMath::Abs(Angle - S.DescentAngle) < 0.01, FString::Printf(TEXT("%s: step %d descends at %.4f degrees"), *Label, Index, Angle));
		}
		Failures.Expect(Site.Heading >= 0 && Site.Heading < S.Headings, FString::Printf(TEXT("%s: the heading index %d is outside the settings' %d"), *Label, Site.Heading, S.Headings));
		if (!Site.bThroughFloor)
		{
			Failures.Expect(Site.Arrival == P.Last(), FString::Printf(TEXT("%s: the arrival is not the last point"), *Label));
		}
		else
		{
			// A grid voxel under the tube's floor within half a step past the last point (an opening at the step or at the
			// middle after it), at the centre line or half the radius to a side: the voxel nearest the point half a voxel under
			// the floor, or one under it where the tube carves that one
			const double V = Context.VoxelSize;
			const double Below = P.Last().Z - Site.Arrival.Z;
			const double Away = FVector2D::Distance(FVector2D(P.Last()), FVector2D(Site.Arrival));
			const double HalfStep = 0.5 * VoxelCaveEntranceRules::StepLength;
			Failures.Expect(Site.Arrival.Equals(LatticePoint(Context, Site.Arrival), 1.0e-3),
				FString::Printf(TEXT("%s: the arrival through the floor %s is not a grid voxel"), *Label, *Site.Arrival.ToString()));
			Failures.Expect(Below >= R * FMath::Sqrt(0.75) - 1.0e-3 && Below <= R + 2.0 * V + HalfStep + 1.0e-3,
				FString::Printf(TEXT("%s: the arrival through the floor lies %.2f under the last point"), *Label, Below));
			Failures.Expect(Away <= HalfStep + 0.5 * R + V + 1.0e-3, FString::Printf(TEXT("%s: the arrival through the floor lies %.2f across from the last point"), *Label, Away));
		}
		Failures.Expect(Site.Length <= S.MaxLength + 1.0f, FString::Printf(TEXT("%s: the length %.1f is over the longest %.1f plus 1"), *Label, Site.Length, S.MaxLength));
		Failures.Expect(FMath::IsNearlyEqual(Site.Length, VoxelCaveEntranceRules::StepLength * (P.Num() - 1), 1.0e-3f),
			FString::Printf(TEXT("%s: the length %.1f is not its %d steps"), *Label, Site.Length, P.Num() - 1));
		FBox Bounds(ForceInit);
		for (const FVector& Point : P)
		{
			Bounds += Point;
		}
		Bounds = Bounds.ExpandBy(R);
		Failures.Expect(Bounds.Min.Equals(Site.Bounds.Min, 1.0e-6) && Bounds.Max.Equals(Site.Bounds.Max, 1.0e-6), FString::Printf(TEXT("%s: the bounds are not the points grown by the radius"), *Label));
		const double ArrivalDepth = HeightAt(Context, Site.Arrival.X, Site.Arrival.Y) - Site.Arrival.Z;
		Failures.Expect(FMath::Abs(ArrivalDepth - Site.ArrivalDepth) < 0.01, FString::Printf(TEXT("%s: the arrival depth %.2f is not %.2f"), *Label, Site.ArrivalDepth, ArrivalDepth));

		// The arrival in a cave (at a centre arrival, the last step's grid voxel); every earlier step past the second solid
		// without the caves or among fewer than three in the open running, and no earlier step whose grid voxel is in a cave.
		// Through the floor every point of the axis is an earlier step
		if (Site.bThroughFloor)
		{
			Failures.Expect(IsSolidAt(Context, Site.Arrival, false), FString::Printf(TEXT("%s: the arrival through the floor is air without the caves"), *Label));
			Failures.Expect(!IsSolidAt(Context, Site.Arrival, true), FString::Printf(TEXT("%s: the arrival through the floor is rock with the caves"), *Label));
		}
		int32 Open = 0;
		for (int32 Index = 1; Index < P.Num(); ++Index)
		{
			const bool bBase = IsSolidAt(Context, P[Index], false);
			const FVector Voxel = LatticePoint(Context, P[Index]);
			const bool bVoxelCave = IsSolidAt(Context, Voxel, false) && !IsSolidAt(Context, Voxel, true);
			if (!Site.bThroughFloor && Index == P.Num() - 1)
			{
				Failures.Expect(IsSolidAt(Context, Voxel, false), FString::Printf(TEXT("%s: the arrival's grid voxel is air without the caves"), *Label));
				Failures.Expect(!IsSolidAt(Context, Voxel, true), FString::Printf(TEXT("%s: the arrival's grid voxel is rock with the caves"), *Label));
				break;
			}
			Failures.Expect(!bVoxelCave, FString::Printf(TEXT("%s: step %d's grid voxel is in a cave before the arrival"), *Label, Index));
			if (!bBase)
			{
				if (Index > 2)
				{
					++Open;
					Failures.Expect(Open < VoxelCaveEntranceRules::OpenStepsToSurface, FString::Printf(TEXT("%s: step %d is the third in the open running"), *Label, Index));
				}
				continue;
			}
			Open = 0;
		}
	}

	/**
	 * Every step of every site whose cover is under 500 must pass the column rules by the probe
	 * (FVoxelCaveEntrances::ProbeShallowSteps).
	 * @param OutProbed The steps looked at
	 * @return The steps under 500 of cover
	 */
	int32 ProbeShallowSteps(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const TArray<FCellRef>& Cells, const TCHAR* Label, int32& OutProbed)
	{
		int32 Shallow = 0;
		OutProbed = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (!Cell->bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceShallowProbe Probe = FVoxelCaveEntrances::ProbeShallowSteps(Context, Cell->Site);
			OutProbed += Probe.Steps;
			Shallow += Probe.Shallow;
			for (const FString& Violation : Probe.Violations)
			{
				Failures.Add(FString::Printf(TEXT("%s cell (%d, %d) %s"), Label, Cell->Cell.X, Cell->Cell.Y, *Violation));
			}
		}
		return Shallow;
	}

	/** How the test's own walk of a candidate ended: the reject, the step (1 the first) and why a shallow step failed */
	struct FWalkTrace
	{
		EReject Reject = EReject::None;
		int32 Step = 0;
		double Cover = 0.0;
		FString Why;
	};

	/**
	 * A candidate's walk recomputed by the test from the rule as written (the hash, the heading, the wander, the steps), with
	 * the ground asked at every step and the conditioning probed on the 100 uu grid.
	 */
	FWalkTrace TraceWalk(const FVoxelCaveEntranceContext& Context, const FIntPoint& Cell, int32 K)
	{
		const FVoxelCaveEntranceSettings& S = Context.Settings;
		const uint32 H = CellHash(Context.Noise.Seed, Cell.X, Cell.Y, 11u + 101u * static_cast<uint32>(K));
		const FVector2D XY = CandidatePoint(Context.Noise.Seed, Cell, K, S.CellSize);
		const double D = 2.0 * Context.VoxelSize;
		const FVector2D Grad((GroundAt(Context, XY.X + D, XY.Y) - GroundAt(Context, XY.X - D, XY.Y)) / (2.0 * D),
			(GroundAt(Context, XY.X, XY.Y + D) - GroundAt(Context, XY.X, XY.Y - D)) / (2.0 * D));
		const float Slope = FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Grad.Size())));
		float Heading = 360.0f * U01(Mix(H ^ 0x2545F491u));
		if (Slope >= S.IntoSlopeMinAngle && Grad.SizeSquared() > 0.0)
		{
			Heading = FMath::RadiansToDegrees(FMath::Atan2(static_cast<float>(Grad.Y), static_cast<float>(Grad.X))) + 30.0f * (U01(Mix(H ^ 0x68E31DA4u)) - 0.5f);
		}
		const float Phase = 1000.0f * U01(Mix(H ^ 0x1B56C4E9u));
		const float Pitch = FMath::DegreesToRadians(S.DescentAngle);
		const double R = 0.5 * S.Width;
		FVector Position(XY.X, XY.Y, GroundAt(Context, XY.X, XY.Y));
		FWalkTrace Out;
		int32 Open = 0;
		for (double T = 150.0; T <= static_cast<double>(S.MaxLength) + 1.0; T += 150.0)
		{
			++Out.Step;
			const float Hd = FMath::DegreesToRadians(Heading + 20.0f * FMath::PerlinNoise1D(Phase + static_cast<float>(T / 4000.0)));
			Position += 150.0 * FVector(FMath::Cos(Pitch) * FMath::Cos(Hd), FMath::Cos(Pitch) * FMath::Sin(Hd), -FMath::Sin(Pitch));
			if (Position.Z < Context.FloorZ)
			{
				Out.Reject = EReject::Floor;
				return Out;
			}
			const bool bBase = IsSolidAt(Context, Position, false);
			if (!bBase)
			{
				if (T > 300.0 && ++Open >= 3)
				{
					Out.Reject = EReject::Surfaced;
					return Out;
				}
			}
			else
			{
				Open = 0;
			}
			const double Ground = GroundAt(Context, Position.X, Position.Y);
			Out.Cover = Ground - (Position.Z + R);
			if (Out.Cover < 500.0)
			{
				Out.Why = FVoxelCaveEntrances::ProbeColumn(Context, Position.X, Position.Y, Ground);
				if (!Out.Why.IsEmpty())
				{
					Out.Reject = EReject::ShallowStep;
					return Out;
				}
			}
			if (bBase && Context.Caves && !IsSolidAt(Context, Position, true))
			{
				return Out;
			}
		}
		Out.Reject = EReject::TooLong;
		return Out;
	}

	/** A lake's record over a rectangle of whole cells, its level given */
	FVoxelWaterBody MakeTestLake(uint32 Id, const FVector2D& Min, double CellSize, const FIntPoint& Size, double Level)
	{
		return FVoxelWaterBody::MakeLake(Id, Level, FVoxelWaterLake::Make(Min, CellSize, Size, TBitArray<>(true, Size.X * Size.Y)), FVoxelWaterFrame(), 3000.0);
	}

	/** The world's water levels with these bodies added, holding everywhere */
	FVoxelWaterLevels WithBodies(const UVoxelWorldConfiguration& World, TArray<FVoxelWaterBody> Bodies)
	{
		const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(World);
		return FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), FVoxelWaterLevels::WholeWorld(), MoveTemp(Bodies));
	}

	/** A straight heightmap line between two points, a vertex every 3000 with the natural height as its target */
	FVoxelConditioningLineRef MakeTestLine(const FVoxelCaveEntranceContext& Natural, const FVector2D& A, const FVector2D& B, float HalfWidth, float Falloff,
		float ClearHalfWidth, int64 Id)
	{
		FVoxelConditioningLineParams Params;
		Params.FalloffWidth = Falloff;
		Params.Blend = EVoxelConditioningLineBlend::Level;
		Params.Id = Id;
		Params.Surface.ClearHalfWidth = ClearHalfWidth;
		const int32 Steps = FMath::Max(1, FMath::CeilToInt32((B - A).Size() / 3000.0));
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const FVector2D Point = FMath::Lerp(A, B, static_cast<double>(Step) / Steps);
			const float Target = static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(*Natural.WorldMode, FVector(Point.X, Point.Y, 0.0), Natural.Noise, nullptr).Position.Z);
			Params.Vertices.Add(FVoxelConditioningLineVertex(FVector(Point.X, Point.Y, 0.0), Target, HalfWidth));
		}
		return FVoxelConditioningLine::Make(Params);
	}

	/** The distance from a point to a segment in XY */
	double DistanceToSegment2D(const FVector2D& P, const FVector2D& A, const FVector2D& B)
	{
		const FVector2D AB = B - A;
		const double T = FMath::Clamp(FVector2D::DotProduct(P - A, AB) / FMath::Max(AB.SizeSquared(), 1.0e-9), 0.0, 1.0);
		return FVector2D::Distance(P, A + AB * T);
	}

	/**
	 * The ShallowSteps and Regions fixture: a road-like line across the window (half width 300, falloff 600, cleared 400
	 * either way, levelled to the natural height) and a lake 3 km by 500 m north of the origin whose level lies 300 under
	 * the lowest ground of its footprint (a footprint with no water on it is still a water body to the rule).
	 */
	struct FRoadAndLake
	{
		FVoxelConditioning Conditioning;
		TArray<FVoxelWaterBody> Bodies;
	};

	FRoadAndLake MakeRoadAndLake(const UVoxelWorldConfiguration& World)
	{
		const FVoxelCaveEntranceContext Natural = MakeEntranceContext(World, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(World));
		FRoadAndLake Out;
		Out.Conditioning.Lines.Add(MakeTestLine(Natural, FVector2D(-310000.0, -260000.0), FVector2D(310000.0, 250000.0), 300.0f, 600.0f, 400.0f, 1));
		const FVector2D LakeMin(-150000.0, 60000.0);
		const FIntPoint LakeSize(300, 50);
		double Lowest = TNumericLimits<double>::Max();
		for (int32 Y = 0; Y < LakeSize.Y; ++Y)
		{
			for (int32 X = 0; X < LakeSize.X; ++X)
			{
				Lowest = FMath::Min(Lowest, HeightAt(Natural, LakeMin.X + 1000.0 * (X + 0.5), LakeMin.Y + 1000.0 * (Y + 0.5)));
			}
		}
		Out.Bodies.Add(MakeTestLake(7, LakeMin, 1000.0, LakeSize, Lowest - 300.0));
		return Out;
	}

	/** The conditioning and water of the fixture as a gather for some bounds takes them: what reaches the bounds */
	FVoxelCaveEntranceContext GatherFor(const UVoxelWorldConfiguration& World, const FRoadAndLake& Fixture, const FBox2D& Bounds)
	{
		FVoxelConditioning Conditioning;
		for (const FVoxelConditioningLineRef& Line : Fixture.Conditioning.Lines)
		{
			if (Line->MeetsRegion(Bounds))
			{
				Conditioning.Lines.Add(Line);
			}
		}
		for (const FVoxelConditioningZone& Zone : Fixture.Conditioning.Zones)
		{
			const FBox2D Reach(Zone.Center - FVector2D(Zone.InnerRadius + Zone.FalloffWidth), Zone.Center + FVector2D(Zone.InnerRadius + Zone.FalloffWidth));
			if (Reach.Intersect(Bounds))
			{
				Conditioning.Zones.Add(Zone);
			}
		}
		TArray<FVoxelWaterBody> Bodies;
		for (const FVoxelWaterBody& Body : Fixture.Bodies)
		{
			if (FBox2D(FVector2D(Body.Bounds.Min), FVector2D(Body.Bounds.Max)).Intersect(Bounds))
			{
				Bodies.Add(Body);
			}
		}
		const FVoxelWaterLevels Sea = FVoxelWaterLevels::FromConfig(World);
		const FBox Box(FVector(Bounds.Min.X, Bounds.Min.Y, -1.0e7), FVector(Bounds.Max.X, Bounds.Max.Y, 1.0e7));
		return MakeEntranceContext(World, MoveTemp(Conditioning), FVoxelWaterLevels::Make(Sea.GetSea(), Sea.GetFrame(), Box, MoveTemp(Bodies)));
	}

	/** Whether two cells' results are the same bit for bit (points compared as doubles) */
	bool SameCell(const FVoxelCaveEntranceCell& A, const FVoxelCaveEntranceCell& B, FString& OutWhy)
	{
		if (A.Cell != B.Cell || A.bHasSite != B.bHasSite)
		{
			OutWhy = TEXT("the cell or whether it has a site");
			return false;
		}
		if (A.CandidateRejects != B.CandidateRejects)
		{
			OutWhy = TEXT("the candidates' rejects");
			return false;
		}
		if (A.CandidateSlopes != B.CandidateSlopes)
		{
			OutWhy = TEXT("the candidates' slopes");
			return false;
		}
		if (!A.bHasSite)
		{
			return true;
		}
		const FVoxelCaveEntranceSite& X = A.Site;
		const FVoxelCaveEntranceSite& Y = B.Site;
		if (X.Cell != Y.Cell || X.Candidate != Y.Candidate || X.Mouth != Y.Mouth || X.SlopeDegrees != Y.SlopeDegrees || X.HeadingDegrees != Y.HeadingDegrees
			|| X.Heading != Y.Heading || X.bThroughFloor != Y.bThroughFloor || X.Arrival != Y.Arrival || X.ArrivalDepth != Y.ArrivalDepth || X.Length != Y.Length || X.Bounds.Min != Y.Bounds.Min || X.Bounds.Max != Y.Bounds.Max)
		{
			OutWhy = TEXT("the site's values");
			return false;
		}
		if (X.Points.Num() != Y.Points.Num())
		{
			OutWhy = TEXT("the number of points");
			return false;
		}
		for (int32 Index = 0; Index < X.Points.Num(); ++Index)
		{
			if (X.Points[Index].X != Y.Points[Index].X || X.Points[Index].Y != Y.Points[Index].Y || X.Points[Index].Z != Y.Points[Index].Z)
			{
				OutWhy = FString::Printf(TEXT("point %d"), Index);
				return false;
			}
		}
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRulesTest,
	"VoxelWorlds.Generation.CaveEntrances.Rules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRulesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestEqual(TEXT("the fixture's entrances are on at the defaults"), Context.Settings.Candidates, FVoxelCaveEntranceSettings().Candidates);

	// The window: every cell's invariants
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	AddInfo(FString::Printf(TEXT("Rules: %d sites in %d cells; candidates by reject: %s"), Sites, Cells.Num(), *DescribeRejects(Cells)));
	AddInfo(FString::Printf(TEXT("Rules: %s"), *DescribeSites(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	FFailures Failures(*this);
	for (const FCellRef& Cell : Cells)
	{
		CheckCell(Failures, Context, *Cell, TEXT("window"));
	}

	// The sites in the window's order, for the cases below
	TArray<FCellRef> SiteCells;
	for (const FCellRef& Cell : Cells)
	{
		if (Cell->bHasSite)
		{
			SiteCells.Add(Cell);
		}
	}

	// A lake laid on the first site's mouth: that candidate is dropped for the water body, the cell takes another or none
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[0]->Site;
		const FVoxelWaterBody Lake = MakeTestLake(11, FVector2D(Site.Mouth.X - 750.0, Site.Mouth.Y - 750.0), 150.0, FIntPoint(10, 10), Site.Mouth.Z - 1000.0);
		const FVoxelCaveEntranceContext WithLake = MakeEntranceContext(*World.Config, FVoxelConditioning(), WithBodies(*World.Config, { Lake }));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithLake, Site.Cell);
		TestEqual(TEXT("lake: the site's candidate is dropped for the water body"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::WaterBody));
		TestTrue(TEXT("lake: the cell takes another candidate or none"), !Cell->bHasSite || Cell->Site.Candidate != Site.Candidate);
		CheckCell(Failures, WithLake, *Cell, TEXT("lake"));
	}

	// A line across another site's third step, farther than the radius and the clearance from the mouth and the first two
	// steps: the candidate is dropped at that step. The site taken is the first in its cell's order, so no earlier
	// candidate's walk can change with the line.
	{
		bool bFound = false;
		for (int32 Index = 1; Index < SiteCells.Num() && !bFound; ++Index)
		{
			const FVoxelCaveEntranceCell& Original = *SiteCells[Index];
			const FVoxelCaveEntranceSite& Site = Original.Site;
			bool bFirst = true;
			for (int32 K = 0; K < Original.CandidateRejects.Num(); ++K)
			{
				bFirst &= K == Site.Candidate || IsColumnReject(Original.CandidateRejects[K]) || Original.CandidateRejects[K] == EReject::None;
			}
			const TArray<FVector>& P = Site.Points;
			if (!bFirst || P.Num() < 6)
			{
				continue;
			}
			const double R = 0.5 * Context.Settings.Width;
			if (GroundAt(Context, P[3].X, P[3].Y) - (P[3].Z + R) >= VoxelCaveEntranceRules::ShallowCover)
			{
				continue;
			}
			const float HalfWidth = 100.0f;
			const float Falloff = 200.0f;
			const double Clear = R + VoxelCaveEntranceRules::ConditioningClearance + HalfWidth + Falloff;
			const FVector2D Mouth(Site.Mouth);
			const FVector2D Third(P[3]);
			const FVector2D Along = (Third - Mouth).GetSafeNormal();
			const FVector2D Across(-Along.Y, Along.X);
			const FVector2D Centre = Third + Along * (Clear - 50.0);
			const FVector2D A = Centre - Across * 200.0;
			const FVector2D B = Centre + Across * 200.0;
			if (DistanceToSegment2D(Mouth, A, B) < Clear + 5.0 || DistanceToSegment2D(FVector2D(P[1]), A, B) < Clear + 5.0
				|| DistanceToSegment2D(FVector2D(P[2]), A, B) < Clear + 5.0 || DistanceToSegment2D(Third, A, B) >= Clear - 5.0)
			{
				continue;
			}
			bFound = true;
			FVoxelConditioning Line;
			Line.Lines.Add(MakeTestLine(Context, A, B, HalfWidth, Falloff, 0.0f, 3));
			const FVoxelCaveEntranceContext WithLine = MakeEntranceContext(*World.Config, MoveTemp(Line), FVoxelWaterLevels::FromConfig(*World.Config));
			// The site's own heading is dropped at its third step; the candidate's other headings walk elsewhere (D246), so
			// the candidate itself may still arrive by another
			FVoxelCaveEntranceSite Walked;
			TestEqual(TEXT("line: the site's heading is dropped at its third step"),
				RejectName(FVoxelCaveEntrances::WalkCandidate(WithLine, Site.Cell, Site.Candidate, Site.Heading, Walked)), RejectName(EReject::ShallowStep));
			const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithLine, Site.Cell);
			TestTrue(TEXT("line: the cell no longer keeps the site's heading"),
				!Cell->bHasSite || Cell->Site.Candidate != Site.Candidate || Cell->Site.Heading != Site.Heading);
			CheckCell(Failures, WithLine, *Cell, TEXT("line"));
		}
		TestTrue(TEXT("line: a site with a shallow third step and four more steps to its arrival is in the window"), bFound);
	}

	// A heightmap zone over a third site's mouth: dropped for the conditioning
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[2]->Site;
		FVoxelConditioning Zone = FVoxelConditioning::OfZones({ FVoxelConditioningZone(FVector2D(Site.Mouth), 300.0f, 300.0f, static_cast<float>(Site.Mouth.Z)) });
		const FVoxelCaveEntranceContext WithZone = MakeEntranceContext(*World.Config, MoveTemp(Zone), FVoxelWaterLevels::FromConfig(*World.Config));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithZone, Site.Cell);
		TestEqual(TEXT("zone: the site's candidate is dropped for the conditioning"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::Conditioning));
		CheckCell(Failures, WithZone, *Cell, TEXT("zone"));
	}

	// The sea raised over a fourth site's mouth: dropped under the water
	{
		const FVoxelCaveEntranceSite& Site = SiteCells[3]->Site;
		const FVoxelCaveEntranceContext WithSea = MakeEntranceContext(*World.Config, FVoxelConditioning(),
			FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(Site.Mouth.Z + 100.0)));
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithSea, Site.Cell);
		TestEqual(TEXT("sea: the site's candidate is dropped under the water"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::UnderWater));
		CheckCell(Failures, WithSea, *Cell, TEXT("sea"));
	}

	// Dense: cells of 5000 at probability 1 over 1 by 1 km
	{
		FVoxelCaveEntranceContext Dense = Context;
		Dense.Settings.CellSize = 5000.0f;
		Dense.Settings.Probability = 1.0f;
		const TArray<FCellRef> DenseCells = ComputeWindow(Dense, FIntPoint(-10, -10), 20, 20);
		const int32 DenseSites = CountSites(DenseCells);
		AddInfo(FString::Printf(TEXT("dense: %d sites in %d cells; candidates by reject: %s"), DenseSites, DenseCells.Num(), *DescribeRejects(DenseCells)));
		TestTrue(TEXT("dense: not vacuous"), DenseSites >= MinSites);
		for (const FCellRef& Cell : DenseCells)
		{
			CheckCell(Failures, Dense, *Cell, TEXT("dense"));
		}
	}

	// Relief: 3 by 3 km of the relief world, and a mouth on a column with relief
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		TestNotNull(TEXT("relief: the world mode has the relief"), ReliefContext.WorldMode->GetRelief3D());
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		const int32 ReliefSites = CountSites(ReliefCells);
		int32 OnRelief = 0;
		for (const FCellRef& Cell : ReliefCells)
		{
			CheckCell(Failures, ReliefContext, *Cell, TEXT("relief"));
			if (Cell->bHasSite && FVoxelSurfaceQuery::GetReliefColumnAmplitude(*ReliefContext.WorldMode, Cell->Site.Mouth.X, Cell->Site.Mouth.Y,
				ReliefContext.VoxelSize, ReliefContext.Noise, nullptr, ReliefContext.Water) > 0.0f)
			{
				++OnRelief;
			}
		}
		AddInfo(FString::Printf(TEXT("relief: %d sites in %d cells, %d on relief columns; candidates by reject: %s"), ReliefSites, ReliefCells.Num(), OnRelief,
			*DescribeRejects(ReliefCells)));
		AddInfo(FString::Printf(TEXT("relief: %s"), *DescribeSites(ReliefCells)));
		TestTrue(TEXT("relief: not vacuous"), ReliefSites >= MinSites);
		TestTrue(TEXT("relief: a mouth stands on a column with relief"), OnRelief > 0);
	}

	// One entry a candidate on every path: a cell with no world mode (every candidate None, no site, one warning) and a
	// cell the probability leaves empty (every candidate Probability)
	{
		FVoxelCaveEntranceContext NoMode = Context;
		NoMode.WorldMode.Reset();
		AddExpectedMessagePlain(TEXT("asked for with no world mode"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(NoMode, FIntPoint(0, 0));
		TestFalse(TEXT("no world mode: no site"), Cell->bHasSite);
		TestEqual(TEXT("no world mode: one reject a candidate"), Cell->CandidateRejects.Num(), Context.Settings.Candidates);
		TestEqual(TEXT("no world mode: one slope a candidate"), Cell->CandidateSlopes.Num(), Context.Settings.Candidates);
		TestTrue(TEXT("no world mode: every candidate None"), !Cell->CandidateRejects.ContainsByPredicate([](EReject Reject) { return Reject != EReject::None; }));

		FVoxelCaveEntranceContext Never = Context;
		Never.Settings.Probability = 0.0f;
		const TSharedRef<const FVoxelCaveEntranceCell> Empty = FVoxelCaveEntrances::ComputeCell(Never, FIntPoint(0, 0));
		TestFalse(TEXT("probability 0: no site"), Empty->bHasSite);
		TestEqual(TEXT("probability 0: one reject a candidate"), Empty->CandidateRejects.Num(), Context.Settings.Candidates);
		TestEqual(TEXT("probability 0: one slope a candidate"), Empty->CandidateSlopes.Num(), Context.Settings.Candidates);
		TestTrue(TEXT("probability 0: every candidate Probability"),
			!Empty->CandidateRejects.ContainsByPredicate([](EReject Reject) { return Reject != EReject::Probability; }));
	}

	TestEqual(TEXT("invariants broken"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceShallowStepsTest,
	"VoxelWorlds.Generation.CaveEntrances.ShallowSteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceShallowStepsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FRoadAndLake Fixture = MakeRoadAndLake(*World.Config);
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, Fixture.Conditioning, WithBodies(*World.Config, Fixture.Bodies));
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	int32 Dropped[3] = {};
	for (const FCellRef& Cell : Cells)
	{
		for (const EReject Reject : Cell->CandidateRejects)
		{
			Dropped[0] += Reject == EReject::ShallowStep ? 1 : 0;
			Dropped[1] += Reject == EReject::Conditioning ? 1 : 0;
			Dropped[2] += Reject == EReject::WaterBody ? 1 : 0;
		}
	}
	AddInfo(FString::Printf(TEXT("ShallowSteps: %d sites in %d cells; dropped ShallowStep %d, Conditioning %d, WaterBody %d; candidates by reject: %s"),
		Sites, Cells.Num(), Dropped[0], Dropped[1], Dropped[2], *DescribeRejects(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	TestTrue(TEXT("not vacuous: at least 5 candidates dropped as ShallowStep, Conditioning or WaterBody"), Dropped[0] + Dropped[1] + Dropped[2] >= 5);

	FFailures Failures(*this);
	int32 Probed = 0;
	const int32 ShallowSteps = ProbeShallowSteps(Failures, Context, Cells, TEXT("plane"), Probed);
	AddInfo(FString::Printf(TEXT("ShallowSteps: %d steps of %d probed are under 500 of cover"), ShallowSteps, Probed));
	TestTrue(TEXT("steps under 500 of cover were probed"), ShallowSteps > 0);

	// The relief world's 3 by 3 km: the ground of every step is the relief's top asked directly (not through the rule's
	// shortcut), so a step the shortcut wrongly let pass would fail here
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		const int32 ReliefSites = CountSites(ReliefCells);
		int32 ReliefProbed = 0;
		const int32 ReliefShallow = ProbeShallowSteps(Failures, ReliefContext, ReliefCells, TEXT("relief"), ReliefProbed);
		AddInfo(FString::Printf(TEXT("ShallowSteps relief: %d sites in %d cells; %d steps of %d probed are under 500 of cover; candidates by reject: %s"),
			ReliefSites, ReliefCells.Num(), ReliefShallow, ReliefProbed, *DescribeRejects(ReliefCells)));
		if (ReliefSites < MinSites)
		{
			AddError(FString::Printf(TEXT("vacuous: %d sites in the relief window"), ReliefSites));
		}
		TestTrue(TEXT("relief: steps under 500 of cover were probed"), ReliefShallow > 0);
	}
	TestEqual(TEXT("shallow steps failing a column rule"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRegionsTest,
	"VoxelWorlds.Generation.CaveEntrances.Regions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRegionsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FRoadAndLake Fixture = MakeRoadAndLake(*World.Config);
	const FVoxelCaveEntranceSettings Settings = World.Config->CaveConfiguration->Entrances.Sanitized(World.Config->VoxelSize);
	const float VoxelSize = World.Config->VoxelSize;
	auto ContextFor = [&](const FIntPoint& Cell)
	{
		return GatherFor(*World.Config, Fixture, FVoxelCaveEntrances::GetCellGatherBounds(Settings, VoxelSize, Cell));
	};

	// The window's 400 cells, crossed by the road, with the lake's to the north
	TArray<FIntPoint> Targets;
	for (int32 Y = WindowMin.Y; Y < WindowMin.Y + WindowCells; ++Y)
	{
		for (int32 X = WindowMin.X; X < WindowMin.X + WindowCells; ++X)
		{
			Targets.Add(FIntPoint(X, Y));
		}
	}

	// On workers, all at once
	TArray<FCellRef> Parallel;
	Parallel.SetNum(Targets.Num());
	ParallelFor(Targets.Num(), [&](int32 Index)
	{
		Parallel[Index] = FVoxelCaveEntrances::ComputeCell(ContextFor(Targets[Index]), Targets[Index]);
	}, EParallelForFlags::Unbalanced);

	int32 Sites = 0;
	int32 Compared = 0;
	int32 Differ = 0;
	for (int32 Index = 0; Index < Targets.Num(); ++Index)
	{
		const FIntPoint Cell = Targets[Index];
		const FVoxelCaveEntranceContext Own = ContextFor(Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Alone = FVoxelCaveEntrances::ComputeCell(Own, Cell);
		Sites += Alone->bHasSite ? 1 : 0;

		// After its eight neighbours, each from its own gather
		for (int32 DY = -1; DY <= 1; ++DY)
		{
			for (int32 DX = -1; DX <= 1; ++DX)
			{
				if (DX || DY)
				{
					FVoxelCaveEntrances::ComputeCell(ContextFor(Cell + FIntPoint(DX, DY)), Cell + FIntPoint(DX, DY));
				}
			}
		}
		const TSharedRef<const FVoxelCaveEntranceCell> After = FVoxelCaveEntrances::ComputeCell(Own, Cell);
		const TSharedRef<const FVoxelCaveEntranceCell> Twice = FVoxelCaveEntrances::ComputeCell(Own, Cell);

		// From a gather twice as wide
		const FBox2D Bounds = FVoxelCaveEntrances::GetCellGatherBounds(Settings, VoxelSize, Cell);
		const FBox2D Wide(Bounds.GetCenter() - Bounds.GetExtent() * 2.0, Bounds.GetCenter() + Bounds.GetExtent() * 2.0);
		const TSharedRef<const FVoxelCaveEntranceCell> Wider = FVoxelCaveEntrances::ComputeCell(GatherFor(*World.Config, Fixture, Wide), Cell);

		const TPair<const TCHAR*, const FVoxelCaveEntranceCell*> Others[] = {
			{ TEXT("after its neighbours"), &After.Get() }, { TEXT("twice"), &Twice.Get() }, { TEXT("from a wider gather"), &Wider.Get() },
			{ TEXT("on a worker"), Parallel[Index].Get() } };
		for (const TPair<const TCHAR*, const FVoxelCaveEntranceCell*>& Other : Others)
		{
			FString Why;
			if (!SameCell(*Alone, *Other.Value, Why))
			{
				AddError(FString::Printf(TEXT("cell (%d, %d) %s differs from the cell alone in %s"), Cell.X, Cell.Y, Other.Key, *Why));
				++Differ;
			}
			++Compared;
		}
	}
	AddInfo(FString::Printf(TEXT("Regions: %d cells, %d with a site, %d comparisons"), Targets.Num(), Sites, Compared));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
	}
	TestEqual(TEXT("comparisons that differ"), Differ, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceSteepestTest,
	"VoxelWorlds.Generation.CaveEntrances.Steepest",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceSteepestTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FVoxelCaveEntranceContext Eight = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	Eight.Settings.Candidates = 8;
	FVoxelCaveEntranceContext One = Eight;
	One.Settings.Candidates = 1;

	// Eight candidates, one cell at a time on this thread so that a cell's time can be read (no assertion is made on it)
	TArray<FCellRef> EightCells;
	TArray<double> Times;
	for (int32 Index = 0; Index < WindowCells * WindowCells; ++Index)
	{
		const FIntPoint Cell(WindowMin.X + Index % WindowCells, WindowMin.Y + Index / WindowCells);
		const double Start = FPlatformTime::Seconds();
		EightCells.Add(FVoxelCaveEntrances::ComputeCell(Eight, Cell));
		Times.Add(1000.0 * (FPlatformTime::Seconds() - Start));
	}
	Times.Sort();
	const TArray<FCellRef> OneCells = ComputeWindow(One, WindowMin, WindowCells, WindowCells);

	auto ShareSteep = [](const TArray<FCellRef>& Cells, int32& OutSites)
	{
		int32 Steep = 0;
		OutSites = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (Cell->bHasSite)
			{
				++OutSites;
				Steep += Cell->Site.SlopeDegrees >= 15.0f ? 1 : 0;
			}
		}
		return OutSites > 0 ? static_cast<double>(Steep) / OutSites : 0.0;
	};
	int32 SitesEight = 0;
	int32 SitesOne = 0;
	const double ShareEight = ShareSteep(EightCells, SitesEight);
	const double ShareOne = ShareSteep(OneCells, SitesOne);
	AddInfo(FString::Printf(TEXT("Steepest: 8 candidates %d sites, %.1f %% at 15 degrees or more; 1 candidate %d sites, %.1f %%"),
		SitesEight, 100.0 * ShareEight, SitesOne, 100.0 * ShareOne));
	AddInfo(FString::Printf(TEXT("Steepest: a cell of 8 candidates took %.2f ms at the median, %.2f at the 90th percentile, %.2f at most (this thread, one at a time)"),
		Times[Times.Num() / 2], Times[(Times.Num() * 9) / 10], Times.Last()));
	AddInfo(FString::Printf(TEXT("Steepest: 8 candidates by reject: %s"), *DescribeRejects(EightCells)));
	AddInfo(FString::Printf(TEXT("Steepest: 1 candidate by reject: %s"), *DescribeRejects(OneCells)));
	AddInfo(FString::Printf(TEXT("Steepest: 1 candidate, %s"), *DescribeSites(OneCells)));
	if (SitesEight < MinSites || SitesOne < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d and %d sites in the window"), SitesEight, SitesOne));
		return false;
	}
	TestTrue(TEXT("eight candidates put at least the share of one on ground of 15 degrees or more"), ShareEight >= ShareOne);

	// Every valid candidate steeper than the site (or as steep, with a lower k) was walked and did not reach
	FFailures Failures(*this);
	for (const FCellRef& Cell : EightCells)
	{
		if (!Cell->bHasSite)
		{
			continue;
		}
		const int32 Site = Cell->Site.Candidate;
		for (int32 K = 0; K < Cell->CandidateRejects.Num(); ++K)
		{
			const EReject Reject = Cell->CandidateRejects[K];
			if (K == Site || IsColumnReject(Reject))
			{
				continue;
			}
			const float Slope = Cell->CandidateSlopes[K];
			if (Slope > Cell->Site.SlopeDegrees || (Slope == Cell->Site.SlopeDegrees && K < Site))
			{
				Failures.Expect(IsWalkReject(Reject), FString::Printf(TEXT("cell (%d, %d): candidate %d (%.2f degrees) is steeper than the site (%.2f) and is %s"),
					Cell->Cell.X, Cell->Cell.Y, K, Slope, Cell->Site.SlopeDegrees, RejectName(Reject)));
			}
		}
	}
	TestEqual(TEXT("steeper valid candidates not walked or reached"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceCandidate0Test,
	"VoxelWorlds.Generation.CaveEntrances.Candidate0",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceCandidate0Test::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	Context.Settings.Candidates = 1;
	const double CellSize = Context.Settings.CellSize;
	const int32 Seed = Context.Noise.Seed;

	// Every site of the window stands at its cell's candidate 0, the first candidate's hashed point
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	FFailures Failures(*this);
	for (const FCellRef& Cell : Cells)
	{
		if (!Cell->bHasSite)
		{
			continue;
		}
		const FVector2D Expected = CandidatePoint(Seed, Cell->Cell, 0, CellSize);
		Failures.Expect(Cell->Site.Candidate == 0 && FMath::Abs(Cell->Site.Mouth.X - Expected.X) < 1.0e-6 && FMath::Abs(Cell->Site.Mouth.Y - Expected.Y) < 1.0e-6,
			FString::Printf(TEXT("cell (%d, %d): the mouth (%.3f, %.3f) is not the hashed point (%.3f, %.3f)"), Cell->Cell.X, Cell->Cell.Y,
				Cell->Site.Mouth.X, Cell->Site.Mouth.Y, Expected.X, Expected.Y));
	}

	// The recorded mouths (T5A record, section 4.14; mouths 2 and 7 are one place): each is its cell's first candidate's
	// hashed point, and a site here wherever the rule keeps one there. A mouth that is not a site is named with its
	// reject, and for a shallow step with the step and the column rule, from the test's own walk.
	const FVector2D Recorded[] = { { 5000.0, -66211.0 }, { -79562.0, 124469.0 }, { 39068.0, -66156.0 }, { -85139.0, 11608.0 }, { 153642.0, 5901.0 },
		{ 46071.0, -130142.0 }, { -79562.0, 124469.0 }, { 12131.0, 6531.0 }, { -51552.0, -50771.0 } };
	int32 Kept = 0;
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Recorded); ++Index)
	{
		const FIntPoint Cell = FVoxelCaveEntrances::CellAt(Context.Settings, Recorded[Index].X, Recorded[Index].Y);
		const FVector2D Expected = CandidatePoint(Seed, Cell, 0, CellSize);
		TestTrue(FString::Printf(TEXT("recorded mouth %d (%.0f, %.0f) is its cell's hashed point (%.2f, %.2f)"), Index + 1, Recorded[Index].X, Recorded[Index].Y,
			Expected.X, Expected.Y), FVector2D::Distance(Expected, Recorded[Index]) < 1.0);
		const TSharedRef<const FVoxelCaveEntranceCell> Result = FVoxelCaveEntrances::ComputeCell(Context, Cell);
		if (Result->bHasSite)
		{
			++Kept;
			TestTrue(FString::Printf(TEXT("recorded mouth %d is the site here"), Index + 1), FVector2D::Distance(FVector2D(Result->Site.Mouth), Expected) < 1.0e-6);
			AddInfo(FString::Printf(TEXT("recorded mouth %d: cell (%d, %d), a site here"), Index + 1, Cell.X, Cell.Y));
			continue;
		}
		const EReject Reject = Result->CandidateRejects.Num() ? Result->CandidateRejects[0] : EReject::None;
		FString Detail;
		if (Reject == EReject::ShallowStep)
		{
			const FWalkTrace Trace = TraceWalk(Context, Cell, 0);
			TestEqual(FString::Printf(TEXT("recorded mouth %d: the test's walk ends as the rule's"), Index + 1), RejectName(Trace.Reject), RejectName(Reject));
			Detail = FString::Printf(TEXT(" at step %d (cover %.0f): %s"), Trace.Step, Trace.Cover, *Trace.Why);
		}
		AddInfo(FString::Printf(TEXT("recorded mouth %d: cell (%d, %d), not a site here: %s%s"), Index + 1, Cell.X, Cell.Y, RejectName(Reject), *Detail));
	}
	AddInfo(FString::Printf(TEXT("Candidate0: %d sites in the window; %d of the nine recorded mouths are sites here"), Sites, Kept));
	TestEqual(TEXT("mouths off the hashed point"), Failures.Count, 0);
	return true;
}

namespace VoxelCaveEntranceTestUtil
{
	/**
	 * Every site of a window read again by the floor probe (FVoxelCaveEntrances::ProbeFloor, a voxel of tolerance): no
	 * opening over the drop, no cave floor standing over the tube's by more than the drop and a voxel at a centre arrival.
	 * The probe reads the tube's sides whatever the context's bProbeTubeSides; where the walk probed the centre line alone,
	 * an opening at a side is counted, not asserted.
	 * @param OutThrough Set to the sites that arrived through their floor
	 * @param OutCentre Set to the sites that arrived at their centre
	 * @param OutByHeading Set to the sites by their heading index
	 * @param OutPockets Set to the sites of either kind into a pocket (FVoxelCaveEntrances::IsPocket's Pocket)
	 * @param OutCentrePockets Set to the sites at their centre into a pocket (of OutPockets)
	 * @param OutCapped Set to the sites whose pocket fill held its cap before it could tell (IsPocket's Capped)
	 * @param OutStartNotCave Set to the sites whose arrival's nearest voxel, where IsPocket's fill starts, is not cave air
	 *        (air with the caves over rock without them; IsPocket's NotCaveAir, which the test's own read must match)
	 * @param OutSideViolations Set to the openings over the drop at a side, where the walk probed the centre line alone
	 * @return The deepest drop under an opening, over every site
	 */
	float ProbeFloors(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const TArray<FCellRef>& Cells, const TCHAR* Label, int32& OutThrough,
		int32& OutCentre, TArray<int32>& OutByHeading, int32& OutPockets, int32& OutCentrePockets, int32& OutCapped, int32& OutStartNotCave, int32& OutSideViolations)
	{
		OutSideViolations = 0;
		OutThrough = 0;
		OutCentre = 0;
		OutPockets = 0;
		OutCentrePockets = 0;
		OutCapped = 0;
		OutStartNotCave = 0;
		TArray<EVoxelCaveEntrancePocket> Pockets;
		Pockets.Init(EVoxelCaveEntrancePocket::Open, Cells.Num());
		TArray<bool> StartCave;
		StartCave.Init(true, Cells.Num());
		OutByHeading.Init(0, 8);
		float Deepest = 0.0f;
		TArray<FVoxelCaveEntranceFloorProbe> Probes;
		Probes.SetNum(Cells.Num());
		ParallelFor(Cells.Num(), [&](int32 Index)
		{
			if (Cells[Index]->bHasSite)
			{
				Probes[Index] = FVoxelCaveEntrances::ProbeFloor(Context, Cells[Index]->Site, Context.VoxelSize);
				Pockets[Index] = FVoxelCaveEntrances::IsPocket(Context, Cells[Index]->Site);
				// The fill's start by the fill's own test: air with the caves over rock without them
				const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize,
					VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, Context.VoxelSize, Cells[Index]->Site.Arrival));
				const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
				StartCave[Index] = !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
					&& FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
			}
		}, EParallelForFlags::Unbalanced);
		for (int32 Index = 0; Index < Cells.Num(); ++Index)
		{
			const FVoxelCaveEntranceCell& Cell = *Cells[Index];
			if (!Cell.bHasSite)
			{
				continue;
			}
			const FVoxelCaveEntranceFloorProbe& Probe = Probes[Index];
			(Cell.Site.bThroughFloor ? OutThrough : OutCentre) += 1;
			const bool bPocket = Pockets[Index] == EVoxelCaveEntrancePocket::Pocket;
			OutPockets += bPocket ? 1 : 0;
			OutCentrePockets += bPocket && !Cell.Site.bThroughFloor ? 1 : 0;
			OutCapped += Pockets[Index] == EVoxelCaveEntrancePocket::Capped ? 1 : 0;
			Failures.Expect((Pockets[Index] == EVoxelCaveEntrancePocket::NotCaveAir) == !StartCave[Index],
				FString::Printf(TEXT("%s cell (%d, %d): IsPocket answers %s where the test reads the arrival's nearest voxel as %s"), Label, Cell.Cell.X, Cell.Cell.Y,
					LexToString(Pockets[Index]), StartCave[Index] ? TEXT("cave air") : TEXT("not cave air")));
			if (!StartCave[Index])
			{
				++OutStartNotCave;
				Failures.Test.AddInfo(FString::Printf(TEXT("%s cell (%d, %d) heading %d%s: the arrival's nearest voxel is not cave air"), Label, Cell.Cell.X, Cell.Cell.Y,
					Cell.Site.Heading, Cell.Site.bThroughFloor ? TEXT(" through the floor") : TEXT(" at its centre")));
			}
			++OutByHeading[FMath::Clamp(Cell.Site.Heading, 0, 7)];
			Deepest = FMath::Max(Deepest, Probe.DeepestDrop);
			Failures.Expect(Probe.Probes > 0, FString::Printf(TEXT("%s cell (%d, %d): the floor probe looked at no point"), Label, Cell.Cell.X, Cell.Cell.Y));
			for (const FString& Violation : Probe.Violations)
			{
				if (!Context.bProbeTubeSides && (Violation.Contains(TEXT(", left:")) || Violation.Contains(TEXT(", right:"))))
				{
					++OutSideViolations;
					continue;
				}
				Failures.Add(FString::Printf(TEXT("%s cell (%d, %d) heading %d%s: %s"), Label, Cell.Cell.X, Cell.Cell.Y, Cell.Site.Heading,
					Cell.Site.bThroughFloor ? TEXT(" through the floor") : TEXT(""), *Violation));
			}
			Failures.Expect(Probe.ArrivalRise <= Context.Settings.ArrivalDrop + Context.VoxelSize,
				FString::Printf(TEXT("%s cell (%d, %d): the cave's floor stands %.1f over the tube's at the arrival"), Label, Cell.Cell.X, Cell.Cell.Y, Probe.ArrivalRise));
		}
		return Deepest;
	}

	/** The sites' count by heading index, as a line for the log */
	FString DescribeHeadings(const TArray<int32>& ByHeading)
	{
		FString Out;
		for (int32 Index = 0; Index < ByHeading.Num(); ++Index)
		{
			Out += FString::Printf(TEXT("%sh%d=%d"), Index ? TEXT(" ") : TEXT(""), Index, ByHeading[Index]);
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceFloorTest,
	"VoxelWorlds.Generation.CaveEntrances.Floor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceFloorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestEqual(TEXT("the fixture's drop is the default"), Context.Settings.ArrivalDrop, 100.0f);
	TestTrue(TEXT("the context probes the tube's sides by default"), Context.bProbeTubeSides);
	FFailures Failures(*this);

	// The main window: both kinds of arrival, every site's floor within the drop
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	int32 Through = 0;
	int32 Centre = 0;
	TArray<int32> ByHeading;
	int32 Pockets = 0;
	int32 CentrePockets = 0;
	int32 Capped = 0;
	int32 StartNotCave = 0;
	int32 SideOpenings = 0;
	const float Deepest = ProbeFloors(Failures, Context, Cells, TEXT("window"), Through, Centre, ByHeading, Pockets, CentrePockets, Capped, StartNotCave, SideOpenings);
	AddInfo(FString::Printf(TEXT("[EntranceFloor] window cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f headings %s; candidates by reject: %s"),
		Cells.Num(), Sites, Through, Pockets, Pockets - CentrePockets, CentrePockets, Sites - Pockets - Capped - StartNotCave, Capped, StartNotCave, Centre, Deepest, *DescribeHeadings(ByHeading), *DescribeRejects(Cells)));
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}
	TestTrue(TEXT("a site arrives through its floor"), Through > 0);
	TestTrue(TEXT("a site arrives at its centre"), Centre > 0);
	for (const FCellRef& Cell : Cells)
	{
		CheckCell(Failures, Context, *Cell, TEXT("window"));
	}

	// The same window with the centre line alone probed by the walk (the floor probe reads the sides whatever the flag)
	{
		FVoxelCaveEntranceContext Sides = Context;
		Sides.bProbeTubeSides = false;
		const TArray<FCellRef> SideCells = ComputeWindow(Sides, WindowMin, WindowCells, WindowCells);
		int32 SideThrough = 0;
		int32 SideCentre = 0;
		TArray<int32> SideByHeading;
		int32 SidePockets = 0;
		int32 SideCentrePockets = 0;
		int32 SideCapped = 0;
		int32 SideStartNotCave = 0;
		const float SideDeepest = ProbeFloors(Failures, Sides, SideCells, TEXT("centre only"), SideThrough, SideCentre, SideByHeading, SidePockets, SideCentrePockets, SideCapped, SideStartNotCave, SideOpenings);
		AddInfo(FString::Printf(TEXT("[EntranceFloor] centre_only cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f side_openings_over_drop=%d headings %s; candidates by reject: %s"),
			SideCells.Num(), CountSites(SideCells), SideThrough, SidePockets, SidePockets - SideCentrePockets, SideCentrePockets,
			CountSites(SideCells) - SidePockets - SideCapped - SideStartNotCave, SideCapped, SideStartNotCave, SideCentre, SideDeepest, SideOpenings, *DescribeHeadings(SideByHeading), *DescribeRejects(SideCells)));
		TestTrue(TEXT("centre only: not vacuous"), CountSites(SideCells) >= MinSites);
		for (const FCellRef& Cell : SideCells)
		{
			CheckCell(Failures, Sides, *Cell, TEXT("centre only"));
		}
	}

	// The relief world's 3 by 3 km
	{
		FHeldWorld Relief = MakeEntranceReliefWorld();
		const FVoxelCaveEntranceContext ReliefContext = MakeEntranceContext(*Relief.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*Relief.Config));
		const TArray<FCellRef> ReliefCells = ComputeWindow(ReliefContext, FIntPoint(-5, -5), 10, 10);
		int32 ReliefThrough = 0;
		int32 ReliefCentre = 0;
		TArray<int32> ReliefByHeading;
		int32 ReliefPockets = 0;
		int32 ReliefCentrePockets = 0;
		int32 ReliefCapped = 0;
		int32 ReliefStartNotCave = 0;
		const float ReliefDeepest = ProbeFloors(Failures, ReliefContext, ReliefCells, TEXT("relief"), ReliefThrough, ReliefCentre, ReliefByHeading, ReliefPockets, ReliefCentrePockets, ReliefCapped, ReliefStartNotCave, SideOpenings);
		AddInfo(FString::Printf(TEXT("[EntranceFloor] relief cells=%d sites=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d open=%d capped=%d not_cave=%d centre=%d deepest_drop=%.1f headings %s; candidates by reject: %s"),
			ReliefCells.Num(), CountSites(ReliefCells), ReliefThrough, ReliefPockets, ReliefPockets - ReliefCentrePockets, ReliefCentrePockets,
			CountSites(ReliefCells) - ReliefPockets - ReliefCapped - ReliefStartNotCave, ReliefCapped, ReliefStartNotCave, ReliefCentre, ReliefDeepest, *DescribeHeadings(ReliefByHeading), *DescribeRejects(ReliefCells)));
		TestTrue(TEXT("relief: not vacuous"), CountSites(ReliefCells) >= MinSites);
	}
	TestEqual(TEXT("sites whose tube's floor breaks the drop"), Failures.Count, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceHeadingsTest,
	"VoxelWorlds.Generation.CaveEntrances.Headings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceHeadingsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	const int32 Headings = Context.Settings.Headings;
	TestEqual(TEXT("the fixture walks the default headings"), Headings, FVoxelCaveEntranceSettings().Headings);
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const int32 Sites = CountSites(Cells);
	if (Sites < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites));
		return false;
	}

	// Each cell recomputed from its candidates' walks (WalkCandidate on every heading), on the workers: the site is the
	// deepest arriving heading of the first candidate in the order with any; the candidates before it arrive on none and
	// carry NoFloor where the floor refused a heading, else their first heading's reject
	TArray<TArray<FString>> Lines;
	Lines.SetNum(Cells.Num());
	TArray<int32> Walked;
	Walked.Init(0, Cells.Num());
	// The cells whose site is not their candidate's first arriving heading (the deepest kept, not the first)
	TArray<int32> PastFirst;
	PastFirst.Init(0, Cells.Num());
	ParallelFor(Cells.Num(), [&](int32 Index)
	{
		const FVoxelCaveEntranceCell& Cell = *Cells[Index];
		TArray<FString>& Out = Lines[Index];
		TArray<int32> Order;
		for (int32 K = 0; K < Cell.CandidateRejects.Num(); ++K)
		{
			if (!IsColumnReject(Cell.CandidateRejects[K]))
			{
				Order.Add(K);
			}
		}
		Order.Sort([&Cell](int32 A, int32 B)
		{
			return Cell.CandidateSlopes[A] > Cell.CandidateSlopes[B] || (Cell.CandidateSlopes[A] == Cell.CandidateSlopes[B] && A < B);
		});
		for (const int32 K : Order)
		{
			bool bArrived = false;
			bool bFloor = false;
			EReject First = EReject::None;
			FVoxelCaveEntranceSite Best;
			int32 BestHeading = -1;
			int32 FirstArriving = -1;
			for (int32 H = 0; H < Headings; ++H)
			{
				FVoxelCaveEntranceSite Site;
				const EReject Reject = FVoxelCaveEntrances::WalkCandidate(Context, Cell.Cell, K, H, Site);
				++Walked[Index];
				if (Reject == EReject::None)
				{
					if (Site.Heading != H)
					{
						Out.Add(FString::Printf(TEXT("candidate %d heading %d: the walk's site carries heading %d"), K, H, Site.Heading));
					}
					FirstArriving = FirstArriving < 0 ? H : FirstArriving;
					if (!bArrived || Site.ArrivalDepth > Best.ArrivalDepth)
					{
						Best = Site;
						BestHeading = H;
						bArrived = true;
					}
					continue;
				}
				bFloor |= Reject == EReject::NoFloor;
				First = H == 0 ? Reject : First;
			}
			const EReject Expected = bArrived ? EReject::None : (bFloor ? EReject::NoFloor : First);
			if (Cell.CandidateRejects[K] != Expected)
			{
				Out.Add(FString::Printf(TEXT("candidate %d: the cell's reject %s, its headings' %s"), K, RejectName(Cell.CandidateRejects[K]), RejectName(Expected)));
			}
			if (!bArrived)
			{
				continue;
			}
			// The first candidate in the order with an arriving heading: the site, the deepest of its headings
			if (!Cell.bHasSite || Cell.Site.Candidate != K)
			{
				Out.Add(FString::Printf(TEXT("candidate %d arrives on heading %d, steeper than the site (has site %d, candidate %d)"), K, BestHeading, Cell.bHasSite,
					Cell.Site.Candidate));
				break;
			}
			PastFirst[Index] = Cell.Site.Heading != FirstArriving ? 1 : 0;
			FVoxelCaveEntranceCell Recomputed;
			Recomputed.Cell = Cell.Cell;
			Recomputed.bHasSite = true;
			Recomputed.Site = Best;
			Recomputed.CandidateRejects = Cell.CandidateRejects;
			Recomputed.CandidateSlopes = Cell.CandidateSlopes;
			FString Why;
			if (!SameCell(Cell, Recomputed, Why) || Cell.Site.Heading != BestHeading)
			{
				Out.Add(FString::Printf(TEXT("the site (heading %d, depth %.2f) is not the deepest arriving heading %d (depth %.2f): %s"), Cell.Site.Heading,
					Cell.Site.ArrivalDepth, BestHeading, Best.ArrivalDepth, *Why));
			}
			break;
		}
	}, EParallelForFlags::Unbalanced);

	FFailures Failures(*this);
	int32 Walks = 0;
	int32 DeeperThanFirst = 0;
	for (int32 Index = 0; Index < Cells.Num(); ++Index)
	{
		Walks += Walked[Index];
		DeeperThanFirst += PastFirst[Index];
		for (const FString& Line : Lines[Index])
		{
			Failures.Add(FString::Printf(TEXT("cell (%d, %d): %s"), Cells[Index]->Cell.X, Cells[Index]->Cell.Y, *Line));
		}
	}

	// The same window computed again, on this thread and in the reverse order: the same cells
	int32 Differ = 0;
	for (int32 Index = Cells.Num() - 1; Index >= 0; --Index)
	{
		FString Why;
		if (!SameCell(*Cells[Index], *FVoxelCaveEntrances::ComputeCell(Context, Cells[Index]->Cell), Why))
		{
			++Differ;
			Failures.Add(FString::Printf(TEXT("cell (%d, %d) computed again differs in %s"), Cells[Index]->Cell.X, Cells[Index]->Cell.Y, *Why));
		}
	}

	// One heading: every site takes heading 0
	FVoxelCaveEntranceContext One = Context;
	One.Settings.Headings = 1;
	const TArray<FCellRef> OneCells = ComputeWindow(One, WindowMin, WindowCells, WindowCells);
	int32 OneSites = 0;
	for (const FCellRef& Cell : OneCells)
	{
		if (Cell->bHasSite)
		{
			++OneSites;
			Failures.Expect(Cell->Site.Heading == 0, FString::Printf(TEXT("one heading: cell (%d, %d) takes heading %d"), Cell->Cell.X, Cell->Cell.Y, Cell->Site.Heading));
		}
	}
	TArray<int32> ByHeading;
	ByHeading.Init(0, Headings);
	for (const FCellRef& Cell : Cells)
	{
		if (Cell->bHasSite)
		{
			++ByHeading[FMath::Clamp(Cell->Site.Heading, 0, Headings - 1)];
		}
	}
	AddInfo(FString::Printf(TEXT("[EntranceHeadings] cells=%d sites=%d (one heading %d) walks=%d deeper_than_first=%d headings %s; candidates by reject: %s; one heading: %s"), Cells.Num(), Sites,
		OneSites, Walks, DeeperThanFirst, *DescribeHeadings(ByHeading), *DescribeRejects(Cells), *DescribeRejects(OneCells)));
	TestTrue(TEXT("one heading: not vacuous"), OneSites >= MinSites);
	TestTrue(TEXT("a site takes a heading other than the first"), ByHeading[0] < Sites);
	// Keeping the first arriving heading instead of the deepest would pass every check above but this one
	TestTrue(TEXT("a site keeps a deeper heading than its candidate's first arriving one"), DeeperThanFirst > 0);
	TestEqual(TEXT("cells computed again that differ"), Differ, 0);
	TestEqual(TEXT("sites off the deepest heading of the steepest arriving candidate"), Failures.Count, 0);
	return true;
}

namespace VoxelCaveEntranceCarveTestUtil
{
	using namespace VoxelCaveEntranceTestUtil;

	/** Every site the store holds */
	TArray<FVoxelCaveEntranceSite> AllSites(const FVoxelCaveEntrances& Store)
	{
		TArray<FVoxelCaveEntranceSite> Sites;
		Store.ListSites(FBox2D(FVector2D(-1.0e12), FVector2D(1.0e12)), Sites);
		return Sites;
	}

	/** The sites whose bounds grown by Grow meet a box */
	FSiteList SitesNear(const TArray<FVoxelCaveEntranceSite>& Sites, const FBox& Box, double Grow)
	{
		FSiteList Out;
		for (const FVoxelCaveEntranceSite& Site : Sites)
		{
			if (Site.Bounds.ExpandBy(Grow).Intersect(Box))
			{
				Out.Add(&Site);
			}
		}
		return Out;
	}

	/** The distance from a point to a segment, in double */
	double SegmentDistance3D(const FVector& P, const FVector& A, const FVector& B)
	{
		const FVector AB = B - A;
		const double T = FMath::Clamp(FVector::DotProduct(P - A, AB) / FMath::Max(AB.SizeSquared(), 1.0e-9), 0.0, 1.0);
		return FVector::Distance(P, A + AB * T);
	}

	/**
	 * The distance from a point to the nearest tube axis of a list of sites, in double. A site whose bounds grown by Reach
	 * miss the point is skipped: its axis is farther than the radius plus Reach.
	 */
	double AxisDistance(const FSiteList& Sites, const FVector& P, double Reach)
	{
		double Best = TNumericLimits<double>::Max();
		for (const FVoxelCaveEntranceSite* Site : Sites)
		{
			if (!Site->Bounds.ExpandBy(Reach).IsInsideOrOn(P))
			{
				continue;
			}
			for (int32 Index = 0; Index + 1 < Site->Points.Num(); ++Index)
			{
				Best = FMath::Min(Best, SegmentDistance3D(P, Site->Points[Index], Site->Points[Index + 1]));
			}
		}
		return Best;
	}

	/**
	 * The timing fixture's chunks: chunks a tunnel's axis passes through, spread over the sites (every k-th of their
	 * sorted list), and surface chunks no tunnel reaches (the chunk holding the generated height at the middle of a
	 * lattice of columns over the window, kept where the request with the store builds no row). The store's cells in each
	 * listed chunk's reach are stored.
	 *
	 * @param S The entrance world and its store
	 * @param Sites Every site the store holds (AllSites)
	 * @param CrossedCount How many crossed chunks are wanted
	 * @param UnreachedCount How many unreached chunks are wanted
	 * @param OutCrossed Set to the crossed chunks, at most CrossedCount
	 * @param OutUnreached Set to the unreached chunks, at most UnreachedCount
	 * @return Whether both counts were met
	 */
	bool MakeTimingChunks(FStoreWorld& S, const TArray<FVoxelCaveEntranceSite>& Sites, int32 CrossedCount, int32 UnreachedCount,
		TArray<FIntVector>& OutCrossed, TArray<FIntVector>& OutUnreached)
	{
		const FGrid Grid(S.Config());
		OutCrossed.Reset();
		OutUnreached.Reset();
		{
			TSet<FIntVector> Set;
			for (const FVoxelCaveEntranceSite& Site : Sites)
			{
				AddChunksAlong(Site, Grid, 0.0, Set);
			}
			TArray<FIntVector> Sorted = Set.Array();
			Sorted.Sort([](const FIntVector& A, const FIntVector& B)
			{
				return A.Y != B.Y ? A.Y < B.Y : (A.X != B.X ? A.X < B.X : A.Z < B.Z);
			});
			const int32 Stride = FMath::Max(1, Sorted.Num() / CrossedCount);
			for (int32 Index = 0; Index < Sorted.Num() && OutCrossed.Num() < CrossedCount; Index += Stride)
			{
				OutCrossed.Add(Sorted[Index]);
			}
		}
		const double ChunkSize = Grid.ChunkWorldSize();
		for (int32 Y = -56; Y <= 56 && OutUnreached.Num() < UnreachedCount; Y += 7)
		{
			for (int32 X = -56; X <= 56 && OutUnreached.Num() < UnreachedCount; X += 7)
			{
				const FVector Middle = Grid.ChunkOrigin(FIntVector(X, Y, 0)) + FVector(0.5 * ChunkSize, 0.5 * ChunkSize, 0.0);
				const double Height = HeightAt(S.Context, Middle.X, Middle.Y);
				const FIntVector Coord = Grid.ChunkOfPosition(FVector(Middle.X, Middle.Y, Height));
				EnsureCells(S.Context, *S.Store, Grid.ChunkBox(Coord));
				FVoxelNoiseGenerationRequest Request = MakeWorldRequest(S.Config(), Coord);
				Request.CaveEntrances = S.Store;
				FVoxelChunkEntranceSegments Segments;
				FVoxelChunkEntranceSegments::Build(Request, Segments);
				if (Segments.Num() == 0)
				{
					OutUnreached.Add(Coord);
				}
			}
		}
		for (const FIntVector& Coord : OutCrossed)
		{
			EnsureCells(S.Context, *S.Store, Grid.ChunkBox(Coord));
		}
		return OutCrossed.Num() == CrossedCount && OutUnreached.Num() == UnreachedCount;
	}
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
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceReachesCaveTest,
	"VoxelWorlds.Generation.CaveEntrances.ReachesCave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceReachesCaveTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FFailures Failures(*this);
	// One window of a world: every site's arrival is cave air, and its tube joins cave air beyond R + 2V of its axis or is
	// a pocket, counted and logged whichever way it arrived; the pockets stay under 5 % of the window's sites
	auto RunWindow = [this, &Failures](FStoreWorld& S, const TCHAR* Window, const FIntPoint& Min, int32 NX, int32 NY) -> bool
	{
		if (!S.Store.IsValid())
		{
			AddError(FString::Printf(TEXT("%s: the entrance world makes no store"), Window));
			return false;
		}
		const TArray<FCellRef> Cells = ComputeWindow(S.Context, Min, NX, NY);
		StoreAll(*S.Store, Cells);
		const FSiteList Sites = FirstSites(Cells, Cells.Num());
		if (Sites.Num() < MinSites)
		{
			AddError(FString::Printf(TEXT("%s: vacuous: %d sites in the window"), Window, Sites.Num()));
			return false;
		}
		const FGrid Grid(S.Config());
		int32 Open = 0;
		int32 StepSolid = 0;
		int32 StepNearestSolid = 0;
		int32 StepFieldSolid = 0;
		int32 StepAsked = 0;
		int32 CaveWithout = 0;
		int32 CaveWithinRadius = 0;
		// The fill of the air the tube joins: its cap, and the sites by how much cave air beyond the tube they join
		constexpr int32 FillCap = 4000;
		int32 JoinedUnder50 = 0;
		int32 JoinedUnder200 = 0;
		int32 JoinedCapped = 0;
		int64 JoinedTotal = 0;
		TArray<FString> SmallJoins;
		// The tunnels through the floor, and the pockets of each kind (no cave air beyond R + 2V of the axis) by the chunk fill
		// below and by FVoxelCaveEntrances::IsPocket
		int32 ThroughFloor = 0;
		int32 PocketsThrough = 0;
		int32 PocketsCentre = 0;
		int32 IsPocketThrough = 0;
		int32 IsPocketCentre = 0;
		int32 IsPocketOpen = 0;
		int32 IsPocketCapped = 0;
		int32 IsPocketNotCave = 0;
		TArray<FString> Pockets;
		constexpr int32 Batch = 24;
		for (int32 First = 0; First < Sites.Num(); First += Batch)
		{
			const int32 Last = FMath::Min(First + Batch, Sites.Num());
			TSet<FIntVector> Set;
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FVoxelCaveEntranceSite& Site = *Sites[Index];
				const FIntVector Nearest = Grid.Nearest(Site.Arrival);
				for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
				{
					Set.Add(Grid.ChunkOfVoxel(Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1)));
				}
				AddCornerChunks(Grid, Site.Arrival, Set);
				AddCornerChunks(Grid, Site.bThroughFloor ? Site.Points.Last() : Site.Points[Site.Points.Num() - 2], Set);
			}
			FChunks With;
			FChunks Without;
			GeneratePairs(S, S.Store, S.Context, Set.Array(), With, Without);
			for (int32 Index = First; Index < Last; ++Index)
			{
				const FVoxelCaveEntranceSite& Site = *Sites[Index];
				const FString Label = FString::Printf(TEXT("%s: site of cell (%d, %d)"), Window, Site.Cell.X, Site.Cell.Y);
				// The arrival's 8 corners with the store: the nearest voxel is one of them (the tube's own air; the fill below is
				// what shows the tube opens into more than itself)
				const FIntVector Base = Grid.Floor(Site.Arrival);
				bool bAirWith = false;
				for (int32 Corner = 0; Corner < 8; ++Corner)
				{
					bAirWith |= !VoxelAt(With, Grid, Base + FIntVector(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1))->IsSolid();
				}
				// Without it, cave air in the arrival's neighbourhood: its nearest voxel and the 26 about it, air carrying the
				// underground flag (open air over a shallow arrival is not a cave)
				const FIntVector Nearest = Grid.Nearest(Site.Arrival);
				bool bAirWithout = false;
				for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
				{
					const FVoxelData* Voxel = VoxelAt(Without, Grid, Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1));
					bAirWithout |= !Voxel->IsSolid() && Voxel->HasUndergroundFlag();
				}
				Open += bAirWith ? 1 : 0;
				CaveWithout += bAirWithout ? 1 : 0;
				switch (FVoxelCaveEntrances::IsPocket(S.Context, Site))
				{
				case EVoxelCaveEntrancePocket::Pocket: (Site.bThroughFloor ? IsPocketThrough : IsPocketCentre) += 1; break;
				case EVoxelCaveEntrancePocket::Capped: ++IsPocketCapped; break;
				case EVoxelCaveEntrancePocket::NotCaveAir: ++IsPocketNotCave; break;
				default: ++IsPocketOpen; break;
				}
				// Through the floor the arrival is the opening's point: rock without the caves and air with them, by the reader
				if (Site.bThroughFloor)
				{
					++ThroughFloor;
					const bool bReaderAir = !FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid();
					const bool bReaderRock = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, nullptr,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid();
					Failures.Expect(bReaderAir && bReaderRock, FString::Printf(TEXT("%s: the opening (%.0f, %.0f, %.0f) is not cave by the reader (air with the caves %d, rock without %d)"),
						*Label, Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z, bReaderAir ? 1 : 0, bReaderRock ? 1 : 0));
				}
				Failures.Expect(bAirWith, FString::Printf(TEXT("%s: the arrival (%.0f, %.0f, %.0f) is closed in its chunk"), *Label, Site.Arrival.X, Site.Arrival.Y, Site.Arrival.Z));

				// With it, the air the tube joins: a 6-connected fill over the air of the arrival's chunk and the chunks that touch
				// it, from the air voxel nearest the arrival, through the tube (within R + 2V of the axis) and cave air (the
				// underground flag; open air outside the tube is not passed, so the fill cannot leave by the mouth). The tube opens
				// into a cave when the fill reaches air farther than R + 2V from every segment of the axis.
				if (bAirWith)
				{
					const double Tube = S.R() + 2.0 * S.V();
					const FIntVector ArrivalChunk = Grid.ChunkOfVoxel(Nearest);
					FChunks Extra;
					FChunks Unused;
					auto FillVoxel = [&](const FIntVector& Global) -> const FVoxelData*
					{
						const FIntVector Chunk = Grid.ChunkOfVoxel(Global);
						const FIntVector Off = Chunk - ArrivalChunk;
						if (FMath::Abs(Off.X) > 1 || FMath::Abs(Off.Y) > 1 || FMath::Abs(Off.Z) > 1)
						{
							return nullptr;
						}
						if (const FVoxelData* Voxel = VoxelAt(With, Grid, Global))
						{
							return Voxel;
						}
						if (!Extra.Contains(Chunk))
						{
							GeneratePairs(S, S.Store, S.Context, { Chunk }, Extra, Unused, TFunction<void(FVoxelNoiseGenerationRequest&)>(), false);
						}
						return VoxelAt(Extra, Grid, Global);
					};
					auto FromAxis = [&](const FIntVector& Global)
					{
						const FVector P = Grid.Origin + FVector(Global) * Grid.VoxelSize;
						double Best = TNumericLimits<double>::Max();
						for (int32 Point = 0; Point + 1 < Site.Points.Num(); ++Point)
						{
							Best = FMath::Min(Best, SegmentDistance3D(P, Site.Points[Point], Site.Points[Point + 1]));
						}
						return Best;
					};
					FIntVector Start = Nearest;
					double StartDistance = -1.0;
					for (int32 Neighbour = 0; Neighbour < 27; ++Neighbour)
					{
						const FIntVector Global = Nearest + FIntVector(Neighbour % 3 - 1, (Neighbour / 3) % 3 - 1, Neighbour / 9 - 1);
						const FVoxelData* Voxel = FillVoxel(Global);
						const double Distance = FVector::Dist(Grid.Origin + FVector(Global) * Grid.VoxelSize, Site.Arrival);
						if (Voxel && !Voxel->IsSolid() && (StartDistance < 0.0 || Distance < StartDistance))
						{
							Start = Global;
							StartDistance = Distance;
						}
					}
					TArray<FIntVector> Queue;
					TSet<FIntVector> Seen;
					Queue.Add(Start);
					Seen.Add(Start);
					int32 Beyond = 0;
					int32 BeyondWall = 0;
					bool bCapped = false;
					static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
					for (int32 Head = 0; Head < Queue.Num(); ++Head)
					{
						if (Queue.Num() >= FillCap)
						{
							bCapped = true;
							break;
						}
						const FIntVector Current = Queue[Head];
						for (const FIntVector& Step : Steps)
						{
							const FIntVector Next = Current + Step;
							if (Seen.Contains(Next))
							{
								continue;
							}
							const FVoxelData* Voxel = FillVoxel(Next);
							if (!Voxel || Voxel->IsSolid())
							{
								continue;
							}
							const double Distance = FromAxis(Next);
							const bool bOutside = Distance > Tube;
							if (bOutside && !Voxel->HasUndergroundFlag())
							{
								continue;
							}
							Seen.Add(Next);
							Queue.Add(Next);
							Beyond += bOutside ? 1 : 0;
							BeyondWall += Distance > S.R() + S.V() && Voxel->HasUndergroundFlag() ? 1 : 0;
						}
					}
					JoinedUnder50 += Beyond < 50 ? 1 : 0;
					JoinedUnder200 += Beyond < 200 ? 1 : 0;
					JoinedCapped += bCapped ? 1 : 0;
					JoinedTotal += Beyond;
					if (Beyond < 50)
					{
						SmallJoins.Add(FString::Printf(TEXT("cell (%d, %d) mouth (%.0f, %.0f, %.0f): %d voxels of cave air beyond the tube (fill %d%s)"),
							Site.Cell.X, Site.Cell.Y, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z, Beyond, Queue.Num(), bCapped ? TEXT(", capped") : TEXT("")));
					}
					if (Beyond == 0)
					{
						// A pocket, whichever way the tunnel arrived: counted, not failed (the header comment says why)
						(Site.bThroughFloor ? PocketsThrough : PocketsCentre) += 1;
						Pockets.Add(FString::Printf(TEXT("cell (%d, %d) mouth (%.0f, %.0f, %.0f) %s heading %d (fill %d voxels, %d of cave air beyond R + V)"),
							Site.Cell.X, Site.Cell.Y, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z, Site.bThroughFloor ? TEXT("through the floor") : TEXT("at its centre"),
							Site.Heading, Queue.Num(), BeyondWall));
					}
				}
				if (!bAirWithout)
				{
					// What the rule saw at the arrival, and how far the nearest air of the chunk without the store lies
					const FVoxelData Point = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes);
					const FVoxelData Rock = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Arrival, S.V(), S.Context.Noise, nullptr, nullptr,
						S.Context.Water, S.Context.bEnableBiomes);
					FChunks Wide;
					FChunks Unused;
					TSet<FIntVector> WideSet;
					for (int32 Neighbour = 0; Neighbour < 729; ++Neighbour)
					{
						WideSet.Add(Grid.ChunkOfVoxel(Nearest + FIntVector(Neighbour % 9 - 4, (Neighbour / 9) % 9 - 4, Neighbour / 81 - 4)));
					}
					GeneratePairs(S, S.Store, S.Context, WideSet.Array(), Unused, Wide);
					// The arrival on a cave's wall (the rule read air at the point, the grid holds rock about it): the tunnel reaches
					// the cave when the cave's air in the chunk lies within the tube's radius of the arrival
					double Air = -1.0;
					for (int32 Neighbour = 0; Neighbour < 729; ++Neighbour)
					{
						const FIntVector Global = Nearest + FIntVector(Neighbour % 9 - 4, (Neighbour / 9) % 9 - 4, Neighbour / 81 - 4);
						const double Distance = FVector::Dist(Grid.Origin + FVector(Global) * Grid.VoxelSize, Site.Arrival);
						const FVoxelData* Voxel = VoxelAt(Wide, Grid, Global);
						if (!Voxel->IsSolid() && Voxel->HasUndergroundFlag() && (Air < 0.0 || Distance < Air))
						{
							Air = Distance;
						}
					}
					if (Air >= 0.0 && Air <= S.R())
					{
						++CaveWithinRadius;
					}
					else
					{
						Failures.Add(FString::Printf(TEXT("%s: without the store no cave air within the tube's radius of the arrival (the point's density with the caves %d, without %d; the nearest air within 4 voxels %.0f away, -1 none)"),
							*Label, Point.Density, Rock.Density, Air));
					}
					AddInfo(FString::Printf(TEXT("ReachesCave: %s: the arrival on the cave's wall (the point's density with the caves %d, without %d); the cave's nearest air in the chunk %.0f from it, the tube's radius %.0f"),
						*Label, Point.Density, Rock.Density, Air, S.R()));
				}
				// The step before the arrival, where the walk was still in rock (the lifted mouth is no step): through the floor the
				// last step, over the opening, where the walk found rock with the caves (a step in the open is not asked). The rule
				// reads the step's point; the chunk holds the grid about it, and a step within a voxel of the cave's wall can have
				// air at its nearest voxel: the chunk holds rock there when one of its 8 corners is solid. The nearest voxel and the
				// corners' densities interpolated at the step are counted too.
				const bool bStepAsked = Site.bThroughFloor
					? FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Site.Points.Last(), S.V(), S.Context.Noise, nullptr, S.Context.Caves,
						S.Context.Water, S.Context.bEnableBiomes).IsSolid()
					: Site.Points.Num() > 2;
				if (bStepAsked)
				{
					++StepAsked;
					const FVector Step = Site.bThroughFloor ? Site.Points.Last() : Site.Points[Site.Points.Num() - 2];
					const FIntVector StepBase = Grid.Floor(Step);
					const FVector Fraction = (Step - Grid.Origin) / Grid.VoxelSize - FVector(StepBase);
					double Field = 0.0;
					bool bRock = false;
					for (int32 Corner = 0; Corner < 8; ++Corner)
					{
						const FIntVector Offset(Corner & 1, (Corner >> 1) & 1, (Corner >> 2) & 1);
						const FVoxelData& Voxel = *VoxelAt(Without, Grid, StepBase + Offset);
						const double Weight = (Offset.X ? Fraction.X : 1.0 - Fraction.X) * (Offset.Y ? Fraction.Y : 1.0 - Fraction.Y) * (Offset.Z ? Fraction.Z : 1.0 - Fraction.Z);
						Field += Weight * Voxel.Density;
						bRock |= Voxel.IsSolid();
					}
					StepNearestSolid += VoxelAt(Without, Grid, Grid.Nearest(Step))->IsSolid() ? 1 : 0;
					StepFieldSolid += Field >= VOXEL_SURFACE_THRESHOLD ? 1 : 0;
					StepSolid += bRock ? 1 : 0;
					if (!bRock)
					{
						const FVoxelData Point = FVoxelSurfaceQuery::GenerateVoxelAt(*S.Context.WorldMode, Step, S.V(), S.Context.Noise, nullptr, S.Context.Caves,
							S.Context.Water, S.Context.bEnableBiomes);
						Failures.Add(FString::Printf(TEXT("%s: without the store the step before the arrival has no rock on its corners (field %.1f; the point itself %d)"),
							*Label, Field, Point.Density));
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("ReachesCave %s: %d sites; arrival open with the store %d; air in the arrival's neighbourhood without it %d (and %d more within the tube's radius); the step before the arrival without it: rock on its corners %d, its nearest voxel solid %d, its interpolated field solid %d, of %d"),
			Window, Sites.Num(), Open, CaveWithout, CaveWithinRadius, StepSolid, StepNearestSolid, StepFieldSolid, StepAsked));
		AddInfo(FString::Printf(TEXT("ReachesCave %s: cave air the tube joins beyond R + 2V of its axis (a fill capped at %d voxels): under 50 voxels at %d sites, under 200 at %d, the cap reached at %d, of %d; %lld voxels in all"),
			Window, FillCap, JoinedUnder50, JoinedUnder200, JoinedCapped, Sites.Num(), JoinedTotal));
		for (const FString& Small : SmallJoins)
		{
			AddInfo(FString::Printf(TEXT("ReachesCave %s: a small join: %s"), Window, *Small));
		}
		const int32 Centre = Sites.Num() - ThroughFloor;
		const int32 PocketsAll = PocketsThrough + PocketsCentre;
		AddInfo(FString::Printf(TEXT("[EntrancePockets] %s sites=%d centre=%d through_floor=%d pockets=%d pockets_through_floor=%d pockets_centre=%d share=%.1f%% is_pocket_through_floor=%d is_pocket_centre=%d is_pocket_open=%d is_pocket_capped=%d is_pocket_not_cave=%d%s%s"),
			Window, Sites.Num(), Centre, ThroughFloor, PocketsAll, PocketsThrough, PocketsCentre, 100.0 * PocketsAll / Sites.Num(), IsPocketThrough, IsPocketCentre,
			IsPocketOpen, IsPocketCapped, IsPocketNotCave,
			Pockets.IsEmpty() ? TEXT("") : TEXT(": "), *FString::Join(Pockets, TEXT("; "))));
		TestTrue(FString::Printf(TEXT("%s: pockets of either kind (%d) are under 5 %% of the window's %d sites"), Window, PocketsAll, Sites.Num()),
			PocketsAll * 20 < Sites.Num());
		return true;
	};
	FStoreWorld Main(MakeEntranceWorld());
	const bool bMain = RunWindow(Main, TEXT("window"), WindowMin, WindowCells, WindowCells);
	FStoreWorld Relief(MakeEntranceReliefWorld());
	const bool bRelief = RunWindow(Relief, TEXT("relief"), FIntPoint(-5, -5), 10, 10);
	TestEqual(TEXT("sites whose tunnel does not reach its cave in the chunks"), Failures.Count, 0);
	return bMain && bRelief;
}

namespace VoxelCaveEntrancePocketTestUtil
{
	using namespace VoxelCaveEntranceCarveTestUtil;

	/** Cave air by the single-voxel reader, as FVoxelCaveEntrances::IsPocket reads it: air with the caves over rock without them */
	bool IsCaveAir(const FVoxelCaveEntranceContext& Context, const FIntVector& Index)
	{
		const FVoxelConditioning* Conditioning = Context.Conditioning.IsEmpty() ? nullptr : &Context.Conditioning;
		const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, Context.VoxelSize, Index);
		return !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid()
			&& FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, P, Context.VoxelSize, Context.Noise, Conditioning, nullptr, Context.Water, Context.bEnableBiomes).IsSolid();
	}

	/**
	 * The test's own fill of a site's cave air with no cap but a safety bound: how many voxels it held, and whether it
	 * reached cave air farther than R + 2V from the axis.
	 */
	int32 FillUncapped(const FVoxelCaveEntranceContext& Context, const FVoxelCaveEntranceSite& Site, bool& bOutBeyond)
	{
		const double V = Context.VoxelSize;
		const double Tube = 0.5 * Context.Settings.Width + 2.0 * V;
		const FIntVector Start = VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Site.Arrival);
		TArray<FIntVector> Queue = { Start };
		TSet<FIntVector> Seen = { Start };
		bOutBeyond = false;
		static const FIntVector Steps[6] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
		for (int32 Head = 0; Head < Queue.Num() && Queue.Num() < 200000 && !bOutBeyond; ++Head)
		{
			for (const FIntVector& Step : Steps)
			{
				const FIntVector Next = Queue[Head] + Step;
				if (Seen.Contains(Next))
				{
					continue;
				}
				Seen.Add(Next);
				if (!IsCaveAir(Context, Next))
				{
					continue;
				}
				const FVector P = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, Next);
				double Best = TNumericLimits<double>::Max();
				for (int32 Point = 0; Point + 1 < Site.Points.Num(); ++Point)
				{
					Best = FMath::Min(Best, SegmentDistance3D(P, Site.Points[Point], Site.Points[Point + 1]));
				}
				bOutBeyond |= Best > Tube;
				Queue.Add(Next);
			}
		}
		return Queue.Num();
	}

	/**
	 * A raster of lines along X, spaced closer than the tube's reach, filling a cube about a point: as a site's axis, every
	 * voxel of the cube lies within R + 2V of it, so a fill from the point leaves the footprint only past the cube's faces.
	 */
	TArray<FVector> MakeRaster(const FVector& Centre, double Half, double Spacing)
	{
		TArray<FVector> Points;
		const int32 Lines = FMath::CeilToInt32(2.0 * Half / Spacing);
		for (int32 K = 0; K <= Lines; ++K)
		{
			for (int32 J = 0; J <= Lines; ++J)
			{
				const bool bForward = (K * (Lines + 1) + J) % 2 == 0;
				const FVector Row(Centre.X, Centre.Y - Half + J * Spacing, Centre.Z - Half + K * Spacing);
				Points.Add(Row + FVector(bForward ? -Half : Half, 0.0, 0.0));
				Points.Add(Row + FVector(bForward ? Half : -Half, 0.0, 0.0));
			}
		}
		return Points;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntrancePocketStatesTest,
	"VoxelWorlds.Generation.CaveEntrances.PocketStates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntrancePocketStatesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntrancePocketTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	const double V = Context.VoxelSize;
	const TArray<FCellRef> Cells = ComputeWindow(Context, WindowMin, WindowCells, WindowCells);
	const FSiteList Sites = FirstSites(Cells, Cells.Num());
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	TArray<EVoxelCaveEntrancePocket> States;
	States.SetNum(Sites.Num());
	ParallelFor(Sites.Num(), [&](int32 Index) { States[Index] = FVoxelCaveEntrances::IsPocket(Context, *Sites[Index]); }, EParallelForFlags::Unbalanced);
	FSiteList Open;
	FSiteList Pockets;
	int32 Counts[4] = {};
	for (int32 Index = 0; Index < Sites.Num(); ++Index)
	{
		++Counts[static_cast<int32>(States[Index])];
		if (States[Index] == EVoxelCaveEntrancePocket::Open)
		{
			Open.Add(Sites[Index]);
		}
		else if (States[Index] == EVoxelCaveEntrancePocket::Pocket)
		{
			Pockets.Add(Sites[Index]);
		}
	}
	AddInfo(FString::Printf(TEXT("[EntrancePocketStates] defaults: sites=%d open=%d pocket=%d capped=%d not_cave=%d cap=%d"), Sites.Num(),
		Counts[0], Counts[1], Counts[2], Counts[3], VoxelCaveEntranceRules::PocketFillCap(Context.Settings.Width, V)));
	if (!TestTrue(TEXT("the window holds open sites"), Open.Num() > 0))
	{
		return false;
	}

	// A wide tube in open cave air: the open sites asked again at a width of 1200 (R + 2V is 10 voxels), where a fixed cap
	// of 400 voxels tripped before the fill could leave the footprint at some of them: none holds the cap now
	{
		FVoxelCaveEntranceContext Wide = Context;
		Wide.Settings.Width = 1200.0f;
		TArray<EVoxelCaveEntrancePocket> WideStates;
		WideStates.SetNum(Open.Num());
		ParallelFor(Open.Num(), [&](int32 Index) { WideStates[Index] = FVoxelCaveEntrances::IsPocket(Wide, *Open[Index]); }, EParallelForFlags::Unbalanced);
		int32 WideCounts[4] = {};
		for (const EVoxelCaveEntrancePocket State : WideStates)
		{
			++WideCounts[static_cast<int32>(State)];
		}
		AddInfo(FString::Printf(TEXT("[EntrancePocketStates] width 1200 on the open sites: sites=%d open=%d pocket=%d capped=%d not_cave=%d cap=%d"), Open.Num(),
			WideCounts[0], WideCounts[1], WideCounts[2], WideCounts[3], VoxelCaveEntranceRules::PocketFillCap(Wide.Settings.Width, V)));
		TestTrue(TEXT("width 1200: most sites open at the default width open at this width too"), WideCounts[0] * 2 > Open.Num());
		TestEqual(TEXT("width 1200: no fill holds its cap before it can tell (a cap of 400 left 52 of these sites capped, read as pockets)"), WideCounts[2], 0);
		TestEqual(TEXT("width 1200: the fill starts in cave air as at the default width"), WideCounts[3], 0);
	}

	// A closed pocket is a pocket: each site read as one, filled again by the test with no cap, reaches no cave air past R + 2V
	TestTrue(TEXT("the window holds a pocket"), Counts[1] > 0);
	for (const FVoxelCaveEntranceSite* Site : Pockets)
	{
		bool bBeyond = false;
		const int32 Filled = FillUncapped(Context, *Site, bBeyond);
		TestFalse(FString::Printf(TEXT("pocket of cell (%d, %d): the test's fill of %d voxels stays within R + 2V"), Site->Cell.X, Site->Cell.Y, Filled), bBeyond);
	}

	// The fill's first voxel not cave air: an open site's arrival raised 50 m over its mouth (air without the caves), and
	// put down its mouth's column on the first voxel the caves leave solid
	{
		FVoxelCaveEntranceSite Sky = *Open[0];
		Sky.Arrival = Sky.Mouth + FVector(0.0, 0.0, 5000.0);
		TestEqual(TEXT("an arrival in the open air over the mouth is not cave air"), FString(LexToString(FVoxelCaveEntrances::IsPocket(Context, Sky))), FString(TEXT("not_cave")));
		FVoxelCaveEntranceSite Rock = *Open[0];
		const FVoxelConditioning* None = nullptr;
		Rock.Arrival = Rock.Mouth;
		for (int32 Down = 0; Down < 100 && !FVoxelSurfaceQuery::GenerateVoxelAt(*Context.WorldMode, VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V,
			VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Rock.Arrival)), V, Context.Noise, None, Context.Caves, Context.Water, Context.bEnableBiomes).IsSolid(); ++Down)
		{
			Rock.Arrival.Z -= V;
		}
		TestEqual(TEXT("an arrival in rock is not cave air"), FString(LexToString(FVoxelCaveEntrances::IsPocket(Context, Rock))), FString(TEXT("not_cave")));
	}

	// The cap: an open site's arrival with a raster of lines 300 apart filling a cube of 60 m about it as its axis, so the
	// fill can leave the footprint only 40 voxels away; in a large cave it holds the cap's voxels first. The first of the
	// open sites whose cave holds that many is asked
	{
		int32 Tried = 0;
		int32 CappedAt = -1;
		for (; Tried < FMath::Min(Open.Num(), 12) && CappedAt < 0; ++Tried)
		{
			FVoxelCaveEntranceSite Raster = *Open[Tried];
			const FVector Centre = VoxelCaveEntranceLattice::PositionOf(Context.GridOrigin, V, VoxelCaveEntranceLattice::Nearest(Context.GridOrigin, V, Raster.Arrival));
			Raster.Points = MakeRaster(Centre, 3000.0, 300.0);
			const EVoxelCaveEntrancePocket State = FVoxelCaveEntrances::IsPocket(Context, Raster);
			AddInfo(FString::Printf(TEXT("[EntrancePocketStates] raster about the arrival of cell (%d, %d): %s"), Raster.Cell.X, Raster.Cell.Y, LexToString(State)));
			CappedAt = State == EVoxelCaveEntrancePocket::Capped ? Tried : -1;
		}
		TestTrue(TEXT("a fill held inside a raster's footprint in a large cave reports capped"), CappedAt >= 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceDryTest,
	"VoxelWorlds.Generation.CaveEntrances.Dry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceDryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceCarveTestUtil;
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const double R = S.R();
	const double V = S.V();

	// The sea level that puts the most tunnels of the window (at the world's own sea) partly under it with their mouths
	// over it by the margin: each site allows the levels from its arrival plus two radii to its mouth less 400. The level
	// is chosen, not raised: it may lie under the world's own
	const TArray<FCellRef> Natural = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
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
			const FSiteList Near = SitesNear(All, Grid.ChunkBox(Coord), 3.0 * V);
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
						const double D = AxisDistance(Near, P, 3.0 * V);
						WaterWithout += B[Index].HasWaterFlag() ? 1 : 0;
						if (D < R)
						{
							ChunkUnder += P.Z < Level ? 1 : 0;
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
	AddInfo(FString::Printf(TEXT("Dry: the sea set to %.0f, the level the water fill used (the world's own at %.0f; %d sites of the window at the world's sea fit it); %d of %d requests carried water bodies; %d sites' tubes cross %d chunks under the level (%lld tube voxels under it); %lld voxels compared away from the tubes, %lld with water without the store"),
		Level, S.Config().WaterLevel, Best, WithBodies.load(), Requests.load(), SitesUnder, ChunksUnder, TubeUnder, Compared, WaterWithout));
	TestEqual(TEXT("requests carrying water bodies (the fill would use their levels, not the one set)"), WithBodies.load(), 0);
	TestTrue(TEXT("at least 3 sites' tunnels cross chunks under the water level"), SitesUnder >= 3);
	TestEqual(TEXT("tube voxels holding water, or water moved away from the tubes"), Failures.Count, 0);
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
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
	StoreAll(*S.Store, Cells);
	const FSiteList Sites = FirstSites(Cells, MinSites);
	if (Sites.Num() < MinSites)
	{
		AddError(FString::Printf(TEXT("vacuous: %d sites in the window"), Sites.Num()));
		return false;
	}
	UVoxelCaveConfiguration* Caves = S.World.Config->CaveConfiguration;
	const uint8 WallID = 201;
	const FGrid Grid(S.Config());
	const double R = S.R();
	const double V = S.V();
	FFailures Failures(*this);
	int64 Wall = 0;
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
		{
			FChunks With;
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
							if (A[Index].MaterialID != WallID)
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
	AddInfo(FString::Printf(TEXT("WallMaterial: %d sites; %lld solid voxels within 1.5 voxels of a tube, %lld of them at %d mouths; %lld solid voxels between 1.5 and 2 voxels of a tube kept their material; %lld voxels compared with the override off"),
		Sites.Num(), Wall, WallAtMouths, MouthsWithWall, Kept, OffCompared));
	TestTrue(TEXT("solid voxels lie in the wall band"), Wall > 0);
	TestTrue(TEXT("solid voxels lie past the wall band within the carve"), Kept > 0);
	TestTrue(TEXT("the wall band reaches the mouths"), MouthsWithWall > 0);
	TestEqual(TEXT("voxels off the wall material's rule"), Failures.Count, 0);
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
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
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
	FStoreWorld S(MakeEntranceWorld());
	if (!S.Store.IsValid())
	{
		AddError(TEXT("the entrance world makes no store"));
		return false;
	}
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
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

		const double Distance = AxisDistance(SitesNear(All, FBox(P, P), 3.0 * V), P, 3.0 * V) - R;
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
		const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, P, S.V(), S.Context.Noise, nullptr, S.Context.Caves, Water, S.Context.bEnableBiomes, 0,
			nullptr, 0.0f, S.Store.Get());
		Failures.Expect(Read.IsSolid() == A.IsSolid(), FString::Printf(TEXT("voxel %s, %.1f from the tube: the reader with the store is solid %d, the chunk %d"),
			*Global.ToString(), Distance, Read.IsSolid(), A.IsSolid()));
		Failures.Expect(NoStore.IsSolid() == B.IsSolid(), FString::Printf(TEXT("voxel %s, %.1f from the tube: the reader without the store is solid %d, the chunk without it %d"),
			*Global.ToString(), Distance, NoStore.IsSolid(), B.IsSolid()));
	}
	AddInfo(FString::Printf(TEXT("Reader: %d points near %d tunnels; %d compared (%d inside a tube), %d within half a voxel of a wall and %d at the threshold left out; %d of %d read without the store as the function's own default"),
		Points.Num(), Tunnels.Num(), Compared, InTube, NearWall, NearThreshold, Today, Points.Num()));
	TestTrue(TEXT("points inside the tubes were compared"), InTube > 0);
	TestEqual(TEXT("without the store the reader is the function as it was"), Today, Points.Num());
	TestEqual(TEXT("points where the reader and the chunk differ"), Failures.Count, 0);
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
	const TArray<FCellRef> Cells = ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells);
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
	StoreAll(*S.Store, ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells));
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
	StoreAll(*S.Store, ComputeWindow(S.Context, WindowMin, WindowCells, WindowCells));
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
