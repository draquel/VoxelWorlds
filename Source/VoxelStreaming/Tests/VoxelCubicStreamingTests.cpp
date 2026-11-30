// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Misc/AutomationTest.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "VoxelChunkManager.h"
#include "VoxelWorldConfiguration.h"
#include "DistanceBandLODStrategy.h"
#include "IVoxelMeshRenderer.h"
#include "VoxelCPUCubicMesher.h"
#include "VoxelMeshingTypes.h"
#include "VoxelMaterialAtlas.h"
#include "VoxelMaterialRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Cubic streaming on the seam path (world modes review WM-C1, KC2/KC14).
//
// A real chunk manager streams a small cubic world (CPU generation, LOD forced off) into a renderer that
// records what it is given. Once the pipeline settles:
//  - every chunk was meshed exactly once: no chunk waited for, or re-meshed on, a neighbour's data;
//  - the interiors plus the face-seam buckets reproduce exactly what meshing each chunk whole against its
//    loaded neighbours' voxels gives (the legacy boundary path's result): no face missing on a chunk
//    plane, none doubled, none on a plane whose other side is not loaded (KC13: no wall at the edge of
//    the loaded region);
//  - the seam registry tracks face seams only, and every seam between two loaded chunks was built.
//
// Because each chunk is meshed once, a mesh the renderer loses is never replaced by a later re-mesh. The
// second test drops everything the renderer holds, as a recreated scene proxy does, and checks that the
// manager sends it all again (UVoxelChunkManager::RecoverLostRenderData).
// ---------------------------------------------------------------------------

namespace VoxelCubicStreamingTestUtils
{
	/** A unit face in global voxel units: (min corner of the unit square, Dir * 256 + MaterialID). */
	using FUnitFace = FIntVector4;

	/** Split each emitted quad into unit faces in global voxel units (OffsetVoxels = chunk coord * size). */
	bool CollectUnitFaces(const FChunkMeshData& Mesh, float VoxelSize, const FIntVector& OffsetVoxels, TMap<FUnitFace, int32>& OutFaces)
	{
		if (Mesh.Positions.Num() % 4 != 0)
		{
			return false;
		}
		for (int32 Base = 0; Base < Mesh.Positions.Num(); Base += 4)
		{
			FIntVector Min(INT32_MAX), Max(INT32_MIN);
			for (int32 i = 0; i < 4; ++i)
			{
				const FVector3f& P = Mesh.Positions[Base + i];
				const FIntVector V(FMath::RoundToInt(P.X / VoxelSize), FMath::RoundToInt(P.Y / VoxelSize), FMath::RoundToInt(P.Z / VoxelSize));
				Min = FIntVector(FMath::Min(Min.X, V.X), FMath::Min(Min.Y, V.Y), FMath::Min(Min.Z, V.Z));
				Max = FIntVector(FMath::Max(Max.X, V.X), FMath::Max(Max.Y, V.Y), FMath::Max(Max.Z, V.Z));
			}
			const FVector3f& Nrm = Mesh.Normals[Base];
			const int32 Axis = FMath::Abs(Nrm.X) > 0.5f ? 0 : (FMath::Abs(Nrm.Y) > 0.5f ? 1 : 2);
			if (Min[Axis] != Max[Axis])
			{
				return false;
			}
			const int32 Dir = Axis * 2 + (Nrm[Axis] > 0.0f ? 0 : 1);
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			const int32 Mat = FMath::RoundToInt(Mesh.UV1s[Base].X);
			for (int32 a = Min[U]; a < Max[U]; ++a)
			for (int32 b = Min[V]; b < Max[V]; ++b)
			{
				FIntVector Cell;
				Cell[Axis] = Min[Axis];
				Cell[U] = a;
				Cell[V] = b;
				Cell += OffsetVoxels;
				OutFaces.FindOrAdd(FUnitFace(Cell.X, Cell.Y, Cell.Z, Dir * 256 + Mat))++;
			}
		}
		return true;
	}

	/** One face plane of a chunk as the whole-chunk mesher's neighbour slice expects it. */
	TArray<FVoxelData> FaceSlice(const TArray<FVoxelData>& Neighbor, int32 N, int32 Axis, int32 Layer)
	{
		TArray<FVoxelData> Slice;
		Slice.SetNum(N * N);
		for (int32 B = 0; B < N; ++B)
		for (int32 A = 0; A < N; ++A)
		{
			int32 C[3];
			C[Axis] = Layer;
			// Slice layout (VoxelCPUCubicMesher::GetSliceVoxel): X faces Y + Z*N, Y faces X + Z*N, Z faces X + Y*N.
			const int32 First = (Axis == 0) ? 1 : 0;
			const int32 Second = (Axis == 2) ? 1 : 2;
			C[First] = A;
			C[Second] = B;
			Slice[A + B * N] = Neighbor[C[0] + C[1] * N + C[2] * N * N];
		}
		return Slice;
	}

	/** Every quad the renderer holds (interiors and seam buckets) as unit faces in global voxel units. */
	bool CollectRendered(const VoxelTesting::FRecordingMeshRenderer& Renderer, float VoxelSize, int32 N, TMap<FUnitFace, int32>& OutFaces)
	{
		bool bOnGrid = true;
		for (const TPair<FIntVector, FChunkMeshData>& Chunk : Renderer.ChunkMeshes)
		{
			bOnGrid &= CollectUnitFaces(Chunk.Value, VoxelSize, Chunk.Key * N, OutFaces);
		}
		for (const TPair<FIntVector, FChunkMeshData>& Bucket : Renderer.SeamBuckets)
		{
			bOnGrid &= CollectUnitFaces(Bucket.Value, VoxelSize, Bucket.Key * N, OutFaces);
		}
		return bOnGrid;
	}

	/** A small cubic world (CPU generation, LOD forced off) streamed by a real chunk manager into the recording renderer. */
	struct FCubicStreamingWorld : VoxelTesting::FTestChunkWorld
	{

		void Start(const TCHAR* WorldName)
		{
			Create(WorldName);
			Config->WorldMode = EWorldMode::InfinitePlane;
			Config->MeshingMode = EMeshingMode::Cubic;
			Config->bUseGreedyMeshing = true;
			Config->bEnableLOD = true; // ignored for cubic (D7): the run must still mesh every chunk once
			Config->ChunkSize = 16;
			Config->VoxelSize = 100.0f;
			Config->ViewDistance = 4000.0f;
			Config->bUseGPUGeneration = false;
			Config->bGenerateCollision = false;
			Config->bEnableScatter = false;
			Config->bEnableWaterLevel = false;
			Config->bEnableCaves = false;
			Config->NoiseParams.Seed = 4242;
			Config->NoiseParams.Frequency = 0.002f;
			Config->NoiseParams.Octaves = 3;
			ClampLODBandsToViewDistance();

			StartManager();

			// Stream from a fixed viewer standing on the terrain at the origin.
			const float SurfaceZ = Manager->GetGeneratedSurfacePoint(FVector(0.0f, 0.0f, 0.0)).Z;
			SetViewer(FVector(0.0, 0.0, SurfaceZ + 200.0));
		}

		/** Tick until the pipeline has been idle for 90 ticks; false if it does not settle within 90 s. */
		bool Settle() { return FTestChunkWorld::Settle(90.0); }

	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCubicStreamingSeamPathTest,
	"VoxelWorlds.Streaming.Cubic.SeamPath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCubicStreamingSeamPathTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCubicStreamingTestUtils;

	FCubicStreamingWorld Test;
	Test.Start(TEXT("VoxelCubicStreamingTestWorld"));
	UVoxelWorldConfiguration* Config = Test.Config;
	UVoxelChunkManager* Manager = Test.Manager;
	VoxelTesting::FRecordingMeshRenderer& Renderer = Test.Renderer;
	TestTrue(TEXT("The pipeline settled"), Test.Settle());

	TArray<FIntVector> Loaded;
	Manager->GetLoadedChunks(Loaded);
	const TSet<FIntVector> LoadedSet(Loaded);
	const int32 N = Config->ChunkSize;
	AddInfo(FString::Printf(TEXT("%d chunks loaded, %d chunk submits, %d seam submits, %lld re-meshes"),
		Loaded.Num(), Renderer.ChunkSubmits, Renderer.SeamSubmits, Manager->GetBenchRemeshCount()));
	TestTrue(TEXT("A neighbourhood streamed in"), Loaded.Num() >= 27);

	// Each chunk was meshed once: nothing waited for or re-meshed on a neighbour (KC2, KC14).
	TestEqual(TEXT("No chunk was meshed twice"), Manager->GetBenchRemeshCount(), (int64)0);
	TestEqual(TEXT("One chunk submit per loaded chunk"), Renderer.ChunkSubmits, Loaded.Num());

	// What the renderer holds: interiors and the merged face-seam buckets, in global voxel units.
	for (const TPair<FIntVector, FChunkMeshData>& Bucket : Renderer.SeamBuckets)
	{
		TestTrue(TEXT("Seam buckets belong to loaded chunks"), LoadedSet.Contains(Bucket.Key));
	}
	TMap<FUnitFace, int32> Rendered;
	bool bOnGrid = CollectRendered(Renderer, Config->VoxelSize, N, Rendered);
	TestTrue(TEXT("Rendered quads lie on the voxel grid"), bOnGrid);

	// Reference: each loaded chunk meshed whole against its loaded neighbours' voxels (absent ones are air),
	// minus the faces on a plane whose other side is not loaded (there is no seam to build there).
	FVoxelCPUCubicMesher Reference;
	Reference.Initialize();
	Reference.SetConfig(Manager->GetMesherPtr()->GetConfig());
	TMap<FUnitFace, int32> Expected;
	int32 OnSharedPlanes = 0;
	for (const FIntVector& Coord : Loaded)
	{
		TSharedPtr<const TArray<FVoxelData>> Own = Manager->GetVoxelSnapshot(Coord);
		if (!TestTrue(TEXT("Loaded chunk has voxels"), Own.IsValid() && Own->Num() == N * N * N))
		{
			continue;
		}
		FVoxelMeshingRequest Request;
		Request.ChunkCoord = Coord;
		Request.ChunkSize = N;
		Request.VoxelSize = Config->VoxelSize;
		Request.VoxelData = *Own;
		bool bHasNeighbor[6] = { false, false, false, false, false, false }; // +X -X +Y -Y +Z -Z
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 Side = 0; Side < 2; ++Side)
			{
				FIntVector NCoord = Coord;
				NCoord[Axis] += (Side == 0) ? 1 : -1;
				if (!LoadedSet.Contains(NCoord))
				{
					continue;
				}
				TSharedPtr<const TArray<FVoxelData>> Neighbor = Manager->GetVoxelSnapshot(NCoord);
				if (!Neighbor.IsValid())
				{
					continue;
				}
				bHasNeighbor[Axis * 2 + Side] = true;
				TArray<FVoxelData> Slice = FaceSlice(*Neighbor, N, Axis, (Side == 0) ? 0 : N - 1);
				TArray<FVoxelData>* Target[6] = { &Request.NeighborXPos, &Request.NeighborXNeg, &Request.NeighborYPos,
					&Request.NeighborYNeg, &Request.NeighborZPos, &Request.NeighborZNeg };
				*Target[Axis * 2 + Side] = MoveTemp(Slice);
			}
		}
		FChunkMeshData Whole;
		Reference.GenerateMeshCPU(Request, Whole);
		TMap<FUnitFace, int32> WholeFaces;
		bOnGrid &= CollectUnitFaces(Whole, Config->VoxelSize, Coord * N, WholeFaces);
		for (const TPair<FUnitFace, int32>& F : WholeFaces)
		{
			const int32 Axis = (F.Key.W / 256) / 2;
			const int32 Plane = FIntVector(F.Key.X, F.Key.Y, F.Key.Z)[Axis] - Coord[Axis] * N;
			if (Plane == 0 || Plane == N)
			{
				const bool bPositiveSide = (Plane == N);
				if (!bHasNeighbor[Axis * 2 + (bPositiveSide ? 0 : 1)])
				{
					continue; // the loaded region's edge: no seam, no wall (KC13)
				}
				++OnSharedPlanes;
			}
			Expected.FindOrAdd(F.Key) += F.Value;
		}
	}
	Reference.Shutdown();

	int32 Missing = 0, Extra = 0, Twice = 0;
	for (const TPair<FUnitFace, int32>& F : Expected)
	{
		Missing += Rendered.Contains(F.Key) ? 0 : 1;
	}
	for (const TPair<FUnitFace, int32>& F : Rendered)
	{
		Extra += Expected.Contains(F.Key) ? 0 : 1;
		Twice += F.Value > 1 ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d unit faces expected, %d of them on planes between loaded chunks; %d rendered"),
		Expected.Num(), OnSharedPlanes, Rendered.Num()));
	TestTrue(TEXT("Faces lie on planes between loaded chunks (the test exercises seams)"), OnSharedPlanes > 0);
	TestEqual(TEXT("No face missing"), Missing, 0);
	TestEqual(TEXT("No extra face (no wall at the loaded region's edge, KC13)"), Extra, 0);
	TestEqual(TEXT("No face rendered twice"), Twice, 0);

	Test.Stop();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCubicStreamingProxyRecreatedTest,
	"VoxelWorlds.Streaming.Cubic.RendererProxyRecreated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCubicStreamingProxyRecreatedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCubicStreamingTestUtils;

	FCubicStreamingWorld Test;
	Test.Start(TEXT("VoxelCubicProxyRecreatedTestWorld"));
	const int32 N = Test.Config->ChunkSize;
	TestTrue(TEXT("The pipeline settled"), Test.Settle());

	TMap<FUnitFace, int32> Before;
	TestTrue(TEXT("Rendered quads lie on the voxel grid"), CollectRendered(Test.Renderer, Test.Config->VoxelSize, N, Before));
	TArray<FIntVector> BucketOwners;
	Test.Renderer.SeamBuckets.GetKeys(BucketOwners);
	const int32 ChunksBefore = Test.Renderer.ChunkMeshes.Num();
	const int32 SubmitsBefore = Test.Renderer.ChunkSubmits;
	TestTrue(TEXT("The world has chunk meshes and seam buckets"), ChunksBefore >= 27 && BucketOwners.Num() > 0);

	// The engine recreates the scene proxy (a material or render-state change): the renderer now holds nothing.
	Test.Renderer.SimulateProxyRecreated();
	TestTrue(TEXT("The pipeline settled again"), Test.Settle());

	TMap<FUnitFace, int32> After;
	CollectRendered(Test.Renderer, Test.Config->VoxelSize, N, After);
	int32 Missing = 0, Extra = 0;
	for (const TPair<FUnitFace, int32>& F : Before)
	{
		Missing += (After.FindRef(F.Key) == F.Value) ? 0 : 1;
	}
	for (const TPair<FUnitFace, int32>& F : After)
	{
		Extra += Before.Contains(F.Key) ? 0 : 1;
	}
	AddInfo(FString::Printf(TEXT("%d chunk meshes and %d seam buckets lost; %d chunk submits and %d buckets after recovery, %d / %d unit faces"),
		ChunksBefore, BucketOwners.Num(), Test.Renderer.ChunkSubmits - SubmitsBefore, Test.Renderer.SeamBuckets.Num(), After.Num(), Before.Num()));
	TestEqual(TEXT("Every chunk mesh was sent again"), Test.Renderer.ChunkMeshes.Num(), ChunksBefore);
	TestEqual(TEXT("Each lost chunk was re-meshed once"), Test.Renderer.ChunkSubmits - SubmitsBefore, ChunksBefore);
	TestEqual(TEXT("Every seam bucket was sent again"), Test.Renderer.SeamBuckets.Num(), BucketOwners.Num());
	TestEqual(TEXT("No face missing after recovery"), Missing, 0);
	TestEqual(TEXT("No extra face after recovery"), Extra, 0);

	Test.Stop();
	return true;
}

// ---------------------------------------------------------------------------
// Visual polish F3.4: a scene proxy recreated while streaming is paused (vox.Freeze 1 streaming, then a Lumen toggle) drew
// only the seam strips until streaming resumed, as the paused chunk manager never ran RecoverLostRenderData. Paused, a
// plain run of ticks submits nothing; after the renderer loses its geometry the paused ticks send every chunk mesh and
// seam bucket again, while the viewer, moved far away meanwhile, loads and unloads nothing; after the resume the world
// streams to the new viewer.
// ---------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCubicStreamingProxyRecreatedWhilePausedTest,
	"VoxelWorlds.Streaming.Cubic.RendererProxyRecreatedWhilePaused",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCubicStreamingProxyRecreatedWhilePausedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCubicStreamingTestUtils;

	FCubicStreamingWorld Test;
	Test.Start(TEXT("VoxelCubicProxyRecreatedPausedTestWorld"));
	const int32 N = Test.Config->ChunkSize;
	TestTrue(TEXT("The pipeline settled"), Test.Settle());

	TMap<FUnitFace, int32> Before;
	CollectRendered(Test.Renderer, Test.Config->VoxelSize, N, Before);
	TArray<FIntVector> ChunksBefore, BucketOwners;
	Test.Renderer.ChunkMeshes.GetKeys(ChunksBefore);
	Test.Renderer.SeamBuckets.GetKeys(BucketOwners);
	TestTrue(TEXT("The world has chunk meshes and seam buckets"), ChunksBefore.Num() >= 27 && BucketOwners.Num() > 0);

	// Pause and move the viewer beyond the unload distance: paused, nothing streams to it.
	Test.Manager->SetStreamingEnabled(false);
	const double Far = Test.Config->ViewDistance * 4.0;
	const float FarSurfaceZ = Test.Manager->GetGeneratedSurfacePoint(FVector(Far, 0.0, 0.0)).Z;
	Test.SetViewer(FVector(Far, 0.0, FarSurfaceZ + 200.0));
	const int32 SubmitsAtPause = Test.Renderer.ChunkSubmits;
	const int32 SeamSubmitsAtPause = Test.Renderer.SeamSubmits;
	const int32 FlushesAtPause = Test.Renderer.Flushes;
	for (int32 i = 0; i < 60; ++i)
	{
		Test.Tick();
	}
	TestEqual(TEXT("Paused with nothing lost: no chunk is submitted"), Test.Renderer.ChunkSubmits, SubmitsAtPause);
	TestEqual(TEXT("Paused with nothing lost: no seam bucket is submitted"), Test.Renderer.SeamSubmits, SeamSubmitsAtPause);
	TestEqual(TEXT("Paused with nothing lost: the renderer is not flushed"), Test.Renderer.Flushes, FlushesAtPause);

	// The engine recreates the scene proxy while paused.
	Test.Renderer.SimulateProxyRecreated();
	TestTrue(TEXT("The pipeline settled while paused"), Test.Settle());

	TMap<FUnitFace, int32> After;
	CollectRendered(Test.Renderer, Test.Config->VoxelSize, N, After);
	int32 Missing = 0, Extra = 0;
	for (const TPair<FUnitFace, int32>& F : Before)
	{
		Missing += (After.FindRef(F.Key) == F.Value) ? 0 : 1;
	}
	for (const TPair<FUnitFace, int32>& F : After)
	{
		Extra += Before.Contains(F.Key) ? 0 : 1;
	}
	TArray<FIntVector> ChunksAfter;
	Test.Renderer.ChunkMeshes.GetKeys(ChunksAfter);
	int32 SameChunks = 0;
	for (const FIntVector& Chunk : ChunksAfter)
	{
		SameChunks += ChunksBefore.Contains(Chunk) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("Paused: %d chunk meshes and %d seam buckets lost; %d chunk submits and %d buckets after recovery, %d / %d unit faces"),
		ChunksBefore.Num(), BucketOwners.Num(), Test.Renderer.ChunkSubmits - SubmitsAtPause, Test.Renderer.SeamBuckets.Num(), After.Num(), Before.Num()));
	TestEqual(TEXT("Paused: every chunk mesh was sent again"), ChunksAfter.Num(), ChunksBefore.Num());
	TestEqual(TEXT("Paused: the same chunks (nothing loaded or unloaded for the moved viewer)"), SameChunks, ChunksBefore.Num());
	TestEqual(TEXT("Paused: each lost chunk was re-meshed once"), Test.Renderer.ChunkSubmits - SubmitsAtPause, ChunksBefore.Num());
	TestEqual(TEXT("Paused: every seam bucket was sent again"), Test.Renderer.SeamBuckets.Num(), BucketOwners.Num());
	TestEqual(TEXT("Paused: no face missing after recovery"), Missing, 0);
	TestEqual(TEXT("Paused: no extra face after recovery"), Extra, 0);
	TestTrue(TEXT("Paused: the renderer's batch is flushed, so the meshes draw (the real renderer batches them)"), Test.Renderer.Flushes > FlushesAtPause);
	TestTrue(TEXT("Paused: still paused"), !Test.Manager->IsStreamingEnabled());

	// Resumed, the world streams to the moved viewer.
	Test.Manager->SetStreamingEnabled(true);
	TestTrue(TEXT("The pipeline settled after the resume"), Test.Settle());
	int32 Kept = 0;
	for (const TPair<FIntVector, FChunkMeshData>& Pair : Test.Renderer.ChunkMeshes)
	{
		Kept += ChunksBefore.Contains(Pair.Key) ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("Resumed: %d chunk meshes, %d of them from before the pause"), Test.Renderer.ChunkMeshes.Num(), Kept));
	TestTrue(TEXT("Resumed: the world streamed to the moved viewer"), Test.Renderer.ChunkMeshes.Num() >= 27 && Kept < ChunksBefore.Num());

	Test.Stop();
	return true;
}

// ---------------------------------------------------------------------------
// G101: two worlds with different atlases at once each mesh with their own atlas's materials. World A's atlas keeps
// Leaves non-occluding and adds a non-occluding ID 22; world B's makes Leaves occluding. Each chunk manager's mesher holds
// its atlas's table, a 2x2x2 leaf block meshes with its inner faces in A (48 unit faces) and without them in B (24), and
// the registry still answers the defaults. Before G101 the last atlas bound was every world's.
// ---------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCubicStreamingTwoWorldsOwnAtlasesTest,
	"VoxelWorlds.Streaming.Cubic.TwoWorldsOwnAtlases",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCubicStreamingTwoWorldsOwnAtlasesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCubicStreamingTestUtils;

	auto MakeAtlas = [](bool bLeavesNonOccluding, bool bGlass)
	{
		UVoxelMaterialAtlas* Atlas = NewObject<UVoxelMaterialAtlas>();
		Atlas->AddToRoot();
		Atlas->MaterialConfigs.Reset();
		for (const FVoxelMaterialDefinition& Mat : FVoxelMaterialTable::Defaults().GetAll())
		{
			FVoxelMaterialTextureConfig& Config = Atlas->MaterialConfigs.AddDefaulted_GetRef();
			Config.MaterialID = Mat.MaterialID;
			Config.MaterialName = Mat.Name;
			Config.bIsMasked = Mat.bIsMasked;
			Config.bNonOccluding = Mat.MaterialID == EVoxelMaterial::Leaves ? bLeavesNonOccluding : Mat.bNonOccluding;
		}
		if (bGlass)
		{
			FVoxelMaterialTextureConfig& Glass = Atlas->MaterialConfigs.AddDefaulted_GetRef();
			Glass.MaterialID = EVoxelMaterial::Count;
			Glass.MaterialName = TEXT("Glass");
			Glass.bNonOccluding = true;
			Glass.SurfaceClass = EVoxelSurfaceClass::Stone;
		}
		return Atlas;
	};
	UVoxelMaterialAtlas* AtlasA = MakeAtlas(true, true);
	UVoxelMaterialAtlas* AtlasB = MakeAtlas(false, false);

	FCubicStreamingWorld WorldA;
	WorldA.Renderer.SetMaterialAtlas(AtlasA);
	WorldA.Start(TEXT("VoxelCubicTwoAtlasesWorldA"));
	FCubicStreamingWorld WorldB;
	WorldB.Renderer.SetMaterialAtlas(AtlasB);
	WorldB.Start(TEXT("VoxelCubicTwoAtlasesWorldB"));

	IVoxelMesher* MesherA = WorldA.Manager->GetMesherPtr();
	IVoxelMesher* MesherB = WorldB.Manager->GetMesherPtr();
	const bool bTables = MesherA && MesherB && MesherA->GetConfig().Materials.IsValid() && MesherB->GetConfig().Materials.IsValid();
	TestTrue(TEXT("Each world's mesher holds a material table"), bTables);
	if (bTables)
	{
		const FVoxelMaterialTable& TableA = *MesherA->GetConfig().Materials;
		const FVoxelMaterialTable& TableB = *MesherB->GetConfig().Materials;
		TestEqual(TEXT("World A's table has its atlas's 23 materials"), TableA.Num(), static_cast<int32>(EVoxelMaterial::Count) + 1);
		TestTrue(TEXT("and its glass, non-occluding"), TableA.IsNonOccluding(EVoxelMaterial::Count));
		TestTrue(TEXT("World A's Leaves are non-occluding"), TableA.IsNonOccluding(EVoxelMaterial::Leaves));
		TestEqual(TEXT("World B's table has the defaults' 22"), TableB.Num(), static_cast<int32>(EVoxelMaterial::Count));
		TestFalse(TEXT("World B's Leaves are occluding"), TableB.IsNonOccluding(EVoxelMaterial::Leaves));
		// The table a game reads a material's gameplay data from (G247) is the one the world meshes with
		TestTrue(TEXT("World A's manager answers its mesher's table"), &WorldA.Manager->GetMaterialTable() == &TableA);
		TestTrue(TEXT("World B's manager answers its mesher's table"), &WorldB.Manager->GetMaterialTable() == &TableB);
		TestEqual(TEXT("World A's glass is stone underfoot"), int32(WorldA.Manager->GetMaterialTable().GetMaterial(EVoxelMaterial::Count)->SurfaceClass), int32(EVoxelSurfaceClass::Stone));

		// The same chunk, a 2x2x2 leaf block in air, meshed by each world's mesher.
		const int32 N = WorldA.Config->ChunkSize;
		FVoxelMeshingRequest Request;
		Request.ChunkSize = N;
		Request.VoxelSize = WorldA.Config->VoxelSize;
		Request.VoxelData.Init(FVoxelData::Air(), N * N * N);
		for (int32 Z = 7; Z < 9; ++Z)
		for (int32 Y = 7; Y < 9; ++Y)
		for (int32 X = 7; X < 9; ++X)
		{
			Request.VoxelData[X + Y * N + Z * N * N] = FVoxelData::Solid(EVoxelMaterial::Leaves);
		}
		FChunkMeshData MeshA, MeshB;
		TestTrue(TEXT("World A meshes the block"), MesherA->GenerateMeshCPU(Request, MeshA));
		TestTrue(TEXT("World B meshes the block"), MesherB->GenerateMeshCPU(Request, MeshB));
		TMap<FUnitFace, int32> FacesA, FacesB;
		CollectUnitFaces(MeshA, Request.VoxelSize, FIntVector::ZeroValue, FacesA);
		CollectUnitFaces(MeshB, Request.VoxelSize, FIntVector::ZeroValue, FacesB);
		int32 CountA = 0, CountB = 0;
		for (const TPair<FUnitFace, int32>& Face : FacesA) { CountA += Face.Value; }
		for (const TPair<FUnitFace, int32>& Face : FacesB) { CountB += Face.Value; }
		TestEqual(TEXT("World A draws the leaves' inner faces (non-occluding)"), CountA, 48);
		TestEqual(TEXT("World B draws the outer faces only (occluding)"), CountB, 24);
	}
	TestEqual(TEXT("The registry answers the defaults"), FVoxelMaterialRegistry::GetMaterialCount(), static_cast<int32>(EVoxelMaterial::Count));
	TestTrue(TEXT("with Leaves non-occluding"), FVoxelMaterialRegistry::IsNonOccluding(EVoxelMaterial::Leaves));

	WorldB.Stop();
	WorldA.Stop();
	AtlasA->RemoveFromRoot();
	AtlasB->RemoveFromRoot();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCubicStreamingRowMasksTest,
	"VoxelWorlds.Streaming.Cubic.RowMasks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCubicStreamingRowMasksTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCubicStreamingTestUtils;

	// The cubic chunk pass's row masks against its voxel masks (G311) on the chunks a real chunk manager generated: a
	// block world of 32-voxel chunks with caves and a sea (water air), each loaded chunk meshed both ways in the Interior
	// domain (a mesh job) and the WholeChunk domain with its loaded neighbours' planes (a collision cook; a neighbour not
	// loaded is missing), and again with every plane missing, then the same after an edit (a dug sphere and placed
	// leaves); greedy and simple, the world's material table. The meshes must be the same array for array.
	VoxelTesting::FTestChunkWorld Test;
	Test.Create(TEXT("VoxelCubicRowMasksTestWorld"));
	UVoxelWorldConfiguration* Config = Test.Config;
	Config->WorldMode = EWorldMode::InfinitePlane;
	Config->MeshingMode = EMeshingMode::Cubic;
	Config->bUseGreedyMeshing = true;
	Config->bCalculateAO = true;
	Config->ChunkSize = 32;
	Config->VoxelSize = 100.0f;
	Config->ViewDistance = 6000.0f;
	Config->bUseGPUGeneration = false;
	Config->bGenerateCollision = false;
	Config->bEnableScatter = false;
	Config->bEnableWaterLevel = true;
	Config->bEnableCaves = true;
	Config->NoiseParams.Seed = 9311;
	Config->NoiseParams.Frequency = 0.003f;
	Config->NoiseParams.Octaves = 4;
	Test.ClampLODBandsToViewDistance();
	Test.StartManager();
	const float SurfaceZ = Test.Manager->GetGeneratedSurfacePoint(FVector(0.0f, 0.0f, 0.0)).Z;
	Test.SetViewer(FVector(0.0, 0.0, SurfaceZ + 200.0));
	TestTrue(TEXT("The pipeline settled"), Test.Settle(90.0));

	UVoxelChunkManager* Manager = Test.Manager;
	TArray<FIntVector> Loaded;
	Manager->GetLoadedChunks(Loaded);
	const TSet<FIntVector> LoadedSet(Loaded);
	const int32 N = Config->ChunkSize;
	TestTrue(TEXT("A neighbourhood streamed in"), Loaded.Num() >= 27);

	int32 Compared = 0;
	int32 Different = 0;
	int32 WithFaces = 0;
	int32 Edited = 0;
	for (int32 Greedy = 1; Greedy >= 0; --Greedy)
	{
		FVoxelCPUCubicMesher Mesher;
		Mesher.Initialize();
		FVoxelMeshingConfig MeshConfig = Manager->GetMesherPtr()->GetConfig();
		MeshConfig.bUseGreedyMeshing = Greedy != 0;
		Mesher.SetConfig(MeshConfig);
		const auto Compare = [this, &Mesher, &Compared, &Different, &WithFaces](const FVoxelMeshingRequest& Request, const TCHAR* What)
		{
			FChunkMeshData Voxels, Rows;
			FVoxelMeshingStats VoxelStats, RowStats;
			Mesher.GenerateMeshCPUWithPath(Request, Voxels, VoxelStats, FVoxelCPUCubicMesher::EMaskPath::Voxels);
			Mesher.GenerateMeshCPUWithPath(Request, Rows, RowStats, FVoxelCPUCubicMesher::EMaskPath::Rows);
			const bool bSame = FVoxelCPUCubicMesher::AreMeshesIdentical(Voxels, Rows) && VoxelStats.FaceCount == RowStats.FaceCount
				&& VoxelStats.SolidVoxelCount == RowStats.SolidVoxelCount && VoxelStats.CulledFaceCount == RowStats.CulledFaceCount;
			++Compared;
			WithFaces += Voxels.Positions.Num() > 0 ? 1 : 0;
			if (!bSame)
			{
				++Different;
				AddError(FString::Printf(TEXT("Chunk %s, %s: the row masks mesh differently (%d against %d vertices)"),
					*Request.ChunkCoord.ToString(), What, Rows.Positions.Num(), Voxels.Positions.Num()));
			}
		};
		for (const FIntVector& Coord : Loaded)
		{
			TSharedPtr<const TArray<FVoxelData>> Own = Manager->GetVoxelSnapshot(Coord);
			if (!Own.IsValid() || Own->Num() != N * N * N)
			{
				continue;
			}
			FVoxelMeshingRequest Request;
			Request.ChunkCoord = Coord;
			Request.ChunkSize = N;
			Request.VoxelSize = Config->VoxelSize;
			Request.VoxelData = *Own;
			for (int32 Edit = 0; Edit < 2; ++Edit)
			{
				if (Edit == 1)
				{
					// An edited chunk: a sphere dug at the chunk's middle and a row of leaves placed across it.
					bool bChanged = false;
					for (int32 Z = 0; Z < N; ++Z)
					for (int32 Y = 0; Y < N; ++Y)
					for (int32 X = 0; X < N; ++X)
					{
						FVoxelData& V = Request.VoxelData[X + Y * N + Z * N * N];
						if (FVector::DistSquared(FVector(X, Y, Z), FVector(N * 0.5)) < FMath::Square(N / 4.0))
						{
							bChanged |= !V.IsAir();
							V = FVoxelData::Air();
						}
						else if (Y == N / 2 && Z == N / 2 + N / 4 + 1)
						{
							V = FVoxelData::Solid(EVoxelMaterial::Leaves);
							bChanged = true;
						}
					}
					Edited += bChanged ? 1 : 0;
				}
				Request.MeshCellDomain = EVoxelMeshCellDomain::Interior;
				Compare(Request, Edit ? TEXT("interior, edited") : TEXT("interior"));
				Request.MeshCellDomain = EVoxelMeshCellDomain::WholeChunk;
				TArray<FVoxelData>* Target[6] = { &Request.NeighborXPos, &Request.NeighborXNeg, &Request.NeighborYPos,
					&Request.NeighborYNeg, &Request.NeighborZPos, &Request.NeighborZNeg };
				for (int32 Face = 0; Face < 6; ++Face)
				{
					Target[Face]->Reset();
				}
				Compare(Request, Edit ? TEXT("whole chunk, no neighbour, edited") : TEXT("whole chunk, no neighbour"));
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					for (int32 Side = 0; Side < 2; ++Side)
					{
						FIntVector NCoord = Coord;
						NCoord[Axis] += (Side == 0) ? 1 : -1;
						TSharedPtr<const TArray<FVoxelData>> Neighbor;
						if (LoadedSet.Contains(NCoord))
						{
							Neighbor = Manager->GetVoxelSnapshot(NCoord);
						}
						if (Neighbor.IsValid() && Neighbor->Num() == N * N * N)
						{
							*Target[Axis * 2 + Side] = FaceSlice(*Neighbor, N, Axis, (Side == 0) ? 0 : N - 1);
						}
					}
				}
				Compare(Request, Edit ? TEXT("whole chunk, loaded neighbours, edited") : TEXT("whole chunk, loaded neighbours"));
			}
		}
		Mesher.Shutdown();
	}
	AddInfo(FString::Printf(TEXT("%d chunks loaded; %d meshes compared both ways (%d with faces, %d chunks edited), %d different"),
		Loaded.Num(), Compared, WithFaces, Edited, Different));
	TestTrue(TEXT("The chunks make faces"), WithFaces > 0);
	TestTrue(TEXT("The edits changed chunks"), Edited > 0);
	TestEqual(TEXT("Every mesh the same both ways"), Different, 0);

	Test.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
