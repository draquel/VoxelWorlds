// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "HAL/PlatformProcess.h"
#include "RHI.h"             // GUsingNullRHI: no scene proxy under -nullrhi, the draw checks skip there
#include "Materials/MaterialInterface.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelChunkManager.h"
#include "VoxelMeshRenderer.h"
#include "VoxelSceneProxy.h"
#include "VoxelRegionComponent.h"
#include "VoxelWorldConfiguration.h"
#include "DistanceBandLODStrategy.h"
#include "VoxelEditManager.h"
#include "VoxelEditTypes.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelSeamRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G294: a chunk mesh's render vertices are made on its mesh worker (voxel.Mesh.PrepareRenderVertices 1, the default) or at
// the submit on the game thread (0, before G294). The chunk manager streams a small plane into the real renderer twice,
// once each way, and a player digs at the surface (an edit's re-mesh goes through the same mesh jobs): every chunk ends
// with the same vertices, indices and bounds handed to its region (the renderer's record of each submit,
// FVoxelMeshRenderer::SetRecordSubmittedVertexHashes), the same bounds in the renderer, the same triangles drawn by the
// proxy, the same loaded chunks, and the renderer took the worker's vertices on the default path and converted every mesh
// on the other (FVoxelSubmitCounters). Dual Contouring and cubic. The proxy's draw checks need a render scene (the editor);
// the rest runs headless too.
//
// F1: a seam's render vertices and box are made on its seam worker and the bucket's merge concatenates them
// (voxel.Seam.PrepareRenderVertices 1, the default), or the merged bucket is converted at the submit (0, before F1). The
// same rig streams the Dual Contouring plane and digs once each way: every seam owner ends with the same bucket's
// vertices, indices and box handed to its region (FVoxelMeshRenderer::GetSubmittedSeamHashes), the same triangles drawn
// by its primitive, the chunks as before, and the renderer took the seam workers' vertices for every bucket on the
// default path and none on the other.
// ---------------------------------------------------------------------------

namespace VoxelPreparedVerticesProxyTest
{
	struct FChunkRecord
	{
		uint64 Hash = 0;
		FBox Bounds = FBox(ForceInit);
		uint32 Triangles = 0;
	};

	struct FRun
	{
		bool bStarted = false;
		bool bSettled = false;
		int32 EditedVoxels = 0;
		TMap<FIntVector, FChunkRecord> Chunks;
		/** Each seam owner's bucket: its record's hash and the triangles its primitive draws (bounds unused) */
		TMap<FIntVector, FChunkRecord> Seams;
		int64 PreparedTaken = 0;
		int64 Converted = 0;
		int64 SeamPreparedTaken = 0;
		int64 SeamConverted = 0;
	};

	void TickFrame(VoxelTesting::FTestChunkWorld& W, FVoxelMeshRenderer& Renderer)
	{
		constexpr float Dt = 1.0f / 60.0f;
		W.Manager->TickComponent(Dt, LEVELTICK_All, nullptr);
		W.World->RealTimeSeconds += Dt;
		TArray<TPair<FIntVector, UVoxelRegionComponent*>> Components;
		Renderer.GetRegionComponents(Components);
		for (const TPair<FIntVector, UVoxelRegionComponent*>& Pair : Components)
		{
			if (Pair.Value)
			{
				Pair.Value->TickComponent(Dt, LEVELTICK_All, nullptr);
			}
		}
		Renderer.FlushPendingOperations();
	}

	bool Settle(VoxelTesting::FTestChunkWorld& W, FVoxelMeshRenderer& Renderer, double TimeoutSeconds = 120.0)
	{
		const FVoxelSeamRegistry* Seams = W.Manager->GetSeamRegistry();
		int32 IdleFrames = 0;
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (IdleFrames < 90 && FPlatformTime::Seconds() < Deadline)
		{
			TickFrame(W, Renderer);
			const bool bIdle = W.Manager->GetPendingGenerationCount() == 0 && W.Manager->GetPendingMeshingCount() == 0
				&& W.Manager->GetAsyncGenerationInProgressCount() == 0 && W.Manager->GetAsyncMeshingInProgressCount() == 0
				&& W.Manager->GetPendingMeshUploadCount() == 0 && W.Manager->GetSeamJobsInFlightCount() == 0
				&& (!Seams || Seams->GetStats().JobQueueDepth == 0)
				&& (!Renderer.GetOriginRegionComponent() || Renderer.GetOriginRegionComponent()->GetActiveFadeCount() == 0);
			IdleFrames = bIdle ? IdleFrames + 1 : 0;
			FPlatformProcess::Sleep(0.002f);
		}
		return IdleFrames >= 90;
	}

	FRun Run(EMeshingMode Mode, int32 Prepare, int32 SeamPrepare = 1)
	{
		FRun R;
		const VoxelTesting::FScopedCVar PrepareCVar(TEXT("voxel.Mesh.PrepareRenderVertices"), Prepare);
		const VoxelTesting::FScopedCVar SeamPrepareCVar(TEXT("voxel.Seam.PrepareRenderVertices"), SeamPrepare);
		UMaterialInterface* Master = LoadObject<UMaterialInterface>(nullptr, TEXT("/VoxelWorlds/Materials/M_VoxelMaster.M_VoxelMaster"));

		VoxelTesting::FTestChunkWorld W;
		W.Create(Mode == EMeshingMode::Cubic ? TEXT("PreparedVerticesCubic") : TEXT("PreparedVerticesSmooth"));
		W.ConfigureSmallPlane();
		W.Config->MeshingMode = Mode;
		FVoxelMeshRenderer Renderer;
		Renderer.SetMaterial(Master);
		W.Owner = W.World->SpawnActor<AActor>();
		W.Manager = NewObject<UVoxelChunkManager>(W.Owner);
		W.Manager->RegisterComponent();
		Renderer.Initialize(W.World, W.Config);
		Renderer.SetRecordSubmittedVertexHashes(true);
		W.Manager->Initialize(W.Config, new FDistanceBandLODStrategy(), &Renderer);
		UVoxelRegionComponent* Component = Renderer.GetOriginRegionComponent();
		R.bStarted = Component != nullptr && Master != nullptr;
		const FVoxelSubmitCounters::FCounts Before = FVoxelSubmitCounters::Get();

		if (R.bStarted)
		{
			const double CW = W.Config->GetChunkWorldSize();
			const FVector Site = W.Manager->GetGeneratedSurfacePoint(FVector(1.5 * CW, 1.5 * CW, 0.0));
			W.SetViewer(Site + FVector(0.0, 0.0, 300.0));
			R.bSettled = Settle(W, Renderer);

			// A player's dig of 3 voxels at the surface: the edited chunks' re-meshes go through the mesh jobs too
			UVoxelEditManager* Edits = W.Manager->GetEditManager();
			const EEditSource Previous = Edits->GetEditSource();
			Edits->SetEditSource(EEditSource::Player);
			FVoxelBrushParams Brush;
			Brush.Shape = EVoxelBrushShape::Sphere;
			Brush.Radius = 3.0f * W.Config->VoxelSize;
			Brush.Strength = 1.0f;
			Brush.FalloffType = EVoxelBrushFalloff::Sharp;
			Brush.DensityDelta = 255;
			Brush.MaterialID = EVoxelMaterial::Stone;
			R.EditedVoxels = Edits->ApplyBrushEdit(Site, Brush, EEditMode::Subtract);
			Edits->SetEditSource(Previous);
			R.bSettled = Settle(W, Renderer) && R.bSettled;

			for (const TPair<FIntVector, uint64>& Pair : Renderer.GetSubmittedVertexHashes())
			{
				FChunkRecord& Record = R.Chunks.Add(Pair.Key);
				Record.Hash = Pair.Value;
				Renderer.GetChunkBounds(Pair.Key, Record.Bounds);
				if (!GUsingNullRHI)
				{
					FVoxelChunkDrawInfo Info;
					Component->GetChunkDrawInfo(Pair.Key, Info);
					Record.Triangles = Info.CurrentTriangles;
				}
			}
			for (const TPair<FIntVector, uint64>& Pair : Renderer.GetSubmittedSeamHashes())
			{
				FChunkRecord& Record = R.Seams.Add(Pair.Key);
				Record.Hash = Pair.Value;
				if (!GUsingNullRHI)
				{
					// The bucket lives with its owner's region (one region on this plane: the origin's)
					FVoxelChunkDrawInfo Info;
					Component->GetSeamDrawInfo(Pair.Key, Info);
					Record.Triangles = Info.CurrentTriangles;
				}
			}
		}
		const FVoxelSubmitCounters::FCounts After = FVoxelSubmitCounters::Get();
		R.PreparedTaken = After.PreparedTaken - Before.PreparedTaken;
		R.Converted = After.Converted - Before.Converted;
		R.SeamPreparedTaken = After.SeamPreparedTaken - Before.SeamPreparedTaken;
		R.SeamConverted = After.SeamConverted - Before.SeamConverted;

		W.Manager->SetBenchmarkView(false, FVector::ZeroVector);
		W.Manager->Shutdown();
		Renderer.Shutdown();
		W.Stop();
		return R;
	}

	void Check(FAutomationTestBase& Test, EMeshingMode Mode)
	{
		const TCHAR* Name = Mode == EMeshingMode::Cubic ? TEXT("Cubic") : TEXT("DC");
		const FRun OnWorker = Run(Mode, 1);
		const FRun AtSubmit = Run(Mode, 0);
		if (!Test.TestTrue(FString::Printf(TEXT("%s: a renderer and its material"), Name), OnWorker.bStarted && AtSubmit.bStarted))
		{
			return;
		}
		Test.TestTrue(FString::Printf(TEXT("%s: both runs settle"), Name), OnWorker.bSettled && AtSubmit.bSettled);
		Test.TestTrue(FString::Printf(TEXT("%s: the dig changed voxels, the same in both"), Name), OnWorker.EditedVoxels > 0 && OnWorker.EditedVoxels == AtSubmit.EditedVoxels);
		Test.TestTrue(FString::Printf(TEXT("%s: chunks with meshes (non-vacuous)"), Name), OnWorker.Chunks.Num() > 8);
		Test.TestEqual(FString::Printf(TEXT("%s: the same chunks have meshes"), Name), OnWorker.Chunks.Num(), AtSubmit.Chunks.Num());
		int32 Differ = 0;
		for (const TPair<FIntVector, FChunkRecord>& Pair : OnWorker.Chunks)
		{
			const FChunkRecord* Other = AtSubmit.Chunks.Find(Pair.Key);
			if (!Other || Other->Hash != Pair.Value.Hash || !Other->Bounds.Equals(Pair.Value.Bounds, 0.0) || Other->Triangles != Pair.Value.Triangles)
			{
				++Differ;
				if (Differ <= 4)
				{
					Test.AddError(FString::Printf(TEXT("%s: chunk %s differs between the paths (%s)"), Name, *Pair.Key.ToString(),
						Other ? TEXT("its render data") : TEXT("missing in the other run")));
				}
			}
		}
		Test.TestEqual(FString::Printf(TEXT("%s: every chunk's vertices, indices, bounds and drawn triangles the same"), Name), Differ, 0);
		Test.TestTrue(FString::Printf(TEXT("%s: the default path took the workers' vertices"), Name), OnWorker.PreparedTaken > 0);
		Test.TestEqual(FString::Printf(TEXT("%s: with voxel.Mesh.PrepareRenderVertices 0 every mesh is converted at the submit"), Name), AtSubmit.PreparedTaken, int64(0));
		Test.TestTrue(FString::Printf(TEXT("%s: with voxel.Mesh.PrepareRenderVertices 0 meshes were converted"), Name), AtSubmit.Converted > 0);
		Test.AddInfo(FString::Printf(TEXT("%s: %d chunks with meshes, %d voxels dug; on the worker %lld taken, %lld converted; at the submit %lld taken, %lld converted"),
			Name, OnWorker.Chunks.Num(), OnWorker.EditedVoxels, OnWorker.PreparedTaken, OnWorker.Converted, AtSubmit.PreparedTaken, AtSubmit.Converted));
	}
}

namespace VoxelPreparedVerticesProxyTest
{
	/** Records equal key for key: how many of A's keys B lacks or holds another hash or triangle count for */
	int32 CountDiffering(FAutomationTestBase& Test, const TCHAR* What, const TMap<FIntVector, FChunkRecord>& A, const TMap<FIntVector, FChunkRecord>& B)
	{
		int32 Differ = 0;
		for (const TPair<FIntVector, FChunkRecord>& Pair : A)
		{
			const FChunkRecord* Other = B.Find(Pair.Key);
			if (!Other || Other->Hash != Pair.Value.Hash || !Other->Bounds.Equals(Pair.Value.Bounds, 0.0) || Other->Triangles != Pair.Value.Triangles)
			{
				++Differ;
				if (Differ <= 4)
				{
					Test.AddError(FString::Printf(TEXT("%s %s differs between the paths (%s)"), What, *Pair.Key.ToString(),
						Other ? TEXT("its render data") : TEXT("missing in the other run")));
				}
			}
		}
		return Differ;
	}

	void CheckSeams(FAutomationTestBase& Test)
	{
		const FRun OnWorker = Run(EMeshingMode::DualContouring, 1, /*SeamPrepare*/ 1);
		const FRun AtSubmit = Run(EMeshingMode::DualContouring, 1, /*SeamPrepare*/ 0);
		if (!Test.TestTrue(TEXT("a renderer and its material"), OnWorker.bStarted && AtSubmit.bStarted))
		{
			return;
		}
		Test.TestTrue(TEXT("both runs settle"), OnWorker.bSettled && AtSubmit.bSettled);
		Test.TestTrue(TEXT("the dig changed voxels, the same in both"), OnWorker.EditedVoxels > 0 && OnWorker.EditedVoxels == AtSubmit.EditedVoxels);
		Test.TestTrue(TEXT("seam owners with buckets (non-vacuous)"), OnWorker.Seams.Num() > 8);
		Test.TestEqual(TEXT("the same seam owners have buckets"), OnWorker.Seams.Num(), AtSubmit.Seams.Num());
		Test.TestEqual(TEXT("every seam bucket's vertices, indices, box and drawn triangles the same"),
			CountDiffering(Test, TEXT("seam owner"), OnWorker.Seams, AtSubmit.Seams), 0);
		Test.TestEqual(TEXT("the same chunks have meshes"), OnWorker.Chunks.Num(), AtSubmit.Chunks.Num());
		Test.TestEqual(TEXT("every chunk's vertices, indices, bounds and drawn triangles the same"),
			CountDiffering(Test, TEXT("chunk"), OnWorker.Chunks, AtSubmit.Chunks), 0);
		Test.TestTrue(TEXT("the default path took the seam workers' vertices"), OnWorker.SeamPreparedTaken > 0);
		Test.TestEqual(TEXT("the default path converted no seam bucket at the submit"), OnWorker.SeamConverted, int64(0));
		Test.TestEqual(TEXT("with voxel.Seam.PrepareRenderVertices 0 no seam bucket took prepared vertices"), AtSubmit.SeamPreparedTaken, int64(0));
		Test.TestTrue(TEXT("with voxel.Seam.PrepareRenderVertices 0 seam buckets were converted"), AtSubmit.SeamConverted > 0);
		if (GUsingNullRHI)
		{
			Test.AddInfo(TEXT("The buckets' drawn triangles are not compared under -nullrhi (no scene proxy): the in-editor gate compares them"));
		}
		else
		{
			int32 SeamsDrawn = 0, ChunksDrawn = 0;
			for (const TPair<FIntVector, FChunkRecord>& Pair : OnWorker.Seams)
			{
				SeamsDrawn += Pair.Value.Triangles > 0 ? 1 : 0;
			}
			for (const TPair<FIntVector, FChunkRecord>& Pair : OnWorker.Chunks)
			{
				ChunksDrawn += Pair.Value.Triangles > 0 ? 1 : 0;
			}
			Test.AddInfo(FString::Printf(TEXT("drawn by their primitives: %d of %d seam buckets, %d of %d chunks"),
				SeamsDrawn, OnWorker.Seams.Num(), ChunksDrawn, OnWorker.Chunks.Num()));
			Test.TestTrue(TEXT("seam buckets drawn (non-vacuous)"), SeamsDrawn > 0);
		}
		Test.AddInfo(FString::Printf(TEXT("%d seam owners, %d chunks, %d voxels dug; seam buckets on the worker %lld taken, %lld converted; at the submit %lld taken, %lld converted"),
			OnWorker.Seams.Num(), OnWorker.Chunks.Num(), OnWorker.EditedVoxels, OnWorker.SeamPreparedTaken, OnWorker.SeamConverted,
			AtSubmit.SeamPreparedTaken, AtSubmit.SeamConverted));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPreparedVerticesProxySmoothTest, "VoxelWorlds.Streaming.PreparedVertices.SmoothSameData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPreparedVerticesProxySmoothTest::RunTest(const FString& Parameters)
{
	VoxelPreparedVerticesProxyTest::Check(*this, EMeshingMode::DualContouring);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPreparedVerticesProxyCubicTest, "VoxelWorlds.Streaming.PreparedVertices.CubicSameData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPreparedVerticesProxyCubicTest::RunTest(const FString& Parameters)
{
	VoxelPreparedVerticesProxyTest::Check(*this, EMeshingMode::Cubic);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPreparedVerticesProxySeamTest, "VoxelWorlds.Streaming.PreparedVertices.SeamBucketsSameData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPreparedVerticesProxySeamTest::RunTest(const FString& Parameters)
{
	VoxelPreparedVerticesProxyTest::CheckSeams(*this);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
