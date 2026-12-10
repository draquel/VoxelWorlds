// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Testing/VoxelTestChunkWorld.h"
#include "VoxelChunkManager.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWaterLevels.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelCPUNoiseGenerator.h"
#include "IVoxelWorldMode.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// Streaming.Relief3D.ReaderWaterNearLake: a reader of a chunk's generated voxels (scatter's extraction) is handed the
// water levels UVoxelChunkManager::GatherWaterLevelsForChunkReader gathers over the chunk's box; on a world with the 3D
// relief it weighs a column's amplitude with the bodies in it (FVoxelRelief3D::KeepAt), as the chunk's generation
// request did with the bodies within the relief's water margin of the chunk. A lake 300 to 600 uu outside a chunk: the
// reader's amplitude bound at each column of the chunk and of the neighbour's two columns past its face is the
// generated column's amplitude, and the reader's voxels within the band are the generated chunks' (within 2 steps,
// 99 %). Control: the reader with the sea alone (the lake left out) disagrees beside the lake. A world without the
// relief gathers over the chunk's box grown by two voxels, as before the relief, and does not see the lake.
// ---------------------------------------------------------------------------

namespace VoxelReliefReaderWaterTest
{
	/** The chunk size and voxel size of FTestChunkWorld::ConfigureSmallPlane, the margin and the lake's offset from the chunk */
	constexpr double LakeGap = 300.0;
	constexpr double LakeWidth = 300.0;
	constexpr float Margin = 800.0f;

	/** A plane with a sea far under its land, and with the 3D relief when bRelief (no mask, no slope weight, no sea term) */
	void Configure(VoxelTesting::FTestChunkWorld& W, bool bRelief)
	{
		W.ConfigureSmallPlane();
		W.Config->bEnableWaterLevel = true;
		W.Config->WaterLevel = -3000.0f;
		if (bRelief)
		{
			UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>(W.Config);
			FVoxelRelief3DSettings& S = Asset->Settings.Relief3D;
			S.bEnabled = true;
			S.Amplitude = 300.0f;
			S.Wavelength = 1000.0f;
			S.Octaves = 2;
			S.Bias = 0.0f;
			S.bRegionMask = false;
			S.bSlopeWeight = false;
			S.MinSlopeWeight = 0.25f;
			S.bSuppressUnderSea = false;
			S.WaterMargin = Margin;
			W.Config->TerrainShapeConfiguration = Asset;
		}
	}

	/** A chunk's world box, as the scatter manager hands it to its water gatherer */
	FBox ChunkBox(const UVoxelWorldConfiguration& Config, const FIntVector& Coord)
	{
		const double Size = Config.GetChunkWorldSize();
		const FVector Min = Config.WorldOrigin + FVector(Coord) * Size;
		return FBox(Min, Min + FVector(Size));
	}

	/** A lake LakeGap past the chunk's +X face, LakeWidth wide and the chunk's length in Y, 100 over the ground there */
	void AddLake(UVoxelChunkManager& Manager, const FBox& Box)
	{
		const double Cell = 100.0;
		const FIntPoint Cells(FMath::RoundToInt32(LakeWidth / Cell), FMath::RoundToInt32((Box.Max.Y - Box.Min.Y) / Cell));
		const FVector Centre(Box.Max.X + LakeGap + 0.5 * LakeWidth, 0.5 * (Box.Min.Y + Box.Max.Y), 0.0);
		const double Level = Manager.GetGeneratedSurfacePoint(Centre).Z + 100.0;
		const TSharedRef<const FVoxelWaterLake> Lake = FVoxelWaterLake::Make(FVector2D(Box.Max.X + LakeGap, Box.Min.Y), Cell, Cells,
			TBitArray<>(true, Cells.X * Cells.Y));
		Manager.AddWaterBody(FVoxelWaterBody::MakeLake(21, Level, Lake, Manager.GetWaterLevels().GetFrame(), 400.0));
	}

	/** What the comparison counts, for one reader's water */
	struct FCounts
	{
		int32 Columns = 0;
		int32 ColumnsBesideLake = 0;
		int32 BoundDiffers = 0;
		float WorstBound = 0.0f;
		int64 Compared = 0;
		int64 Close = 0;
		int64 PastFaceCompared = 0;
		int64 PastFaceClose = 0;
	};

	/** Whether a reader's water holds the lake */
	bool HoldsLake(const FVoxelWaterLevels& Water)
	{
		return Water.GetBodies().ContainsByPredicate([](const FVoxelWaterBody& Body) { return Body.Id == 21; });
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefReaderWaterNearLakeTest,
	"VoxelWorlds.Streaming.Relief3D.ReaderWaterNearLake",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefReaderWaterNearLakeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefReaderWaterTest;

	// ---- A world without the relief: the reader's gather is the chunk's box grown by two voxels, as before the relief.
	{
		VoxelTesting::FTestChunkWorld W;
		W.Create(TEXT("VoxelReliefReaderWaterOffWorld"));
		Configure(W, false);
		W.StartManager();
		const FBox Box = ChunkBox(*W.Config, FIntVector(0, 0, 0));
		AddLake(*W.Manager, Box);
		const FVoxelWaterLevels Reader = W.Manager->GatherWaterLevelsForChunkReader(Box);
		const FVoxelWaterLevels TwoVoxels = W.Manager->GatherWaterLevels(Box.ExpandBy(2.0 * W.Config->VoxelSize), EVoxelConditioningGather::Complete);
		TestNull(TEXT("off: the world mode has no relief"), W.Manager->GetWorldMode() ? W.Manager->GetWorldMode()->GetRelief3D() : nullptr);
		TestTrue(TEXT("off: the reader's gather is over the chunk's box grown by two voxels"), Reader.GetBounds().Equals(TwoVoxels.GetBounds()));
		TestFalse(TEXT("off: a lake 300 uu past the face is not in it"), HoldsLake(Reader));
		W.Stop();
	}

	// ---- The world with the relief.
	VoxelTesting::FTestChunkWorld W;
	W.Create(TEXT("VoxelReliefReaderWaterWorld"));
	Configure(W, true);
	W.StartManager();
	UVoxelChunkManager& Manager = *W.Manager;
	const IVoxelWorldMode* Mode = Manager.GetWorldMode();
	const FVoxelRelief3DParams* Relief = Mode ? Mode->GetRelief3D() : nullptr;
	if (!TestNotNull(TEXT("the world mode has the relief"), Relief))
	{
		return false;
	}
	const int32 N = W.Config->ChunkSize;
	const float VoxelSize = W.Config->VoxelSize;
	const double ChunkWorldSize = W.Config->GetChunkWorldSize();

	// The chunk C (0, 0, Zc), Zc the layer the ground crosses at C's +X face, and its +X neighbour; the lake past C's face
	const double FaceHeight = Manager.GetGeneratedSurfacePoint(FVector(ChunkWorldSize, 0.5 * ChunkWorldSize, 0.0)).Z;
	const int32 LayerZ = FMath::FloorToInt32(FaceHeight / ChunkWorldSize);
	AddLake(Manager, ChunkBox(*W.Config, FIntVector(0, 0, LayerZ)));

	const FVoxelWaterLevels SeaAlone = Manager.GetWaterLevels();
	FCounts Reader;
	FCounts Control;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	bool bGenerated = true;
	bool bRequestHoldsLake = false;
	bool bReaderHoldsLake = true;
	const double ReachBelow = Relief->ReachBelow() + 4.0 * VoxelSize;
	const double ReachAbove = Relief->ReachAbove() + 4.0 * VoxelSize;
	for (int32 CZ = LayerZ - 1; CZ <= LayerZ + 1; ++CZ)
	{
		const FIntVector Coord(0, 0, CZ);
		const FIntVector Neighbour(1, 0, CZ);
		// The water scatter's extraction of C is handed
		const FVoxelWaterLevels ReaderWater = Manager.GatherWaterLevelsForChunkReader(ChunkBox(*W.Config, Coord));
		bReaderHoldsLake &= HoldsLake(ReaderWater);

		FVoxelNoiseGenerationRequest Requests[2];
		Manager.GetGenerationRequestForChunk(Coord, Requests[0]);
		Manager.GetGenerationRequestForChunk(Neighbour, Requests[1]);
		bRequestHoldsLake |= Requests[0].WaterBodies.IsValid() && HoldsLake(*Requests[0].WaterBodies);
		TArray<FVoxelData> Voxels[2];
		FVoxelColumnHeights Columns[2];
		for (int32 Index = 0; Index < 2; ++Index)
		{
			bGenerated &= Generator.GenerateChunkCPU(Requests[Index], Voxels[Index]);
			FVoxelColumnHeights::Build(Requests[Index], *Mode, FVoxelBiomeSnapshot::FromConfig(Requests[Index].BiomeConfiguration), Columns[Index]);
			bGenerated &= Voxels[Index].Num() == N * N * N && Columns[Index].ReliefAmplitudes.Num() == N * N && Columns[Index].Heights.Num() == N * N;
		}
		if (!bGenerated)
		{
			break;
		}

		// C's columns from the middle of the chunk to its +X face, and the neighbour's two columns past the face (the
		// voxels an extraction of C reads there)
		for (int32 Index = 0; Index < 2; ++Index)
		{
			const FVoxelNoiseGenerationRequest& Request = Requests[Index];
			const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
			const int32 FirstX = Index == 0 ? N / 2 : 0;
			const int32 LastX = Index == 0 ? N - 1 : 1;
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = FirstX; X <= LastX; ++X)
				{
					const int32 Column = X + Y * N;
					const FVector P = ChunkWorldPos + FVector(X * VoxelSize, Y * VoxelSize, 0.0);
					const float Amplitude = Columns[Index].ReliefAmplitudes[Column];
					const double Height = Columns[Index].Heights[Column];
					const float Tolerance = 1e-4f * Relief->Amplitude + 1.0f;
					for (int32 Pass = 0; Pass < 2; ++Pass)
					{
						FCounts& C = Pass == 0 ? Reader : Control;
						const FVoxelWaterLevels& Water = Pass == 0 ? ReaderWater : SeaAlone;
						if (CZ == LayerZ)
						{
							const float Bound = FVoxelRelief3D::AmplitudeBoundAt(*Mode, P.X, P.Y, &Request.Conditioning, Water);
							++C.Columns;
							C.ColumnsBesideLake += Amplitude < Relief->Amplitude - Tolerance ? 1 : 0;
							C.BoundDiffers += FMath::Abs(Bound - Amplitude) > Tolerance ? 1 : 0;
							C.WorstBound = FMath::Max(C.WorstBound, FMath::Abs(Bound - Amplitude));
						}
						for (int32 Z = 0; Z < N; ++Z)
						{
							const FVector WorldPos = ChunkWorldPos + FVector(X * VoxelSize, Y * VoxelSize, Z * VoxelSize);
							if (WorldPos.Z < Height - ReachBelow || WorldPos.Z > Height + ReachAbove)
							{
								continue;
							}
							const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(*Mode, WorldPos, VoxelSize, Request.NoiseParams,
								&Request.Conditioning, nullptr, Water, false, 0);
							const bool bClose = FMath::Abs(static_cast<int32>(Read.Density) - static_cast<int32>(Voxels[Index][Column + Z * N * N].Density)) <= 2;
							(Index == 0 ? C.Compared : C.PastFaceCompared) += 1;
							(Index == 0 ? C.Close : C.PastFaceClose) += bClose ? 1 : 0;
						}
					}
				}
			}
		}
	}
	Generator.Shutdown();

	AddInfo(FString::Printf(TEXT("layer %d; columns %d, %d of them beside the lake (amplitude under the setting's); the reader's bound differs from the column's amplitude on %d (worst %g uu); voxels within 2 steps: %lld of %lld in the chunk, %lld of %lld past its face"),
		LayerZ, Reader.Columns, Reader.ColumnsBesideLake, Reader.BoundDiffers, Reader.WorstBound, Reader.Close, Reader.Compared, Reader.PastFaceClose, Reader.PastFaceCompared));
	AddInfo(FString::Printf(TEXT("control (the sea alone): the bound differs on %d columns (worst %g uu); voxels within 2 steps: %lld of %lld in the chunk, %lld of %lld past its face"),
		Control.BoundDiffers, Control.WorstBound, Control.Close, Control.Compared, Control.PastFaceClose, Control.PastFaceCompared));

	TestTrue(TEXT("the chunks generate"), bGenerated);
	TestTrue(TEXT("the chunk's generation request holds the lake (its box grown by the water margin)"), bRequestHoldsLake);
	TestTrue(FString::Printf(TEXT("at least 64 columns beside the lake have a lowered amplitude (%d)"), Reader.ColumnsBesideLake), Reader.ColumnsBesideLake >= 64);
	TestTrue(TEXT("the reader's water holds the lake"), bReaderHoldsLake);
	TestEqual(TEXT("the reader's amplitude bound is each column's amplitude, in the chunk and past its face"), Reader.BoundDiffers, 0);
	TestTrue(FString::Printf(TEXT("voxels compared in the chunk (%lld)"), Reader.Compared), Reader.Compared > 2000);
	TestTrue(FString::Printf(TEXT("voxels compared past the face (%lld)"), Reader.PastFaceCompared), Reader.PastFaceCompared > 200);
	TestTrue(TEXT("the reader's voxels are the chunk's (within 2 steps, 99 %)"), Reader.Close * 100 >= Reader.Compared * 99);
	TestTrue(TEXT("the reader's voxels past the face are the neighbour's (within 2 steps, 99 %)"), Reader.PastFaceClose * 100 >= Reader.PastFaceCompared * 99);
	// Control: without the lake the reader weighs the columns beside it with 1
	TestTrue(FString::Printf(TEXT("control: with the sea alone the bound differs beside the lake (%d columns)"), Control.BoundDiffers),
		Control.BoundDiffers >= Reader.ColumnsBesideLake && Control.BoundDiffers > 0);
	TestTrue(FString::Printf(TEXT("control: with the sea alone at least 200 voxels differ (%lld)"), (Control.Compared - Control.Close) + (Control.PastFaceCompared - Control.PastFaceClose)),
		(Control.Compared - Control.Close) + (Control.PastFaceCompared - Control.PastFaceClose) >= 200);
	W.Stop();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
