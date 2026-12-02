// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Async/ParallelFor.h"
#include "HAL/IConsoleManager.h"
#include "IVoxelWorldMode.h"
#include "Misc/AutomationTest.h"
#include "VoxelHydrology.h"
#include "VoxelHydrologyConfiguration.h"
#include "VoxelValleyConfiguration.h"
#include "VoxelValleyNetwork.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A lake's second flood on the fine grid and the ground it reads (G318), on real world modes built from configurations:
// a plane, a plane with valleys, an island with valleys, a block world and a planet with valleys, three seeds each.
//
// - Generation.Hydrology.FineGridBodies: every lake of a region made again from its pit, as until G318 (the hash maps,
//   every place read, the valleys' reach looked up under its lock) and as now (the dense grid with its reads shared,
//   the reach kept per thread), is the same lake field for field, every number to its bits
//   (FVoxelHydrology::FindLakeDifference), and the same as the region's own.
// - Generation.Hydrology.HollowFromAlone (G326): the same pits made one after another with the lakes kept by their hollow
//   (a later pit of a hollow takes a body, or the whole lake, made before) are field for field the lakes made from each
//   pit alone; a lake that took a body runs no fine flood, and the rest run the one made alone runs.
// - Generation.Hydrology.FineGridCost: the dense grid reads the ground at fewer places for the same lakes (the shore's
//   centres are the flood's cells, its corners the edge's): a count, not a time, so it holds on a loaded machine.
// - Generation.Valleys.ReachPerThread: the ground of a world with valleys read with the reach kept per thread is the
//   ground read with the lock, bit for bit, at every place a lake's fine flood reads and on every thread at once, two
//   networks read by turns; and a thread reading one tile takes the lock once, not once a read.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyFineGridTest
{
	/** The valleys' switch set for the networks made while it lives (read when a network is made), then put back. */
	struct FScopedReachPerThread
	{
		IConsoleVariable* Var = nullptr;
		int32 Previous = 1;

		explicit FScopedReachPerThread(int32 Value)
		{
			Var = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.World.Valleys.ReachPerThread"));
			if (Var)
			{
				Previous = Var->GetInt();
				Var->Set(Value, ECVF_SetByConsole);
			}
		}

		~FScopedReachPerThread()
		{
			if (Var)
			{
				Var->Set(Previous, ECVF_SetByConsole);
			}
		}
	};

	enum class EKind : uint8 { Plane, PlaneValleys, IslandValleys, Blocks, PlanetValleys };

	const TCHAR* KindName(EKind Kind)
	{
		switch (Kind)
		{
		case EKind::Plane: return TEXT("a plane");
		case EKind::PlaneValleys: return TEXT("a plane with valleys");
		case EKind::IslandValleys: return TEXT("an island with valleys");
		case EKind::Blocks: return TEXT("a block world");
		default: return TEXT("a planet with valleys");
		}
	}

	bool HasValleys(EKind Kind)
	{
		return Kind == EKind::PlaneValleys || Kind == EKind::IslandValleys || Kind == EKind::PlanetValleys;
	}

	/** The hydrology's settings: VoxelDemo's cell (6 voxels, a fine cell of two), small lakes, short rivers (a quick region). */
	FVoxelHydrologySettings MakeSettings()
	{
		FVoxelHydrologySettings Settings;
		Settings.CellVoxels = 6;
		Settings.SpringSpacingCells = 6;
		Settings.MinSpringHeight = 150.0f;
		Settings.MinRiverLength = 2500.0f;
		Settings.MaxRiverLength = 20000.0f;
		Settings.MaxMeanGrade = 0.6f;
		Settings.MinLakeDepthVoxels = 2.0f;
		Settings.MinLakeArea = 1.0e6f;
		Settings.HeadLength = 400.0f;
		return Settings;
	}

	/** The world: rough hills of 100 m with a sea, the valleys' lattice and widths at 0.3 of their defaults (a 105 m lattice). */
	UVoxelWorldConfiguration* MakeConfig(EKind Kind, int32 Seed, UVoxelValleyConfiguration* Valleys)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->MeshingMode = Kind == EKind::Blocks ? EMeshingMode::Cubic : EMeshingMode::DualContouring;
		Config->VoxelSize = 100.0f;
		Config->ChunkSize = 32;
		Config->bEnableBiomes = false;
		Config->bEnableCaves = false;
		Config->bUseGPUGeneration = false;
		Config->NoiseParams.Seed = Seed;
		Config->NoiseParams.Frequency = 0.0001f;
		Config->NoiseParams.Octaves = 4;
		Config->bEnableWaterLevel = true;
		Config->WaterLevel = -400.0f;
		Config->ValleyConfiguration = HasValleys(Kind) ? Valleys : nullptr;
		switch (Kind)
		{
		case EKind::IslandValleys:
			Config->WorldMode = EWorldMode::IslandBowl;
			Config->HeightScale = 2500.0f;
			Config->BaseHeight = 0.0f;
			break;
		case EKind::PlanetValleys:
			Config->WorldMode = EWorldMode::SphericalPlanet;
			Config->WorldOrigin = FVector::ZeroVector;
			Config->WorldRadius = 60000.0f;
			Config->PlanetHeightScale = 3000.0f;
			Config->BaseHeight = 0.0f;
			Config->PlanetMaxTerrainHeight = 2500.0f;
			Config->PlanetMaxTerrainDepth = 2500.0f;
			Config->WaterRadius = 60000.0f - 400.0f;
			break;
		default:
			Config->WorldMode = EWorldMode::InfinitePlane;
			Config->HeightScale = 2500.0f;
			Config->BaseHeight = 0.0f;
			break;
		}
		return Config;
	}

	UVoxelValleyConfiguration* MakeValleys()
	{
		UVoxelValleyConfiguration* Valleys = NewObject<UVoxelValleyConfiguration>();
		Valleys->AddToRoot();
		FVoxelValleySettings& V = Valleys->Settings;
		const float Scale = 0.3f;
		V.CellSize *= Scale;
		V.FloorHalfWidthMin *= Scale;
		V.FloorHalfWidthMax *= Scale;
		V.ValleyHalfWidthMin *= Scale;
		V.ValleyHalfWidthMax *= Scale;
		V.RiverHalfWidthMin *= Scale;
		V.RiverHalfWidthMax *= Scale;
		return Valleys;
	}

	/** A world made twice from one configuration: with the valleys' reach looked up under the lock (as until G318) and kept per thread. */
	struct FWorld
	{
		EKind Kind = EKind::Plane;
		int32 Seed = 0;
		UVoxelWorldConfiguration* Config = nullptr;
		TSharedPtr<IVoxelWorldMode> OldMode;
		TSharedPtr<IVoxelWorldMode> NewMode;
		FVoxelHydrologyGround OldGround;
		FVoxelHydrologyGround NewGround;
		FVoxelHydrologySettings Settings;

		FWorld(EKind InKind, int32 InSeed, UVoxelValleyConfiguration* Valleys)
			: Kind(InKind), Seed(InSeed)
		{
			Config = MakeConfig(Kind, Seed, Valleys);
			{
				FScopedReachPerThread Old(0);
				OldMode = FVoxelWorldModeFactory::Create(*Config);
			}
			{
				FScopedReachPerThread New(1);
				NewMode = FVoxelWorldModeFactory::Create(*Config);
			}
			OldGround = FVoxelHydrologyGround::FromConfig(*Config, OldMode.ToSharedRef());
			NewGround = FVoxelHydrologyGround::FromConfig(*Config, NewMode.ToSharedRef());
			Settings = FVoxelHydrology::Sanitize(MakeSettings(), NewGround);
		}

		~FWorld()
		{
			Config->RemoveFromRoot();
		}

		FString Name() const
		{
			return FString::Printf(TEXT("%s, seed %d"), KindName(Kind), Seed);
		}

		/** @return Whether each ground's valleys keep the reach as asked (a switch set from the console may hold) */
		bool HasBothForms() const
		{
			const TSharedPtr<const FVoxelValleyNetwork> Old = OldMode->GetValleyNetwork();
			const TSharedPtr<const FVoxelValleyNetwork> New = NewMode->GetValleyNetwork();
			return !HasValleys(Kind) || (Old.IsValid() && New.IsValid() && !Old->UsesReachPerThread() && New->UsesReachPerThread());
		}

		/**
		 * The pits whose lakes are made again: on a heightmap world every pit over the land of a 1.2 km box round the
		 * origin (every hollow, those too shallow or too small for a fine flood, those dropped after it and those
		 * kept; on the island its shore and the seabed beyond), on a planet the pits of the lakes a cap of 0.5 rad finds.
		 */
		TArray<FIntPoint> Pits() const
		{
			TArray<FIntPoint> Out;
			if (Kind == EKind::PlanetValleys)
			{
				FVoxelHydrologyRegion Region;
				FVoxelHydrology::BuildRegion(Settings, NewGround, FVoxelConditioningRegion::OfCap(FVector(0.3, 0.8, 0.52).GetSafeNormal(), 0.5), nullptr, Region);
				for (const TSharedRef<const FVoxelHydrologyLake>& Lake : Region.Lakes)
				{
					Out.Add(Lake->Pit);
				}
				return Out;
			}
			FVoxelHydrologyHeights Heights(NewGround, Settings);
			for (int32 Y = -100; Y <= 100; ++Y)
			{
				for (int32 X = -100; X <= 100; ++X)
				{
					FIntPoint Next;
					if (!Heights.IsSea(FIntPoint(X, Y)) && !Heights.GetDownhill(FIntPoint(X, Y), Next))
					{
						Out.Add(FIntPoint(X, Y));
					}
				}
			}
			return Out;
		}
	};

	/** A lake made again from its pit on a ground, with the fine flood's path asked for, and what it cost. */
	TSharedRef<const FVoxelHydrologyLake> MakeLake(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FIntPoint& Pit, int32 Path,
		FVoxelHydrologyLakeCost* OutCost = nullptr, TArray<FIntPoint>* OutCells = nullptr)
	{
		FVoxelHydrologyHeights Heights(Ground, Settings);
		Heights.SetLakeFineGrid(Path);
		Heights.GetLakeCost().FineCellsOut = OutCells;
		const TSharedRef<const FVoxelHydrologyLake> Lake = FVoxelHydrology::MakeLake(Settings, Heights, Pit);
		if (OutCost)
		{
			OutCost->Add(Heights.GetLakeCost());
		}
		return Lake;
	}

	const EKind Kinds[] = { EKind::Plane, EKind::PlaneValleys, EKind::IslandValleys, EKind::Blocks, EKind::PlanetValleys };
	const int32 Seeds[] = { 9001, 1234, 777 };

	/** The lakes by their hollow, on one thread (G326; the network's FindHollow and StoreHollow, the first stored kept). */
	struct FHollowCache : IVoxelHydrologyCache
	{
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologyHollow>> Hollows;

		virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace) override { return Trace; }
		virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake) override { return Lake; }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System) override { return System; }
		virtual TSharedPtr<const FVoxelHydrologyHollow> FindHollow(const FIntPoint& LowestCell, bool bClaim) override
		{
			const TSharedRef<const FVoxelHydrologyHollow>* Found = Hollows.Find(LowestCell);
			return Found ? Found->ToSharedPtr() : nullptr;
		}
		virtual void StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow) override
		{
			if (!Hollows.Contains(Hollow->Lake->LowestCell))
			{
				Hollows.Add(Hollow->Lake->LowestCell, Hollow);
			}
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyFineGridBodiesTest,
	"VoxelWorlds.Generation.Hydrology.FineGridBodies",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyFineGridBodiesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyFineGridTest;
	UVoxelValleyConfiguration* Valleys = MakeValleys();
	int64 AllFine = 0, AllKept = 0;
	for (const EKind Kind : Kinds)
	{
		int64 KindLakes = 0, KindFine = 0, KindKept = 0;
		for (const int32 Seed : Seeds)
		{
			const FWorld World(Kind, Seed, Valleys);
			if (!TestTrue(*FString::Printf(TEXT("%s: the old and the new valleys' reach (the switch is not held from the console)"), *World.Name()), World.HasBothForms()))
			{
				continue;
			}
			const TArray<FIntPoint> Pits = World.Pits();
			TArray<FString> Differences;
			Differences.SetNum(Pits.Num());
			TArray<FVoxelHydrologyLakeCost> Costs;
			Costs.SetNum(Pits.Num());
			// Over the task workers, as the warm-up makes them: each lake with heights of its own, the old and the new.
			ParallelFor(Pits.Num(), [&](int32 Index)
			{
				const TSharedRef<const FVoxelHydrologyLake> Old = MakeLake(World.Settings, World.OldGround, Pits[Index], 0);
				const TSharedRef<const FVoxelHydrologyLake> New = MakeLake(World.Settings, World.NewGround, Pits[Index], 1, &Costs[Index]);
				Differences[Index] = FVoxelHydrology::FindLakeDifference(*Old, *New);
			});
			int32 Differ = 0;
			FString First;
			FVoxelHydrologyLakeCost NewCost;
			for (int32 Index = 0; Index < Pits.Num(); ++Index)
			{
				NewCost.Add(Costs[Index]);
				if (!Differences[Index].IsEmpty())
				{
					First = First.IsEmpty() ? FString::Printf(TEXT(" (the first: pit %d,%d, %s)"), Pits[Index].X, Pits[Index].Y, *Differences[Index]) : First;
					++Differ;
				}
			}
			TestEqual(*FString::Printf(TEXT("%s: every pit's lake is the same lake field for field, old and new%s"), *World.Name(), *First), Differ, 0);
			KindLakes += Pits.Num();
			KindFine += NewCost.FineFloods;
			KindKept += NewCost.KeptLakes;
			if (Kind != EKind::PlanetValleys)
			{
				TestEqual(*FString::Printf(TEXT("%s: every cell the dense grid read lies in its box"), *World.Name()), NewCost.CellsOutOfBox, 0ll);
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %lld lake(s) compared, %lld fine flood(s), %lld kept as bodies"), KindName(Kind), KindLakes, KindFine, KindKept));
		// The fixture: every kind floods lakes on the fine grid, and keeps some and drops some after it.
		TestTrue(*FString::Printf(TEXT("%s: lakes run the fine flood, some kept and some dropped after it (the fixture)"), KindName(Kind)),
			KindFine > 0 && KindKept > 0 && (Kind == EKind::PlanetValleys || KindKept < KindFine));
		AllFine += KindFine;
		AllKept += KindKept;
	}
	TestTrue(TEXT("some lakes are kept as bodies (the fixture: the shore and the edge are compared)"), AllKept > 0);
	Valleys->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyHollowFromAloneTest,
	"VoxelWorlds.Generation.Hydrology.HollowFromAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyHollowFromAloneTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyFineGridTest;
	UVoxelValleyConfiguration* Valleys = MakeValleys();
	int64 AllBodies = 0, AllWhole = 0;
	for (const EKind Kind : Kinds)
	{
		int64 KindLakes = 0, KindBodies = 0, KindWhole = 0, KindFineAlone = 0, KindFineKept = 0;
		for (const int32 Seed : Seeds)
		{
			const FWorld World(Kind, Seed, Valleys);
			const TArray<FIntPoint> Pits = World.Pits();
			// Each pit's lake alone, as until G326, over the task workers.
			TArray<TSharedPtr<const FVoxelHydrologyLake>> Alone;
			Alone.SetNum(Pits.Num());
			TArray<FVoxelHydrologyLakeCost> AloneCosts;
			AloneCosts.SetNum(Pits.Num());
			ParallelFor(Pits.Num(), [&](int32 Index)
			{
				Alone[Index] = MakeLake(World.Settings, World.NewGround, Pits[Index], -1, &AloneCosts[Index]).ToSharedPtr();
			});
			// The same pits one after another, the lakes kept by their hollow: the later pits of a hollow take a body made before.
			FHollowCache Cache;
			FVoxelHydrologyLakeCost Kept;
			int32 Differ = 0, FloodsWrong = 0;
			FString First;
			for (int32 Index = 0; Index < Pits.Num(); ++Index)
			{
				FVoxelHydrologyHeights Heights(World.NewGround, World.Settings);
				const TSharedRef<const FVoxelHydrologyLake> Lake = FVoxelHydrology::MakeLake(World.Settings, Heights, Pits[Index], &Cache);
				const FVoxelHydrologyLakeCost& Cost = Heights.GetLakeCost();
				Kept.Add(Cost);
				KindFineAlone += AloneCosts[Index].FineFloods;
				// A lake that took a body ran no fine flood; one that did not ran the fine flood made alone runs.
				FloodsWrong += (Cost.HollowBodies > 0 ? Cost.FineFloods != 0 : Cost.FineFloods != AloneCosts[Index].FineFloods) ? 1 : 0;
				const FString Difference = FVoxelHydrology::FindLakeDifference(Lake.Get(), *Alone[Index]);
				if (!Difference.IsEmpty())
				{
					First = First.IsEmpty() ? FString::Printf(TEXT(" (the first: pit %d,%d, %s)"), Pits[Index].X, Pits[Index].Y, *Difference) : First;
					++Differ;
				}
			}
			TestEqual(*FString::Printf(TEXT("%s: every pit's lake kept by its hollow is the lake made from it alone, field for field%s"), *World.Name(), *First), Differ, 0);
			TestEqual(*FString::Printf(TEXT("%s: ... no fine flood for a lake that took a body, the one made alone runs for the rest"), *World.Name()), FloodsWrong, 0);
			KindLakes += Pits.Num();
			KindBodies += Kept.HollowBodies;
			KindWhole += Kept.HollowLakes;
			KindFineKept += Kept.FineFloods;
		}
		AddInfo(FString::Printf(TEXT("%s: %lld lake(s); %lld took a body made before (%lld the whole lake); fine floods %lld against %lld made alone"),
			KindName(Kind), KindLakes, KindBodies, KindWhole, KindFineKept, KindFineAlone));
		TestTrue(*FString::Printf(TEXT("%s: the fine floods do not rise (%lld against %lld)"), KindName(Kind), KindFineKept, KindFineAlone), KindFineKept <= KindFineAlone);
		AllBodies += KindBodies;
		AllWhole += KindWhole;
	}
	// The fixture: the worlds' pits share hollows, open and closed.
	TestTrue(*FString::Printf(TEXT("lakes take a body made before for their hollow (the fixture: %lld)"), AllBodies), AllBodies > 0);
	TestTrue(*FString::Printf(TEXT("... and some the whole lake (the fixture: %lld)"), AllWhole), AllWhole > 0);
	Valleys->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyFineGridCostTest,
	"VoxelWorlds.Generation.Hydrology.FineGridCost",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyFineGridCostTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyFineGridTest;
	UVoxelValleyConfiguration* Valleys = MakeValleys();
	for (const EKind Kind : { EKind::Plane, EKind::PlaneValleys, EKind::Blocks })
	{
		FVoxelHydrologyLakeCost Old, New;
		for (const int32 Seed : Seeds)
		{
			const FWorld World(Kind, Seed, Valleys);
			for (const FIntPoint& Pit : World.Pits())
			{
				MakeLake(World.Settings, World.NewGround, Pit, 0, &Old);
				MakeLake(World.Settings, World.NewGround, Pit, 1, &New);
			}
		}
		const int64 OldReads = Old.FineReads + Old.EdgeReads + Old.ShoreReads;
		const int64 NewReads = New.FineReads + New.EdgeReads + New.ShoreReads;
		AddInfo(FString::Printf(TEXT("%s: ground reads %lld against %lld (%.2f): fine %lld against %lld, edge %lld against %lld, shore %lld against %lld, %lld shared"),
			KindName(Kind), NewReads, OldReads, OldReads > 0 ? static_cast<double>(NewReads) / OldReads : 0.0, New.FineReads, Old.FineReads, New.EdgeReads, Old.EdgeReads,
			New.ShoreReads, Old.ShoreReads, New.ReadsShared));
		if (!TestTrue(*FString::Printf(TEXT("%s: the fine floods read the ground (the fixture)"), KindName(Kind)), Old.FineFloods > 0 && OldReads > 0))
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("%s: the same fine cells are read"), KindName(Kind)), New.FineReads, Old.FineReads);
		if (Kind == EKind::Blocks)
		{
			// A block world reads no shore and its edge from the flood's columns: nothing to share, nothing more read.
			TestTrue(TEXT("a block world: no more reads than before"), NewReads <= OldReads);
			continue;
		}
		TestTrue(*FString::Printf(TEXT("%s: the shore and the edge read each place once (at most 0.8 of the reads before)"), KindName(Kind)), NewReads * 5 <= OldReads * 4);
		TestTrue(*FString::Printf(TEXT("%s: the shore's centres are the flood's cells"), KindName(Kind)), New.ReadsShared > 0 && New.ShoreReads < Old.ShoreReads);
	}
	Valleys->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelValleyReachPerThreadTest,
	"VoxelWorlds.Generation.Valleys.ReachPerThread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelValleyReachPerThreadTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyFineGridTest;
	UVoxelValleyConfiguration* Valleys = MakeValleys();
	for (const EKind Kind : { EKind::PlaneValleys, EKind::IslandValleys, EKind::PlanetValleys })
	{
		for (const int32 Seed : Seeds)
		{
			const FWorld World(Kind, Seed, Valleys);
			if (!TestTrue(*FString::Printf(TEXT("%s: the old and the new valleys' reach"), *World.Name()), World.HasBothForms()))
			{
				continue;
			}
			// The places a lake's fine flood reads (every fine cell of the region's lakes), and on a heightmap world a
			// 6 km square every 37 m (many tiles of the valleys), as world places or a planet's directions.
			TArray<FVector> Places;
			const TArray<FIntPoint> Pits = World.Pits();
			TArray<TSharedRef<const FVoxelHydrologyLake>> Lakes;
			const bool bRadial = World.NewGround.bRadial;
			const double Fine = 2.0 * World.Config->VoxelSize;
			for (const FIntPoint& Pit : Pits)
			{
				TArray<FIntPoint> Cells;
				Lakes.Add(MakeLake(World.Settings, World.NewGround, Pit, bRadial ? 0 : 1, nullptr, &Cells));
				for (const FIntPoint& Cell : Cells)
				{
					// A heightmap fine cell's place (the fine grid's offset is 0 off a block world); a planet's are read below.
					if (!bRadial)
					{
						Places.Add(FVector(Cell.X * Fine, Cell.Y * Fine, 0.0));
					}
				}
			}
			for (int32 Y = 0; Y < 160; ++Y)
			{
				for (int32 X = 0; X < 160; ++X)
				{
					const FVector2D P(-300000.0 + X * 3750.0, -300000.0 + Y * 3750.0);
					Places.Add(bRadial ? FVector(1.0, P.X / 300000.0, P.Y / 300000.0).GetSafeNormal() : FVector(P.X, P.Y, 0.0));
				}
			}
			const auto Read = [bRadial](const FVoxelHydrologyGround& Ground, const FVector& Place)
			{
				return bRadial ? Ground.Altitude(Place) : Ground.Height(Place.X, Place.Y);
			};
			TArray<double> Old, New, MixedOld, MixedNew;
			Old.SetNumUninitialized(Places.Num());
			New.SetNumUninitialized(Places.Num());
			MixedOld.SetNumUninitialized(Places.Num());
			MixedNew.SetNumUninitialized(Places.Num());
			for (int32 Index = 0; Index < Places.Num(); ++Index)
			{
				Old[Index] = Read(World.OldGround, Places[Index]);
				New[Index] = Read(World.NewGround, Places[Index]);
			}
			// Every thread at once, each reading a run of places from both networks by turns (the thread's kept reach
			// changes network and tile all the time).
			ParallelFor(Places.Num() / 64 + 1, [&](int32 Part)
			{
				for (int32 Index = Part * 64; Index < FMath::Min((Part + 1) * 64, Places.Num()); ++Index)
				{
					MixedOld[Index] = Read(World.OldGround, Places[Index]);
					MixedNew[Index] = Read(World.NewGround, Places[Index]);
				}
			});
			int32 Differ = 0, DifferMixed = 0;
			for (int32 Index = 0; Index < Places.Num(); ++Index)
			{
				Differ += FMemory::Memcmp(&Old[Index], &New[Index], sizeof(double)) != 0 ? 1 : 0;
				DifferMixed += (FMemory::Memcmp(&Old[Index], &MixedOld[Index], sizeof(double)) != 0 || FMemory::Memcmp(&Old[Index], &MixedNew[Index], sizeof(double)) != 0) ? 1 : 0;
			}
			TestEqual(*FString::Printf(TEXT("%s: the ground with the reach kept per thread is the ground read under the lock, bit for bit, at %d places"), *World.Name(), Places.Num()), Differ, 0);
			TestEqual(*FString::Printf(TEXT("%s: ... and read on every thread at once, two networks by turns"), *World.Name()), DifferMixed, 0);

			// The lookups under the lock on this thread: over the lakes' cells lake by lake (land over the sea, where the
			// valleys are read; a lake's cells cross a tile's border back and forth, and the next lake is elsewhere), and
			// 2,000 reads at the deepest lake's lowest cell: with the reach kept, one lookup there, not 2,000.
			const FVoxelHydrologyGrid Grid(World.NewGround, World.Settings);
			TArray<FVector> LakePlaces;
			const FVoxelHydrologyLake* Deepest = nullptr;
			for (const TSharedRef<const FVoxelHydrologyLake>& Found : Lakes)
			{
				for (const FIntPoint& Cell : Found->Cells)
				{
					LakePlaces.Add(Grid.PlaceOf(Cell));
				}
				Deepest = (!Deepest || Found->Depth > Deepest->Depth) ? &Found.Get() : Deepest;
			}
			const auto LookupsOver = [&](const FVoxelHydrologyGround& Ground, TConstArrayView<FVector> Over)
			{
				const int64 Before = FVoxelValleyNetwork::GetReachLookupsOnThisThread();
				for (const FVector& Place : Over)
				{
					Read(Ground, Place);
				}
				return FVoxelValleyNetwork::GetReachLookupsOnThisThread() - Before;
			};
			TArray<FVector> OnePlace;
			OnePlace.Init(Deepest ? Grid.PlaceOf(Deepest->LowestCell) : FVector::ZeroVector, 2000);
			const int64 OldCells = LookupsOver(World.OldGround, LakePlaces);
			const int64 NewCells = LookupsOver(World.NewGround, LakePlaces);
			const int64 OldOne = LookupsOver(World.OldGround, OnePlace);
			LookupsOver(World.NewGround, TConstArrayView<FVector>(OnePlace).Left(1));
			const int64 NewOne = LookupsOver(World.NewGround, OnePlace);
			AddInfo(FString::Printf(TEXT("%s: %d places the same; lookups under the lock: %d reads of the lakes' cells %lld against %lld, 2,000 reads at one place %lld against %lld"),
				*World.Name(), Places.Num(), LakePlaces.Num(), NewCells, OldCells, NewOne, OldOne));
			if (TestTrue(*FString::Printf(TEXT("%s: the lakes' lowest cell is read with the valleys (the fixture)"), *World.Name()), Deepest != nullptr && OldOne == 2000))
			{
				TestEqual(*FString::Printf(TEXT("%s: a thread reading its tile again takes no lock"), *World.Name()), NewOne, 0ll);
				TestTrue(*FString::Printf(TEXT("%s: ... and over the lakes' cells fewer than a third of the lookups (%lld against %lld)"), *World.Name(), NewCells, OldCells), NewCells * 3 <= OldCells);
			}
		}
	}
	Valleys->RemoveFromRoot();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
