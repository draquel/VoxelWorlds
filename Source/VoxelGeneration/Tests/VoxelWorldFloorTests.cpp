// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "IVoxelWorldMode.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelCaveConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The world's underground depth (Documentation/TERRAIN_VARIETY_PLAN.md, section 6.7, D228). Pure logic, runs headless.
//
// - WorldModes.Floor.Bounds: on a plane, an island and a plane with the 3D relief meshed smooth, and on a block plane
//   and a block island (cubic meshing), at depths of 0, 1, 200, 1000 and 5000 m (5000 clamped to 1000):
//   GetWorldBounds().MinZ is the depth-0 world's less the clamped depth in uu, MaxZ and the footprint are the depth-0
//   world's; GetSurfaceMinZ and both altitude bounds are the depth-0 world's at every depth; a depth of 0 set on the
//   asset is the asset built without it. The floor the mode keeps (GetFloorZ) is GetWorldBounds().MinZ at every
//   depth, and again after a setter whose state the bounds read (the depth, the 3D relief) runs. None of these worlds
//   has a depth warning. A planet with a depth of 200 has the bounds of the same planet at 0, a depth of 0 from the
//   factory and one settings warning.
// - WorldModes.Floor.CaveBoundWarnings: CollectCaveBoundWarnings on a plane and an island, smooth and block, with one
//   cave layer of a greatest depth computed from the world's bounds and the layer's fade: a layer whose greatest depth
//   plus its fade is one voxel past the bound warns once, its greatest depth alone being above it, and the sentence names
//   the sum; one that ends on the bound or above it, one with no greatest depth, a world with a depth, caves off and a
//   planet do not. The reference is the water's level where the world has water, else SeaLevel + BaseHeight (G575).
// ---------------------------------------------------------------------------

namespace VoxelWorldFloorTests
{
	/**
	 * A world for the bounds: VoxelDemo's grid (voxels of 75, chunks of 64), a seed, the given mode and meshing; with the
	 * 3D relief's defaults when asked.
	 * @param Mode The world mode
	 * @param Meshing The meshing mode
	 * @param bRelief Whether the world has the 3D relief
	 * @return The world, rooted (the caller removes it from the root)
	 */
	UVoxelWorldConfiguration* MakeWorld(EWorldMode Mode, EMeshingMode Meshing, bool bRelief = false)
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->AddToRoot();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->VoxelSize = 75.0f;
		Config->ChunkSize = 64;
		Config->WorldSeed = 1234;
		Config->SeaLevel = 250.0f; // off zero, so an altitude and a Z differ
		Config->HeightScale = 8000.0f;
		if (bRelief)
		{
			UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>(Config);
			Shape->Settings.Relief3D.bEnabled = true;
			Config->TerrainShapeConfiguration = Shape;
		}
		return Config;
	}

	/**
	 * How many of a configuration's settings warnings are about the underground depth and contain a text.
	 * @param Config The configuration
	 * @param Text The text the warning contains ("" for any)
	 * @return The count
	 */
	int32 CountDepthWarnings(const UVoxelWorldConfiguration& Config, const TCHAR* Text)
	{
		int32 Count = 0;
		for (const FString& Warning : Config.GetSettingsWarnings())
		{
			Count += Warning.Contains(TEXT("underground depth")) && Warning.Contains(Text) ? 1 : 0;
		}
		return Count;
	}

	/** The fade width the tests' cave layers set, in voxels */
	constexpr int32 LayerFade = 4;

	/**
	 * Give a world caves with one enabled layer, of a fade width of LayerFade.
	 * @param Config The world
	 * @param MaxDepth The layer's greatest depth in voxels (0: none)
	 * @return The cave configuration
	 */
	UVoxelCaveConfiguration* AddCaveLayer(UVoxelWorldConfiguration* Config, float MaxDepth)
	{
		UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>(Config);
		Caves->bEnableCaves = true;
		Caves->CaveLayers.Reset();
		FCaveLayerConfig Layer;
		Layer.bEnabled = true;
		Layer.MaxDepth = MaxDepth;
		Layer.DepthFadeWidth = static_cast<float>(LayerFade);
		Caves->CaveLayers.Add(Layer);
		Config->bEnableCaves = true;
		Config->CaveConfiguration = Caves;
		return Caves;
	}

	/**
	 * The greatest whole depth (voxels) that, under ground at a Z, stays at or above the world's lower bound.
	 * @param Config The world
	 * @param ReferenceZ The ground's Z
	 * @return The voxels
	 */
	int32 VoxelsAboveBound(const UVoxelWorldConfiguration& Config, double ReferenceZ)
	{
		const double MinZ = FVoxelWorldModeFactory::Create(Config)->GetWorldBounds().MinZ;
		return FMath::FloorToInt32((ReferenceZ - MinZ) / Config.VoxelSize);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWorldFloorBoundsTest, "VoxelWorlds.WorldModes.Floor.Bounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWorldFloorBoundsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldFloorTests;

	struct FCase
	{
		const TCHAR* Name;
		EWorldMode Mode;
		EMeshingMode Meshing;
		bool bRelief;
	};
	const FCase Cases[] = {
		{ TEXT("plane"), EWorldMode::InfinitePlane, EMeshingMode::DualContouring, false },
		{ TEXT("island"), EWorldMode::IslandBowl, EMeshingMode::DualContouring, false },
		{ TEXT("relief plane"), EWorldMode::InfinitePlane, EMeshingMode::DualContouring, true },
		{ TEXT("block plane"), EWorldMode::InfinitePlane, EMeshingMode::Cubic, false },
		{ TEXT("block island"), EWorldMode::IslandBowl, EMeshingMode::Cubic, false } };
	const float Depths[] = { 0.0f, 1.0f, 200.0f, 1000.0f, 5000.0f };

	float PlainPlaneMinZ = 0.0f;
	float ReliefPlaneMinZ = 0.0f;
	for (const FCase& Case : Cases)
	{
		// The world built without touching the depth: today's bounds
		UVoxelWorldConfiguration* Config = MakeWorld(Case.Mode, Case.Meshing, Case.bRelief);
		const TSharedRef<IVoxelWorldMode> Base = FVoxelWorldModeFactory::Create(*Config);
		const FVoxelWorldBounds BaseBounds = Base->GetWorldBounds();
		float BaseAltMin = 0.0f, BaseAltMax = 0.0f;
		Base->GetAltitudeBounds(BaseAltMin, BaseAltMax);
		TestEqual(FString::Printf(TEXT("%s: the asset's depth is 0 by default"), Case.Name), Config->UndergroundDepth, 0.0f);
		TestEqual(FString::Printf(TEXT("%s: built untouched, the world mode has no depth"), Case.Name), Base->GetUndergroundDepth(), 0.0);
		TestEqual(FString::Printf(TEXT("%s: built untouched, the lowest ground is the bounds' minimum"), Case.Name),
			Base->GetSurfaceMinZ(), static_cast<double>(BaseBounds.MinZ));
		TestTrue(FString::Printf(TEXT("%s: the bounds are finite (%.0f to %.0f)"), Case.Name, BaseBounds.MinZ, BaseBounds.MaxZ),
			BaseBounds.MinZ > -1.0e6f && BaseBounds.MaxZ < 1.0e6f && BaseBounds.MinZ < BaseBounds.MaxZ);
		if (Case.bRelief)
		{
			float Below = 0.0f, Above = 0.0f;
			Base->GetReliefReach(Below, Above);
			TestTrue(FString::Printf(TEXT("%s: the relief reaches under the height (%.0f uu; non-vacuous)"), Case.Name, Below), Below > 0.0f);
			ReliefPlaneMinZ = BaseBounds.MinZ;
		}
		else if (Case.Mode == EWorldMode::InfinitePlane)
		{
			PlainPlaneMinZ = BaseBounds.MinZ;
		}

		for (const float Depth : Depths)
		{
			Config->UndergroundDepth = Depth;
			const double DepthUU = FMath::Min(Depth, 1000.0f) * 100.0;
			const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
			const FVoxelWorldBounds Bounds = Mode->GetWorldBounds();
			const FString At = FString::Printf(TEXT("%s at %.0f m"), Case.Name, Depth);

			TestEqual(At + TEXT(": the factory's depth is the clamped metres in uu"), FVoxelWorldModeFactory::GetUndergroundDepth(*Config), DepthUU);
			TestEqual(At + TEXT(": the world mode carries the factory's depth"), Mode->GetUndergroundDepth(), DepthUU);
			TestEqual(At + TEXT(": the bounds' minimum is the depth-0 world's less the depth"), Bounds.MinZ,
				static_cast<float>(static_cast<double>(BaseBounds.MinZ) - DepthUU));
			TestTrue(At + TEXT(": the bounds' minimum is under the depth-0 world's by the depth (within a float's step)"),
				FMath::IsNearlyEqual(static_cast<double>(BaseBounds.MinZ) - Bounds.MinZ, DepthUU, 0.05));
			TestEqual(At + TEXT(": the bounds' maximum is the depth-0 world's"), Bounds.MaxZ, BaseBounds.MaxZ);
			TestEqual(At + TEXT(": the floor the mode keeps is the bounds' minimum"), Mode->GetFloorZ(), static_cast<double>(Bounds.MinZ));
			TestTrue(At + TEXT(": the footprint is the depth-0 world's"), Bounds.Shape == BaseBounds.Shape
				&& Bounds.Center == BaseBounds.Center && Bounds.HalfExtent == BaseBounds.HalfExtent && Bounds.OuterRadius == BaseBounds.OuterRadius);
			TestEqual(At + TEXT(": the lowest ground is the depth-0 world's"), Mode->GetSurfaceMinZ(), Base->GetSurfaceMinZ());
			float AltMin = 0.0f, AltMax = 0.0f;
			Mode->GetAltitudeBounds(AltMin, AltMax);
			TestEqual(At + TEXT(": the lowest altitude is the depth-0 world's"), AltMin, BaseAltMin);
			TestEqual(At + TEXT(": the highest altitude is the depth-0 world's"), AltMax, BaseAltMax);
			TestEqual(At + TEXT(": no depth warning"), CountDepthWarnings(*Config, TEXT("")), 0);
		}

		// A depth of 0 set on the asset is the asset built without it
		Config->UndergroundDepth = 0.0f;
		const FVoxelWorldBounds Zero = FVoxelWorldModeFactory::Create(*Config)->GetWorldBounds();
		TestTrue(FString::Printf(TEXT("%s: a depth set to 0 gives the bounds built without it"), Case.Name),
			Zero.MinZ == BaseBounds.MinZ && Zero.MaxZ == BaseBounds.MaxZ);

		// The kept floor follows a setter whose state the bounds read, on a mode already built
		const TSharedRef<IVoxelWorldMode> Changed = FVoxelWorldModeFactory::Create(*Config);
		TestEqual(FString::Printf(TEXT("%s: built untouched, the floor the mode keeps is the bounds' minimum"), Case.Name),
			Changed->GetFloorZ(), static_cast<double>(Changed->GetWorldBounds().MinZ));
		Changed->SetUndergroundDepth(30000.0);
		TestEqual(FString::Printf(TEXT("%s: after a new depth, the floor the mode keeps is the bounds' minimum"), Case.Name),
			Changed->GetFloorZ(), static_cast<double>(Changed->GetWorldBounds().MinZ));
		FVoxelRelief3DParams Relief;
		if (!Case.bRelief)
		{
			Relief.bEnabled = true;
			Relief.Amplitude = 1500.0f;
		}
		Changed->SetRelief3D(Relief);
		float ReachBelow = 0.0f, ReachAbove = 0.0f;
		Changed->GetReliefReach(ReachBelow, ReachAbove);
		TestTrue(FString::Printf(TEXT("%s: the new relief changes the reach under the height (non-vacuous)"), Case.Name),
			Case.bRelief ? ReachBelow == 0.0f : ReachBelow > 0.0f);
		TestEqual(FString::Printf(TEXT("%s: after a new relief, the floor the mode keeps is the bounds' minimum"), Case.Name),
			Changed->GetFloorZ(), static_cast<double>(Changed->GetWorldBounds().MinZ));
		Config->RemoveFromRoot();
	}

	// The relief and the depth both lower the bound: the relief plane's bound is under the plain plane's by the reach, and
	// at 200 m under that by the depth
	{
		UVoxelWorldConfiguration* Relief = MakeWorld(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, true);
		Relief->UndergroundDepth = 200.0f;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Relief);
		float Below = 0.0f, Above = 0.0f;
		Mode->GetReliefReach(Below, Above);
		TestEqual(TEXT("relief plane: the depth-0 bound is the plain plane's less the reach"), ReliefPlaneMinZ, PlainPlaneMinZ - Below, 0.5f);
		TestEqual(TEXT("relief plane at 200 m: the bound is the plain plane's less the reach and the depth"),
			Mode->GetWorldBounds().MinZ, PlainPlaneMinZ - Below - 20000.0f, 0.5f);
		Relief->RemoveFromRoot();
	}

	// A planet ignores a depth: the bounds of the same world at 0, a depth of 0, one warning
	struct FIgnored
	{
		const TCHAR* Name;
		EWorldMode Mode;
		EMeshingMode Meshing;
		const TCHAR* Warning;
	};
	const FIgnored Ignored[] = {
		{ TEXT("planet"), EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, TEXT("a planet ignores it") } };
	for (const FIgnored& Case : Ignored)
	{
		UVoxelWorldConfiguration* Config = MakeWorld(Case.Mode, Case.Meshing);
		const FVoxelWorldBounds AtZero = FVoxelWorldModeFactory::Create(*Config)->GetWorldBounds();
		TestEqual(FString::Printf(TEXT("%s at 0 m: no depth warning"), Case.Name), CountDepthWarnings(*Config, TEXT("")), 0);

		Config->UndergroundDepth = 200.0f;
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Config);
		const FVoxelWorldBounds Bounds = Mode->GetWorldBounds();
		TestEqual(FString::Printf(TEXT("%s at 200 m: the factory's depth is 0"), Case.Name), FVoxelWorldModeFactory::GetUndergroundDepth(*Config), 0.0);
		TestEqual(FString::Printf(TEXT("%s at 200 m: the world mode has no depth"), Case.Name), Mode->GetUndergroundDepth(), 0.0);
		TestTrue(FString::Printf(TEXT("%s at 200 m: the bounds are the world's at 0"), Case.Name),
			Bounds.MinZ == AtZero.MinZ && Bounds.MaxZ == AtZero.MaxZ);
		TestEqual(FString::Printf(TEXT("%s at 200 m: one depth warning"), Case.Name), CountDepthWarnings(*Config, TEXT("")), 1);
		TestEqual(FString::Printf(TEXT("%s at 200 m: the warning says why"), Case.Name), CountDepthWarnings(*Config, Case.Warning), 1);
		Config->RemoveFromRoot();
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWorldFloorCaveBoundWarningsTest, "VoxelWorlds.WorldModes.Floor.CaveBoundWarnings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWorldFloorCaveBoundWarningsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWorldFloorTests;

	struct FCase
	{
		const TCHAR* Name;
		EWorldMode Mode;
		EMeshingMode Meshing;
	};
	const FCase Cases[] = {
		{ TEXT("smooth plane"), EWorldMode::InfinitePlane, EMeshingMode::DualContouring },
		{ TEXT("block plane"), EWorldMode::InfinitePlane, EMeshingMode::Cubic },
		{ TEXT("island"), EWorldMode::IslandBowl, EMeshingMode::DualContouring },
		{ TEXT("block island"), EWorldMode::IslandBowl, EMeshingMode::Cubic } };
	for (const FCase& Case : Cases)
	{
		UVoxelWorldConfiguration* Config = MakeWorld(Case.Mode, Case.Meshing);
		Config->BaseHeight = 400.0f; // off zero, so the reference is not the sea level
		const double ReferenceZ = static_cast<double>(Config->SeaLevel) + Config->BaseHeight;
		const double MinZ = FVoxelWorldModeFactory::Create(*Config)->GetWorldBounds().MinZ;
		const int32 Reach = VoxelsAboveBound(*Config, ReferenceZ);
		const int32 Short = Reach - LayerFade; // its fade ends at or above the bound
		const int32 Past = Short + 1;
		const FString Name = Case.Name;
		TestTrue(Name + TEXT(": the bound leaves room for a layer (non-vacuous)"), Short > 1);

		UVoxelCaveConfiguration* Caves = AddCaveLayer(Config, static_cast<float>(Past));
		const TArray<FString> Warnings = FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config);
		if (TestEqual(Name + TEXT(": a layer one voxel past the bound: one warning"), Warnings.Num(), 1))
		{
			TestEqual(Name + TEXT(": the sentence"), Warnings[0], FString::Printf(
				TEXT("cave layer 0 of %s reaches %d voxels under the ground with its fade and the world has no underground depth: under ground at Z %.0f it carves below the world's bound (Z %.0f), where a cave can open onto the space under it"),
				*Caves->GetName(), Past + LayerFade, ReferenceZ, MinZ));
		}

		Caves->CaveLayers[0].MaxDepth = static_cast<float>(Short);
		TestEqual(Name + TEXT(": a layer one voxel short of passing the bound: none"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);

		// The fade carves under the greatest depth: the depth alone stays above the bound, depth and fade pass it
		Caves->CaveLayers[0].MaxDepth = static_cast<float>(Reach);
		TestTrue(Name + TEXT(": the greatest depth alone stays above the bound (non-vacuous)"),
			ReferenceZ - static_cast<double>(Reach) * Config->VoxelSize >= MinZ);
		TestEqual(Name + TEXT(": only the fade passes the bound: one warning"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 1);

		Caves->CaveLayers[0].MaxDepth = 0.0f;
		TestEqual(Name + TEXT(": a layer with no greatest depth: none from this function"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		// With the ground under the bound, any depth and fade would pass it: the greatest depth of 0 alone holds it back
		Config->bEnableWaterLevel = true;
		Config->WaterLevel = static_cast<float>(MinZ - 1000.0);
		TestEqual(Name + TEXT(": a layer with no greatest depth, the ground under the bound: none"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);

		// A layer whose fade ends exactly on the bound does not reach under it
		Caves->CaveLayers[0].MaxDepth = static_cast<float>(Short);
		const double Total = static_cast<double>(Short + LayerFade) * Config->VoxelSize;
		Config->WaterLevel = static_cast<float>(MinZ + Total);
		TestTrue(Name + TEXT(": the fade ends exactly on the bound (non-vacuous)"),
			static_cast<double>(Config->WaterLevel) - Total
				== static_cast<double>(FVoxelWorldModeFactory::Create(*Config)->GetWorldBounds().MinZ));
		TestEqual(Name + TEXT(": a layer whose fade ends on the bound: none"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->bEnableWaterLevel = false;

		// The water's level is the reference where the world has water, and ignored where it has none
		Caves->CaveLayers[0].MaxDepth = static_cast<float>(Short);
		Config->WaterLevel = static_cast<float>(ReferenceZ - 3000.0);
		Config->bEnableWaterLevel = false;
		TestEqual(Name + TEXT(": a low water level with water off: none"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->bEnableWaterLevel = true;
		const TArray<FString> UnderWater = FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config);
		if (TestEqual(Name + TEXT(": the same layer under a low water level: one warning"), UnderWater.Num(), 1))
		{
			TestTrue(Name + TEXT(": it names the water's level as the ground"),
				UnderWater[0].Contains(FString::Printf(TEXT("under ground at Z %.0f "), ReferenceZ - 3000.0)));
		}
		Config->bEnableWaterLevel = false;

		// A world with a depth is not warned, even of a layer that passes its lowered bound
		Config->UndergroundDepth = 200.0f;
		Caves->CaveLayers[0].MaxDepth = static_cast<float>(VoxelsAboveBound(*Config, ReferenceZ) + 1);
		TestEqual(Name + TEXT(": a depth of 200 m: none"), FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->UndergroundDepth = 0.0f;

		// Caves off, at each switch
		Caves->CaveLayers[0].MaxDepth = static_cast<float>(Past);
		Config->bEnableCaves = false;
		TestEqual(Name + TEXT(": the world's caves off: none"), FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->bEnableCaves = true;
		Caves->bEnableCaves = false;
		TestEqual(Name + TEXT(": the cave configuration's caves off: none"), FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Caves->bEnableCaves = true;
		Config->CaveConfiguration = nullptr;
		TestEqual(Name + TEXT(": no cave configuration: none"), FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->CaveConfiguration = Caves;

		// The bounds are the given world mode's: with the relief the bound is lower and the layer stays above it
		const TSharedRef<IVoxelWorldMode> Lower = FVoxelWorldModeFactory::Create(*Config);
		FVoxelRelief3DParams Relief;
		Relief.bEnabled = true;
		Relief.Amplitude = 1500.0f;
		Lower->SetRelief3D(Relief);
		if (Case.Mode == EWorldMode::InfinitePlane)
		{
			TestEqual(Name + TEXT(": a given world mode with a lower bound: none"),
				FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config, &Lower.Get()).Num(), 0);
		}
		const TSharedRef<IVoxelWorldMode> Same = FVoxelWorldModeFactory::Create(*Config);
		TestEqual(Name + TEXT(": the world's own mode given: one warning"),
			FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config, &Same.Get()).Num(), 1);

		// A fractional reach prints as it is, a disabled layer is skipped and the index is the layer's own
		FCaveLayerConfig Disabled = Caves->CaveLayers[0];
		Disabled.bEnabled = false;
		Caves->CaveLayers.Insert(Disabled, 0);
		Caves->CaveLayers[1].MaxDepth = static_cast<float>(Past) + 0.5f;
		const TArray<FString> Second = FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config);
		if (TestEqual(Name + TEXT(": a disabled layer first: one warning"), Second.Num(), 1))
		{
			TestTrue(Name + TEXT(": it names layer 1 and its voxels"), Second[0].Contains(
				FString::Printf(TEXT("cave layer 1 of %s reaches %d.5 voxels"), *Caves->GetName(), Past + LayerFade)));
		}
		Config->RemoveFromRoot();
	}

	// A planet has no bound of this kind
	{
		UVoxelWorldConfiguration* Config = MakeWorld(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring);
		AddCaveLayer(Config, 100000.0f);
		TestEqual(TEXT("planet: none"), FVoxelWorldModeFactory::CollectCaveBoundWarnings(*Config).Num(), 0);
		Config->RemoveFromRoot();
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
