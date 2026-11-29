// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "HAL/IConsoleManager.h"
#include "VoxelChunkManager.h"
#include "VoxelCollisionManager.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldsSettings.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// G299, D201 (decided by the user on 2026-11-28: (b), on for every process at 2 chunk widths): where a neighbour re-cook
// stands in the cook queue.
//
// A cook reads a missing neighbour as air and is cooked again when the neighbour arrives (G32); that re-cook queued below
// every first cook. On a machine whose first cooks never run out (a dedicated server process: four workers, the CPU
// generating its window) it was never launched, and the server kept the cook that read air under a walking player: a
// few uu off the client's collision at each chunk face the walk crossed (Scripts/qa/server_process.py). Now a re-cook
// within UVoxelWorldsSettings::CollisionRecookNearChunks (2) chunk widths of a focus queues as a first cook at its
// distance would; voxel.Collision.RecookNearChunks overrides the setting once set, and 0 keeps every re-cook below every
// first cook, as before.
//
// On a plane's chunk manager (its collision manager initialized from it), the priorities GetDirtyPriority gives:
// - nothing set (the setting's 2, or the variable at its default 2 when an earlier test left it set): a re-cook one chunk
//   width out has the first cook's priority at its distance, one three widths out is below every first cook;
// - the setting at 0 with the variable never set (checked only while it is not set): both below every first cook;
// - the variable at 0: both below every first cook, whatever the setting; at 2 with the setting at 0: the near one at a
//   first cook's priority (the variable wins);
// - an edit's re-cook is above a first cook's at the same distance whatever is set.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionRecookNearTest, "VoxelWorlds.Collision.RecookNear",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCollisionRecookNearTest::RunTest(const FString& Parameters)
{
	TestEqual(TEXT("The setting's default: 2 chunk widths"), GetDefault<UVoxelWorldsSettings>()->CollisionRecookNearChunks, 2.0f);
	IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(TEXT("voxel.Collision.RecookNearChunks"));
	if (!TestNotNull(TEXT("voxel.Collision.RecookNearChunks exists"), Var))
	{
		return false;
	}
	TestEqual(TEXT("The variable's default is the setting's"), FCString::Atof(*Var->GetDefaultValue()), 2.0f);

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("CollisionRecookNear"));
	W.ConfigureSmallPlane();
	W.Config->bGenerateCollision = true;
	W.StartManager();
	UVoxelCollisionManager* Collision = W.Manager ? W.Manager->GetCollisionManager() : nullptr;
	if (!TestNotNull(TEXT("The chunk manager has a collision manager"), Collision))
	{
		W.Stop();
		return false;
	}
	const float Width = W.Config->GetChunkWorldSize();
	Collision->SetCollisionRadius(4.0f * Width);
	const float Radius = Collision->GetCollisionRadius();
	// The furthest first cook in the shell: at the larger of the configured and the effective radius.
	const float FurthestFirstCook = Radius - FMath::Max(Collision->GetCurrentEffectiveRadius(), Radius);

	FChunkCollisionData Recook;
	Recook.bNeedsUpdate = true;
	Recook.bNeighborRecookOnly = true;
	FChunkCollisionData Edit;
	Edit.bNeedsUpdate = true;
	Edit.bNeighborRecookOnly = false;
	const float NearDistance = 1.0f * Width;
	const float FarDistance = 3.0f * Width;
	const float FirstCookNear = Radius - NearDistance;

	struct FPriorities
	{
		float Near = 0.0f;
		float Far = 0.0f;
		float EditNear = 0.0f;
	};
	auto Read = [&]() -> FPriorities
	{
		FPriorities P;
		P.Near = Collision->GetDirtyPriority(Recook, NearDistance);
		P.Far = Collision->GetDirtyPriority(Recook, FarDistance);
		P.EditNear = Collision->GetDirtyPriority(Edit, NearDistance);
		return P;
	};
	UVoxelWorldsSettings* Settings = GetMutableDefault<UVoxelWorldsSettings>();
	const float SavedSetting = Settings->CollisionRecookNearChunks;
	ON_SCOPE_EXIT { Settings->CollisionRecookNearChunks = SavedSetting; };

	// Nothing set: the default. A variable left set by an earlier test holds the default only at the default's value.
	const bool bVariableSet = VoxelSettings::IsOverridden(Var);
	const bool bAtDefault = !bVariableSet || Var->GetString() == Var->GetDefaultValue();
	FPriorities Default;
	if (bAtDefault)
	{
		Settings->CollisionRecookNearChunks = 2.0f;
		Default = Read();
		TestEqual(TEXT("Default: a re-cook one width out has a first cook's priority at its distance"), Default.Near, FirstCookNear);
		TestTrue(TEXT("Default: a re-cook three widths out is below every first cook"), Default.Far < FurthestFirstCook);
	}
	else
	{
		AddWarning(FString::Printf(TEXT("voxel.Collision.RecookNearChunks was left at %s by something earlier: the default's checks skipped"), *Var->GetString()));
	}

	// The setting at 0 with the variable never set: the behaviour of before D201.
	FPriorities SettingOff;
	if (!bVariableSet)
	{
		Settings->CollisionRecookNearChunks = 0.0f;
		SettingOff = Read();
		TestTrue(TEXT("Setting 0: a re-cook near the focus is below every first cook"), SettingOff.Near < FurthestFirstCook);
		TestTrue(TEXT("Setting 0: a re-cook far from it too"), SettingOff.Far < FurthestFirstCook);
	}
	else
	{
		AddInfo(TEXT("The variable was set before this test: the setting-alone check is skipped (a set variable overrides it for the session)"));
	}

	// The variable overrides the setting both ways.
	FPriorities VarOff;
	FPriorities VarOn;
	{
		Settings->CollisionRecookNearChunks = 2.0f;
		VoxelTesting::FScopedCVar Switch(TEXT("voxel.Collision.RecookNearChunks"), 0.0f);
		VarOff = Read();
	}
	{
		Settings->CollisionRecookNearChunks = 0.0f;
		VoxelTesting::FScopedCVar Switch(TEXT("voxel.Collision.RecookNearChunks"), 2.0f);
		VarOn = Read();
	}
	AddInfo(FString::Printf(TEXT("Chunk width %.0f, shell %.0f, the furthest first cook %.0f, a first cook at one width %.0f: default near %.0f far %.0f; setting 0 near %.0f far %.0f; variable 0 near %.0f far %.0f edit %.0f; variable 2 over setting 0 near %.0f far %.0f edit %.0f"),
		Width, Radius, FurthestFirstCook, FirstCookNear, Default.Near, Default.Far, SettingOff.Near, SettingOff.Far,
		VarOff.Near, VarOff.Far, VarOff.EditNear, VarOn.Near, VarOn.Far, VarOn.EditNear));

	TestTrue(TEXT("Variable 0 over the setting's 2: a re-cook near the focus is below every first cook"), VarOff.Near < FurthestFirstCook);
	TestTrue(TEXT("Variable 0: a re-cook far from it too"), VarOff.Far < FurthestFirstCook);
	TestEqual(TEXT("Variable 2 over the setting's 0: a re-cook one width out has a first cook's priority"), VarOn.Near, FirstCookNear);
	TestTrue(TEXT("Variable 2: a re-cook three widths out is still below every first cook"), VarOn.Far < FurthestFirstCook);
	TestTrue(TEXT("An edit's re-cook is above a first cook at the same distance, variable 0"), VarOff.EditNear > FirstCookNear);
	TestEqual(TEXT("... and the same at 2"), VarOn.EditNear, VarOff.EditNear);
	W.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
