// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelRelief3D.h"
#include "VoxelNoiseTypes.h"
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "VoxelWaterLevels.h"
#include "VoxelSeaSurface.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelCPUNoiseGenerator.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The 3D relief's top on a column, computed without any chunk (FVoxelSurfaceQuery::GetReliefTop) and the column's
// amplitude it reads (FVoxelSurfaceQuery::GetReliefColumnAmplitude). On the relief plane (MakeReliefPlane: amplitude
// 1800, the region mask off, the slope weight off) unless said.
//
// - Generation.Relief3D.Top.ZeroAmplitudeIsHeight: on a world with no relief, and on the relief plane inside a flatten
//   zone, inside a lake and outside a region mask, the top is the generated height bit for bit, the amplitude 0 and the
//   normal the generated height's central-difference normal (within 1e-4).
// - Generation.Relief3D.Top.ColumnAmplitude: at 2,048 columns with the slope weight off and on, GetReliefColumnAmplitude
//   (and the height it reports) is GetReliefTop's, and within 1e-4 of the amplitude and 1 uu of the chunk's column table
//   (FVoxelColumnHeights::ReliefAmplitudes); 0 on a world with no relief.
// - Generation.Relief3D.Top.MatchesChunk: over the CPU chunks X, Y 0..1 and every layer the band reaches, the topmost
//   solid-to-air crossing of each column's densities against GetReliefTop: within half a voxel on 99.5 % of the
//   columns, within one voxel on all; the columns with more than one crossing (roofed: the slope weight off and the
//   amplitude 1800 make them) must exist.
// - Generation.Relief3D.Top.InsideItsCell: on MatchesChunk's chunks, no column's top lies under the grid Z of the chunk's
//   topmost solid voxel by less than a fiftieth of a voxel (more than 0.01 uu): the interpolation in the last bracket is
//   clamped to it, so a voxel solid by the density's rounding with its field a hair under 0 keeps the top at its Z.
// - Generation.Relief3D.Top.FarOriginAndVoxelSize: the same comparison on one chunk column at the grid origin
//   (1,000,037.5, -1,999,887.5) at voxel sizes 75 and 100, with the origin's Z at 0 and at 37.5 (not on either grid),
//   passed to GetReliefTop as GridOriginZ.
// - Generation.Relief3D.Top.NormalFacesOut: on MatchesChunk's chunks, at the inner columns (at least 2,000, all with the
//   relief) the normal is unit length within 1e-3; where the chunk's density gradient at the crossing (central
//   differences over two voxels, density / 255 per voxel) is longer than 0.1 (at half the columns or more), the two
//   normals agree within 25 degrees on 95 % of them.
// - Generation.Relief3D.Top.SampleAtTop: at 1,000 live columns of the relief plane, SampleSurface with the argument set
//   (ReliefTopGridOriginZ, the chunks' grid origin Z) is at GetReliefTop's Z with its normal and a slope of acos(Normal.Z)
//   in degrees (within 0.01), its material the one read at that Z; unset, the sample is the sample of the same terrain
//   with no relief, bit for bit; a column inside a flatten zone (amplitude 0) is the unset sample with the argument set;
//   SampleSurfacePoint forwards the argument; and the same at voxel size 75 with a grid origin Z of 37.5.
// The cost of GetReliefTop is logged by Generation.Relief3D.Timing ("[ReliefTopTiming]").
// ---------------------------------------------------------------------------

namespace VoxelReliefTopTest
{
	/** A plane world mode of a request's terrain carrying the request's relief (none when the request has it off) */
	TSharedRef<FInfinitePlaneWorldMode> MakeMode(const FVoxelNoiseGenerationRequest& Request)
	{
		TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		if (Request.Relief3D.bEnabled)
		{
			Mode->SetRelief3D(Request.Relief3D);
		}
		return Mode;
	}

	/**
	 * The generated height's normal at a column: ComputeSurfaceNormal's formula, (-dH/dX, -dH/dY, 1) normalised, over the
	 * generated heights (GetGeneratedSurface with the conditioning) one voxel away in X and Y.
	 */
	FVector3f HeightNormal(const IVoxelWorldMode& Mode, double X, double Y, float VoxelSize, const FVoxelNoiseParams& Noise,
		const FVoxelConditioning* Conditioning)
	{
		auto H = [&](double DX, double DY)
		{
			return static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(X + DX, Y + DY, 0.0), Noise, Conditioning).Position.Z);
		};
		const float DHDX = (H(VoxelSize, 0.0) - H(-VoxelSize, 0.0)) / (2.0f * VoxelSize);
		const float DHDY = (H(0.0, VoxelSize) - H(0.0, -VoxelSize)) / (2.0f * VoxelSize);
		return FVector3f(-DHDX, -DHDY, 1.0f).GetSafeNormal();
	}

	/** What ZeroAmplitudeIsHeight counts over a set of columns */
	struct FZeroCounts
	{
		int32 Columns = 0;
		/** Columns whose top is not exactly their height or whose amplitude is not 0 */
		int32 NotHeight = 0;
		/** Columns whose height is not GetGeneratedSurface's */
		int32 HeightDiffers = 0;
		float WorstNormal = 0.0f;
	};

	/** Checks the top at one column of amplitude 0 and adds it to the counts */
	void AddZeroColumn(const IVoxelWorldMode& Mode, double X, double Y, float VoxelSize, const FVoxelNoiseParams& Noise,
		const FVoxelConditioning* Conditioning, const FVoxelWaterLevels& Water, FZeroCounts& Counts)
	{
		const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(Mode, X, Y, VoxelSize, Noise, Conditioning, Water, 0.0);
		const float Height = static_cast<float>(FVoxelSurfaceQuery::GetGeneratedSurface(Mode, FVector(X, Y, 0.0), Noise, Conditioning).Position.Z);
		++Counts.Columns;
		Counts.NotHeight += (Top.Z == Top.Height && Top.Amplitude == 0.0f) ? 0 : 1;
		Counts.HeightDiffers += Top.Height == Height ? 0 : 1;
		const FVector3f Expected = HeightNormal(Mode, X, Y, VoxelSize, Noise, Conditioning);
		Counts.WorstNormal = FMath::Max(Counts.WorstNormal, (Top.Normal - Expected).GetAbsMax());
	}

	/** Reports and asserts one ZeroAmplitudeIsHeight case */
	void CheckZero(FAutomationTestBase& Test, const TCHAR* Case, const FZeroCounts& Counts, int32 MinColumns)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: %d columns; not the height %d; height not the generated one %d; worst normal component %g"),
			Case, Counts.Columns, Counts.NotHeight, Counts.HeightDiffers, Counts.WorstNormal));
		Test.TestTrue(FString::Printf(TEXT("%s: at least %d columns (%d)"), Case, MinColumns, Counts.Columns), Counts.Columns >= MinColumns);
		Test.TestEqual(FString::Printf(TEXT("%s: the top is the height, bit for bit, with amplitude 0"), Case), Counts.NotHeight, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: the height is the generated height"), Case), Counts.HeightDiffers, 0);
		Test.TestTrue(FString::Printf(TEXT("%s: the normal is the height's (worst %g)"), Case, Counts.WorstNormal), Counts.WorstNormal <= 1e-4f);
	}

	/**
	 * A block of CPU chunks stacked into columns: chunks X 0..ChunksX-1, Y 0..ChunksY-1 of a request, every layer from the
	 * lowest height less the relief's reach under it to the highest plus the reach over it.
	 */
	struct FReliefBlock
	{
		FVoxelNoiseGenerationRequest Base;
		int32 N = 0;
		int32 ChunksX = 0;
		int32 ChunksY = 0;
		int32 MinLayer = 0;
		int32 Layers = 0;
		float VoxelSize = 0.0f;
		/** World Z of the lowest voxel */
		double BaseZ = 0.0;
		/** Voxels by (X, Y, Z) over the block, X fastest */
		TArray<FVoxelData> Voxels;
		/** Each column's world X and Y, as its chunk forms them (the chunk's origin plus the index times the voxel size) */
		TArray<FVector2D> ColumnXY;

		int32 SizeX() const { return ChunksX * N; }
		int32 SizeY() const { return ChunksY * N; }
		int32 SizeZ() const { return Layers * N; }
		int32 Index(int32 X, int32 Y, int32 Z) const { return X + Y * SizeX() + Z * SizeX() * SizeY(); }
		float Density(int32 X, int32 Y, int32 Z) const { return static_cast<float>(Voxels[Index(X, Y, Z)].Density); }

		/** @return A column's voxels, lowest first */
		TArray<FVoxelData> Column(int32 X, int32 Y) const
		{
			TArray<FVoxelData> Out;
			Out.SetNumUninitialized(SizeZ());
			for (int32 Z = 0; Z < SizeZ(); ++Z)
			{
				Out[Z] = Voxels[Index(X, Y, Z)];
			}
			return Out;
		}
	};

	/**
	 * Generates a block on the CPU.
	 * @return Whether every chunk generated
	 */
	bool BuildBlock(const FVoxelNoiseGenerationRequest& Base, int32 ChunksX, int32 ChunksY, FReliefBlock& Out)
	{
		Out = FReliefBlock();
		Out.Base = Base;
		Out.N = Base.ChunkSize;
		Out.ChunksX = ChunksX;
		Out.ChunksY = ChunksY;
		Out.VoxelSize = Base.VoxelSize;
		const int32 N = Out.N;
		const FInfinitePlaneWorldMode Mode(FWorldModeTerrainParams(Base.SeaLevel, Base.HeightScale, Base.BaseHeight));
		float Low = TNumericLimits<float>::Max();
		float High = TNumericLimits<float>::Lowest();
		Out.ColumnXY.SetNumUninitialized(Out.SizeX() * Out.SizeY());
		for (int32 CY = 0; CY < ChunksY; ++CY)
		{
			for (int32 CX = 0; CX < ChunksX; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = FIntVector(CX, CY, 0);
				FVoxelColumnHeights Columns;
				FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
				if (Columns.Heights.Num() != N * N)
				{
					return false;
				}
				for (const float Height : Columns.Heights)
				{
					Low = FMath::Min(Low, Height);
					High = FMath::Max(High, Height);
				}
				const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const FVector P = ChunkWorldPos + FVector(X * Base.VoxelSize, Y * Base.VoxelSize, 0.0f);
						Out.ColumnXY[(CX * N + X) + (CY * N + Y) * Out.SizeX()] = FVector2D(P.X, P.Y);
					}
				}
			}
		}
		const double LayerSize = static_cast<double>(N) * Base.VoxelSize;
		Out.MinLayer = FMath::FloorToInt32((Low - Base.Relief3D.ReachBelow() - Base.WorldOrigin.Z) / LayerSize);
		const int32 MaxLayer = FMath::FloorToInt32((High + Base.Relief3D.ReachAbove() - Base.WorldOrigin.Z) / LayerSize);
		Out.Layers = MaxLayer - Out.MinLayer + 1;
		Out.Voxels.SetNumUninitialized(Out.SizeX() * Out.SizeY() * Out.SizeZ());
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		bool bGenerated = true;
		for (int32 CZ = 0; CZ < Out.Layers; ++CZ)
		{
			for (int32 CY = 0; CY < ChunksY; ++CY)
			{
				for (int32 CX = 0; CX < ChunksX; ++CX)
				{
					FVoxelNoiseGenerationRequest Request = Base;
					Request.ChunkCoord = FIntVector(CX, CY, Out.MinLayer + CZ);
					if (CX == 0 && CY == 0 && CZ == 0)
					{
						Out.BaseZ = Request.GetChunkWorldPosition().Z;
					}
					TArray<FVoxelData> Voxels;
					bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
					if (Voxels.Num() != N * N * N)
					{
						bGenerated = false;
						continue;
					}
					for (int32 Z = 0; Z < N; ++Z)
					{
						for (int32 Y = 0; Y < N; ++Y)
						{
							for (int32 X = 0; X < N; ++X)
							{
								Out.Voxels[Out.Index(CX * N + X, CY * N + Y, CZ * N + Z)] = Voxels[X + Y * N + Z * N * N];
							}
						}
					}
				}
			}
		}
		Generator.Shutdown();
		return bGenerated;
	}

	/** A column's topmost crossing in a block */
	struct FChunkTop
	{
		bool bFound = false;
		/** World Z of the crossing, interpolated (FVoxelSurfaceQuery::ExtractSurfaceFromColumn) */
		float Z = 0.0f;
		/** The solid voxel under the crossing */
		int32 Voxel = 0;
		/** Its share of the way to the air voxel over it */
		float T = 0.0f;
		/** Solid-to-air crossings in the column */
		int32 Crossings = 0;
	};

	/** @return A block column's topmost solid-to-air crossing and its count of crossings */
	FChunkTop FindChunkTop(const FReliefBlock& Block, int32 X, int32 Y)
	{
		FChunkTop Out;
		const TArray<FVoxelData> Column = Block.Column(X, Y);
		uint8 Material = 0;
		uint8 Biome = 0;
		float Height = 0.0f;
		Out.bFound = FVoxelSurfaceQuery::ExtractSurfaceFromColumn(Column, static_cast<float>(Block.BaseZ), Block.VoxelSize, Height, Material, Biome);
		Out.Z = Height;
		for (int32 Z = Column.Num() - 2; Z >= 0; --Z)
		{
			if (Column[Z].IsSolid() && Column[Z + 1].IsAir())
			{
				if (Out.Crossings == 0)
				{
					Out.Voxel = Z;
					Out.T = (Height - static_cast<float>(Block.BaseZ)) / Block.VoxelSize - Z;
				}
				++Out.Crossings;
			}
		}
		return Out;
	}

	/** What MatchesChunk counts over a block */
	struct FTopCounts
	{
		int32 Columns = 0;
		int32 Live = 0;
		int32 NoCrossing = 0;
		int32 WithinHalf = 0;
		int32 WithinOne = 0;
		int32 Roofed = 0;
		int32 RoofedWithinHalf = 0;
		float Worst = 0.0f;
		FString WorstWhere;
	};

	/** Compares every column's topmost crossing in a block with GetReliefTop */
	FTopCounts CompareTops(const FReliefBlock& Block)
	{
		FTopCounts Out;
		const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Block.Base);
		const FVoxelWaterLevels Water;
		const float V = Block.VoxelSize;
		for (int32 Y = 0; Y < Block.SizeY(); ++Y)
		{
			for (int32 X = 0; X < Block.SizeX(); ++X)
			{
				const FVector2D XY = Block.ColumnXY[X + Y * Block.SizeX()];
				const FChunkTop Chunk = FindChunkTop(Block, X, Y);
				const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, XY.X, XY.Y, V, Block.Base.NoiseParams, &Block.Base.Conditioning, Water,
					Block.Base.WorldOrigin.Z);
				++Out.Columns;
				Out.Live += Top.Amplitude > 0.0f ? 1 : 0;
				if (!Chunk.bFound)
				{
					++Out.NoCrossing;
					continue;
				}
				const float Difference = FMath::Abs(Chunk.Z - Top.Z);
				Out.WithinHalf += Difference <= 0.5f * V ? 1 : 0;
				Out.WithinOne += Difference <= V ? 1 : 0;
				if (Chunk.Crossings > 1)
				{
					++Out.Roofed;
					Out.RoofedWithinHalf += Difference <= 0.5f * V ? 1 : 0;
				}
				if (Difference > Out.Worst)
				{
					Out.Worst = Difference;
					Out.WorstWhere = FString::Printf(TEXT("column (%d, %d) at (%.1f, %.1f): chunk %.2f, top %.2f, height %.2f, amplitude %.1f, crossings %d"),
						X, Y, XY.X, XY.Y, Chunk.Z, Top.Z, Top.Height, Top.Amplitude, Chunk.Crossings);
				}
			}
		}
		return Out;
	}

	/** Reports and asserts one comparison */
	void CheckTops(FAutomationTestBase& Test, const TCHAR* Case, const FReliefBlock& Block, const FTopCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: layers %d..%d; %d columns, %d with the relief; within half a voxel %d, within one %d, no crossing %d; roofed %d (%d of them within half a voxel); worst %.2f uu (%.3f voxels): %s"),
			Case, Block.MinLayer, Block.MinLayer + Block.Layers - 1, C.Columns, C.Live, C.WithinHalf, C.WithinOne, C.NoCrossing, C.Roofed,
			C.RoofedWithinHalf, C.Worst, C.Worst / Block.VoxelSize, *C.WorstWhere));
		Test.TestEqual(FString::Printf(TEXT("%s: every column has the relief (no mask, no slope weight)"), Case), C.Live, C.Columns);
		Test.TestEqual(FString::Printf(TEXT("%s: every column has a crossing in the block"), Case), C.NoCrossing, 0);
		Test.TestTrue(FString::Printf(TEXT("%s: within half a voxel on 99.5 %% of the columns (%d of %d)"), Case, C.WithinHalf, C.Columns),
			C.WithinHalf * 1000 >= C.Columns * 995);
		Test.TestEqual(FString::Printf(TEXT("%s: within one voxel on every column"), Case), C.WithinOne, C.Columns);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopZeroAmplitudeTest,
	"VoxelWorlds.Generation.Relief3D.Top.ZeroAmplitudeIsHeight",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopZeroAmplitudeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	const FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeReliefPlane();
	const float V = Plane.VoxelSize;
	const FVoxelWaterLevels NoWater;

	// A world with no relief: the relief plane's terrain, the relief off
	{
		FVoxelNoiseGenerationRequest Off = Plane;
		Off.Relief3D.bEnabled = false;
		const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Off);
		FZeroCounts Counts;
		for (int32 I = 0; I < 400; ++I)
		{
			AddZeroColumn(*Mode, 37.5 * (I % 20) + 1013.0 * (I / 20), 51.25 * (I / 20) - 777.0 * (I % 20), V, Plane.NoiseParams, nullptr, NoWater, Counts);
		}
		CheckZero(*this, TEXT("no relief"), Counts, 400);
	}

	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Plane);
	if (!TestNotNull(TEXT("the relief plane's mode has the relief"), Mode->GetRelief3D()))
	{
		return false;
	}

	// Inside a flatten zone (its inner radius 300): the keep weight is 0
	{
		const FVector2D Centre(1200.0, 1200.0);
		const FVoxelConditioning Zone = FVoxelConditioning::OfZones({ FVoxelConditioningZone(Centre, 300.0f, 200.0f, 400.0f) });
		FZeroCounts Counts;
		for (double DY = -262.5; DY <= 262.5; DY += 37.5)
		{
			for (double DX = -262.5; DX <= 262.5; DX += 37.5)
			{
				if (DX * DX + DY * DY < 280.0 * 280.0)
				{
					AddZeroColumn(*Mode, Centre.X + DX, Centre.Y + DY, V, Plane.NoiseParams, &Zone, NoWater, Counts);
				}
			}
		}
		CheckZero(*this, TEXT("zone"), Counts, 100);
	}

	// Inside a lake's footprint (10 x 10 cells of 150 uu, every cell in): the water's keep term is 0
	{
		const FVector2D Corner(-2400.0, 600.0);
		const TSharedRef<const FVoxelWaterLake> Footprint = FVoxelWaterLake::Make(Corner, 150.0, FIntPoint(10, 10), TBitArray<>(true, 100));
		const FBox Box(FVector(Corner.X - 3000.0, Corner.Y - 3000.0, -1.0e5), FVector(Corner.X + 4500.0, Corner.Y + 4500.0, 1.0e5));
		const FVoxelWaterLevels Water = FVoxelWaterLevels::Make(FVoxelSeaSurface(), FVoxelWaterFrame(), Box,
			{ FVoxelWaterBody::MakeLake(21, 0.0, Footprint, FVoxelWaterFrame(), 3000.0, 0.0f) });
		FZeroCounts Counts;
		for (double DY = 160.0; DY < 1340.0; DY += 110.0)
		{
			for (double DX = 160.0; DX < 1340.0; DX += 110.0)
			{
				AddZeroColumn(*Mode, Corner.X + DX, Corner.Y + DY, V, Plane.NoiseParams, nullptr, Water, Counts);
			}
		}
		CheckZero(*this, TEXT("lake"), Counts, 100);
	}

	// Outside a region mask (wavelength 6000, threshold 0.55, fade 0.1): the columns where the mask is 0
	{
		FVoxelNoiseGenerationRequest Masked = Plane;
		Masked.Relief3D.bRegionMask = true;
		Masked.Relief3D.MaskFrequency = 1.0f / 6000.0f;
		Masked.Relief3D.MaskThreshold = 0.55f;
		Masked.Relief3D.MaskFade = 0.1f;
		const TSharedRef<FInfinitePlaneWorldMode> MaskedMode = MakeMode(Masked);
		FZeroCounts Counts;
		int32 Live = 0;
		for (int32 J = 0; J < 60; ++J)
		{
			for (int32 I = 0; I < 60; ++I)
			{
				const double X = 210.0 * I;
				const double Y = 190.0 * J;
				if (FVoxelRelief3D::RegionMask(Masked.Relief3D, FVector(X, Y, 0.0), FVector3f::ZeroVector) > 0.0f)
				{
					++Live;
					continue;
				}
				AddZeroColumn(*MaskedMode, X, Y, V, Plane.NoiseParams, nullptr, NoWater, Counts);
			}
		}
		TestTrue(FString::Printf(TEXT("mask: some columns have the mask over 0 (%d)"), Live), Live > 0);
		CheckZero(*this, TEXT("mask"), Counts, 100);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopColumnAmplitudeTest,
	"VoxelWorlds.Generation.Relief3D.Top.ColumnAmplitude",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopColumnAmplitudeTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	const FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeReliefPlane();
	const FVoxelWaterLevels NoWater;
	const int32 N = Plane.ChunkSize;
	const float V = Plane.VoxelSize;

	// The relief plane with the slope weight off and on (the settings' default start and full, its floor at 0.25), and
	// the same terrain with no relief: every other column of chunks X, Y 0..1, against GetReliefTop and the chunk's table
	for (int32 Case = 0; Case < 3; ++Case)
	{
		const TCHAR* Name = Case == 0 ? TEXT("slope weight off") : Case == 1 ? TEXT("slope weight on") : TEXT("no relief");
		FVoxelNoiseGenerationRequest Request = Plane;
		Request.Relief3D.bSlopeWeight = Case == 1;
		Request.Relief3D.bEnabled = Case != 2;
		const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Request);
		const FInfinitePlaneWorldMode TableMode(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		int32 Columns = 0, NotTop = 0, HeightNotTop = 0, TableFar = 0, Live = 0;
		float Least = TNumericLimits<float>::Max(), Most = 0.0f, WorstTable = 0.0f;
		for (int32 CY = 0; CY <= 1; ++CY)
		{
			for (int32 CX = 0; CX <= 1; ++CX)
			{
				FVoxelNoiseGenerationRequest Chunk = Request;
				Chunk.ChunkCoord = FIntVector(CX, CY, 0);
				FVoxelColumnHeights Table;
				FVoxelColumnHeights::Build(Chunk, TableMode, FVoxelBiomeSnapshot::FromConfig(nullptr), Table);
				const FVector ChunkWorldPos = Chunk.GetChunkWorldPosition();
				for (int32 Column = 0; Column < N * N; Column += 2)
				{
					const FVector P = ChunkWorldPos + FVector((Column % N) * V, (Column / N) * V, 0.0f);
					float Height = 0.0f;
					const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(*Mode, P.X, P.Y, V, Request.NoiseParams, &Request.Conditioning, NoWater, &Height);
					const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, P.X, P.Y, V, Request.NoiseParams, &Request.Conditioning, NoWater,
						Request.WorldOrigin.Z);
					++Columns;
					Live += Amplitude > 0.0f ? 1 : 0;
					NotTop += Amplitude == Top.Amplitude ? 0 : 1;
					HeightNotTop += Height == Top.Height ? 0 : 1;
					Least = FMath::Min(Least, Amplitude);
					Most = FMath::Max(Most, Amplitude);
					const float TableAmplitude = Table.ReliefAmplitudes.Num() == N * N ? Table.ReliefAmplitudes[Column] : 0.0f;
					const float Difference = FMath::Abs(TableAmplitude - Amplitude);
					WorstTable = FMath::Max(WorstTable, Difference);
					TableFar += Difference > 1e-4f * Plane.Relief3D.Amplitude + 1.0f ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %d columns, %d with the relief; amplitude %.2f to %.2f; worst against the chunk's table %g uu"),
			Name, Columns, Live, Least, Most, WorstTable));
		TestEqual(FString::Printf(TEXT("%s: 2,048 columns"), Name), Columns, 2048);
		TestEqual(FString::Printf(TEXT("%s: the amplitude is GetReliefTop's"), Name), NotTop, 0);
		TestEqual(FString::Printf(TEXT("%s: the height is GetReliefTop's"), Name), HeightNotTop, 0);
		if (Case == 2)
		{
			TestEqual(TEXT("no relief: every amplitude is 0"), Live, 0);
			continue;
		}
		TestEqual(FString::Printf(TEXT("%s: the amplitude is the chunk table's (within 1e-4 of the amplitude and 1 uu)"), Name), TableFar, 0);
		TestEqual(FString::Printf(TEXT("%s: every column has the relief"), Name), Live, Columns);
		if (Case == 0)
		{
			TestTrue(TEXT("slope weight off: every amplitude is the setting's"), Least == Plane.Relief3D.Amplitude && Most == Plane.Relief3D.Amplitude);
		}
		else
		{
			TestTrue(FString::Printf(TEXT("slope weight on: the amplitude varies (%.1f to %.1f)"), Least, Most), Most - Least > 0.1f * Plane.Relief3D.Amplitude);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopMatchesChunkTest,
	"VoxelWorlds.Generation.Relief3D.Top.MatchesChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopMatchesChunkTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	// The relief plane: the slope weight off and the amplitude 1800 everywhere, which make roofs over hollows
	const FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeReliefPlane();
	if (!TestTrue(TEXT("the relief plane: amplitude 1800, no slope weight, no mask"),
		Plane.Relief3D.bEnabled && Plane.Relief3D.Amplitude == 1800.0f && !Plane.Relief3D.bSlopeWeight && !Plane.Relief3D.bRegionMask))
	{
		return false;
	}
	FReliefBlock Block;
	if (!TestTrue(TEXT("the chunks generate"), BuildBlock(Plane, 2, 2, Block)))
	{
		return false;
	}
	const FTopCounts Counts = CompareTops(Block);
	CheckTops(*this, TEXT("relief plane"), Block, Counts);
	TestTrue(FString::Printf(TEXT("roofed columns exist (%d)"), Counts.Roofed), Counts.Roofed > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopInsideItsCellTest,
	"VoxelWorlds.Generation.Relief3D.Top.InsideItsCell",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopInsideItsCellTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	// MatchesChunk's block. Where the chunk's topmost solid voxel is solid by the density's rounding with its field a hair
	// under 0, no point of the cell over it has a field at or over 0, and an unclamped interpolation puts the top under
	// that voxel's Z by up to a 255th of a voxel. The top must lie in its cell: never just under the solid voxel's Z.
	FReliefBlock Block;
	if (!TestTrue(TEXT("the chunks generate"), BuildBlock(VoxelGenerationTestRequests::MakeReliefPlane(), 2, 2, Block)))
	{
		return false;
	}
	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Block.Base);
	const FVoxelWaterLevels Water;
	const float V = Block.VoxelSize;
	// The float error of Height + (GridZ - Height) at these heights is under a thousandth of a uu
	constexpr double Tolerance = 0.01;
	int32 Columns = 0, InCell = 0, JustUnder = 0;
	double WorstUnder = 0.0;
	for (int32 Y = 0; Y < Block.SizeY(); ++Y)
	{
		for (int32 X = 0; X < Block.SizeX(); ++X)
		{
			const FChunkTop Chunk = FindChunkTop(Block, X, Y);
			if (!Chunk.bFound)
			{
				continue;
			}
			const FVector2D XY = Block.ColumnXY[X + Y * Block.SizeX()];
			const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, XY.X, XY.Y, V, Block.Base.NoiseParams, &Block.Base.Conditioning, Water,
				Block.Base.WorldOrigin.Z);
			const double SolidZ = Block.BaseZ + static_cast<double>(Chunk.Voxel) * V;
			++Columns;
			InCell += (Top.Z >= SolidZ - Tolerance && Top.Z <= SolidZ + V + Tolerance) ? 1 : 0;
			if (Top.Z < SolidZ - Tolerance && Top.Z >= SolidZ - 0.02 * V)
			{
				++JustUnder;
				WorstUnder = FMath::Max(WorstUnder, SolidZ - Top.Z);
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d columns; the top in the cell over the chunk's topmost solid voxel on %d; just under that voxel's Z (within a fiftieth of a voxel) on %d, worst %.4f uu"),
		Columns, InCell, JustUnder, WorstUnder));
	TestTrue(FString::Printf(TEXT("the block has columns (%d)"), Columns), Columns >= 2000);
	TestEqual(TEXT("no top lies just under the chunk's topmost solid voxel"), JustUnder, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopFarOriginTest,
	"VoxelWorlds.Generation.Relief3D.Top.FarOriginAndVoxelSize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopFarOriginTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	// The grid's origin Z at 0 and at 37.5 (not a multiple of either voxel size): the chunks generated with that origin
	// against GetReliefTop given it as GridOriginZ
	for (const double OriginZ : { 0.0, 37.5 })
	{
		for (const float VoxelSize : { 75.0f, 100.0f })
		{
			FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefPlane();
			Request.WorldOrigin = FVector(1000037.5, -1999887.5, OriginZ);
			Request.VoxelSize = VoxelSize;
			FReliefBlock Block;
			const FString Case = FString::Printf(TEXT("far origin, grid origin Z %.1f, voxel size %.0f"), OriginZ, VoxelSize);
			if (!TestTrue(FString::Printf(TEXT("%s: the chunks generate"), *Case), BuildBlock(Request, 1, 1, Block)))
			{
				continue;
			}
			CheckTops(*this, *Case, Block, CompareTops(Block));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopNormalTest,
	"VoxelWorlds.Generation.Relief3D.Top.NormalFacesOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopNormalTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	const FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeReliefPlane();
	FReliefBlock Block;
	if (!TestTrue(TEXT("the chunks generate"), BuildBlock(Plane, 2, 2, Block)))
	{
		return false;
	}
	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Plane);
	const FVoxelWaterLevels NoWater;
	const float CosLimit = FMath::Cos(FMath::DegreesToRadians(25.0f));
	int32 Columns = 0, NotUnit = 0, Compared = 0, Agree = 0;
	float WorstLength = 0.0f, WorstAngle = 0.0f;
	// The inner columns, whose density neighbours in X and Y lie in the block
	for (int32 Y = 1; Y < Block.SizeY() - 1; ++Y)
	{
		for (int32 X = 1; X < Block.SizeX() - 1; ++X)
		{
			const FVector2D XY = Block.ColumnXY[X + Y * Block.SizeX()];
			const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, XY.X, XY.Y, Block.VoxelSize, Plane.NoiseParams, nullptr, NoWater,
				Plane.WorldOrigin.Z);
			if (Top.Amplitude <= 0.0f)
			{
				continue;
			}
			++Columns;
			const float Length = Top.Normal.Size();
			WorstLength = FMath::Max(WorstLength, FMath::Abs(Length - 1.0f));
			NotUnit += FMath::Abs(Length - 1.0f) <= 1e-3f ? 0 : 1;
			const FChunkTop Chunk = FindChunkTop(Block, X, Y);
			if (!Chunk.bFound || Chunk.Voxel < 1 || Chunk.Voxel + 2 >= Block.SizeZ())
			{
				continue;
			}
			// The density's gradient (density / 255 per voxel) at the solid voxel under the crossing and the air voxel
			// over it, interpolated to the crossing
			auto Gradient = [&Block, X, Y](int32 Z)
			{
				return FVector3f(
					Block.Density(X + 1, Y, Z) - Block.Density(X - 1, Y, Z),
					Block.Density(X, Y + 1, Z) - Block.Density(X, Y - 1, Z),
					Block.Density(X, Y, Z + 1) - Block.Density(X, Y, Z - 1)) / (2.0f * 255.0f);
			};
			const FVector3f DensityGradient = FMath::Lerp(Gradient(Chunk.Voxel), Gradient(Chunk.Voxel + 1), Chunk.T);
			if (DensityGradient.Size() <= 0.1f)
			{
				continue;
			}
			// The density rises into the ground: the outward normal is its gradient negated
			const FVector3f DensityNormal = -DensityGradient.GetSafeNormal();
			const float Cos = FVector3f::DotProduct(DensityNormal, Top.Normal.GetSafeNormal());
			++Compared;
			Agree += Cos >= CosLimit ? 1 : 0;
			WorstAngle = FMath::Max(WorstAngle, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Cos, -1.0f, 1.0f))));
		}
	}
	AddInfo(FString::Printf(TEXT("%d columns with the relief; worst length error %g; %d compared with the density's normal, %d within 25 degrees; worst %.1f degrees"),
		Columns, WorstLength, Compared, Agree, WorstAngle));
	TestTrue(FString::Printf(TEXT("at least 2,000 columns (%d)"), Columns), Columns >= 2000);
	TestEqual(TEXT("the normal is unit length within 1e-3"), NotUnit, 0);
	TestTrue(FString::Printf(TEXT("the density's gradient is long enough at half the columns or more (%d of %d)"), Compared, Columns), Compared * 2 >= Columns);
	TestTrue(FString::Printf(TEXT("the normals agree within 25 degrees on 95 %% of the columns (%d of %d)"), Agree, Compared), Agree * 100 >= Compared * 95);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelReliefTopSampleAtTopTest,
	"VoxelWorlds.Generation.Relief3D.Top.SampleAtTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelReliefTopSampleAtTopTest::RunTest(const FString& Parameters)
{
	using namespace VoxelReliefTopTest;
	const FVoxelBiomeSnapshot Biomes = FVoxelBiomeSnapshot::FromConfig(nullptr);
	const FVoxelWaterLevels NoWater;
	// The chunks' grid (voxel size 100 at the origin Z of the request) and a grid that is on neither voxel size's multiples
	for (const bool bOffGrid : { false, true })
	{
		FVoxelNoiseGenerationRequest Plane = VoxelGenerationTestRequests::MakeReliefPlane();
		if (bOffGrid)
		{
			Plane.VoxelSize = 75.0f;
			Plane.WorldOrigin.Z = 37.5;
		}
		const FString Case = bOffGrid ? TEXT("voxel size 75, grid origin Z 37.5") : TEXT("the plane's grid");
		const float V = Plane.VoxelSize;
		const double OriginZ = Plane.WorldOrigin.Z;
		const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeMode(Plane);
		FVoxelNoiseGenerationRequest NoReliefRequest = Plane;
		NoReliefRequest.Relief3D.bEnabled = false;
		const TSharedRef<FInfinitePlaneWorldMode> NoReliefMode = MakeMode(NoReliefRequest);

		int32 Columns = 0, NotTopZ = 0, NotNormal = 0, NotSlope = 0, NotMaterial = 0, UnsetDiffers = 0, PointDiffers = 0, Raised = 0;
		float WorstSlope = 0.0f;
		for (int32 I = 0; I < 1000; ++I)
		{
			const float X = 37.5f * (I % 40) + 1013.0f * (I / 40);
			const float Y = 51.25f * (I / 40) - 777.0f * (I % 40);
			const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*Mode, X, Y, V, Plane.NoiseParams, nullptr, NoWater, OriginZ);
			if (Top.Amplitude <= 0.0f)
			{
				continue;
			}
			++Columns;
			const FVoxelSurfaceSample Sample = FVoxelSurfaceQuery::SampleSurface(*Mode, X, Y, V, Plane.NoiseParams, Biomes, Plane.NoiseParams.Seed,
				false, 0.0f, nullptr, &NoWater, TOptional<double>(OriginZ));
			NotTopZ += Sample.Position.Z == static_cast<double>(Top.Z) ? 0 : 1;
			NotNormal += (FVector3f(Sample.Normal) - Top.Normal).GetAbsMax() <= 1e-6f ? 0 : 1;
			const float ExpectedSlope = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Top.Normal.Z, -1.0f, 1.0f)));
			WorstSlope = FMath::Max(WorstSlope, FMath::Abs(Sample.SlopeDegrees - ExpectedSlope));
			NotSlope += FMath::Abs(Sample.SlopeDegrees - ExpectedSlope) <= 0.01f ? 0 : 1;
			Raised += FMath::Abs(Top.Z - Top.Height) > 1.0f ? 1 : 0;
			// The material read at the top's Z, the biome at the column
			uint8 Material = 0, Biome = 0;
			FVoxelSurfaceQuery::QuerySurfaceConditions(X, Y, Top.Z, V, Biomes, Plane.NoiseParams.Seed, false, 0.0f, Material, Biome, nullptr);
			NotMaterial += (Sample.MaterialID == Material && Sample.BiomeID == Biome) ? 0 : 1;

			// Unset: the sample of the same terrain with no relief at all, bit for bit
			const FVoxelSurfaceSample Unset = FVoxelSurfaceQuery::SampleSurface(*Mode, X, Y, V, Plane.NoiseParams, Biomes, Plane.NoiseParams.Seed, false, 0.0f);
			const FVoxelSurfaceSample Reference = FVoxelSurfaceQuery::SampleSurface(*NoReliefMode, X, Y, V, Plane.NoiseParams, Biomes, Plane.NoiseParams.Seed, false, 0.0f);
			UnsetDiffers += (Unset.Position == Reference.Position && Unset.Normal == Reference.Normal && Unset.SlopeDegrees == Reference.SlopeDegrees
				&& Unset.MaterialID == Reference.MaterialID && Unset.BiomeID == Reference.BiomeID && Unset.Altitude == Reference.Altitude) ? 0 : 1;

			// SampleSurfacePoint forwards the argument
			const FVoxelSurfaceSample Point = FVoxelSurfaceQuery::SampleSurfacePoint(*Mode, FVector(X, Y, 0.0), V, Plane.NoiseParams, Biomes, NoWater, nullptr,
				TOptional<double>(OriginZ));
			PointDiffers += (Point.Position == Sample.Position && Point.Normal == Sample.Normal && Point.SlopeDegrees == Sample.SlopeDegrees
				&& Point.MaterialID == Sample.MaterialID) ? 0 : 1;
		}
		AddInfo(FString::Printf(TEXT("%s: %d live columns (%d with the top over a voxel off the height); top Z differs %d; normal %d; slope %d (worst %g degrees); material or biome %d; unset differs from a world with no relief %d; SampleSurfacePoint differs %d"),
			*Case, Columns, Raised, NotTopZ, NotNormal, NotSlope, WorstSlope, NotMaterial, UnsetDiffers, PointDiffers));
		TestTrue(FString::Printf(TEXT("%s: 1,000 live columns (%d)"), *Case, Columns), Columns >= 1000 - 5);
		TestTrue(FString::Printf(TEXT("%s: some tops lie off the height (%d)"), *Case, Raised), Raised > 0);
		TestEqual(FString::Printf(TEXT("%s: the sample's Z is the top's"), *Case), NotTopZ, 0);
		TestEqual(FString::Printf(TEXT("%s: the sample's normal is the top's"), *Case), NotNormal, 0);
		TestEqual(FString::Printf(TEXT("%s: the slope is the normal's angle to up (within 0.01)"), *Case), NotSlope, 0);
		TestEqual(FString::Printf(TEXT("%s: the material and biome are read at the top's Z"), *Case), NotMaterial, 0);
		TestEqual(FString::Printf(TEXT("%s: unset, the sample is today's bit for bit"), *Case), UnsetDiffers, 0);
		TestEqual(FString::Printf(TEXT("%s: SampleSurfacePoint is SampleSurface's"), *Case), PointDiffers, 0);

		// Inside a flatten zone (inner radius 300) the amplitude is 0: the argument changes nothing
		const FVector2D Centre(1200.0, 1200.0);
		const FVoxelConditioning Zone = FVoxelConditioning::OfZones({ FVoxelConditioningZone(Centre, 300.0f, 200.0f, 400.0f) });
		int32 ZoneColumns = 0, ZoneDiffers = 0;
		for (double DY = -262.5; DY <= 262.5; DY += 37.5)
		{
			for (double DX = -262.5; DX <= 262.5; DX += 37.5)
			{
				if (DX * DX + DY * DY >= 280.0 * 280.0)
				{
					continue;
				}
				const float X = static_cast<float>(Centre.X + DX);
				const float Y = static_cast<float>(Centre.Y + DY);
				const FVoxelSurfaceSample With = FVoxelSurfaceQuery::SampleSurface(*Mode, X, Y, V, Plane.NoiseParams, Biomes, Plane.NoiseParams.Seed, false, 0.0f,
					&Zone, &NoWater, TOptional<double>(OriginZ));
				const FVoxelSurfaceSample Without = FVoxelSurfaceQuery::SampleSurface(*Mode, X, Y, V, Plane.NoiseParams, Biomes, Plane.NoiseParams.Seed, false, 0.0f, &Zone);
				++ZoneColumns;
				ZoneDiffers += (With.Position == Without.Position && With.Normal == Without.Normal && With.SlopeDegrees == Without.SlopeDegrees
					&& With.MaterialID == Without.MaterialID && With.BiomeID == Without.BiomeID) ? 0 : 1;
			}
		}
		TestTrue(FString::Printf(TEXT("%s: columns in the zone (%d)"), *Case, ZoneColumns), ZoneColumns >= 100);
		TestEqual(FString::Printf(TEXT("%s: with no relief on the column the argument changes nothing"), *Case), ZoneDiffers, 0);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
