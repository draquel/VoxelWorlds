// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "VoxelScatterTestFixtures.h"
#include "Misc/AutomationTest.h"
#include "Animation/TransformProviderData.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Components/InstancedSkinnedMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/World.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelScatterManager.h"
#include "VoxelScatterRenderer.h"
#include "VoxelScatterTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The skeletal definitions (the foliage and bolt plan's D68, F3): a definition with a SkeletalMesh is drawn through one
// UInstancedSkinnedMeshComponent per type and region, and the rest of the pipeline is a static definition's.
//
// Through the scatter manager's own pipeline on a tilted heightmap plane (the test definitions given an engine mesh), the
// trees (type 2) once static and once skeletal (the engine's SkeletalCube), regions of one chunk:
// - Its mesh's load is requested as the definition is added, before any instance; its instances wait in the add queue
//   while it loads, and none is drawn as a HISM.
// - Its components are made with no tick (none registered), at their region's origin, with the definition's fade start
//   and cull distance, shadows, no collision, the Dynamic Wind provider when the plugin is loaded, and the definition's
//   dynamic material instance.
// - The instances drawn are the static definition's, transform for transform; each chunk holds as many as its spawn
//   points; a harvest query finds them; the component's bounds hold them.
// - A chunk unloaded takes its instances out of its region's component; Shutdown destroys the components.
// ---------------------------------------------------------------------------

namespace VoxelScatterSkeletalTestUtils
{
	using namespace VoxelScatterTesting;

	constexpr int32 ChunkSize = 16;
	constexpr float VoxelSize = 100.0f;
	constexpr float ChunkWorldSize = ChunkSize * VoxelSize;
	constexpr int32 TreeID = 2;
	const TCHAR* const SkeletalCubePath = TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube");
	const TCHAR* const CubePath = TEXT("/Engine/BasicShapes/Cube.Cube");
	constexpr float CapsuleRadius = 30.0f;
	constexpr float CapsuleHeight = 200.0f;

	TArray<FVoxelData> MakeChunk(const FIntVector& Coord)
	{
		return MakeHeightmapChunk(FVector(Coord) * ChunkWorldSize, ChunkSize, VoxelSize,
			[](double X, double Y) { return TiltedPlane().GetTerrainHeightAt(X, Y, FVoxelNoiseParams()); },
			[](int32, int32) { return static_cast<uint8>(EVoxelMaterial::Grass); });
	}

	/** A plane world whose trees are static or skeletal, regions of one chunk. */
	struct FHarness : FScatterTestWorld
	{
		explicit FHarness(const TCHAR* WorldName, bool bSkeletal, UMaterialInterface* Override, bool bCollision = false, bool bTrunk = false)
			: FScatterTestWorld(WorldName)
		{
			Config->ChunkSize = ChunkSize;
			Config->VoxelSize = VoxelSize;
			Config->ScatterRadius = 100000.0f;
			Config->MeshingMode = EMeshingMode::DualContouring;
			StartManager(/*bSmoothDefinitions=*/true);
			Manager->SetSurfacePointSpacing(VoxelSize);
			UseWorldMode(TiltedPlaneMode());
			FVoxelRenderRegions Regions;
			Regions.RegionChunks = 1;
			Regions.ChunkWorldSize = ChunkWorldSize;
			Renderer()->SetRenderRegions(Regions);
			if (const FScatterDefinition* Def = Manager->GetScatterDefinition(TreeID))
			{
				FScatterDefinition Copy = *Def;
				Copy.Mesh = TSoftObjectPtr<UStaticMesh>(FSoftObjectPath(CubePath));
				Copy.Density = 0.3f;
				Copy.bEnableCollision = bCollision;
				Copy.SkeletalCollisionRadius = bCollision ? CapsuleRadius : 0.0f;
				Copy.SkeletalCollisionHeight = bCollision ? CapsuleHeight : 0.0f;
				Copy.bTrunkCollision = bTrunk;
				Copy.TrunkCollisionRadius = bTrunk ? CapsuleRadius : 0.0f;
				Copy.TrunkCollisionHeight = bTrunk ? CapsuleHeight : 0.0f;
				if (bCollision)
				{
					Copy.HarvestCategory = TEXT("Tree");
				}
				if (bSkeletal)
				{
					Copy.SkeletalMesh = TSoftObjectPtr<USkeletalMesh>(FSoftObjectPath(SkeletalCubePath));
					if (Override)
					{
						Copy.OverrideMaterials = { TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(Override->GetPathName())) };
						Copy.bDynamicMaterials = true;
					}
				}
				Manager->AddScatterDefinition(Copy);
			}
		}

		UVoxelScatterRenderer* Renderer() const { return const_cast<UVoxelScatterRenderer*>(Manager->GetScatterRenderer()); }

		void Submit(const FIntVector& Coord) { Manager->HandOffChunkVoxels(Coord, MakeChunk(Coord), ChunkSize, VoxelSize); }

		/** Pump until the extractions are done and the renderer has run; land held writes. */
		void Settle()
		{
			const double Start = FPlatformTime::Seconds();
			while (FPlatformTime::Seconds() < Start + 15.0)
			{
				Manager->Update(FVector::ZeroVector, 0.05f);
				if (Manager->GetPendingGenerationCount() == 0 && FPlatformTime::Seconds() >= Start + 0.5)
				{
					break;
				}
				FPlatformProcess::Sleep(0.005f);
			}
			for (int32 i = 0; i < 12; ++i)
			{
				Manager->Update(FVector::ZeroVector, 0.05f);
			}
			Renderer()->FlushHISMWrites();
		}

		/** The trees drawn: every live instance of their HISMs or skinned components, world transforms. */
		TArray<FTransform> DrawnTrees() const
		{
			TArray<FTransform> Out;
			TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>> HISMs;
			Renderer()->GetTypeHISMs(TreeID, HISMs);
			for (const TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>& Pair : HISMs)
			{
				for (int32 i = 0; i < Pair.Value->GetInstanceCount(); ++i)
				{
					FTransform Xf;
					if (Pair.Value->GetInstanceTransform(i, Xf, /*bWorldSpace=*/true) && !Xf.GetScale3D().IsNearlyZero())
					{
						Out.Add(Xf);
					}
				}
			}
			TArray<TPair<FIntVector, UInstancedSkinnedMeshComponent*>> Skinned;
			Renderer()->GetTypeSkinnedComponents(TreeID, Skinned);
			for (const TPair<FIntVector, UInstancedSkinnedMeshComponent*>& Pair : Skinned)
			{
				for (int32 i = 0; i < Pair.Value->GetInstanceCount(); ++i)
				{
					FTransform Xf;
					if (Pair.Value->GetInstanceTransform(Pair.Value->GetInstanceId(i), Xf, /*bWorldSpace=*/true))
					{
						Out.Add(Xf);
					}
				}
			}
			return Out;
		}
	};

	/** Instances of A with no instance of B within 0.05 uu and 1e-3 in rotation and scale, each B matched once. */
	int32 CountUnmatched(const TArray<FTransform>& A, const TArray<FTransform>& B)
	{
		TArray<bool> Used;
		Used.Init(false, B.Num());
		int32 Unmatched = 0;
		for (const FTransform& Xf : A)
		{
			bool bFound = false;
			for (int32 j = 0; j < B.Num() && !bFound; ++j)
			{
				if (!Used[j] && FVector::Dist(Xf.GetLocation(), B[j].GetLocation()) < 0.05
					&& Xf.GetRotation().Equals(B[j].GetRotation(), 1e-3) && Xf.GetScale3D().Equals(B[j].GetScale3D(), 1e-3))
				{
					Used[j] = true;
					bFound = true;
				}
			}
			Unmatched += bFound ? 0 : 1;
		}
		return Unmatched;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterSkeletalTest,
	"VoxelWorlds.Scatter.Skeletal",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterSkeletalTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterSkeletalTestUtils;
	const TArray<FIntVector> Coords = { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 1, 0), FIntVector(1, 1, 0) };
	UMaterialInterface* Override = UMaterial::GetDefaultMaterial(MD_Surface);

	// The trees as a static definition: the reference placements.
	TArray<FTransform> StaticTrees;
	{
		FHarness Static(TEXT("VoxelScatterSkeletalTest_Static"), /*bSkeletal=*/false, nullptr);
		for (const FIntVector& Coord : Coords)
		{
			Static.Submit(Coord);
		}
		Static.Settle();
		StaticTrees = Static.DrawnTrees();
		TestEqual(TEXT("A static definition makes no skinned component"), Static.Renderer()->GetSkinnedComponentCount(), 0);
		// A static definition's assets load ahead too with voxel.Scatter.PreloadAssets (G287), not before it
		TestEqual(TEXT("... and requests a load ahead only with voxel.Scatter.PreloadAssets"), Static.Renderer()->IsDefinitionLoadRequested(TreeID),
			UVoxelScatterRenderer::IsPreloadingStaticAssets());
		TestEqual(TEXT("... and no collision component"), Static.Renderer()->GetCollisionComponentCount(), 0);
	}
	if (!TestTrue(TEXT("The plane grows trees"), StaticTrees.Num() > 4))
	{
		return false;
	}

	FHarness Harness(TEXT("VoxelScatterSkeletalTest_Skeletal"), /*bSkeletal=*/true, Override);
	UVoxelScatterManager* Manager = Harness.Manager;
	UVoxelScatterRenderer* Renderer = Harness.Renderer();
	const FScatterDefinition* Trees = Manager->GetScatterDefinition(TreeID);
	if (!TestNotNull(TEXT("The trees' definition"), Trees) || !TestTrue(TEXT("... skeletal"), Trees->IsSkeletal()))
	{
		return false;
	}

	// Loaded ahead: requested as the definition was added, before any chunk; instances wait while it loads.
	TestTrue(TEXT("The skeletal mesh's load is requested as the definition is added"), Renderer->IsDefinitionLoadRequested(TreeID));
	TestEqual(TEXT("... with no component yet"), Renderer->GetSkinnedComponentCount(), 0);
	for (const FIntVector& Coord : Coords)
	{
		Harness.Submit(Coord);
	}
	if (!Renderer->IsDefinitionLoaded(*Trees))
	{
		// Still loading (nothing else had loaded the cube): one pass leaves the trees queued, no component made
		Manager->Update(FVector::ZeroVector, 0.05f);
		TestEqual(TEXT("While it loads, no component is made"), Renderer->GetSkinnedComponentCount(), 0);
	}
	Renderer->WaitForDefinitionLoads();
	Harness.Settle();

	// The instances: the static definition's, never in a HISM, each chunk as many as its spawn points.
	TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>> HISMs;
	Renderer->GetTypeHISMs(TreeID, HISMs);
	TestEqual(TEXT("No HISM for a skeletal definition"), HISMs.Num(), 0);
	const TArray<FTransform> SkinnedTrees = Harness.DrawnTrees();
	TestEqual(TEXT("As many instances as the static definition"), SkinnedTrees.Num(), StaticTrees.Num());
	TestEqual(TEXT("... the same transforms"), CountUnmatched(SkinnedTrees, StaticTrees), 0);
	TestEqual(TEXT("The renderer counts them"), Renderer->GetSkinnedInstanceCount(), SkinnedTrees.Num());
	TestEqual(TEXT("Without bEnableCollision, no collision component"), Renderer->GetCollisionComponentCount(), 0);
	TestEqual(TEXT("... and no capsule"), Renderer->GetSkinnedCollisionCount(), 0);
	for (const FIntVector& Coord : Coords)
	{
		int32 Spawns = 0;
		if (const FChunkScatterData* Data = Manager->GetChunkScatterData(Coord))
		{
			for (const FScatterSpawnPoint& Point : Data->SpawnPoints)
			{
				Spawns += Point.ScatterTypeID == TreeID ? 1 : 0;
			}
		}
		TestEqual(*FString::Printf(TEXT("Chunk %s holds its spawn points"), *Coord.ToString()), Renderer->GetChunkInstanceCount(Coord, TreeID), Spawns);
	}

	// The components: no tick, the region's origin, the definition's fade and cull, shadows, no collision, the provider,
	// the dynamic material.
	TArray<TPair<FIntVector, UInstancedSkinnedMeshComponent*>> Components;
	Renderer->GetTypeSkinnedComponents(TreeID, Components);
	TestTrue(TEXT("A component per region with trees"), Components.Num() > 1 && Components.Num() <= Coords.Num());
	const TArray<UMaterialInstanceDynamic*> Published = Manager->GetDynamicMaterials(Trees->Name);
	TestEqual(TEXT("One dynamic instance published for the slot"), Published.Num(), 1);
	UClass* ProviderClass = UVoxelScatterRenderer::GetSkinnedTransformProviderClass();
	for (const TPair<FIntVector, UInstancedSkinnedMeshComponent*>& Pair : Components)
	{
		UInstancedSkinnedMeshComponent* Component = Pair.Value;
		const FString Where = Pair.Key.ToString();
		TestFalse(*FString::Printf(TEXT("Region %s: no tick"), *Where), Component->IsComponentTickEnabled());
		TestFalse(*FString::Printf(TEXT("Region %s: ... none can be"), *Where), Component->PrimaryComponentTick.bCanEverTick);
		TestFalse(*FString::Printf(TEXT("Region %s: ... none registered"), *Where), Component->PrimaryComponentTick.IsTickFunctionRegistered());
		TestTrue(*FString::Printf(TEXT("Region %s: at its origin"), *Where),
			Component->GetComponentLocation().Equals(Renderer->GetRenderRegions().GetRegionOrigin(Pair.Key), 0.01));
		int32 StartCull = 0, EndCull = 0;
		Component->GetCullDistances(StartCull, EndCull);
		TestEqual(*FString::Printf(TEXT("Region %s: fades from the definition's start"), *Where), StartCull, static_cast<int32>(Trees->LODStartDistance));
		TestEqual(*FString::Printf(TEXT("Region %s: culls at its distance"), *Where), EndCull, static_cast<int32>(Trees->CullDistance));
		TestEqual(*FString::Printf(TEXT("Region %s: shadows as the definition"), *Where), static_cast<bool>(Component->CastShadow), Trees->bCastShadows);
		TestEqual(*FString::Printf(TEXT("Region %s: no collision"), *Where), Component->GetCollisionEnabled(), ECollisionEnabled::NoCollision);
		TestTrue(*FString::Printf(TEXT("Region %s: the definition's mesh"), *Where),
			Component->GetSkinnedAsset() && Component->GetSkinnedAsset()->GetPathName() == SkeletalCubePath);
		if (ProviderClass)
		{
			TestTrue(*FString::Printf(TEXT("Region %s: the Dynamic Wind provider"), *Where),
				Component->GetTransformProvider() && Component->GetTransformProvider()->GetClass() == ProviderClass);
		}
		TestTrue(*FString::Printf(TEXT("Region %s: the dynamic material"), *Where), Published.Num() == 1 && Component->GetMaterial(0) == Published[0]);
		const FBoxSphereBounds Bounds = Component->CalcBounds(Component->GetComponentTransform());
		for (int32 i = 0; i < Component->GetInstanceCount(); ++i)
		{
			FTransform Xf;
			if (Component->GetInstanceTransform(Component->GetInstanceId(i), Xf, /*bWorldSpace=*/true)
				&& !Bounds.GetBox().ExpandBy(1.0).IsInside(Xf.GetLocation()))
			{
				AddError(FString::Printf(TEXT("Region %s: instance %d at %s outside its bounds %s"), *Where, i, *Xf.GetLocation().ToString(), *Bounds.GetBox().ToString()));
				break;
			}
		}
	}
	if (!ProviderClass)
	{
		AddInfo(TEXT("The Dynamic Wind plugin is not loaded: the components are drawn with no provider (at rest)."));
	}

	// A harvest query finds a skeletal instance.
	{
		const FVector Target = SkinnedTrees[0].GetLocation();
		int32 Index = INDEX_NONE;
		FTransform Found;
		TestTrue(TEXT("FindNearestInstance finds a skinned instance"), Renderer->FindNearestInstance(TreeID, Target + FVector(10.0, 0.0, 0.0), 200.0f, Index, Found));
		TestTrue(TEXT("... the one there"), Found.GetLocation().Equals(Target, 1.0));
	}

	// A chunk unloaded: its instances leave its region's component, the others stay.
	const FIntVector Unloaded = Coords[0];
	const int32 Before = Renderer->GetSkinnedInstanceCount();
	const int32 InChunk = Renderer->GetChunkInstanceCount(Unloaded, TreeID);
	Manager->OnChunkUnloaded(Unloaded);
	TestEqual(TEXT("Unloaded: the chunk holds no tree"), Renderer->GetChunkInstanceCount(Unloaded, TreeID), 0);
	TestEqual(TEXT("... the others stay"), Renderer->GetSkinnedInstanceCount(), Before - InChunk);
	int32 InComponents = 0;
	Renderer->GetTypeSkinnedComponents(TreeID, Components);
	for (const TPair<FIntVector, UInstancedSkinnedMeshComponent*>& Pair : Components)
	{
		InComponents += Pair.Value->GetInstanceCount();
		if (Pair.Key == Renderer->GetRenderRegions().GetRegion(Unloaded))
		{
			TestEqual(TEXT("... its region's component is empty"), Pair.Value->GetInstanceCount(), 0);
		}
	}
	TestEqual(TEXT("... the components hold the rest"), InComponents, Before - InChunk);

	// Shutdown: the components go.
	TWeakObjectPtr<UInstancedSkinnedMeshComponent> Any = Components.Num() > 0 ? Components[0].Value : nullptr;
	Manager->Shutdown();
	TestTrue(TEXT("Shutdown destroys the skinned components"), !Any.IsValid() || Any->IsBeingDestroyed() || !Any->IsRegistered());
	return true;
}

// ---------------------------------------------------------------------------
// A skeletal definition's collision (G149): with bEnableCollision every skinned instance has a capsule in a hidden
// collision-only instanced static mesh per type and region, added and removed with it.
// - One collision component per skinned component, at its region's origin, hidden and out of the render scene, blocking,
//   a physics body per capsule.
// - As many capsules as skinned instances, each the definition's capsule on its instance's transform; a trace hits one.
// - A harvest takes the tree's capsule with it; a chunk unloaded takes its capsules, reloaded brings them back once.
// - The capsule falls back to the mesh's bounds; Shutdown destroys the components.
// ---------------------------------------------------------------------------

namespace VoxelScatterSkeletalTestUtils
{
	/** Every capsule of the trees' collision components, world transforms; counts the capsules with no physics body. */
	TArray<FTransform> Capsules(const UVoxelScatterRenderer* Renderer, int32& OutMissingBodies)
	{
		TArray<FTransform> Out;
		OutMissingBodies = 0;
		TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>> Components;
		Renderer->GetTypeCollisionComponents(TreeID, Components);
		for (const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair : Components)
		{
			for (int32 i = 0; i < Pair.Value->GetInstanceCount(); ++i)
			{
				FTransform Xf;
				if (Pair.Value->GetInstanceTransform(i, Xf, /*bWorldSpace=*/true))
				{
					Out.Add(Xf);
				}
				const FBodyInstance* Body = Pair.Value->GetBodyInstance(NAME_None, /*bGetWelded=*/false, i);
				OutMissingBodies += (Body && Body->IsValidBodyInstance()) ? 0 : 1;
			}
		}
		return Out;
	}

	/** The capsules the trees drawn should have. */
	TArray<FTransform> ExpectedCapsules(const TArray<FTransform>& Trees)
	{
		TArray<FTransform> Out;
		for (const FTransform& Tree : Trees)
		{
			Out.Add(UVoxelScatterRenderer::MakeSkinnedCollisionTransform(FVector2D(CapsuleRadius, CapsuleHeight), Tree));
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterSkeletalCollisionTest,
	"VoxelWorlds.Scatter.SkeletalCollision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterSkeletalCollisionTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterSkeletalTestUtils;
	const TArray<FIntVector> Coords = { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 1, 0), FIntVector(1, 1, 0) };

	FHarness Harness(TEXT("VoxelScatterSkeletalCollisionTest"), /*bSkeletal=*/true, nullptr, /*bCollision=*/true);
	UVoxelScatterManager* Manager = Harness.Manager;
	UVoxelScatterRenderer* Renderer = Harness.Renderer();
	const FScatterDefinition* Trees = Manager->GetScatterDefinition(TreeID);
	if (!TestNotNull(TEXT("The trees' definition"), Trees) || !TestTrue(TEXT("... skeletal with collision"), Trees->IsSkeletal() && Trees->bEnableCollision))
	{
		return false;
	}
	for (const FIntVector& Coord : Coords)
	{
		Harness.Submit(Coord);
	}
	Renderer->WaitForDefinitionLoads();
	Harness.Settle();
	const TArray<FTransform> Drawn = Harness.DrawnTrees();
	if (!TestTrue(TEXT("The plane grows trees"), Drawn.Num() > 4))
	{
		return false;
	}

	// The components: one beside each skinned component, at its region's origin, hidden and out of the scene, blocking.
	TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>> Collision;
	Renderer->GetTypeCollisionComponents(TreeID, Collision);
	TArray<TPair<FIntVector, UInstancedSkinnedMeshComponent*>> Skinned;
	Renderer->GetTypeSkinnedComponents(TreeID, Skinned);
	TestEqual(TEXT("A collision component per skinned component"), Collision.Num(), Skinned.Num());
	for (const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair : Collision)
	{
		UInstancedStaticMeshComponent* Component = Pair.Value;
		const FString Where = Pair.Key.ToString();
		TestTrue(*FString::Printf(TEXT("Region %s: at its origin"), *Where),
			Component->GetComponentLocation().Equals(Renderer->GetRenderRegions().GetRegionOrigin(Pair.Key), 0.01));
		TestFalse(*FString::Printf(TEXT("Region %s: hidden"), *Where), Component->IsVisible());
		TestNull(*FString::Printf(TEXT("Region %s: ... never in the render scene"), *Where), Component->SceneProxy);
		TestFalse(*FString::Printf(TEXT("Region %s: no tick"), *Where), Component->PrimaryComponentTick.IsTickFunctionRegistered());
		TestEqual(*FString::Printf(TEXT("Region %s: queries and physics"), *Where), Component->GetCollisionEnabled(), ECollisionEnabled::QueryAndPhysics);
		TestEqual(*FString::Printf(TEXT("Region %s: blocks a pawn"), *Where), Component->GetCollisionResponseToChannel(ECC_Pawn), ECR_Block);
		bool bBeside = false;
		for (const TPair<FIntVector, UInstancedSkinnedMeshComponent*>& SkinnedPair : Skinned)
		{
			if (SkinnedPair.Key == Pair.Key)
			{
				bBeside = true;
				TestEqual(*FString::Printf(TEXT("Region %s: as many capsules as skinned instances"), *Where),
					Component->GetInstanceCount(), SkinnedPair.Value->GetInstanceCount());
			}
		}
		TestTrue(*FString::Printf(TEXT("Region %s: beside a skinned component"), *Where), bBeside);
	}

	// The capsules: one per tree drawn, the definition's capsule on the tree's transform, each with its body.
	int32 MissingBodies = 0;
	TestEqual(TEXT("The renderer counts a capsule per instance"), Renderer->GetSkinnedCollisionCount(), Renderer->GetSkinnedInstanceCount());
	TArray<FTransform> Placed = Capsules(Renderer, MissingBodies);
	TestEqual(TEXT("A capsule per tree drawn"), Placed.Num(), Drawn.Num());
	TestEqual(TEXT("... each on its tree"), CountUnmatched(Placed, ExpectedCapsules(Drawn)), 0);
	TestEqual(TEXT("... each with a physics body"), MissingBodies, 0);

	// A trace across a tree's trunk at half its capsule's height hits a capsule.
	{
		const FTransform& Tree = Drawn[0];
		const FVector Up = Tree.GetRotation().GetUpVector();
		const FVector Side = Tree.GetRotation().GetRightVector();
		const FVector Mid = Tree.GetLocation() + Up * (CapsuleHeight * 0.5 * Tree.GetScale3D().Z);
		FHitResult Hit;
		const bool bHit = Harness.World->LineTraceSingleByChannel(Hit, Mid - Side * 500.0, Mid + Side * 500.0, ECC_Pawn);
		TestTrue(TEXT("A trace across a trunk hits"), bHit);
		TestTrue(TEXT("... a collision component"), bHit && Collision.ContainsByPredicate(
			[&Hit](const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair) { return Pair.Value == Hit.GetComponent(); }));
	}

	// A harvest takes its tree's capsule with it.
	{
		const FVector Base = Drawn[0].GetLocation();
		FScatterHarvestResult Removed;
		TestTrue(TEXT("The tree is harvested"), Manager->HarvestScatterNear(Base, 50.0f, /*bRemove=*/true, Removed));
		Harness.Settle();
		const TArray<FTransform> After = Harness.DrawnTrees();
		TestTrue(TEXT("... it is gone"), After.Num() < Drawn.Num());
		TestEqual(TEXT("... the capsules still pair with the instances"), Renderer->GetSkinnedCollisionCount(), Renderer->GetSkinnedInstanceCount());
		Placed = Capsules(Renderer, MissingBodies);
		TestEqual(TEXT("... a capsule per tree left"), CountUnmatched(Placed, ExpectedCapsules(After)), 0);
		TestEqual(TEXT("... and none for a tree gone"), Placed.Num(), After.Num());
		TestFalse(TEXT("... no capsule where it stood"), Placed.ContainsByPredicate([&Base](const FTransform& Xf) { return Xf.GetLocation().Equals(Base, 1.0); }));
	}

	// A chunk unloaded takes its capsules; reloaded, they come back once.
	const FIntVector Unloaded = Coords[1];
	const int32 InChunk = Renderer->GetChunkInstanceCount(Unloaded, TreeID);
	const int32 Before = Renderer->GetSkinnedCollisionCount();
	Manager->OnChunkUnloaded(Unloaded);
	TestTrue(TEXT("The unloaded chunk had trees"), InChunk > 0);
	TestEqual(TEXT("Unloaded: its capsules go"), Renderer->GetSkinnedCollisionCount(), Before - InChunk);
	Placed = Capsules(Renderer, MissingBodies);
	TestEqual(TEXT("... the components hold the rest"), Placed.Num(), Before - InChunk);
	Harness.Submit(Unloaded);
	Harness.Settle();
	TestEqual(TEXT("Reloaded: its capsules come back"), Renderer->GetSkinnedCollisionCount(), Before);
	TestEqual(TEXT("... paired with its instances"), Renderer->GetSkinnedCollisionCount(), Renderer->GetSkinnedInstanceCount());
	Placed = Capsules(Renderer, MissingBodies);
	TestEqual(TEXT("... none twice"), CountUnmatched(Placed, ExpectedCapsules(Harness.DrawnTrees())), 0);
	TestEqual(TEXT("... each with a physics body"), MissingBodies, 0);

	// The capsule's fallback: from the mesh's bounds when the fields are zero, the radius at most half the height.
	{
		FScatterDefinition Bare = *Trees;
		Bare.SkeletalCollisionRadius = 0.0f;
		Bare.SkeletalCollisionHeight = 0.0f;
		const USkeletalMesh* Mesh = Bare.SkeletalMesh.Get();
		const FVector2D Derived = UVoxelScatterRenderer::GetSkeletalCollisionCapsule(Bare, Mesh);
		if (Mesh && Mesh->GetImportedBounds().GetBox().Max.Z > 0.0)
		{
			const FBox Box = Mesh->GetImportedBounds().GetBox();
			TestEqual(TEXT("Fallback height: the bounds' top"), Derived.Y, Box.Max.Z, 0.01);
			TestEqual(TEXT("Fallback radius: a fifth of the smaller half extent"), Derived.X,
				FMath::Min(0.2 * FMath::Min(Box.GetExtent().X, Box.GetExtent().Y), Box.Max.Z * 0.5), 0.01);
		}
		TestTrue(TEXT("No mesh and no fields: no capsule"), UVoxelScatterRenderer::GetSkeletalCollisionCapsule(Bare, nullptr).IsZero());
		Bare.SkeletalCollisionRadius = 500.0f;
		Bare.SkeletalCollisionHeight = 100.0f;
		TestEqual(TEXT("The radius at most half the height"), UVoxelScatterRenderer::GetSkeletalCollisionCapsule(Bare, nullptr).X, 50.0, 0.01);
	}

	// Shutdown: the collision components go.
	TWeakObjectPtr<UInstancedStaticMeshComponent> Any = Collision.Num() > 0 ? Collision[0].Value : nullptr;
	Manager->Shutdown();
	TestTrue(TEXT("Shutdown destroys the collision components"), !Any.IsValid() || Any->IsBeingDestroyed() || !Any->IsRegistered());
	return true;
}

// ---------------------------------------------------------------------------
// A static definition's trunk collision (G336): with bEnableCollision and bTrunkCollision its HISMs ignore the Pawn channel
// and a hidden collision-only instanced static mesh per type and region (its trunk component) holds a capsule per instance
// that blocks the Pawn channel alone, unwalkable, added with the instances and removed with their release.
// - The HISMs ignore the Pawn channel and block every other as before; the trunk components sit at their region's origin,
//   hidden and out of the render scene, static objects blocking the Pawn channel alone, unwalkable, no step up.
// - A capsule per instance drawn, the definition's capsule on its transform, each with a physics body; a trace on the Pawn
//   channel across a trunk hits a capsule, one on the Visibility channel the mesh.
// - A harvest, an edit's re-add, an unload and a reload through the HISM's pool (its released instances reused) keep a
//   capsule per instance drawn, none left behind, none twice; Shutdown destroys the trunk components.
// - With bTrunkCollision off (the default), or for a skeletal definition, nothing changes: the HISM blocks a pawn with its
//   mesh and no trunk component is made. The capsule falls back to the mesh's bounds.
// Red with voxel.Scatter.TrunkCollision 0 (the setting ignored: the HISMs as before G336).
// ---------------------------------------------------------------------------

namespace VoxelScatterSkeletalTestUtils
{
	/** Every capsule of the trees' trunk components, world transforms; counts the capsules with no physics body. */
	TArray<FTransform> TrunkCapsules(const UVoxelScatterRenderer* Renderer, int32& OutMissingBodies)
	{
		TArray<FTransform> Out;
		OutMissingBodies = 0;
		TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>> Components;
		Renderer->GetTypeTrunkComponents(TreeID, Components);
		for (const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair : Components)
		{
			for (int32 i = 0; i < Pair.Value->GetInstanceCount(); ++i)
			{
				FTransform Xf;
				if (Pair.Value->GetInstanceTransform(i, Xf, /*bWorldSpace=*/true))
				{
					Out.Add(Xf);
				}
				const FBodyInstance* Body = Pair.Value->GetBodyInstance(NAME_None, /*bGetWelded=*/false, i);
				OutMissingBodies += (Body && Body->IsValidBodyInstance()) ? 0 : 1;
			}
		}
		return Out;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelScatterTrunkCollisionTest,
	"VoxelWorlds.Scatter.TrunkCollision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelScatterTrunkCollisionTest::RunTest(const FString& Parameters)
{
	using namespace VoxelScatterSkeletalTestUtils;
	const TArray<FIntVector> Coords = { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 1, 0), FIntVector(1, 1, 0) };

	// The default: bTrunkCollision off leaves a static definition with collision as before G336.
	{
		FHarness Plain(TEXT("VoxelScatterTrunkCollisionPlainTest"), /*bSkeletal=*/false, nullptr, /*bCollision=*/true);
		UVoxelScatterRenderer* Renderer = Plain.Renderer();
		const FScatterDefinition* Trees = Plain.Manager->GetScatterDefinition(TreeID);
		if (!TestNotNull(TEXT("Plain: the trees' definition"), Trees))
		{
			return false;
		}
		TestFalse(TEXT("Plain: no trunk collision asked"), Trees->WantsTrunkCollision() || Renderer->UsesTrunkCollision(*Trees));
		for (const FIntVector& Coord : Coords)
		{
			Plain.Submit(Coord);
		}
		Renderer->WaitForDefinitionLoads();
		Plain.Settle();
		TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>> HISMs;
		Renderer->GetTypeHISMs(TreeID, HISMs);
		TestTrue(TEXT("Plain: the trees are drawn"), HISMs.Num() > 0 && Plain.DrawnTrees().Num() > 4);
		for (const TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>& Pair : HISMs)
		{
			TestEqual(TEXT("Plain: the HISM blocks a pawn"), Pair.Value->GetCollisionResponseToChannel(ECC_Pawn), ECR_Block);
		}
		TestEqual(TEXT("Plain: no trunk component"), Renderer->GetTrunkComponentCount(), 0);
		TestEqual(TEXT("Plain: no trunk capsule"), Renderer->GetTrunkCapsuleCount(), 0);

		// A skeletal definition never takes it (its own capsules, G149), nor one without collision
		FScatterDefinition Other = *Trees;
		Other.bTrunkCollision = true;
		Other.SkeletalMesh = TSoftObjectPtr<USkeletalMesh>(FSoftObjectPath(SkeletalCubePath));
		TestFalse(TEXT("A skeletal definition takes no trunk collision"), Other.WantsTrunkCollision());
		Other.SkeletalMesh.Reset();
		Other.bEnableCollision = false;
		TestFalse(TEXT("Nor one without collision"), Other.WantsTrunkCollision());
	}

	FHarness Harness(TEXT("VoxelScatterTrunkCollisionTest"), /*bSkeletal=*/false, nullptr, /*bCollision=*/true, /*bTrunk=*/true);
	UVoxelScatterManager* Manager = Harness.Manager;
	UVoxelScatterRenderer* Renderer = Harness.Renderer();
	const FScatterDefinition* Trees = Manager->GetScatterDefinition(TreeID);
	if (!TestNotNull(TEXT("The trees' definition"), Trees) || !TestTrue(TEXT("... static, with collision and trunk collision"),
		!Trees->IsSkeletal() && Trees->WantsTrunkCollision()))
	{
		return false;
	}
	TestTrue(TEXT("The renderer uses it (voxel.Scatter.TrunkCollision 1)"), Renderer->UsesTrunkCollision(*Trees));
	for (const FIntVector& Coord : Coords)
	{
		Harness.Submit(Coord);
	}
	Renderer->WaitForDefinitionLoads();
	Harness.Settle();
	const TArray<FTransform> Drawn = Harness.DrawnTrees();
	if (!TestTrue(TEXT("The plane grows trees"), Drawn.Num() > 4))
	{
		return false;
	}

	// The HISMs: the Pawn channel ignored, the others blocked as before.
	TArray<TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>> HISMs;
	Renderer->GetTypeHISMs(TreeID, HISMs);
	for (const TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>& Pair : HISMs)
	{
		const FString Where = Pair.Key.ToString();
		TestEqual(*FString::Printf(TEXT("HISM %s: ignores a pawn"), *Where), Pair.Value->GetCollisionResponseToChannel(ECC_Pawn), ECR_Ignore);
		TestEqual(*FString::Printf(TEXT("HISM %s: blocks visibility"), *Where), Pair.Value->GetCollisionResponseToChannel(ECC_Visibility), ECR_Block);
		TestEqual(*FString::Printf(TEXT("HISM %s: blocks the camera"), *Where), Pair.Value->GetCollisionResponseToChannel(ECC_Camera), ECR_Block);
		TestEqual(*FString::Printf(TEXT("HISM %s: blocks world static"), *Where), Pair.Value->GetCollisionResponseToChannel(ECC_WorldStatic), ECR_Block);
		TestEqual(*FString::Printf(TEXT("HISM %s: blocks world dynamic"), *Where), Pair.Value->GetCollisionResponseToChannel(ECC_WorldDynamic), ECR_Block);
	}

	// The trunk components: one beside each HISM, at its region's origin, hidden and out of the scene, the Pawn channel's alone.
	TArray<TPair<FIntVector, UInstancedStaticMeshComponent*>> Trunks;
	Renderer->GetTypeTrunkComponents(TreeID, Trunks);
	TestEqual(TEXT("A trunk component per HISM"), Trunks.Num(), HISMs.Num());
	for (const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair : Trunks)
	{
		UInstancedStaticMeshComponent* Component = Pair.Value;
		const FString Where = Pair.Key.ToString();
		TestTrue(*FString::Printf(TEXT("Region %s: at its origin"), *Where),
			Component->GetComponentLocation().Equals(Renderer->GetTypeRegions(TreeID).GetRegionOrigin(Pair.Key), 0.01));
		TestFalse(*FString::Printf(TEXT("Region %s: hidden"), *Where), Component->IsVisible());
		TestNull(*FString::Printf(TEXT("Region %s: ... never in the render scene"), *Where), Component->SceneProxy);
		TestFalse(*FString::Printf(TEXT("Region %s: no tick"), *Where), Component->PrimaryComponentTick.IsTickFunctionRegistered());
		TestEqual(*FString::Printf(TEXT("Region %s: queries and physics"), *Where), Component->GetCollisionEnabled(), ECollisionEnabled::QueryAndPhysics);
		TestEqual(*FString::Printf(TEXT("Region %s: a static object"), *Where), Component->GetCollisionObjectType(), ECC_WorldStatic);
		TestEqual(*FString::Printf(TEXT("Region %s: blocks a pawn"), *Where), Component->GetCollisionResponseToChannel(ECC_Pawn), ECR_Block);
		TestEqual(*FString::Printf(TEXT("Region %s: ignores visibility"), *Where), Component->GetCollisionResponseToChannel(ECC_Visibility), ECR_Ignore);
		TestEqual(*FString::Printf(TEXT("Region %s: ignores the camera"), *Where), Component->GetCollisionResponseToChannel(ECC_Camera), ECR_Ignore);
		TestEqual(*FString::Printf(TEXT("Region %s: ignores world dynamic"), *Where), Component->GetCollisionResponseToChannel(ECC_WorldDynamic), ECR_Ignore);
		TestEqual(*FString::Printf(TEXT("Region %s: unwalkable"), *Where),
			Component->GetWalkableSlopeOverride().GetWalkableSlopeBehavior(), WalkableSlope_Unwalkable);
		TestEqual(*FString::Printf(TEXT("Region %s: no step up"), *Where), Component->CanCharacterStepUpOn.GetValue(), ECB_No);
	}

	// The capsules: one per tree drawn, the definition's capsule on the tree's transform, each with its body.
	int32 MissingBodies = 0;
	TestEqual(TEXT("The renderer counts a capsule per instance"), Renderer->GetTrunkCapsuleCount(), Drawn.Num());
	TArray<FTransform> Placed = TrunkCapsules(Renderer, MissingBodies);
	TestEqual(TEXT("A capsule per tree drawn"), Placed.Num(), Drawn.Num());
	TestEqual(TEXT("... each on its tree"), CountUnmatched(Placed, ExpectedCapsules(Drawn)), 0);
	TestEqual(TEXT("... each with a physics body"), MissingBodies, 0);

	// A trace across a tree's trunk: on the Pawn channel a capsule, on the Visibility channel the mesh.
	{
		const FTransform& Tree = Drawn[0];
		const FVector Up = Tree.GetRotation().GetUpVector();
		const FVector Side = Tree.GetRotation().GetRightVector();
		const FVector Mid = Tree.GetLocation() + Up * (CapsuleHeight * 0.2 * Tree.GetScale3D().Z);
		FHitResult Hit;
		const bool bPawnHit = Harness.World->LineTraceSingleByChannel(Hit, Mid - Side * 500.0, Mid + Side * 500.0, ECC_Pawn);
		TestTrue(TEXT("A pawn trace across a trunk hits"), bPawnHit);
		TestTrue(TEXT("... a trunk component"), bPawnHit && Trunks.ContainsByPredicate(
			[&Hit](const TPair<FIntVector, UInstancedStaticMeshComponent*>& Pair) { return Pair.Value == Hit.GetComponent(); }));
		const bool bSeen = Harness.World->LineTraceSingleByChannel(Hit, Mid - Side * 500.0, Mid + Side * 500.0, ECC_Visibility);
		TestTrue(TEXT("A visibility trace across it hits"), bSeen);
		TestTrue(TEXT("... the mesh's HISM"), bSeen && HISMs.ContainsByPredicate(
			[&Hit](const TPair<FIntVector, UHierarchicalInstancedStaticMeshComponent*>& Pair) { return Pair.Value == Hit.GetComponent(); }));
	}

	// A harvest takes its tree's capsule with it.
	{
		const FVector Base = Drawn[0].GetLocation();
		FScatterHarvestResult Removed;
		TestTrue(TEXT("The tree is harvested"), Manager->HarvestScatterNear(Base, 50.0f, /*bRemove=*/true, Removed));
		Harness.Settle();
		const TArray<FTransform> After = Harness.DrawnTrees();
		TestTrue(TEXT("... it is gone"), After.Num() < Drawn.Num());
		TestEqual(TEXT("... the capsules still pair with the instances"), Renderer->GetTrunkCapsuleCount(), After.Num());
		Placed = TrunkCapsules(Renderer, MissingBodies);
		TestEqual(TEXT("... a capsule per tree left"), CountUnmatched(Placed, ExpectedCapsules(After)), 0);
		TestEqual(TEXT("... and none for a tree gone"), Placed.Num(), After.Num());
		TestFalse(TEXT("... no capsule where it stood"), Placed.ContainsByPredicate([&Base](const FTransform& Xf) { return Xf.GetLocation().Equals(Base, 1.0); }));
	}

	// An edit's re-add (the chunk's instances of the type replaced, here by half of them) keeps them paired.
	{
		const FIntVector Edited = Coords[2];
		TArray<FTransform> Kept;
		Renderer->GetChunkInstanceTransforms(Edited, TreeID, Kept);
		TestTrue(TEXT("The edited chunk has trees"), Kept.Num() > 1);
		Kept.SetNum(Kept.Num() / 2);
		const int32 KeptNum = Kept.Num();
		Renderer->UpdateChunkTypeInstances(Edited, TreeID, Kept);
		Harness.Settle();
		TestEqual(TEXT("Edited: the chunk's capsules are its instances"), Renderer->GetChunkTrunkCapsuleCount(Edited, TreeID), KeptNum);
		TestEqual(TEXT("... the capsules pair with the instances"), Renderer->GetTrunkCapsuleCount(), Harness.DrawnTrees().Num());
		Placed = TrunkCapsules(Renderer, MissingBodies);
		TestEqual(TEXT("... each on its tree"), CountUnmatched(Placed, ExpectedCapsules(Harness.DrawnTrees())), 0);
	}

	// A chunk unloaded takes its capsules; reloaded (its instances from the HISM's pool), they come back once.
	const FIntVector Unloaded = Coords[1];
	const int32 InChunk = Renderer->GetChunkInstanceCount(Unloaded, TreeID);
	const int32 Before = Renderer->GetTrunkCapsuleCount();
	Manager->OnChunkUnloaded(Unloaded);
	TestTrue(TEXT("The unloaded chunk had trees"), InChunk > 0);
	TestEqual(TEXT("Unloaded: its capsules go"), Renderer->GetTrunkCapsuleCount(), Before - InChunk);
	TestEqual(TEXT("... none left in the chunk"), Renderer->GetChunkTrunkCapsuleCount(Unloaded, TreeID), 0);
	Placed = TrunkCapsules(Renderer, MissingBodies);
	TestEqual(TEXT("... the components hold the rest"), Placed.Num(), Before - InChunk);
	Harness.Submit(Unloaded);
	Harness.Settle();
	TestEqual(TEXT("Reloaded: its capsules come back"), Renderer->GetTrunkCapsuleCount(), Before);
	TestEqual(TEXT("... paired with its instances"), Renderer->GetTrunkCapsuleCount(), Harness.DrawnTrees().Num());
	Placed = TrunkCapsules(Renderer, MissingBodies);
	TestEqual(TEXT("... none twice"), CountUnmatched(Placed, ExpectedCapsules(Harness.DrawnTrees())), 0);
	TestEqual(TEXT("... as many as drawn"), Placed.Num(), Harness.DrawnTrees().Num());
	TestEqual(TEXT("... each with a physics body"), MissingBodies, 0);

	// The capsule's fallback: from the mesh's bounds when the fields are zero, the radius at most half the height.
	{
		FScatterDefinition Bare = *Trees;
		Bare.TrunkCollisionRadius = 0.0f;
		Bare.TrunkCollisionHeight = 0.0f;
		const UStaticMesh* Mesh = Bare.Mesh.Get();
		const FVector2D Derived = UVoxelScatterRenderer::GetTrunkCollisionCapsule(Bare, Mesh);
		if (TestNotNull(TEXT("The trees' mesh"), Mesh) && Mesh->GetBoundingBox().Max.Z > 0.0)
		{
			const FBox Box = Mesh->GetBoundingBox();
			TestEqual(TEXT("Fallback height: the bounds' top"), Derived.Y, Box.Max.Z, 0.01);
			TestEqual(TEXT("Fallback radius: a fifth of the smaller half extent"), Derived.X,
				FMath::Min(0.2 * FMath::Min(Box.GetExtent().X, Box.GetExtent().Y), Box.Max.Z * 0.5), 0.01);
		}
		TestTrue(TEXT("No mesh and no fields: no capsule"), UVoxelScatterRenderer::GetTrunkCollisionCapsule(Bare, nullptr).IsZero());
		Bare.TrunkCollisionRadius = 500.0f;
		Bare.TrunkCollisionHeight = 100.0f;
		TestEqual(TEXT("The radius at most half the height"), UVoxelScatterRenderer::GetTrunkCollisionCapsule(Bare, nullptr).X, 50.0, 0.01);
	}

	// Shutdown: the trunk components go.
	TWeakObjectPtr<UInstancedStaticMeshComponent> Any = Trunks.Num() > 0 ? Trunks[0].Value : nullptr;
	Manager->Shutdown();
	TestTrue(TEXT("Shutdown destroys the trunk components"), !Any.IsValid() || Any->IsBeingDestroyed() || !Any->IsRegistered());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
