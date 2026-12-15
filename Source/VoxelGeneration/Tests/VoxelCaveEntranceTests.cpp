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
#include "IVoxelWorldMode.h"
#include "VoxelConditioningLine.h"
#include "VoxelGenerationTestRequests.h"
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
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceSettingsTest,
	"VoxelWorlds.Generation.CaveEntrances.Settings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceSettingsTest::RunTest(const FString& Parameters)
{
	const FVoxelCaveEntranceSettings Defaults;
	TestFalse(TEXT("entrances are off by default"), Defaults.bEnableEntrances);
	TestEqual(TEXT("CellSize"), Defaults.CellSize, 30000.0f);
	TestEqual(TEXT("Candidates"), Defaults.Candidates, 8);
	TestEqual(TEXT("Probability"), Defaults.Probability, 1.0f);
	TestEqual(TEXT("DescentAngle"), Defaults.DescentAngle, 30.0f);
	TestEqual(TEXT("MaxLength"), Defaults.MaxLength, 20000.0f);
	TestEqual(TEXT("Width"), Defaults.Width, 400.0f);
	TestEqual(TEXT("SlopeMin"), Defaults.SlopeMin, 0.0f);
	TestEqual(TEXT("SlopeMax"), Defaults.SlopeMax, 90.0f);
	TestEqual(TEXT("IntoSlopeMinAngle"), Defaults.IntoSlopeMinAngle, 10.0f);
	TestTrue(TEXT("a default struct is already inside its ranges"), Defaults.Sanitized(75.0f).Describe().IsEmpty());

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
	const FVoxelCaveEntranceSettings HeldLow = Low.Sanitized(75.0f);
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
	const FVoxelCaveEntranceSettings HeldHigh = High.Sanitized(75.0f);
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
		FString(TEXT("Cell=30000.0;Candidates=8;Probability=1.0000;Angle=30.00;Length=20000.0;Width=400.0;Slope=0.00-90.00;Into=10.00")));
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
	TestTrue(TEXT("the shape is the off shape plus the term"), On.Shape.StartsWith(Off.Shape + TEXT(";CaveEntrances=1:")));
	const FString Digits = On.Shape.Mid(Off.Shape.Len() + FString(TEXT(";CaveEntrances=1:")).Len());
	TestEqual(TEXT("... and eight hex digits end it"), Digits.Len(), 8);
	bool bHex = true;
	for (const TCHAR Char : Digits)
	{
		bHex &= FChar::IsHexDigit(Char) && !FChar::IsLower(Char);
	}
	TestTrue(TEXT("... upper-case hex"), bHex);
	TestEqual(TEXT("the term is the one the world's own accessor gives"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), FString(TEXT("CaveEntrances=1:")) + Digits);
	TestFalse(TEXT("a save made without entrances is refused"), On.Matches(Off));
	TestEqual(TEXT("the generation version does not move"), On.GenerationVersion, Off.GenerationVersion);
	TestEqual(TEXT("an applicable world has no warning"), CountWarnings(TEXT("")), 0);

	// A setting moves the digits; two settings that sanitise alike do not
	Caves->Entrances.Width = 800.0f;
	const FString Wider = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	TestNotEqual(TEXT("changing Width changes the digits"), Wider, FString(TEXT("CaveEntrances=1:")) + Digits);
	Caves->Entrances.Width = 400.0f;
	Caves->Entrances.Candidates = 99;
	const FString Many = FVoxelCaveEntrances::GetFingerprintTerm(*Config);
	Caves->Entrances.Candidates = 32;
	TestEqual(TEXT("a setting held to the same value gives the same term"), FVoxelCaveEntrances::GetFingerprintTerm(*Config), Many);
	Caves->Entrances.Candidates = 8;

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
	TestTrue(TEXT("... and has the term"), FVoxelWorldModeFactory::MakeFingerprint(*Config).Shape.Contains(TEXT("CaveEntrances=1:")));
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
	using namespace VoxelGenerationTestRequests;
	using EReject = EVoxelCaveEntranceReject;
	using FCellRef = TSharedPtr<const FVoxelCaveEntranceCell>;

	/** The least sites a window must hold for a test that walks them to mean anything */
	constexpr int32 MinSites = 20;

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
		return Reject == EReject::Surfaced || Reject == EReject::TooLong || Reject == EReject::Floor || Reject == EReject::ShallowStep;
	}

	const TCHAR* RejectName(EReject Reject)
	{
		static const TCHAR* Names[] = { TEXT("None"), TEXT("Probability"), TEXT("UnderWater"), TEXT("WaterBody"), TEXT("Conditioning"),
			TEXT("Slope"), TEXT("Surfaced"), TEXT("TooLong"), TEXT("Floor"), TEXT("ShallowStep") };
		const int32 Index = static_cast<int32>(Reject);
		return Index < UE_ARRAY_COUNT(Names) ? Names[Index] : TEXT("?");
	}

	/** Collects failures and reports the first few, so that a broken rule does not flood the log */
	struct FFailures
	{
		FAutomationTestBase& Test;
		int32 Count = 0;

		explicit FFailures(FAutomationTestBase& InTest) : Test(InTest) {}

		void Add(const FString& Message)
		{
			if (Count++ < 25)
			{
				Test.AddError(Message);
			}
		}

		void Expect(bool bCondition, const FString& Message)
		{
			if (!bCondition)
			{
				Add(Message);
			}
		}
	};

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
			return FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, Context.VoxelSize, Context.Noise, ConditioningOf(Context), Context.Water, Context.GridOriginZ).Z;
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

	/**
	 * The conditioning rule probed on a 100 uu grid over a disc: a line's profile over 0, a cleared point, or a heightmap
	 * zone's weight over 0 at any grid point.
	 * @return Empty when nothing is found, else what and where
	 */
	FString ProbeConditioning(const FVoxelConditioning& Conditioning, double X, double Y, double Radius)
	{
		if (Conditioning.IsEmpty())
		{
			return FString();
		}
		const int32 N = FMath::FloorToInt32(Radius / 100.0);
		for (int32 J = -N; J <= N; ++J)
		{
			for (int32 I = -N; I <= N; ++I)
			{
				if (static_cast<double>(I * I + J * J) * 10000.0 > Radius * Radius)
				{
					continue;
				}
				const double QX = X + 100.0 * I;
				const double QY = Y + 100.0 * J;
				if (Conditioning.Lines.Num() > 0)
				{
					if (Conditioning.GetLineProfileAt(QX, QY) > 0.0f)
					{
						return FString::Printf(TEXT("(c) a line's profile at (%.0f, %.0f)"), QX, QY);
					}
					if (Conditioning.IsClearedAt(QX, QY))
					{
						return FString::Printf(TEXT("(c) a cleared point at (%.0f, %.0f)"), QX, QY);
					}
				}
				for (const FVoxelConditioningZone& Zone : Conditioning.Zones)
				{
					if (!Zone.IsRadial() && Zone.GetWeightAt(QX, QY) > 0.0f)
					{
						return FString::Printf(TEXT("(c) a zone's weight at (%.0f, %.0f)"), QX, QY);
					}
				}
			}
		}
		return FString();
	}

	/**
	 * The column rules (a), (b) and (c) at a column, conditioning probed on a 100 uu grid.
	 * @return Empty when the column passes, else the first rule it fails
	 */
	FString ColumnFailure(const FVoxelCaveEntranceContext& Context, double X, double Y, double Ground)
	{
		const FVector Column(X, Y, Ground);
		FVoxelWaterSample Sample;
		if (Context.Water.Sample(Column, Sample) && Sample.bWater && Ground < Sample.SurfaceLevel + VoxelCaveEntranceRules::WaterMargin)
		{
			return FString::Printf(TEXT("(a) the ground %.1f is under the water %.1f plus the margin"), Ground, Sample.SurfaceLevel);
		}
		const float BodyDistance = Context.Water.GetDistanceToBodies(Column, VoxelCaveEntranceRules::WaterBodyClearance);
		if (BodyDistance < VoxelCaveEntranceRules::WaterBodyClearance)
		{
			return FString::Printf(TEXT("(b) a water body %.1f away"), BodyDistance);
		}
		const FString Conditioning = ProbeConditioning(Context.Conditioning, X, Y, 0.5 * Context.Settings.Width + VoxelCaveEntranceRules::ConditioningClearance);
		if (!Conditioning.IsEmpty())
		{
			return Conditioning;
		}
		return FString();
	}

	/** The ground's slope at a column as the rule takes it: central differences two voxels either way */
	float SlopeAt(const FVoxelCaveEntranceContext& Context, double X, double Y)
	{
		const double D = 2.0 * Context.VoxelSize;
		const FVector2D Grad((GroundAt(Context, X + D, Y) - GroundAt(Context, X - D, Y)) / (2.0 * D),
			(GroundAt(Context, X, Y + D) - GroundAt(Context, X, Y - D)) / (2.0 * D));
		return FMath::RadiansToDegrees(FMath::Atan(static_cast<float>(Grad.Size())));
	}

	/** Every cell of a window, computed in parallel (the rule is safe on any thread) */
	TArray<FCellRef> ComputeWindow(const FVoxelCaveEntranceContext& Context, const FIntPoint& Min, int32 NX, int32 NY)
	{
		TArray<FCellRef> Cells;
		Cells.SetNum(NX * NY);
		ParallelFor(NX * NY, [&](int32 Index)
		{
			Cells[Index] = FVoxelCaveEntrances::ComputeCell(Context, FIntPoint(Min.X + Index % NX, Min.Y + Index / NX));
		}, EParallelForFlags::Unbalanced);
		return Cells;
	}

	int32 CountSites(const TArray<FCellRef>& Cells)
	{
		int32 Sites = 0;
		for (const FCellRef& Cell : Cells)
		{
			Sites += Cell->bHasSite ? 1 : 0;
		}
		return Sites;
	}

	/** How many candidates of a window ended with each reject, as a line for the log */
	FString DescribeRejects(const TArray<FCellRef>& Cells)
	{
		int32 Counts[10] = {};
		for (const FCellRef& Cell : Cells)
		{
			for (const EReject Reject : Cell->CandidateRejects)
			{
				++Counts[FMath::Min(static_cast<int32>(Reject), 9)];
			}
		}
		FString Out;
		for (int32 Index = 0; Index < 10; ++Index)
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
		const FString Column = ColumnFailure(Context, Site.Mouth.X, Site.Mouth.Y, Site.Mouth.Z);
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
		Failures.Expect(Site.Arrival == P.Last(), FString::Printf(TEXT("%s: the arrival is not the last point"), *Label));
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

		// The arrival in a cave; every earlier step past the second solid without the caves or among fewer than three in
		// the open running, and no earlier solid step in a cave
		int32 Open = 0;
		for (int32 Index = 1; Index < P.Num(); ++Index)
		{
			const bool bBase = IsSolidAt(Context, P[Index], false);
			if (Index == P.Num() - 1)
			{
				Failures.Expect(bBase, FString::Printf(TEXT("%s: the arrival is air without the caves"), *Label));
				Failures.Expect(!IsSolidAt(Context, P[Index], true), FString::Printf(TEXT("%s: the arrival is rock with the caves"), *Label));
				break;
			}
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
			Failures.Expect(IsSolidAt(Context, P[Index], true), FString::Printf(TEXT("%s: step %d is in a cave before the arrival"), *Label, Index));
		}
	}

	/**
	 * Every step of every site whose cover (the ground, asked directly, less the step's Z and the radius) is under 500 must
	 * pass the column rules by the probe.
	 * @param OutProbed The steps looked at
	 * @return The steps under 500 of cover
	 */
	int32 ProbeShallowSteps(FFailures& Failures, const FVoxelCaveEntranceContext& Context, const TArray<FCellRef>& Cells, const TCHAR* Label, int32& OutProbed)
	{
		const double R = 0.5 * Context.Settings.Width;
		int32 Shallow = 0;
		OutProbed = 0;
		for (const FCellRef& Cell : Cells)
		{
			if (!Cell->bHasSite)
			{
				continue;
			}
			const TArray<FVector>& P = Cell->Site.Points;
			for (int32 Index = 1; Index < P.Num(); ++Index)
			{
				++OutProbed;
				const double Ground = GroundAt(Context, P[Index].X, P[Index].Y);
				const double Cover = Ground - (P[Index].Z + R);
				if (Cover >= VoxelCaveEntranceRules::ShallowCover)
				{
					continue;
				}
				++Shallow;
				const FString Column = ColumnFailure(Context, P[Index].X, P[Index].Y, Ground);
				Failures.Expect(Column.IsEmpty(), FString::Printf(TEXT("%s cell (%d, %d) step %d (cover %.0f): %s"), Label, Cell->Cell.X, Cell->Cell.Y, Index,
					Cover, *Column));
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
				Out.Why = ColumnFailure(Context, Position.X, Position.Y, Ground);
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
			|| X.Arrival != Y.Arrival || X.ArrivalDepth != Y.ArrivalDepth || X.Length != Y.Length || X.Bounds.Min != Y.Bounds.Min || X.Bounds.Max != Y.Bounds.Max)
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

	/** The main window: 20 by 20 cells of 300 m about the origin (6 by 6 km) */
	const FIntPoint WindowMin(-10, -10);
	constexpr int32 WindowCells = 20;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCaveEntranceRulesTest,
	"VoxelWorlds.Generation.CaveEntrances.Rules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCaveEntranceRulesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCaveEntranceTestUtil;
	FHeldWorld World = MakeEntranceWorld();
	const FVoxelCaveEntranceContext Context = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
	TestEqual(TEXT("the fixture's entrances are on at the defaults"), Context.Settings.Candidates, 8);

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
			const TSharedRef<const FVoxelCaveEntranceCell> Cell = FVoxelCaveEntrances::ComputeCell(WithLine, Site.Cell);
			TestEqual(TEXT("line: the site's candidate is dropped at its third step"), RejectName(Cell->CandidateRejects[Site.Candidate]), RejectName(EReject::ShallowStep));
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
	const FVoxelCaveEntranceContext Eight = MakeEntranceContext(*World.Config, FVoxelConditioning(), FVoxelWaterLevels::FromConfig(*World.Config));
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

#endif // WITH_DEV_AUTOMATION_TESTS
