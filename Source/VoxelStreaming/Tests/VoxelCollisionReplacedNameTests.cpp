// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Async/TaskGraphInterfaces.h"
#include "Hash/CityHash.h"
#include "Engine/World.h"
#include "Engine/CollisionProfile.h"
#include "GameFramework/Actor.h"
#include "PhysicsEngine/BodySetup.h"
#include "Chaos/TriangleMeshImplicitObject.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UObjectGlobals.h"
#include "VoxelChunkManager.h"
#include "VoxelCollisionManager.h"
#include "VoxelWorldConfiguration.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G320 (Documentation/FINDINGS.md): a re-cooked chunk's collision component is made under the name of the component it
// replaces (VoxelCollision_X_Y_Z), which was destroyed a moment before and still holds the name until a garbage
// collection. NewObject then made the new component over the old object: the engine destroyed it in place and the game
// thread waited for the render thread to pass the old component's detach fence (8 to 20 ms a re-cook on a -game client).
// The same for a body setup made again after its chunk left the shell. voxel.Collision.FreeNames 1 renames the old
// object out of the way first. The wait itself needs a render thread (under -nullrhi a fence is passed at once), so the
// tests count what holds on any machine: the creations made over an object of their name.
//
// - Collision.ReplacedName.FreeNames (the default): on a plane, sampled chunks with a body are re-cooked (as a neighbour's
//   arrival or an edit makes): no creation is made over an object of its name, a name is freed for each, the old
//   component is still an object of its own (renamed, destroyed, waiting for a collection), and the collision is the same:
//   the body's triangles hash the same, a trace down the chunk hits at the same place with the same normal, the live
//   component has the chunk's name, the container as owner, the container's root as parent, the same place, mobility and
//   collision profile; no tick between the two in which a sampled chunk reported no collision or a trace through it missed.
//   Then the viewer leaves and comes back: the chunks cooked again make their body setups and components with no creation
//   over an object of their name, and the same triangles.
// - Collision.ReplacedName.OldPath: the same with voxel.Collision.FreeNames 0, as before G320: every re-cook's component is
//   made over the old one (the count G320's wait came from), no name freed, and the same collision.
// - Collision.ReplacedName.LiveName: every chunk with collision re-cooked; then each live component is the object the
//   container holds under its chunk's name (VoxelCollision_X_Y_Z: what the logs and a debugger show of the floor a pawn
//   stands on, vc.Net.TraceMoves' floor=), and no live component has a freed name.
// ---------------------------------------------------------------------------

namespace VoxelCollisionReplacedNameTest
{
	/** A hash of a body's triangle mesh (positions and indices); 0 with no body. */
	uint64 HashBody(const UBodySetup* Body)
	{
		if (!Body || Body->TriMeshGeometries.Num() == 0 || !Body->TriMeshGeometries[0].IsValid())
		{
			return 0;
		}
		const Chaos::FTriangleMeshImplicitObject& Mesh = *Body->TriMeshGeometries[0];
		const auto& Particles = Mesh.Particles();
		TArray<float> Positions;
		const int32 Count = static_cast<int32>(Particles.Size());
		Positions.Reserve(Count * 3);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const auto& X = Particles.GetX(Index);
			Positions.Append({ static_cast<float>(X[0]), static_cast<float>(X[1]), static_cast<float>(X[2]) });
		}
		TArray<int32> Indices;
		const Chaos::FTrimeshIndexBuffer& Elements = Mesh.Elements();
		if (Elements.RequiresLargeIndices())
		{
			for (const auto& Tri : Elements.GetLargeIndexBuffer())
			{
				Indices.Append({ static_cast<int32>(Tri[0]), static_cast<int32>(Tri[1]), static_cast<int32>(Tri[2]) });
			}
		}
		else
		{
			for (const auto& Tri : Elements.GetSmallIndexBuffer())
			{
				Indices.Append({ static_cast<int32>(Tri[0]), static_cast<int32>(Tri[1]), static_cast<int32>(Tri[2]) });
			}
		}
		const uint64 PositionHash = CityHash64(reinterpret_cast<const char*>(Positions.GetData()), static_cast<uint32>(Positions.Num() * sizeof(float)));
		return CityHash64WithSeed(reinterpret_cast<const char*>(Indices.GetData()), static_cast<uint32>(Indices.Num() * sizeof(int32)), PositionHash) | 1;
	}

	FName ChunkName(const FIntVector& Chunk)
	{
		return FName(*FString::Printf(TEXT("VoxelCollision_%d_%d_%d"), Chunk.X, Chunk.Y, Chunk.Z));
	}

	/** The chunk a component's box is in. */
	FIntVector ChunkOf(const VoxelTesting::FTestChunkWorld& W, const UPrimitiveComponent* Component)
	{
		return W.Manager->WorldToChunkCoord(Component->GetComponentLocation() + FVector(W.Config->GetChunkWorldSize() * 0.5));
	}

	/** The live (valid, registered) component of a chunk, or null. */
	UVoxelCollisionComponent* FindLiveComponent(const VoxelTesting::FTestChunkWorld& W, const FIntVector& Chunk)
	{
		for (TObjectIterator<UVoxelCollisionComponent> It; It; ++It)
		{
			UVoxelCollisionComponent* Component = *It;
			if (IsValid(Component) && Component->GetWorld() == W.World && Component->IsRegistered() && ChunkOf(W, Component) == Chunk)
			{
				return Component;
			}
		}
		return nullptr;
	}

	/** A trace down a chunk's middle column, within the chunk's height. */
	bool TraceChunk(const VoxelTesting::FTestChunkWorld& W, const FIntVector& Chunk, FHitResult& OutHit)
	{
		const double ChunkWorld = W.Config->GetChunkWorldSize();
		const FVector Min = W.Config->WorldOrigin + FVector(Chunk) * ChunkWorld;
		const FVector Start(Min.X + ChunkWorld * 0.5, Min.Y + ChunkWorld * 0.5, Min.Z + ChunkWorld - 1.0);
		const FVector End(Start.X, Start.Y, Min.Z + 1.0);
		FCollisionQueryParams Params(FName(TEXT("CollisionReplacedName")), /*bTraceComplex=*/true);
		return W.World->LineTraceSingleByObjectType(OutHit, Start, End, FCollisionObjectQueryParams(ECC_WorldStatic), Params);
	}

	/** Tick the manager once and let the game thread's tasks run. */
	void TickOnce(VoxelTesting::FTestChunkWorld& W)
	{
		W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.002f);
	}

	/** Tick until the stream and the collision pipeline have both been idle for 60 ticks, calling PerTick after each; false on timeout. */
	bool WaitIdle(VoxelTesting::FTestChunkWorld& W, double TimeoutSeconds, TFunctionRef<void()> PerTick)
	{
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		int32 IdleTicks = 0;
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (Collision && IdleTicks < 60 && FPlatformTime::Seconds() < Deadline)
		{
			TickOnce(W);
			PerTick();
			const bool bIdle = W.IsIdle() && Collision->GetCookQueueCount() == 0 && Collision->GetCookingCount() == 0;
			IdleTicks = bIdle ? IdleTicks + 1 : 0;
		}
		return IdleTicks >= 60;
	}

	/** What a sampled chunk's collision was before its re-cook. */
	struct FSample
	{
		FIntVector Chunk = FIntVector::ZeroValue;
		uint64 BodyHash = 0;
		FVector HitPoint = FVector::ZeroVector;
		FVector HitNormal = FVector::ZeroVector;
		FVector Location = FVector::ZeroVector;
		FName Profile;
		TWeakObjectPtr<UVoxelCollisionComponent> Old;
	};

	/** Compare a chunk's collision now against its sample; returns the differences found (0 = the same). */
	int32 CompareCollision(FAutomationTestBase& Test, const VoxelTesting::FTestChunkWorld& W, const FSample& S, const FString& What)
	{
		int32 Differences = 0;
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		UVoxelCollisionComponent* Live = FindLiveComponent(W, S.Chunk);
		if (!Live)
		{
			Test.AddError(FString::Printf(TEXT("%s: chunk (%d,%d,%d) has no live component"), *What, S.Chunk.X, S.Chunk.Y, S.Chunk.Z));
			return 1;
		}
		const AActor* Container = Live->GetOwner();
		Differences += HashBody(Collision->GetChunkBodySetup(S.Chunk)) != S.BodyHash ? 1 : 0;
		Differences += Live->GetFName() != ChunkName(S.Chunk) ? 1 : 0;
		Differences += (!Container || Live->GetAttachParent() != Container->GetRootComponent()) ? 1 : 0;
		Differences += Live->Mobility != EComponentMobility::Static ? 1 : 0;
		Differences += !Live->GetComponentLocation().Equals(S.Location, 0.01) ? 1 : 0;
		Differences += Live->GetCollisionProfileName() != S.Profile ? 1 : 0;
		Differences += (!Live->BodyInstance.IsValidBodyInstance() || Live->GetBodySetup() != Collision->GetChunkBodySetup(S.Chunk)) ? 1 : 0;
		FHitResult Hit;
		const bool bHit = TraceChunk(W, S.Chunk, Hit);
		Differences += (!bHit || Hit.GetComponent() != Live || !Hit.ImpactPoint.Equals(S.HitPoint, 0.01) || !Hit.ImpactNormal.Equals(S.HitNormal, 1.0e-4)) ? 1 : 0;
		if (Differences > 0)
		{
			Test.AddError(FString::Printf(TEXT("%s: chunk (%d,%d,%d) collision differs in %d of its checks (body hash %llx vs %llx, name %s, hit %d at %s vs %s)"),
				*What, S.Chunk.X, S.Chunk.Y, S.Chunk.Z, Differences, HashBody(Collision->GetChunkBodySetup(S.Chunk)), S.BodyHash,
				*Live->GetName(), bHit ? 1 : 0, *Hit.ImpactPoint.ToString(), *S.HitPoint.ToString()));
		}
		return Differences;
	}

	/**
	 * Re-cook chunks with every neighbour's voxels present (all those with a live component when Chunks is empty) and wait.
	 * A streamed chunk's first cook may have read a neighbour as air and kept a wall the neighbour's arrival needed no
	 * re-cook for (solid on both sides of the boundary, G283): such a chunk's next cook builds other triangles whatever
	 * the creation path. The collision the tests compare is the complete one, after this.
	 */
	bool RecookComplete(VoxelTesting::FTestChunkWorld& W, TArray<FIntVector> Chunks)
	{
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		if (Chunks.Num() == 0)
		{
			for (TObjectIterator<UVoxelCollisionComponent> It; It; ++It)
			{
				if (IsValid(*It) && It->GetWorld() == W.World && It->IsRegistered())
				{
					Chunks.Add(ChunkOf(W, *It));
				}
			}
		}
		for (const FIntVector& Chunk : Chunks)
		{
			Collision->MarkChunkDirty(Chunk);
		}
		return WaitIdle(W, 120.0, [] {});
	}

	/** A small plane with collision, streamed and cooked around a viewer over its middle. */
	bool StartWorld(FAutomationTestBase& Test, VoxelTesting::FTestChunkWorld& W, const TCHAR* Name)
	{
		W.Create(Name);
		W.ConfigureSmallPlane();
		// A wider window than the helper's (3,000 uu, a collision shell of half that: two or three chunks), so a few dozen
		// chunks are cooked around the viewer; the shell's radius is set by the caller's voxel.Collision.BaseRadius.
		W.Config->ViewDistance = 5000.0f;
		W.Config->LODBands = { FLODBand(0.0f, 5000.0f, 0, 1) };
		W.Config->bGenerateCollision = true;
		W.Config->CollisionLODLevel = 0;
		W.StartManager();
		if (!Test.TestNotNull(TEXT("the chunk manager has a collision manager"), W.Manager->GetCollisionManager()))
		{
			return false;
		}
		const double ChunkWorld = W.Config->GetChunkWorldSize();
		W.SetViewer(W.ViewerOverGround(ChunkWorld * 0.5, ChunkWorld * 0.5, 200.0f));
		return Test.TestTrue(TEXT("streaming and collision settle"), W.Settle() && WaitIdle(W, 120.0, [] {}))
			&& Test.TestTrue(TEXT("the first re-cook of every chunk settles"), RecookComplete(W, {}));
	}

	/** Up to MaxSamples chunks (the lowest coordinates) whose own component a trace down their middle hits. */
	TArray<FSample> TakeSamples(const VoxelTesting::FTestChunkWorld& W, int32 MaxSamples)
	{
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		TArray<FSample> Samples;
		for (TObjectIterator<UVoxelCollisionComponent> It; It; ++It)
		{
			UVoxelCollisionComponent* Component = *It;
			if (!IsValid(Component) || Component->GetWorld() != W.World || !Component->IsRegistered())
			{
				continue;
			}
			FSample S;
			S.Chunk = ChunkOf(W, Component);
			FHitResult Hit;
			if (!TraceChunk(W, S.Chunk, Hit) || Hit.GetComponent() != Component)
			{
				continue;
			}
			S.BodyHash = HashBody(Collision->GetChunkBodySetup(S.Chunk));
			S.HitPoint = Hit.ImpactPoint;
			S.HitNormal = Hit.ImpactNormal;
			S.Location = Component->GetComponentLocation();
			S.Profile = Component->GetCollisionProfileName();
			S.Old = Component;
			if (S.BodyHash != 0)
			{
				Samples.Add(S);
			}
		}
		// The same chunks every run, whatever order the objects are iterated in.
		Samples.Sort([](const FSample& A, const FSample& B)
		{
			return A.Chunk.X != B.Chunk.X ? A.Chunk.X < B.Chunk.X : A.Chunk.Y != B.Chunk.Y ? A.Chunk.Y < B.Chunk.Y : A.Chunk.Z < B.Chunk.Z;
		});
		Samples.SetNum(FMath::Min(Samples.Num(), MaxSamples));
		return Samples;
	}

	/** One run on a plane with voxel.Collision.FreeNames at bFreeNames: the re-cook, then the shell left and come back. */
	void RunRecook(FAutomationTestBase& Test, const TCHAR* WorldName, bool bFreeNames)
	{
		VoxelTesting::FScopedCVar FreeNames(TEXT("voxel.Collision.FreeNames"), bFreeNames ? 1 : 0);
		VoxelTesting::FScopedCVar Radius(TEXT("voxel.Collision.BaseRadius"), 3500.0f);
		VoxelTesting::FTestChunkWorld W;
		if (!StartWorld(Test, W, WorldName))
		{
			W.Stop();
			return;
		}
		UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();
		TArray<FSample> Samples = TakeSamples(W, 6);
		Test.AddInfo(FString::Printf(TEXT("%d sampled chunks"), Samples.Num()));
		if (!Test.TestTrue(TEXT("chunks with a body to re-cook (non-vacuous)"), Samples.Num() >= 3))
		{
			W.Stop();
			return;
		}

		// 1. The re-cook, as a neighbour's arrival or an edit makes: no tick without collision under any sampled chunk.
		Collision->ResetCreationStats();
		TSet<FIntVector> Recooked;
		const FDelegateHandle Handle = Collision->OnCollisionReady.AddLambda([&Recooked](const FIntVector& Chunk) { Recooked.Add(Chunk); });
		for (const FSample& S : Samples)
		{
			Collision->MarkChunkDirty(S.Chunk);
		}
		int32 TicksWithout = 0;
		int32 Ticks = 0;
		const bool bSettled = WaitIdle(W, 120.0, [&]
		{
			++Ticks;
			for (const FSample& S : Samples)
			{
				FHitResult Hit;
				TicksWithout += (!Collision->HasCollision(S.Chunk) || !TraceChunk(W, S.Chunk, Hit)) ? 1 : 0;
			}
		});
		Collision->OnCollisionReady.Remove(Handle);
		Test.TestTrue(TEXT("the re-cooks settle"), bSettled);
		int32 SamplesRecooked = 0;
		for (const FSample& S : Samples)
		{
			SamplesRecooked += Recooked.Contains(S.Chunk) ? 1 : 0;
		}
		Test.TestEqual(TEXT("every sampled chunk was cooked again (non-vacuous)"), SamplesRecooked, Samples.Num());
		Test.AddInfo(FString::Printf(TEXT("re-cook: %d ticks; %s"), Ticks, *Collision->DescribeCreationStats()));
		Test.TestEqual(TEXT("no tick in which a re-cooked chunk had no collision or a trace through it missed"), TicksWithout, 0);

		const FVoxelCollisionCreationStats Recook = Collision->GetCreationStats();
		Test.TestTrue(TEXT("a component made for each re-cooked chunk"), Recook.Components.Made >= Samples.Num());
		if (bFreeNames)
		{
			Test.TestEqual(TEXT("no component made over an object of its name"), Recook.Components.MadeOverOld, static_cast<int64>(0));
			Test.TestTrue(TEXT("the replaced component's name freed for each re-cook"), Recook.Components.NamesFreed >= Samples.Num());
		}
		else
		{
			Test.TestTrue(TEXT("as before G320: each re-cook's component made over the one it replaced"), Recook.Components.MadeOverOld >= Samples.Num());
			Test.TestEqual(TEXT("as before G320: no name freed"), Recook.Components.NamesFreed, static_cast<int64>(0));
		}
		Test.TestEqual(TEXT("a re-cook keeps its chunk's body setup (none made)"), Recook.BodySetups.Made, static_cast<int64>(0));

		int32 Differences = 0;
		int32 OldKept = 0;
		for (const FSample& S : Samples)
		{
			Differences += CompareCollision(Test, W, S, TEXT("after the re-cook"));
			// Freed, the old component is an object of its own until a collection (destroyed, renamed); made over, its
			// object was destroyed in place and the weak pointer no longer resolves.
			const UVoxelCollisionComponent* Old = S.Old.Get(/*bEvenIfGarbage=*/true);
			OldKept += (Old && Old != FindLiveComponent(W, S.Chunk) && !IsValid(Old) && Old->GetFName() != ChunkName(S.Chunk)) ? 1 : 0;
		}
		Test.TestEqual(TEXT("the same collision after the re-cook (triangles, trace, name, owner, attachment, place, profile)"), Differences, 0);
		Test.TestEqual(bFreeNames ? TEXT("each replaced component kept as its own destroyed object, under another name")
			: TEXT("as before G320: no replaced component kept (each destroyed in place)"), OldKept, bFreeNames ? Samples.Num() : 0);

		// 2. The shell left and come back: the chunks cooked again make their body setups and components afresh, while the
		// old ones (left by the stream-out, destroyed, marked as garbage) still hold the names.
		const double ChunkWorld = W.Config->GetChunkWorldSize();
		W.SetViewer(W.ViewerOverGround(ChunkWorld * 12.5, ChunkWorld * 0.5, 200.0f));
		Test.TestTrue(TEXT("the viewer's move away settles"), W.Settle() && WaitIdle(W, 120.0, [] {}));
		int32 StillCooked = 0;
		for (const FSample& S : Samples)
		{
			StillCooked += Collision->GetChunkBodySetup(S.Chunk) ? 1 : 0;
		}
		Test.TestEqual(TEXT("the sampled chunks left the collision shell (non-vacuous)"), StillCooked, 0);
		Collision->ResetCreationStats();
		W.SetViewer(W.ViewerOverGround(ChunkWorld * 0.5, ChunkWorld * 0.5, 200.0f));
		Test.TestTrue(TEXT("the viewer's move back settles"), W.Settle() && WaitIdle(W, 120.0, [] {}));
		const FVoxelCollisionCreationStats Back = Collision->GetCreationStats();
		Test.AddInfo(FString::Printf(TEXT("back: %s"), *Collision->DescribeCreationStats()));
		Test.TestTrue(TEXT("body setups made again for the chunks back in the shell"), Back.BodySetups.Made >= Samples.Num());
		if (bFreeNames)
		{
			Test.TestEqual(TEXT("no body setup made over an object of its name"), Back.BodySetups.MadeOverOld, static_cast<int64>(0));
			Test.TestEqual(TEXT("no component made over an object of its name"), Back.Components.MadeOverOld, static_cast<int64>(0));
			Test.TestTrue(TEXT("names freed for the chunks back in the shell (non-vacuous)"), Back.BodySetups.NamesFreed + Back.Components.NamesFreed > 0);
		}
		else
		{
			Test.TestTrue(TEXT("as before G320: body setups and components made over the ones the stream-out left"),
				Back.BodySetups.MadeOverOld + Back.Components.MadeOverOld > 0);
			Test.TestEqual(TEXT("as before G320: no name freed"), Back.BodySetups.NamesFreed + Back.Components.NamesFreed, static_cast<int64>(0));
		}
		// Their first cooks may again have read a neighbour as air (above): compared once re-cooked complete.
		TArray<FIntVector> SampleChunks;
		for (const FSample& S : Samples)
		{
			SampleChunks.Add(S.Chunk);
		}
		Test.TestTrue(TEXT("the chunks back in the shell re-cook complete"), RecookComplete(W, SampleChunks));
		int32 BackDifferences = 0;
		for (const FSample& S : Samples)
		{
			BackDifferences += CompareCollision(Test, W, S, TEXT("back in the shell"));
		}
		Test.TestEqual(TEXT("the same collision back in the shell"), BackDifferences, 0);
		W.Stop();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionReplacedNameFreeNamesTest, "VoxelWorlds.Collision.ReplacedName.FreeNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelCollisionReplacedNameFreeNamesTest::RunTest(const FString& Parameters)
{
	VoxelCollisionReplacedNameTest::RunRecook(*this, TEXT("CollisionReplacedNameFree"), true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionReplacedNameOldPathTest, "VoxelWorlds.Collision.ReplacedName.OldPath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelCollisionReplacedNameOldPathTest::RunTest(const FString& Parameters)
{
	VoxelCollisionReplacedNameTest::RunRecook(*this, TEXT("CollisionReplacedNameOld"), false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionReplacedNameLiveNameTest, "VoxelWorlds.Collision.ReplacedName.LiveName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FVoxelCollisionReplacedNameLiveNameTest::RunTest(const FString& Parameters)
{
	using namespace VoxelCollisionReplacedNameTest;
	VoxelTesting::FScopedCVar FreeNames(TEXT("voxel.Collision.FreeNames"), 1);
	VoxelTesting::FScopedCVar Radius(TEXT("voxel.Collision.BaseRadius"), 3500.0f);
	VoxelTesting::FTestChunkWorld W;
	if (!StartWorld(*this, W, TEXT("CollisionReplacedNameLive")))
	{
		W.Stop();
		return true;
	}
	UVoxelCollisionManager* Collision = W.Manager->GetCollisionManager();

	// Every chunk with a component re-cooked once.
	TArray<FIntVector> Chunks;
	for (TObjectIterator<UVoxelCollisionComponent> It; It; ++It)
	{
		if (IsValid(*It) && It->GetWorld() == W.World && It->IsRegistered())
		{
			Chunks.Add(ChunkOf(W, *It));
		}
	}
	TestTrue(TEXT("chunks with components (non-vacuous)"), Chunks.Num() >= 3);
	Collision->ResetCreationStats();
	for (const FIntVector& Chunk : Chunks)
	{
		Collision->MarkChunkDirty(Chunk);
	}
	TestTrue(TEXT("the re-cooks settle"), WaitIdle(W, 120.0, [] {}));
	TestTrue(TEXT("names freed (non-vacuous)"), Collision->GetCreationStats().Components.NamesFreed > 0);

	// Each live component is what its container holds under its chunk's name; none has a freed name.
	int32 Live = 0;
	int32 Misnamed = 0;
	int32 NotFoundByName = 0;
	for (TObjectIterator<UVoxelCollisionComponent> It; It; ++It)
	{
		UVoxelCollisionComponent* Component = *It;
		if (!IsValid(Component) || Component->GetWorld() != W.World || !Component->IsRegistered())
		{
			continue;
		}
		++Live;
		const FName Name = ChunkName(ChunkOf(W, Component));
		Misnamed += Component->GetFName() != Name ? 1 : 0;
		NotFoundByName += StaticFindObjectFast(UVoxelCollisionComponent::StaticClass(), Component->GetOwner(), Name) != Component ? 1 : 0;
	}
	AddInfo(FString::Printf(TEXT("%d live components after %d re-cooks; %s"), Live, Chunks.Num(), *Collision->DescribeCreationStats()));
	TestTrue(TEXT("live components (non-vacuous)"), Live >= 3);
	TestEqual(TEXT("every live component has its chunk's name"), Misnamed, 0);
	TestEqual(TEXT("every live component is found under its chunk's name in its container"), NotFoundByName, 0);
	W.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
