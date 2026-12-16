// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelEditManager.h"
#include "IVoxelEditValidator.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Edit-protection seam: a validator installed on the edit manager vetoes
// Player-source voxels inside a protected box, passes System edits, and a
// brush straddling the boundary edits only the unprotected part.
// ---------------------------------------------------------------------------

namespace VoxelEditValidatorTestUtils
{
	/** Rejects PLAYER edits inside an AABB; everything else passes. */
	struct FDenyBoxValidator : public IVoxelEditValidator
	{
		FBox ProtectedBox;

		explicit FDenyBoxValidator(const FBox& InBox) : ProtectedBox(InBox) {}

		virtual bool CanApplyEdit(const FVector& WorldPos, EEditSource Source) const override
		{
			if (Source != EEditSource::Player)
			{
				return true;
			}
			return !ProtectedBox.IsInsideOrOn(WorldPos);
		}
	};

	/** Lets every edit through, and says so (AcceptsEveryEdit), as a validator with no claim does. */
	struct FAcceptAllValidator : public IVoxelEditValidator
	{
		virtual bool CanApplyEdit(const FVector& WorldPos, EEditSource Source) const override { return true; }
		virtual bool AcceptsEveryEdit(EEditSource Source) const override { return true; }
	};

	// The floor fixture: voxels of 100 uu in chunks of 16 (1,600 uu), the floor at Z = -20,000 (inside chunk Z -13, whose
	// origin is at -20,800, on a voxel boundary: the voxel of local Z 7 has its centre at -20,050, one voxel under the floor;
	// the one of local Z 8 at -19,950, one voxel over it).
	constexpr double FloorZ = -20000.0;
	constexpr double VoxelSize = 100.0;
	constexpr int32 ChunkSize = 16;
	constexpr int32 FloorChunkZ = -13;

	/** A voxel centre's world position at X = Y = 50 (the column of voxel 0, 0) and a given Z. */
	FVector AtZ(double Z) { return FVector(50.0, 50.0, Z); }

	/** A configuration and an initialised, rooted edit manager on it. */
	UVoxelEditManager* MakeManager()
	{
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->ChunkSize = ChunkSize;
		Config->VoxelSize = static_cast<float>(VoxelSize);
		UVoxelEditManager* EditManager = NewObject<UVoxelEditManager>();
		EditManager->AddToRoot();
		EditManager->Initialize(Config);
		return EditManager;
	}

	/** Shut a manager made by MakeManager down. */
	void FreeManager(UVoxelEditManager* EditManager)
	{
		EditManager->Shutdown();
		EditManager->RemoveFromRoot();
	}

	/** Whether the manager holds an edit for the voxel whose cell holds WorldPos. */
	bool HasEditAt(const UVoxelEditManager& EditManager, const FVector& WorldPos)
	{
		const double ChunkWorldSize = ChunkSize * VoxelSize;
		const FIntVector Chunk(FMath::FloorToInt(WorldPos.X / ChunkWorldSize), FMath::FloorToInt(WorldPos.Y / ChunkWorldSize),
			FMath::FloorToInt(WorldPos.Z / ChunkWorldSize));
		const FVector Offset = WorldPos - FVector(Chunk) * ChunkWorldSize;
		const FIntVector Local(FMath::FloorToInt(Offset.X / VoxelSize), FMath::FloorToInt(Offset.Y / VoxelSize),
			FMath::FloorToInt(Offset.Z / VoxelSize));
		const FChunkEditLayer* Layer = EditManager.GetEditLayer(Chunk);
		return Layer && Layer->GetEdit(Local) != nullptr;
	}

	/** A cube brush of radius 250 (5 x 5 x 5 voxels about its centre), linear falloff, setting solid. */
	FVoxelBrushParams MakeCubeBrush()
	{
		FVoxelBrushParams Brush;
		Brush.Shape = EVoxelBrushShape::Cube;
		Brush.Radius = 250.0f;
		Brush.Strength = 1.0f;
		Brush.FalloffType = EVoxelBrushFalloff::Linear;
		Brush.DensityDelta = 255;
		return Brush;
	}

	/** Three voxels of one column of a floor chunk: local Z 7 (under the floor), 8 and 9 (over it). */
	TArray<FVoxelChunkSetVoxel> MakeColumnVoxels(int32 FromZ = 7)
	{
		TArray<FVoxelChunkSetVoxel> Voxels;
		for (int32 Z = FromZ; Z <= 9; ++Z)
		{
			FVoxelChunkSetVoxel& Voxel = Voxels.AddDefaulted_GetRef();
			Voxel.LocalPosition = FIntVector(1, 1, Z);
			Voxel.Voxel = FVoxelData::Solid(1);
		}
		return Voxels;
	}

	/**
	 * Write a prepared set into an empty chunk in a Local operation outside the history with no record (a dungeon stamp's
	 * write, the one a prepared map may be moved for).
	 * @param OutRejected Receives the voxels the write refused
	 * @return The voxels taken
	 */
	int32 ApplyPreparedAsStamp(UVoxelEditManager& EditManager, const FIntVector& Chunk, TConstArrayView<FVoxelChunkSetVoxel> Voxels,
		int32& OutRejected)
	{
		FVoxelPreparedChunkSet Prepared;
		UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, Voxels, Prepared);
		const EVoxelEditReplication Previous = EditManager.GetEditReplication();
		EditManager.SetEditReplication(EVoxelEditReplication::Local);
		EditManager.BeginEditOperation(TEXT("Floor test stamp"), false);
		const int32 Taken = EditManager.ApplyPreparedSetVoxelsInChunk(Chunk, Prepared, false);
		OutRejected = EditManager.GetLastRejectedEditCount();
		EditManager.EndEditOperation();
		EditManager.SetEditReplication(Previous);
		return Taken;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditValidatorTest,
	"VoxelWorlds.Edit.Validator.PlayerEditsVetoedInsideProtection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEditValidatorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditValidatorTestUtils;

	UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
	Config->ChunkSize = 16;
	Config->VoxelSize = 100.0f;

	UVoxelEditManager* EditManager = NewObject<UVoxelEditManager>();
	EditManager->AddToRoot();
	EditManager->Initialize(Config);

	// Protect a 10m box around the origin.
	FDenyBoxValidator Validator(FBox(FVector(-1000.0f), FVector(1000.0f)));
	EditManager->SetEditValidator(&Validator);

	FVoxelBrushParams Brush;
	Brush.Shape = EVoxelBrushShape::Sphere;
	Brush.Radius = 300.0f;
	Brush.Strength = 1.0f;
	Brush.DensityDelta = 255;

	// Player brush fully inside protection: nothing modified, rejections counted.
	EditManager->SetEditSource(EEditSource::Player);
	const int32 InsideModified = EditManager->ApplyBrushEdit(FVector::ZeroVector, Brush, EEditMode::Subtract);
	TestEqual(TEXT("Player brush inside protection modifies nothing"), InsideModified, 0);
	TestTrue(TEXT("Rejections were counted"), EditManager->GetLastRejectedEditCount() > 0);

	// System edits pass everywhere (the dungeon stamper / POI flatten path).
	EditManager->SetEditSource(EEditSource::System);
	const int32 SystemModified = EditManager->ApplyBrushEdit(FVector::ZeroVector, Brush, EEditMode::Subtract);
	TestTrue(TEXT("System brush inside protection edits normally"), SystemModified > 0);
	TestEqual(TEXT("No rejections for System"), EditManager->GetLastRejectedEditCount(), 0);

	// Player brush far outside protection: unaffected.
	EditManager->SetEditSource(EEditSource::Player);
	const int32 OutsideModified = EditManager->ApplyBrushEdit(FVector(5000.0f, 0.0f, 0.0f), Brush, EEditMode::Subtract);
	TestTrue(TEXT("Player brush outside protection edits normally"), OutsideModified > 0);
	TestEqual(TEXT("No rejections outside"), EditManager->GetLastRejectedEditCount(), 0);

	// Straddling brush: edits the unprotected half only, counts the protected half.
	const int32 StraddleModified = EditManager->ApplyBrushEdit(FVector(1000.0f, 0.0f, 0.0f), Brush, EEditMode::Subtract);
	TestTrue(TEXT("Straddling brush edits the unprotected part"), StraddleModified > 0);
	TestTrue(TEXT("Straddling brush counts the protected part"), EditManager->GetLastRejectedEditCount() > 0);

	// Single-edit path honors the veto too.
	const bool bSingleInside = EditManager->ApplyEdit(FVector::ZeroVector, FVoxelData::Air(), EEditMode::Set);
	TestFalse(TEXT("Single player edit inside protection rejected"), bSingleInside);

	// Removing the validator restores normal editing.
	EditManager->SetEditValidator(nullptr);
	const int32 UnprotectedModified = EditManager->ApplyBrushEdit(FVector::ZeroVector, Brush, EEditMode::Subtract);
	TestTrue(TEXT("No validator -> edits apply"), UnprotectedModified > 0);

	EditManager->Shutdown();
	EditManager->RemoveFromRoot();
	return true;
}

// ---------------------------------------------------------------------------
// A world's floor in the edit manager (D228): a player's edit at a position under the floor is refused wherever the
// validator is asked, counted as a veto is; System and Editor edits are applied; a manager never given a floor refuses
// nothing for its height; a validator neither lifts the floor nor loses its own veto over it.
// ---------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditFloorPlayerTest, "VoxelWorlds.Edit.Floor.Player",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEditFloorPlayerTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditValidatorTestUtils;

	UVoxelEditManager* EditManager = MakeManager();
	EditManager->SetWorldFloor(FloorZ);
	EditManager->SetEditSource(EEditSource::Player);
	TestTrue(TEXT("The manager has a floor"), EditManager->HasWorldFloor());

	// The predicate at the floor's edges
	const FVector Under = AtZ(FloorZ - VoxelSize * 0.5);
	const FVector At = AtZ(FloorZ);
	const FVector Over = AtZ(FloorZ + VoxelSize * 0.5);
	TestTrue(TEXT("One voxel under the floor is under it"), EditManager->IsUnderWorldFloor(Under));
	TestFalse(TEXT("Exactly at the floor is not under it"), EditManager->IsUnderWorldFloor(At));
	TestFalse(TEXT("One voxel over the floor is not under it"), EditManager->IsUnderWorldFloor(Over));
	TestFalse(TEXT("CanEditAt refuses a player one voxel under the floor"), EditManager->CanEditAt(Under, EEditSource::Player));
	TestTrue(TEXT("CanEditAt lets a player edit exactly at the floor"), EditManager->CanEditAt(At, EEditSource::Player));
	TestTrue(TEXT("CanEditAt lets a player edit one voxel over the floor"), EditManager->CanEditAt(Over, EEditSource::Player));

	// ApplyEdit
	TestFalse(TEXT("ApplyEdit one voxel under the floor is refused"), EditManager->ApplyEdit(Under, FVoxelData::Air(), EEditMode::Set));
	TestEqual(TEXT("ApplyEdit under the floor counts one rejection"), EditManager->GetLastRejectedEditCount(), 1);
	TestFalse(TEXT("ApplyEdit under the floor leaves the voxel"), HasEditAt(*EditManager, Under));
	TestTrue(TEXT("ApplyEdit exactly at the floor is applied"), EditManager->ApplyEdit(At, FVoxelData::Air(), EEditMode::Set));
	TestTrue(TEXT("ApplyEdit one voxel over the floor is applied"), EditManager->ApplyEdit(Over + FVector(VoxelSize, 0.0, 0.0), FVoxelData::Air(), EEditMode::Set));
	TestEqual(TEXT("ApplyEdit over the floor counts no rejection"), EditManager->GetLastRejectedEditCount(), 0);
	TestTrue(TEXT("ApplyEdit over the floor wrote the voxel"), HasEditAt(*EditManager, Over + FVector(VoxelSize, 0.0, 0.0)));

	// A brush that straddles the floor: 5 x 5 x 5 voxels centred one voxel over it, two layers under it
	const FVoxelBrushParams Brush = MakeCubeBrush();
	const FVector BrushCentre(1050.0, 1050.0, FloorZ + VoxelSize * 0.5);
	const int32 PlayerModified = EditManager->ApplyBrushEdit(BrushCentre, Brush, EEditMode::Set);
	const int32 PlayerRejected = EditManager->GetLastRejectedEditCount();
	AddInfo(FString::Printf(TEXT("Straddling brush: %d modified, %d rejected"), PlayerModified, PlayerRejected));
	TestEqual(TEXT("The brush modifies the three layers at or over the floor"), PlayerModified, 75);
	TestEqual(TEXT("The brush counts the two layers under the floor as rejected"), PlayerRejected, 50);
	bool bAnyUnder = false;
	bool bAllOver = true;
	for (int32 DZ = -2; DZ <= 2; ++DZ)
	{
		for (int32 DY = -2; DY <= 2; ++DY)
		{
			for (int32 DX = -2; DX <= 2; ++DX)
			{
				const FVector Voxel = BrushCentre + FVector(DX, DY, DZ) * VoxelSize;
				const bool bEdited = HasEditAt(*EditManager, Voxel);
				bAnyUnder |= bEdited && Voxel.Z < FloorZ;
				bAllOver &= bEdited || Voxel.Z < FloorZ;
			}
		}
	}
	TestFalse(TEXT("The brush wrote no voxel under the floor"), bAnyUnder);
	TestTrue(TEXT("The brush wrote every voxel at or over the floor"), bAllOver);

	// ApplySetVoxelsInChunk: local Z 7 under, 8 and 9 over
	const FIntVector SetChunk(0, 0, FloorChunkZ);
	const int32 SetTaken = EditManager->ApplySetVoxelsInChunk(SetChunk, MakeColumnVoxels());
	TestEqual(TEXT("ApplySetVoxelsInChunk takes the two voxels over the floor"), SetTaken, 2);
	TestEqual(TEXT("ApplySetVoxelsInChunk counts the one under the floor"), EditManager->GetLastRejectedEditCount(), 1);
	TestFalse(TEXT("ApplySetVoxelsInChunk wrote nothing under the floor"), HasEditAt(*EditManager, AtZ(FloorZ - 50.0) + FVector(100.0, 100.0, 0.0)));
	TestTrue(TEXT("ApplySetVoxelsInChunk wrote over the floor"), HasEditAt(*EditManager, AtZ(FloorZ + 50.0) + FVector(100.0, 100.0, 0.0)));

	// The prepared set: a map with a voxel under the floor is not moved for a player and is refused voxel by voxel; one
	// wholly over the floor is still moved
	FVoxelPreparedChunkSet Straddling;
	UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, MakeColumnVoxels(), Straddling);
	FVoxelPreparedChunkSet OverOnly;
	UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, MakeColumnVoxels(8), OverOnly);
	const FIntVector PreparedChunk(3, 0, FloorChunkZ);
	TestFalse(TEXT("A player's prepared set reaching under the floor is not moved"),
		EditManager->WouldMovePreparedSet(PreparedChunk, Straddling, false, EEditSource::Player));
	TestTrue(TEXT("A player's prepared set wholly over the floor is moved"),
		EditManager->WouldMovePreparedSet(PreparedChunk, OverOnly, false, EEditSource::Player));
	int32 PreparedRejected = 0;
	const int32 PreparedTaken = ApplyPreparedAsStamp(*EditManager, PreparedChunk, MakeColumnVoxels(), PreparedRejected);
	TestEqual(TEXT("The prepared set takes the two voxels over the floor"), PreparedTaken, 2);
	TestEqual(TEXT("The prepared set counts the one under the floor"), PreparedRejected, 1);
	const FVector PreparedColumn(3 * ChunkSize * VoxelSize + 150.0, 150.0, 0.0);
	TestFalse(TEXT("The prepared set wrote nothing under the floor"), HasEditAt(*EditManager, PreparedColumn + FVector(0.0, 0.0, FloorZ - 50.0)));
	TestTrue(TEXT("The prepared set wrote over the floor"), HasEditAt(*EditManager, PreparedColumn + FVector(0.0, 0.0, FloorZ + 50.0)));

	FreeManager(EditManager);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditFloorSystemTest, "VoxelWorlds.Edit.Floor.System",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEditFloorSystemTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditValidatorTestUtils;

	const EEditSource Sources[] = { EEditSource::System, EEditSource::Editor };
	for (const EEditSource Source : Sources)
	{
		const FString Name = Source == EEditSource::System ? TEXT("System") : TEXT("Editor");
		UVoxelEditManager* EditManager = MakeManager();
		EditManager->SetWorldFloor(FloorZ);
		EditManager->SetEditSource(Source);
		const FVector Under = AtZ(FloorZ - VoxelSize * 0.5);

		TestTrue(*FString::Printf(TEXT("%s: CanEditAt under the floor"), *Name), EditManager->CanEditAt(Under, Source));
		TestTrue(*FString::Printf(TEXT("%s: ApplyEdit under the floor is applied"), *Name), EditManager->ApplyEdit(Under, FVoxelData::Air(), EEditMode::Set));
		TestEqual(*FString::Printf(TEXT("%s: ApplyEdit counts no rejection"), *Name), EditManager->GetLastRejectedEditCount(), 0);
		TestTrue(*FString::Printf(TEXT("%s: ApplyEdit wrote the voxel"), *Name), HasEditAt(*EditManager, Under));

		const int32 Modified = EditManager->ApplyBrushEdit(FVector(1050.0, 1050.0, FloorZ + VoxelSize * 0.5), MakeCubeBrush(), EEditMode::Set);
		TestEqual(*FString::Printf(TEXT("%s: the straddling brush modifies all 125 voxels"), *Name), Modified, 125);
		TestEqual(*FString::Printf(TEXT("%s: the brush counts no rejection"), *Name), EditManager->GetLastRejectedEditCount(), 0);

		TestEqual(*FString::Printf(TEXT("%s: ApplySetVoxelsInChunk takes all three voxels"), *Name),
			EditManager->ApplySetVoxelsInChunk(FIntVector(0, 0, FloorChunkZ), MakeColumnVoxels()), 3);
		TestEqual(*FString::Printf(TEXT("%s: ApplySetVoxelsInChunk counts no rejection"), *Name), EditManager->GetLastRejectedEditCount(), 0);

		FVoxelPreparedChunkSet Straddling;
		UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, MakeColumnVoxels(), Straddling);
		TestTrue(*FString::Printf(TEXT("%s: a prepared set reaching under the floor is moved"), *Name),
			EditManager->WouldMovePreparedSet(FIntVector(3, 0, FloorChunkZ), Straddling, false, Source));
		int32 PreparedRejected = 0;
		TestEqual(*FString::Printf(TEXT("%s: the prepared set takes all three voxels"), *Name),
			ApplyPreparedAsStamp(*EditManager, FIntVector(3, 0, FloorChunkZ), MakeColumnVoxels(), PreparedRejected), 3);
		TestEqual(*FString::Printf(TEXT("%s: the prepared set counts no rejection"), *Name), PreparedRejected, 0);
		TestTrue(*FString::Printf(TEXT("%s: the prepared set wrote under the floor"), *Name),
			HasEditAt(*EditManager, FVector(3 * ChunkSize * VoxelSize + 150.0, 150.0, FloorZ - 50.0)));

		FreeManager(EditManager);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditFloorOffTest, "VoxelWorlds.Edit.Floor.Off",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEditFloorOffTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditValidatorTestUtils;

	UVoxelEditManager* EditManager = MakeManager();
	EditManager->SetEditSource(EEditSource::Player);
	const FVector Deep = AtZ(-10000000.0 + VoxelSize * 0.5);

	TestFalse(TEXT("A manager never given a floor has none"), EditManager->HasWorldFloor());
	TestFalse(TEXT("Nothing is under a floor never given"), EditManager->IsUnderWorldFloor(Deep));
	TestTrue(TEXT("CanEditAt lets a player edit at any Z"), EditManager->CanEditAt(Deep, EEditSource::Player));
	TestTrue(TEXT("A player's ApplyEdit far down is applied"), EditManager->ApplyEdit(Deep, FVoxelData::Air(), EEditMode::Set));
	TestEqual(TEXT("No rejection"), EditManager->GetLastRejectedEditCount(), 0);
	TestEqual(TEXT("A player's brush about the would-be floor modifies all 125 voxels"),
		EditManager->ApplyBrushEdit(FVector(1050.0, 1050.0, FloorZ + VoxelSize * 0.5), MakeCubeBrush(), EEditMode::Set), 125);
	FVoxelPreparedChunkSet Straddling;
	UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, MakeColumnVoxels(), Straddling);
	TestTrue(TEXT("A player's prepared set is moved with no floor and no validator"),
		EditManager->WouldMovePreparedSet(FIntVector(3, 0, FloorChunkZ), Straddling, false, EEditSource::Player));

	// A floor set and cleared refuses nothing again
	EditManager->SetWorldFloor(FloorZ);
	TestFalse(TEXT("With the floor set a player cannot edit under it"), EditManager->CanEditAt(AtZ(FloorZ - 50.0), EEditSource::Player));
	EditManager->ClearWorldFloor();
	TestFalse(TEXT("A cleared floor is gone"), EditManager->HasWorldFloor());
	TestTrue(TEXT("With the floor cleared a player can edit under it"), EditManager->CanEditAt(AtZ(FloorZ - 50.0), EEditSource::Player));

	FreeManager(EditManager);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelEditFloorWithValidatorTest, "VoxelWorlds.Edit.Floor.WithValidator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEditFloorWithValidatorTest::RunTest(const FString& Parameters)
{
	using namespace VoxelEditValidatorTestUtils;

	UVoxelEditManager* EditManager = MakeManager();
	EditManager->SetWorldFloor(FloorZ);
	EditManager->SetEditSource(EEditSource::Player);
	const FVector Under = AtZ(FloorZ - VoxelSize * 0.5);
	const FVector Over = AtZ(FloorZ + VoxelSize * 0.5);

	// A validator that lets everything through (and says so) does not lift the floor
	FAcceptAllValidator AcceptAll;
	EditManager->SetEditValidator(&AcceptAll);
	TestFalse(TEXT("Accept-all: CanEditAt still refuses a player under the floor"), EditManager->CanEditAt(Under, EEditSource::Player));
	TestFalse(TEXT("Accept-all: ApplyEdit under the floor still refused"), EditManager->ApplyEdit(Under, FVoxelData::Air(), EEditMode::Set));
	TestEqual(TEXT("Accept-all: one rejection"), EditManager->GetLastRejectedEditCount(), 1);
	TestTrue(TEXT("Accept-all: ApplyEdit over the floor applied"), EditManager->ApplyEdit(Over, FVoxelData::Air(), EEditMode::Set));
	FVoxelPreparedChunkSet Straddling;
	UVoxelEditManager::PrepareChunkSetVoxels(ChunkSize, MakeColumnVoxels(), Straddling);
	TestFalse(TEXT("Accept-all: the prepared set's fast path does not skip the floor"),
		EditManager->WouldMovePreparedSet(FIntVector(3, 0, FloorChunkZ), Straddling, false, EEditSource::Player));
	TestTrue(TEXT("Accept-all: a System prepared set reaching under the floor is moved"),
		EditManager->WouldMovePreparedSet(FIntVector(3, 0, FloorChunkZ), Straddling, false, EEditSource::System));

	// A validator that vetoes a box over the floor still vetoes there
	const FVector Protected = AtZ(FloorZ + 1050.0);
	FDenyBoxValidator DenyBox(FBox(Protected - FVector(300.0), Protected + FVector(300.0)));
	EditManager->SetEditValidator(&DenyBox);
	TestFalse(TEXT("Deny-box: CanEditAt refuses inside the box over the floor"), EditManager->CanEditAt(Protected, EEditSource::Player));
	TestFalse(TEXT("Deny-box: ApplyEdit inside the box refused"), EditManager->ApplyEdit(Protected, FVoxelData::Air(), EEditMode::Set));
	TestEqual(TEXT("Deny-box: one rejection"), EditManager->GetLastRejectedEditCount(), 1);
	TestTrue(TEXT("Deny-box: ApplyEdit over the floor outside the box applied"),
		EditManager->ApplyEdit(Over + FVector(VoxelSize, 0.0, 0.0), FVoxelData::Air(), EEditMode::Set));
	TestFalse(TEXT("Deny-box: ApplyEdit under the floor outside the box refused"), EditManager->ApplyEdit(Under, FVoxelData::Air(), EEditMode::Set));
	TestTrue(TEXT("Deny-box: CanEditAt lets a System edit inside the box"), EditManager->CanEditAt(Protected, EEditSource::System));

	EditManager->SetEditValidator(nullptr);
	FreeManager(EditManager);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
