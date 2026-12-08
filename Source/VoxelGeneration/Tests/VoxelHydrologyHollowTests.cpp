// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelHydrology.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// A lake kept by its hollow (G326): a hollow that descents reach at two pits is made once.
//
// - Generation.Hydrology.HollowSecondPit: on made ground, a hollow with two pits. Open (two nested pits spilling over
//   one saddle): the second pit's lake runs its own flood on the generator's grid and takes the first's body, no fine
//   flood run for it, the body's shape the same record. Closed (the same hollow under a depth cap, whose floods go on from
//   its lowest cell): the second pit takes the whole lake, its floods from the lowest cell not run (none at all when the
//   second pit is that cell). Either order. And each lake so taken is field for field the lake made from its pit alone,
//   as until G326 (FVoxelHydrology::FindLakeDifference); a cache that keeps no hollow makes each whole.
// The same on real world modes is Generation.Hydrology.HollowFromAlone (VoxelHydrologyFineGridTests.cpp); two threads at
// once and a network's lakes are Streaming.Hydrology.HollowThreads and HollowNetwork.
// ---------------------------------------------------------------------------

namespace VoxelHydrologyHollowTest
{
	/** What the generator keeps between pieces of work, on one thread: the lakes by their hollow, or none (as until G326). */
	struct FCache : IVoxelHydrologyCache
	{
		bool bByHollow = true;
		TMap<FIntPoint, TSharedRef<const FVoxelHydrologyHollow>> Hollows;

		virtual TSharedPtr<const FVoxelHydrologyTrace> FindTrace(const FIntPoint& Square) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologyTrace> StoreTrace(const TSharedRef<const FVoxelHydrologyTrace>& Trace) override { return Trace; }
		virtual TSharedPtr<const FVoxelHydrologyLake> FindLake(const FIntPoint& Pit) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologyLake> StoreLake(const TSharedRef<const FVoxelHydrologyLake>& Lake) override { return Lake; }
		virtual TSharedPtr<const FVoxelHydrologySystem> FindSystem(const FIntPoint& Mouth) override { return nullptr; }
		virtual TSharedRef<const FVoxelHydrologySystem> StoreSystem(const TSharedRef<const FVoxelHydrologySystem>& System) override { return System; }
		virtual TSharedPtr<const FVoxelHydrologyHollow> FindHollow(const FIntPoint& LowestCell, bool bClaim) override
		{
			const TSharedRef<const FVoxelHydrologyHollow>* Found = bByHollow ? Hollows.Find(LowestCell) : nullptr;
			return Found ? Found->ToSharedPtr() : nullptr;
		}
		virtual void StoreHollow(const TSharedRef<const FVoxelHydrologyHollow>& Hollow) override
		{
			if (bByHollow && !Hollows.Contains(Hollow->Lake->LowestCell))
			{
				Hollows.Add(Hollow->Lake->LowestCell, Hollow);
			}
		}
	};

	/** A round dip: Depth at its middle, gone at about twice Width. */
	double Dip(double X, double Y, double CentreX, double CentreY, double Depth, double Width)
	{
		return Depth * FMath::Exp(-(FMath::Square(X - CentreX) + FMath::Square(Y - CentreY)) / (Width * Width));
	}

	/** One wide hollow on a slope with two pits in it, the deeper at (1800, 400) (Generation.Hydrology.Lakes' nested pits) */
	FVoxelHydrologyGround MakeTwoPits()
	{
		FVoxelHydrologyGround Ground;
		Ground.Height = [](double X, double Y)
		{
			return 4000.0 - 0.02 * X - Dip(X, Y, 0.0, 0.0, 900.0, 5000.0) - Dip(X, Y, -1800.0, 0.0, 300.0, 1100.0) - Dip(X, Y, 1800.0, 400.0, 420.0, 1100.0);
		};
		Ground.bSea = true;
		Ground.SeaLevel = 0.0;
		Ground.VoxelSize = 100.0;
		Ground.ChunkWorldSize = 3200.0;
		Ground.Seed = 4242;
		return Ground;
	}

	/** The pit a place's water runs to. */
	FIntPoint PitUnder(FVoxelHydrologyHeights& Heights, double X, double Y)
	{
		FIntPoint Cell(FMath::RoundToInt32(X / Heights.GetCellSize()), FMath::RoundToInt32(Y / Heights.GetCellSize()));
		FIntPoint Next;
		for (int32 Guard = 0; Guard < 4096 && Heights.GetDownhill(Cell, Next); ++Guard)
		{
			Cell = Next;
		}
		return Cell;
	}

	/** A lake made from its pit with heights of its own, through a cache or none, and what it cost. */
	TSharedRef<const FVoxelHydrologyLake> Make(const FVoxelHydrologySettings& Settings, const FVoxelHydrologyGround& Ground, const FIntPoint& Pit, IVoxelHydrologyCache* Cache,
		FVoxelHydrologyLakeCost& OutCost)
	{
		FVoxelHydrologyHeights Heights(Ground, Settings);
		const TSharedRef<const FVoxelHydrologyLake> Lake = FVoxelHydrology::MakeLake(Settings, Heights, Pit, Cache);
		OutCost = Heights.GetLakeCost();
		return Lake;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHydrologyHollowSecondPitTest,
	"VoxelWorlds.Generation.Hydrology.HollowSecondPit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHydrologyHollowSecondPitTest::RunTest(const FString& Parameters)
{
	using namespace VoxelHydrologyHollowTest;
	const FVoxelHydrologyGround Ground = MakeTwoPits();

	FVoxelHydrologySettings Open;
	Open.MinLakeArea = 2.0e5f;
	// The same hollow under a depth cap: the rim lies about 1,000 over the deeper pit, the ground between the pits under 300.
	FVoxelHydrologySettings Closed = Open;
	Closed.MaxLakeDepth = 600.0f;

	for (const bool bClosed : { false, true })
	{
		const FVoxelHydrologySettings Settings = FVoxelHydrology::Sanitize(bClosed ? Closed : Open, Ground);
		const TCHAR* Kind = bClosed ? TEXT("a closed hollow") : TEXT("an open hollow");
		FVoxelHydrologyHeights Heights(Ground, Settings);
		const FIntPoint Upper = PitUnder(Heights, -1800.0, 0.0);
		const FIntPoint Lower = PitUnder(Heights, 1800.0, 400.0);

		// Each pit's lake alone, as until G326.
		FVoxelHydrologyLakeCost UpperAloneCost, LowerAloneCost;
		const TSharedRef<const FVoxelHydrologyLake> UpperAlone = Make(Settings, Ground, Upper, nullptr, UpperAloneCost);
		const TSharedRef<const FVoxelHydrologyLake> LowerAlone = Make(Settings, Ground, Lower, nullptr, LowerAloneCost);
		const bool bFixture = Upper != Lower && UpperAlone->LowestCell == Lower && LowerAlone->LowestCell == Lower && UpperAlone->bKept && LowerAlone->bKept
			&& FVoxelHydrology::IsSameHollow(UpperAlone.Get(), LowerAlone.Get()) && UpperAloneCost.FineFloods == 1 && LowerAloneCost.FineFloods == 1
			&& (bClosed ? (UpperAlone->Closed == 1 && LowerAlone->Closed == 1 && UpperAloneCost.Floods == 2 && LowerAloneCost.Floods == 1)
				: (UpperAlone->IsOpen() && LowerAlone->IsOpen() && UpperAloneCost.Floods == 1 && LowerAloneCost.Floods == 1));
		AddInfo(FString::Printf(TEXT("%s: pits %d,%d and %d,%d, lowest cell %d,%d; alone: closure %d and %d, floods %lld and %lld, fine floods %lld and %lld, %d cells, rim %.1f"),
			Kind, Upper.X, Upper.Y, Lower.X, Lower.Y, UpperAlone->LowestCell.X, UpperAlone->LowestCell.Y, UpperAlone->Closed, LowerAlone->Closed, UpperAloneCost.Floods,
			LowerAloneCost.Floods, UpperAloneCost.FineFloods, LowerAloneCost.FineFloods, UpperAlone->Cells.Num(), UpperAlone->RimLevel));
		if (!TestTrue(FString::Printf(TEXT("%s: two pits of one hollow, one body from each alone (the fixture%s)"), Kind,
			bClosed ? TEXT(": closed for its depth, the upper pit's floods going on from the lower") : TEXT(": open, one flood each")), bFixture))
		{
			continue;
		}

		for (const bool bUpperFirst : { true, false })
		{
			const FIntPoint First = bUpperFirst ? Upper : Lower;
			const FIntPoint Second = bUpperFirst ? Lower : Upper;
			const FVoxelHydrologyLake& SecondAlone = bUpperFirst ? LowerAlone.Get() : UpperAlone.Get();
			const FString Order = FString::Printf(TEXT("%s, the %s pit first"), Kind, bUpperFirst ? TEXT("upper") : TEXT("lower"));

			FCache Cache;
			FVoxelHydrologyLakeCost FirstCost, SecondCost;
			const TSharedRef<const FVoxelHydrologyLake> FirstLake = Make(Settings, Ground, First, &Cache, FirstCost);
			const TSharedRef<const FVoxelHydrologyLake> SecondLake = Make(Settings, Ground, Second, &Cache, SecondCost);
			TestEqual(FString::Printf(TEXT("%s: the first pit's lake is made whole (its fine flood run)"), *Order), FirstCost.FineFloods, 1ll);
			TestEqual(FString::Printf(TEXT("%s: the second pit's lake takes the first's body: no fine flood for it"), *Order), SecondCost.FineFloods, 0ll);
			TestEqual(FString::Printf(TEXT("%s: ... counted as a body taken"), *Order), SecondCost.HollowBodies, 1ll);
			TestTrue(FString::Printf(TEXT("%s: ... its body's shape the first's own record, shared not copied"), *Order),
				SecondLake->Body.Lake.IsValid() && SecondLake->Body.Lake == FirstLake->Body.Lake);
			TestTrue(FString::Printf(TEXT("%s: ... kept by its own pit"), *Order), SecondLake->Pit == Second);
			if (bClosed)
			{
				// The floods: the upper pit's first flood finds the lower pit, the lake made from there before. The lower
				// pit's lake is that one before any flood.
				TestEqual(FString::Printf(TEXT("%s: the second takes the whole lake"), *Order), SecondCost.HollowLakes, 1ll);
				TestEqual(FString::Printf(TEXT("%s: ... its floods on the generator's grid: %s"), *Order, bUpperFirst ? TEXT("none") : TEXT("its first alone")),
					SecondCost.Floods, bUpperFirst ? 0ll : 1ll);
			}
			else
			{
				TestEqual(FString::Printf(TEXT("%s: an open lake's second pit runs its own flood (its saddle and cost are its own)"), *Order), SecondCost.Floods, 1ll);
				TestEqual(FString::Printf(TEXT("%s: ... and takes the body alone"), *Order), SecondCost.HollowLakes, 0ll);
			}
			const FString Difference = FVoxelHydrology::FindLakeDifference(SecondLake.Get(), SecondAlone);
			TestTrue(FString::Printf(TEXT("%s: the second pit's lake is field for field the one made from it alone (%s)"), *Order,
				Difference.IsEmpty() ? TEXT("no difference") : *Difference), Difference.IsEmpty());
			const FString FirstDifference = FVoxelHydrology::FindLakeDifference(FirstLake.Get(), bUpperFirst ? UpperAlone.Get() : LowerAlone.Get());
			TestTrue(FString::Printf(TEXT("%s: ... and the first's the one made alone (%s)"), *Order, FirstDifference.IsEmpty() ? TEXT("no difference") : *FirstDifference),
				FirstDifference.IsEmpty());
		}

		// A cache that keeps no hollow (voxel.Water.Hydrology.LakeByHollow 0): each pit's lake made whole, as until G326.
		FCache Off;
		Off.bByHollow = false;
		FVoxelHydrologyLakeCost OffFirst, OffSecond;
		Make(Settings, Ground, Upper, &Off, OffFirst);
		const TSharedRef<const FVoxelHydrologyLake> OffLake = Make(Settings, Ground, Lower, &Off, OffSecond);
		TestTrue(FString::Printf(TEXT("%s: kept by no hollow, the second pit's lake is made whole: its fine flood and floods as alone"), Kind),
			OffSecond.FineFloods == 1 && OffSecond.Floods == LowerAloneCost.Floods && OffSecond.HollowBodies == 0 && FVoxelHydrology::FindLakeDifference(OffLake.Get(), LowerAlone.Get()).IsEmpty());
	}

	// A different hollow with the same lowest cell takes nothing: its body is made from its own.
	{
		FVoxelHydrologySettings Base;
		Base.MinLakeArea = 2.0e5f;
		const FVoxelHydrologySettings Settings = FVoxelHydrology::Sanitize(Base, Ground);
		FVoxelHydrologyHeights Heights(Ground, Settings);
		const FIntPoint Lower = PitUnder(Heights, 1800.0, 400.0);
		FVoxelHydrologyLakeCost Cost;
		const TSharedRef<const FVoxelHydrologyLake> Real = Make(Settings, Ground, Lower, nullptr, Cost);
		const TSharedRef<FVoxelHydrologyLake> Other = MakeShared<FVoxelHydrologyLake>(Real.Get());
		Other->RimLevel += 1.0;
		Other->WaterLevel += 50.0;
		TestFalse(TEXT("a hollow whose rim differs by a unit is another hollow"), FVoxelHydrology::IsSameHollow(Real.Get(), Other.Get()));
		FCache Cache;
		const TSharedRef<FVoxelHydrologyHollow> Planted = MakeShared<FVoxelHydrologyHollow>();
		Planted->From = FIntPoint(Lower.X + 7, Lower.Y);
		Planted->Lake = Other;
		Cache.Hollows.Add(Lower, Planted);
		FVoxelHydrologyLakeCost TakenCost;
		const TSharedRef<const FVoxelHydrologyLake> Lake = Make(Settings, Ground, Lower, &Cache, TakenCost);
		TestTrue(TEXT("... a lake whose lowest cell another hollow's lake has takes nothing from it: its own body, field for field the one made alone"),
			TakenCost.HollowBodies == 0 && TakenCost.FineFloods == 1 && FVoxelHydrology::FindLakeDifference(Lake.Get(), Real.Get()).IsEmpty());
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
