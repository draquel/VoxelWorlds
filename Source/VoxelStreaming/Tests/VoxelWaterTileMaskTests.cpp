// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "Materials/Material.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelChunkManager.h"
#include "VoxelData.h"
#include "VoxelEditManager.h"
#include "VoxelEditTypes.h"
#include "VoxelMaterialRegistry.h"
#include "VoxelWaterPropagation.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// F3: at every mesh submit of a chunk under its water tile's level the game thread scanned the chunk's whole voxel array
// for the tile's column mask (UVoxelChunkManager::UpdateWaterTileContribution, scope VoxelWater_TileMask). The mask is now
// built with the chunk's face summary on the generation's worker, kept up to date by the pull's flood, and read at the
// submit (voxel.Water.TileMaskFromSummary 1, the default); a chunk with edits scans its edit-merged voxels as before.
//
// - Streaming.Water.TileMaskFromSummary: the small plane under a sea at 2,900 over caves left dry by generation (the pulls
//   flood them: a cave's water, which no column counts), with the water tiles on, streamed with the cvar 0 and with 1 (and
//   voxel.Water.FaceSummaryVerify 1: every mask from a summary also scanned and compared), then a shaft dug from the
//   seabed down into the rock two chunk layers under it, which the sea floods through the edit layer. In both runs, before
//   and after the dig: the same chunks loaded, every chunk's contribution to its tile's mask the same, column for column,
//   and every tile's mesh the same. With 1 masks come from the summaries and none differs from its scan; with 0 none does.
//   The shaft's bottom chunk (edited, its generated voxels all rock) contributes its flooded column in both runs: it was
//   scanned, since its summary knows nothing of the edit layer.
// ---------------------------------------------------------------------------

namespace VoxelWaterTileMaskTestUtils
{
	/** What one run left: the loaded chunks, each chunk's column mask as its tile holds it, each tile's mesh. */
	struct FTileRun
	{
		TArray<FIntVector> Loaded;
		/** Per chunk with a contribution, its wet columns (X + Y * ChunkSize). */
		TMap<FIntVector, TArray<bool>> Masks;
		/** Per tile, a CRC of its mesh's positions and indices. */
		TMap<FIntVector2, uint32> TileMeshes;
		/** The chunk layers the shaft's voxel column is wet in, after the dig. */
		TArray<int32> ShaftLayers;
	};

	struct FRunResult
	{
		FTileRun Before;
		FTileRun After;
		UVoxelChunkManager::FWaterPullStats StatsBefore;
		UVoxelChunkManager::FWaterPullStats StatsAfter;
		int64 FlaggedAfterDig = 0;
	};

	/** Tick until streaming, the edit-driven water and the second pulls are idle for 90 ticks, then mesh the dirty tiles. */
	bool SettleAll(VoxelTesting::FTestChunkWorld& W)
	{
		if (!W.Settle())
		{
			return false;
		}
		const UVoxelWaterPropagation* Water = W.Manager->GetWaterPropagation();
		int32 Idle = 0;
		for (int32 Tick = 0; Tick < 3000 && Idle < 90; ++Tick)
		{
			W.Manager->TickComponent(1.0f / 60.0f, LEVELTICK_All, nullptr);
			const bool bIdle = W.IsIdle() && W.Manager->GetWaterRepullStats().Pending == 0 && (!Water || !Water->HasPendingWork());
			Idle = bIdle ? Idle + 1 : 0;
			FPlatformProcess::Sleep(0.001f);
		}
		return Idle >= 90;
	}

	/** A player's sphere brush at full strength (Subtract digs). */
	void Dig(VoxelTesting::FTestChunkWorld& W, const FVector& Center, float RadiusVoxels)
	{
		UVoxelEditManager* Edits = W.Manager->GetEditManager();
		const EEditSource Previous = Edits->GetEditSource();
		Edits->SetEditSource(EEditSource::Player);
		FVoxelBrushParams Params;
		Params.Shape = EVoxelBrushShape::Sphere;
		Params.Radius = RadiusVoxels * W.Config->VoxelSize;
		Params.Strength = 1.0f;
		Params.FalloffType = EVoxelBrushFalloff::Sharp;
		Params.DensityDelta = 255;
		Params.MaterialID = EVoxelMaterial::Stone;
		Edits->ApplyBrushEdit(Center, Params, EEditMode::Subtract);
		Edits->SetEditSource(Previous);
	}

	/** The seabed's height under (X, Y): the first solid edit-merged voxel down from Top. */
	double SeabedZ(VoxelTesting::FTestChunkWorld& W, double X, double Y, double Top)
	{
		for (double Z = Top; Z > Top - 6000.0; Z -= W.Config->VoxelSize)
		{
			if (W.Manager->GetVoxelAt(FVector(X, Y, Z)).IsSolid())
			{
				return Z;
			}
		}
		return Top - 6000.0;
	}

	/** The voxel column (X, Y)'s wet chunk layers, from its tile (none when the column has no tile). */
	TArray<int32> ColumnLayers(VoxelTesting::FTestChunkWorld& W, double X, double Y)
	{
		TArray<int32> Layers;
		W.Manager->GetWaterTileColumn(FVector(X, Y, 0.0), Layers);
		return Layers;
	}

	/** Every loaded chunk column's voxel columns, read back from the tiles into each chunk's mask; the tiles' meshes. */
	FTileRun Read(VoxelTesting::FTestChunkWorld& W, const FVector2D& Shaft)
	{
		FTileRun Out;
		const int32 CS = W.Config->ChunkSize;
		const double VS = W.Config->VoxelSize;
		W.Manager->GetLoadedChunks(Out.Loaded);
		Out.Loaded.Sort([](const FIntVector& A, const FIntVector& B)
		{
			return A.X != B.X ? A.X < B.X : (A.Y != B.Y ? A.Y < B.Y : A.Z < B.Z);
		});
		TSet<FIntVector2> Columns;
		for (const FIntVector& Coord : Out.Loaded)
		{
			Columns.Add(FIntVector2(Coord.X, Coord.Y));
		}
		TArray<int32> Layers;
		for (const FIntVector2& Column : Columns)
		{
			for (int32 Y = 0; Y < CS; ++Y)
			{
				for (int32 X = 0; X < CS; ++X)
				{
					const FVector At = W.Config->WorldOrigin + FVector((Column.X * CS + X + 0.5) * VS, (Column.Y * CS + Y + 0.5) * VS, 0.0);
					if (!W.Manager->GetWaterTileColumn(At, Layers))
					{
						continue;
					}
					for (const int32 Z : Layers)
					{
						TArray<bool>& Mask = Out.Masks.FindOrAdd(FIntVector(Column.X, Column.Y, Z));
						if (Mask.Num() == 0)
						{
							Mask.Init(false, CS * CS);
						}
						Mask[X + Y * CS] = true;
					}
				}
			}
		}
		for (const TPair<FIntVector2, FChunkMeshData>& Tile : W.Renderer.WaterTiles)
		{
			uint32 Crc = FCrc::MemCrc32(Tile.Value.Positions.GetData(), Tile.Value.Positions.Num() * Tile.Value.Positions.GetTypeSize());
			Crc = FCrc::MemCrc32(Tile.Value.Indices.GetData(), Tile.Value.Indices.Num() * Tile.Value.Indices.GetTypeSize(), Crc);
			Out.TileMeshes.Add(Tile.Key, Crc);
		}
		Out.ShaftLayers = ColumnLayers(W, Shaft.X, Shaft.Y);
		return Out;
	}

	/** Stream the sea over caves with the cvar at FromSummary, read its tiles, dig the shaft, read them again. */
	FRunResult StreamTiles(FAutomationTestBase& Test, int32 FromSummary, UVoxelCaveConfiguration* Caves, const FVector2D& Shaft, double ShaftBottomZ)
	{
		const VoxelTesting::FScopedCVar FromSummaryCVar(TEXT("voxel.Water.TileMaskFromSummary"), FromSummary);
		const VoxelTesting::FScopedCVar Verify(TEXT("voxel.Water.FaceSummaryVerify"), FromSummary);
		FRunResult Out;
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("WaterTileMaskFromSummary"));
		W.ConfigureSmallPlane();
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = 2900.0f;
		W.Config->bEnableCaves = true;
		W.Config->CaveConfiguration = Caves;
		W.Config->WaterMeshMaterial = UMaterial::GetDefaultMaterial(MD_Surface); // the water tiles run with a material
		W.StartManager();
		W.SetViewer(FVector(0.0, 0.0, -1200.0));
		Test.TestTrue(*FString::Printf(TEXT("cvar %d: the pipeline settled"), FromSummary), SettleAll(W));
		Out.Before = Read(W, Shaft);
		Out.StatsBefore = W.Manager->GetWaterPullStats();

		// The shaft: spheres from the seabed down to ShaftBottomZ, opening the rock under the sea to it.
		const double Top = W.Config->WaterLevel - 100.0;
		for (double Z = SeabedZ(W, Shaft.X, Shaft.Y, Top) + W.Config->VoxelSize; Z >= ShaftBottomZ; Z -= 100.0)
		{
			Dig(W, FVector(Shaft.X, Shaft.Y, Z), 3.0f);
		}
		Test.TestTrue(*FString::Printf(TEXT("cvar %d: settles after the dig"), FromSummary), SettleAll(W));
		Out.After = Read(W, Shaft);
		Out.StatsAfter = W.Manager->GetWaterPullStats();
		Out.FlaggedAfterDig = W.Manager->GetVoxelAt(FVector(Shaft.X, Shaft.Y, ShaftBottomZ + 50.0)).HasWaterFlag() ? 1 : 0;
		W.Stop();
		return Out;
	}

	/** The two runs' tiles the same: loaded chunks, every chunk's mask, every tile's mesh. */
	void CompareRuns(FAutomationTestBase& Test, const FString& What, const FTileRun& Off, const FTileRun& On)
	{
		Test.TestTrue(*FString::Printf(TEXT("%s: the same chunks loaded"), *What), Off.Loaded == On.Loaded);
		int32 Differ = 0;
		for (const TPair<FIntVector, TArray<bool>>& Pair : Off.Masks)
		{
			const TArray<bool>* Other = On.Masks.Find(Pair.Key);
			if (!Other || *Other != Pair.Value)
			{
				if (++Differ <= 4)
				{
					Test.AddError(FString::Printf(TEXT("%s: chunk %s's mask differs (or is missing) with the summaries"), *What, *Pair.Key.ToString()));
				}
			}
		}
		Test.TestEqual(*FString::Printf(TEXT("%s: the same chunks contribute"), *What), On.Masks.Num(), Off.Masks.Num());
		Test.TestEqual(*FString::Printf(TEXT("%s: no chunk's mask differs"), *What), Differ, 0);
		int32 MeshesDiffer = 0;
		for (const TPair<FIntVector2, uint32>& Pair : Off.TileMeshes)
		{
			const uint32* Other = On.TileMeshes.Find(Pair.Key);
			MeshesDiffer += (!Other || *Other != Pair.Value) ? 1 : 0;
		}
		Test.TestEqual(*FString::Printf(TEXT("%s: the same tiles meshed"), *What), On.TileMeshes.Num(), Off.TileMeshes.Num());
		Test.TestEqual(*FString::Printf(TEXT("%s: no tile's mesh differs"), *What), MeshesDiffer, 0);
		Test.TestTrue(*FString::Printf(TEXT("%s: tiles meshed (non-vacuous)"), *What), Off.TileMeshes.Num() > 4 && Off.Masks.Num() > 4);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelWaterTileMaskFromSummaryTest,
	"VoxelWorlds.Streaming.Water.TileMaskFromSummary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterTileMaskFromSummaryTest::RunTest(const FString& Parameters)
{
	using namespace VoxelWaterTileMaskTestUtils;
	// The default cave layers with no depth kept under the water: generation leaves the caves dry under the sea and the
	// pulls flood them (a cave's water: underground-flagged, in no column).
	UVoxelCaveConfiguration* Caves = NewObject<UVoxelCaveConfiguration>();
	Caves->AddToRoot();
	Caves->bEnableCaves = true;
	Caves->UnderwaterMinDepth = 0.0f;
	// Mid-chunk (chunks of 1,600 uu), down into the chunk layer from -3,200 to -1,600: rock under the seabed (the terrain
	// lies within +-800).
	const FVector2D Shaft(800.0, 800.0);
	const double ShaftBottomZ = -2400.0;
	const int32 ShaftLayer = -2;
	const FRunResult Off = StreamTiles(*this, 0, Caves, Shaft, ShaftBottomZ);
	const FRunResult On = StreamTiles(*this, 1, Caves, Shaft, ShaftBottomZ);
	Caves->RemoveFromRoot();

	CompareRuns(*this, TEXT("streamed"), Off.Before, On.Before);
	CompareRuns(*this, TEXT("after the dig"), Off.After, On.After);

	const UVoxelChunkManager::FWaterPullStats& P0 = Off.StatsAfter;
	const UVoxelChunkManager::FWaterPullStats& P1 = On.StatsAfter;
	AddInfo(FString::Printf(TEXT("cvar 0: %lld masks scanned, %lld from summaries; cvar 1: %lld scanned, %lld from summaries (%lld before the dig), %lld verified, %lld differed; %d chunks contribute, %d tiles; the shaft's column wet in layers [%s] (cvar 0) and [%s] (cvar 1)"),
		P0.TileMasksScanned, P0.TileMasksFromSummary, P1.TileMasksScanned, P1.TileMasksFromSummary, On.StatsBefore.TileMasksFromSummary,
		P1.TileMasksVerified, P1.TileMaskVerifyMismatches, On.After.Masks.Num(), On.After.TileMeshes.Num(),
		*FString::JoinBy(Off.After.ShaftLayers, TEXT(", "), [](int32 Z) { return FString::FromInt(Z); }),
		*FString::JoinBy(On.After.ShaftLayers, TEXT(", "), [](int32 Z) { return FString::FromInt(Z); })));

	TestTrue(TEXT("cvar 1: masks come from the summaries"), P1.TileMasksFromSummary > 0);
	TestTrue(TEXT("cvar 1: the masks from the summaries were verified"), P1.TileMasksVerified > 0);
	TestEqual(TEXT("cvar 1: no mask from a summary differs from its scan"), P1.TileMaskVerifyMismatches, static_cast<int64>(0));
	TestEqual(TEXT("cvar 0: no mask from a summary"), P0.TileMasksFromSummary, static_cast<int64>(0));
	TestTrue(TEXT("cvar 0: the masks scanned"), P0.TileMasksScanned > 0);
	TestTrue(TEXT("the pulls flooded (the update of a summary's mask at a flood ran)"), P1.Seeds > 0);

	// The edited chunks scanned: the shaft's bottom chunk's generated voxels are rock, its water only in the edit layer.
	TestTrue(TEXT("cvar 0: the shaft's bottom is flooded"), Off.FlaggedAfterDig > 0);
	TestTrue(TEXT("cvar 1: the shaft's bottom is flooded"), On.FlaggedAfterDig > 0);
	TestTrue(TEXT("cvar 0: the shaft's bottom chunk contributes its column (scanned)"), Off.After.ShaftLayers.Contains(ShaftLayer));
	TestTrue(TEXT("cvar 1: the shaft's bottom chunk contributes its column (scanned, not from its summary)"), On.After.ShaftLayers.Contains(ShaftLayer));
	TestFalse(TEXT("before the dig the shaft's bottom chunk was dry (non-vacuous)"), On.Before.ShaftLayers.Contains(ShaftLayer));
	TestTrue(TEXT("cvar 1: the dig's re-meshes scanned"), P1.TileMasksScanned > On.StatsBefore.TileMasksScanned);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
