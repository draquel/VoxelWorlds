// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Testing/VoxelScatterTestDefinitions.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "Testing/VoxelTestScopedCVar.h"
#include "VoxelBiomeConfiguration.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelChunkManager.h"
#include "VoxelHydrologyConfiguration.h"
#include "VoxelRegionBuilder.h"
#include "VoxelScatterConfiguration.h"
#include "VoxelScatterManager.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// FVoxelRegionBuilder (the demo videos' plan, P2): a block of chunks built outside the streaming holds what the streaming
// draws. The streamed side is the chunk manager on the recording renderer and the scatter manager's spawn cache.
// ---------------------------------------------------------------------------

namespace VoxelRegionBuilderTestUtils
{
	/** An island on the CPU, LOD off, chunks of 32 voxels of 50 uu, biomes, a sea, the steep-face density and three plant types. */
	void ConfigureIsland(VoxelTesting::FTestChunkWorld& W, float ViewDistance)
	{
		W.ConfigureCommon(50.0f, 32, ViewDistance);
		W.Config->WorldMode = EWorldMode::IslandBowl;
		W.Config->WorldOrigin = FVector::ZeroVector;
		W.Config->HeightScale = 2500.0f;
		W.Config->BaseHeight = 600.0f;
		W.Config->IslandRadius = 20000.0f;
		W.Config->IslandFalloffWidth = 5000.0f;
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -300.0f;

		UVoxelBiomeConfiguration* Biomes = NewObject<UVoxelBiomeConfiguration>(W.Config);
		Biomes->InitializeDefaults();
		W.Config->bEnableBiomes = true;
		W.Config->BiomeConfiguration = Biomes;

		UVoxelTerrainShapeConfiguration* Shape = NewObject<UVoxelTerrainShapeConfiguration>(W.Config);
		Shape->Settings.bSlopeCorrectedDensity = true;
		W.Config->TerrainShapeConfiguration = Shape;

		UVoxelScatterConfiguration* Plants = NewObject<UVoxelScatterConfiguration>(W.Config);
		Plants->ScatterDefinitions = VoxelScatterTesting::SmoothDefinitions();
		Plants->SurfacePointSpacing = 100.0f;
		for (FScatterDefinition& Def : Plants->ScatterDefinitions)
		{
			Def.AllowedMaterials.Reset(); // the default biomes' materials are not this test's subject
			Def.SpawnDistance = 0.0f;
		}
		W.Config->ScatterConfiguration = Plants;
		W.Config->bEnableScatter = true;
		W.Config->ScatterRadius = 100000.0f;
	}

	/** A mesh's triangles as sorted text: each its three corners (position to 0.01 uu and colour), starting at the least. */
	TArray<FString> TrianglesOf(const FChunkMeshData& Mesh)
	{
		TArray<FString> Out;
		Out.Reserve(Mesh.Indices.Num() / 3);
		for (int32 i = 0; i + 2 < Mesh.Indices.Num(); i += 3)
		{
			FString Corner[3];
			for (int32 k = 0; k < 3; ++k)
			{
				const int32 V = Mesh.Indices[i + k];
				const FVector3f P = Mesh.Positions[V];
				Corner[k] = FString::Printf(TEXT("%.2f,%.2f,%.2f:%08x"), P.X, P.Y, P.Z, Mesh.Colors[V].ToPackedARGB()).Replace(TEXT("-0.00"), TEXT("0.00"));
			}
			int32 First = Corner[1] < Corner[0] ? 1 : 0;
			First = Corner[2] < Corner[First] ? 2 : First;
			Out.Add(Corner[First] + TEXT(" ") + Corner[(First + 1) % 3] + TEXT(" ") + Corner[(First + 2) % 3]);
		}
		Out.Sort();
		return Out;
	}

	/** The spawn points sorted by type, then place (the streaming adds types in the order their distances came up). */
	TArray<FScatterSpawnPoint> SortedPlants(TArray<FScatterSpawnPoint> Points)
	{
		Points.Sort([](const FScatterSpawnPoint& A, const FScatterSpawnPoint& B)
		{
			return A.ScatterTypeID != B.ScatterTypeID ? A.ScatterTypeID < B.ScatterTypeID
				: A.Position.X != B.Position.X ? A.Position.X < B.Position.X
				: A.Position.Y != B.Position.Y ? A.Position.Y < B.Position.Y : A.Position.Z < B.Position.Z;
		});
		return Points;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRegionMatchesStreamedTest, "VoxelWorlds.Editor.Region.MatchesStreamed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRegionMatchesStreamedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRegionBuilderTestUtils;
	const VoxelTesting::FScopedCVar FarFieldVar(TEXT("voxel.World.FarField"), TEXT("0"));

	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("RegionMatchesStreamed"));
	ConfigureIsland(W, 8000.0f);
	W.StartManager();
	W.SetViewer(W.ViewerOverGround(0.0, 0.0, 300.0f));
	UVoxelScatterManager* Scatter = W.Manager->GetScatterManager();
	if (!TestNotNull(TEXT("The streamed world has a scatter manager"), Scatter))
	{
		return false;
	}
	int32 Idle = 0;
	for (const double Deadline = FPlatformTime::Seconds() + 180.0; Idle < 90 && FPlatformTime::Seconds() < Deadline;)
	{
		W.Tick();
		Idle = W.IsIdle() && Scatter->GetPendingGenerationCount() == 0 ? Idle + 1 : 0;
	}
	if (!TestTrue(TEXT("The streamed world settled"), Idle >= 90))
	{
		return false;
	}

	FVoxelRegionRequest Request;
	Request.Configuration = W.Config;
	Request.Columns = FIntRect(-1, -1, 1, 1);
	FVoxelRegion Region;
	FString Error;
	if (!TestTrue(TEXT("The region builds"), FVoxelRegionBuilder::Build(Request, Region, Error)))
	{
		AddError(Error);
		return false;
	}

	auto InColumns = [&Request](const FIntVector& C) { return Request.Columns.Contains(FIntPoint(C.X, C.Y)); };
	const auto Compare = [&](const TCHAR* Kind, const TMap<FIntVector, FChunkMeshData>& Built, const TMap<FIntVector, FChunkMeshData>& Streamed)
	{
		int32 Same = 0, Triangles = 0;
		for (const auto& Pair : Streamed)
		{
			if (!InColumns(Pair.Key) || !Pair.Value.IsValid())
			{
				continue;
			}
			const FChunkMeshData* Mine = Built.Find(Pair.Key);
			const TArray<FString> Expected = TrianglesOf(Pair.Value);
			const TArray<FString> Actual = Mine ? TrianglesOf(*Mine) : TArray<FString>();
			if (Expected != Actual)
			{
				AddError(FString::Printf(TEXT("%s %s: %d triangles built, %d streamed, not the same"), Kind, *Pair.Key.ToString(), Actual.Num(), Expected.Num()));
				continue;
			}
			++Same;
			Triangles += Expected.Num();
		}
		for (const auto& Pair : Built)
		{
			const FChunkMeshData* Theirs = Streamed.Find(Pair.Key);
			TestTrue(FString::Printf(TEXT("%s %s is streamed too"), Kind, *Pair.Key.ToString()), !Pair.Value.IsValid() || (Theirs && Theirs->IsValid()));
		}
		AddInfo(FString::Printf(TEXT("%s: %d the same, %d triangles"), Kind, Same, Triangles));
		TestTrue(FString::Printf(TEXT("Some %s has triangles"), Kind), Triangles > 0);
	};
	Compare(TEXT("chunk"), Region.Chunks, W.Renderer.ChunkMeshes);
	Compare(TEXT("seam"), Region.Seams, W.Renderer.SeamBuckets);

	int32 Plants = 0;
	for (const auto& Pair : Region.Chunks)
	{
		const FChunkScatterData* Streamed = Scatter->GetChunkScatterData(Pair.Key);
		const TArray<FScatterSpawnPoint> Expected = SortedPlants(Streamed ? Streamed->SpawnPoints : TArray<FScatterSpawnPoint>());
		const TArray<FScatterSpawnPoint>* Mine = Region.Plants.Find(Pair.Key);
		const TArray<FScatterSpawnPoint> Actual = SortedPlants(Mine ? *Mine : TArray<FScatterSpawnPoint>());
		bool bSame = Expected.Num() == Actual.Num();
		for (int32 i = 0; bSame && i < Expected.Num(); ++i)
		{
			bSame = Expected[i].ScatterTypeID == Actual[i].ScatterTypeID && Expected[i].Position.Equals(Actual[i].Position, 0.01)
				&& Expected[i].Scale == Actual[i].Scale && Expected[i].RotationYaw == Actual[i].RotationYaw;
		}
		TestTrue(FString::Printf(TEXT("Chunk %s: %d plants built, %d streamed"), *Pair.Key.ToString(), Actual.Num(), Expected.Num()), bSame);
		Plants += Expected.Num();
	}
	AddInfo(FString::Printf(TEXT("%d plants"), Plants));
	TestTrue(TEXT("Some chunk has plants"), Plants > 0);

	// Leaving a type out by its cull distance leaves the others where they were
	Request.MinPlantCullDistance = 10000.0f; // the grass culls at 8,000
	FVoxelRegion Fewer;
	TestTrue(TEXT("The region builds without the grass"), FVoxelRegionBuilder::Build(Request, Fewer, Error));
	int32 Grass = 0, Others = 0, Kept = 0;
	for (const auto& Pair : Region.Plants)
	{
		for (const FScatterSpawnPoint& P : Pair.Value) { (P.ScatterTypeID == 0 ? Grass : Others)++; }
	}
	for (const auto& Pair : Fewer.Plants)
	{
		for (const FScatterSpawnPoint& P : Pair.Value) { TestTrue(TEXT("No grass"), P.ScatterTypeID != 0); ++Kept; }
	}
	TestTrue(TEXT("There was grass to leave out"), Grass > 0);
	TestEqual(TEXT("The other types are all there"), Kept, Others);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRegionNeighboursTest, "VoxelWorlds.Editor.Region.Neighbours",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRegionNeighboursTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRegionBuilderTestUtils;
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("RegionNeighbours"));
	ConfigureIsland(W, 3000.0f);

	FVoxelRegion Region[3];
	const FIntRect Columns[3] = { FIntRect(0, 0, 2, 2), FIntRect(2, 0, 4, 2), FIntRect(0, 0, 4, 2) };
	for (int32 i = 0; i < 3; ++i)
	{
		FVoxelRegionRequest Request;
		Request.Configuration = W.Config;
		Request.Columns = Columns[i];
		Request.bPlants = false;
		FString Error;
		if (!FVoxelRegionBuilder::Build(Request, Region[i], Error))
		{
			AddError(Error);
			return false;
		}
		TestEqual(TEXT("No plants asked for, none built"), Region[i].Plants.Num(), 0);
		const FChunkMeshData Merged = Region[i].Merge();
		int32 Indices = 0;
		for (const TMap<FIntVector, FChunkMeshData>* Map : { &Region[i].Chunks, &Region[i].Seams })
		{
			for (const auto& Pair : *Map) { Indices += Pair.Value.Indices.Num(); }
		}
		TestEqual(TEXT("Every triangle is merged"), Merged.Indices.Num(), Indices);
		TestEqual(TEXT("The origin is the first column's corner"), Region[i].Origin, FVector(Columns[i].Min.X * 1600.0, 0.0, 0.0));
		// The ground reaches from side to side: the interior and the seams end within a voxel of the region's sides
		const FBox3f Box(Merged.Positions);
		TestTrue(TEXT("The merged mesh spans the region"), Box.Min.X < 100.0f && Box.Min.Y < 100.0f && Box.Min.X >= 0.0f
			&& Box.Max.X > Columns[i].Width() * 1600.0f - 50.0f && Box.Max.X < Columns[i].Width() * 1600.0f + 100.0f);
		TestEqual(TEXT("A blend for each vertex"), Merged.MaterialBlends.Num(), Merged.Positions.Num());

		double Low = UE_BIG_NUMBER, High = -UE_BIG_NUMBER;
		for (const FVector3f& P : Merged.Positions)
		{
			Low = FMath::Min(Low, P.Z + Region[i].Origin.Z);
			High = FMath::Max(High, P.Z + Region[i].Origin.Z);
		}
		TestTrue(TEXT("Ground is the lowest and the highest vertex"), FMath::IsNearlyEqual(Region[i].Ground.Min, Low, 0.1) && FMath::IsNearlyEqual(Region[i].Ground.Max, High, 0.1));
	}
	const auto Compare = [this](const TCHAR* Kind, const TMap<FIntVector, FChunkMeshData>& A, const TMap<FIntVector, FChunkMeshData>& B, const TMap<FIntVector, FChunkMeshData>& Whole)
	{
		int32 Triangles = 0;
		for (const auto& Pair : Whole)
		{
			const FChunkMeshData* Half = A.Contains(Pair.Key) ? A.Find(Pair.Key) : B.Find(Pair.Key);
			const TArray<FString> Expected = TrianglesOf(Pair.Value);
			TestTrue(FString::Printf(TEXT("%s %s is the same"), Kind, *Pair.Key.ToString()), (Half ? TrianglesOf(*Half) : TArray<FString>()) == Expected);
			Triangles += Expected.Num();
		}
		TestTrue(TEXT("There is something to compare"), Triangles > 0);
	};
	Compare(TEXT("chunk"), Region[0].Chunks, Region[1].Chunks, Region[2].Chunks);
	Compare(TEXT("seam"), Region[0].Seams, Region[1].Seams, Region[2].Seams);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRegionRefusesTest, "VoxelWorlds.Editor.Region.Refuses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRegionRefusesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRegionBuilderTestUtils;
	const auto Refused = [this](const TCHAR* Setting, TFunctionRef<void(UVoxelWorldConfiguration&)> Change)
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("RegionRefuses"));
		ConfigureIsland(W, 3000.0f);
		Change(*W.Config);
		FVoxelRegionRequest Request;
		Request.Configuration = W.Config;
		Request.Columns = FIntRect(0, 0, 1, 1);
		FVoxelRegion Region;
		FString Error;
		const bool bBuilt = FVoxelRegionBuilder::Build(Request, Region, Error);
		TestFalse(FString::Printf(TEXT("%s is refused"), Setting), bBuilt);
		TestTrue(FString::Printf(TEXT("The error names %s: %s"), Setting, *Error), Error.Contains(Setting));
		TestEqual(TEXT("Nothing is built"), Region.Chunks.Num(), 0);
	};
	Refused(TEXT("WorldMode"), [](UVoxelWorldConfiguration& C) { C.WorldMode = EWorldMode::SphericalPlanet; });
	Refused(TEXT("MeshingMode"), [](UVoxelWorldConfiguration& C) { C.MeshingMode = EMeshingMode::Cubic; });
	Refused(TEXT("bEnableCaves"), [](UVoxelWorldConfiguration& C) { C.bEnableCaves = true; });
	Refused(TEXT("HydrologyConfiguration"), [](UVoxelWorldConfiguration& C) { C.HydrologyConfiguration = NewObject<UVoxelHydrologyConfiguration>(&C); });
	Refused(TEXT("Relief3D"), [](UVoxelWorldConfiguration& C) { C.TerrainShapeConfiguration->Settings.Relief3D.bEnabled = true; });
	// Ground far taller than the five height samples a column's layers are chosen by can see: named, not cut off
	Refused(TEXT("chunk"), [](UVoxelWorldConfiguration& C) { C.HeightScale = 40000.0f; C.NoiseParams.Frequency = 0.0023f; C.NoiseParams.Octaves = 1; });

	FVoxelRegionRequest Request;
	Request.Columns = FIntRect(0, 0, 1, 1);
	FVoxelRegion Region;
	FString Error;
	TestFalse(TEXT("No configuration is refused"), FVoxelRegionBuilder::Build(Request, Region, Error));
	TestTrue(TEXT("The error says so"), Error.Contains(TEXT("Configuration")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
