// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelColumnHeights.h"
#include "VoxelNoiseTypes.h"
#include "VoxelData.h"
#include "VoxelBiomeSnapshot.h"
#include "InfinitePlaneWorldMode.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelWaterLevels.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "IVoxelWorldMode.h"
#include "VoxelGenerationShared.ush"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The steep-face density on the CPU: with the request's flag, a voxel's density
// is made from its vertical distance to the column's height over the column's slope divisor, so across a steep face the
// horizontal edges of the grid cross the surface on the density's ramp, not between two saturated voxels.
//
// - Generation.SlopeDensity.EdgesOnRamp: on the steep plane (chunks X, Y 0..2, Z -2..1), the X and Y edges whose ends
//   differ in solidity with both ends saturated (density 0 or 255), among columns with a divisor under 7.07: at least
//   100 without the flag, and with it at most 1 % of that.
// - Generation.SlopeDensity.SurfaceStays: the same chunks; per column with a divisor under 8.06, the height where the
//   density crosses the surface threshold along Z moves by at most 0.05 voxels with the flag.
// - Generation.SlopeDensity.DeepVoxelsIdentical: plane_caves and plane_biomes on the steep plane's terrain; every voxel
//   VOXELGEN_DENSITY_REACH_VOXELS or more from its column's height is the same voxel (density, material, biome,
//   metadata) with the flag and without; some nearer voxel differs; the heights do not move.
// - Generation.SlopeDensity.Timing: "[GenTiming] steep_slopedensity ms=<mean ms a chunk>", the steep plane with the flag,
//   measured as the digest measures "steep" (VoxelGenerationDigestTests.cpp): its four chunks generated once, then three
//   more times timed. Then a full world off and on, timed the same way: "plane_all" / "plane_all_slopedensity" and
//   "island_all" / "island_all_slopedensity", the DigestExtra cases' requests (VoxelGenerationTestRequests.h). The test
//   logs these [GenTiming] lines and asserts nothing about the times (only that each chunk generates and each world's
//   site is found): the 15 % budget of the flag's cost is a gate read from the log, not a test result.
// - Generation.SlopeDensity.VoxelAtMatchesChunk: on a flagged plane with a flatten zone across the border of two chunks,
//   the single-voxel reader (FVoxelSurfaceQuery::GenerateVoxelAt) gives the density of the flagged chunk's voxels within
//   10 voxels of their column's height (within 2 steps, 99 %); a reader of the same world without the flag does not.
// ---------------------------------------------------------------------------

namespace VoxelSlopeDensityTest
{
	/**
	 * A request at another chunk, with the flag set or not.
	 * @param Base The request
	 * @param Coord The chunk
	 * @param bSlope The steep-face density's flag
	 * @return The request
	 */
	static FVoxelNoiseGenerationRequest At(const FVoxelNoiseGenerationRequest& Base, const FIntVector& Coord, bool bSlope)
	{
		FVoxelNoiseGenerationRequest Request = Base;
		Request.ChunkCoord = Coord;
		Request.LODLevel = 0;
		Request.bSlopeCorrectedDensity = bSlope;
		return Request;
	}

	/**
	 * A plane request's columns as the generator builds them (its world mode from the request's terrain, the biome
	 * snapshot from its configuration).
	 * @param Request An InfinitePlane request
	 * @param Out The columns
	 */
	static void BuildColumns(const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const FInfinitePlaneWorldMode Mode(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight));
		FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Out);
	}

	/** @return Whether a density is saturated (0 or 255) */
	static bool IsSaturated(uint8 Density)
	{
		return Density == 0 || Density == 255;
	}

	/** The chunk layers the steep plane's surface crosses in the tests (Z of the chunk) */
	constexpr int32 MinZ = -2;
	constexpr int32 MaxZ = 1;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSlopeDensityEdgesOnRampTest, "VoxelWorlds.Generation.SlopeDensity.EdgesOnRamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelSlopeDensityEdgesOnRampTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSlopeDensityTest;
	const FVoxelNoiseGenerationRequest Base = VoxelGenerationTestRequests::MakeSteepPlane();
	const int32 ChunkSize = Base.ChunkSize;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	int64 SaturatedOff = 0;
	int64 SaturatedOn = 0;
	int64 EdgesCounted = 0;
	bool bGenerated = true;
	for (int32 CY = 0; CY <= 2; ++CY)
	{
		for (int32 CX = 0; CX <= 2; ++CX)
		{
			FVoxelColumnHeights Columns;
			BuildColumns(At(Base, FIntVector(CX, CY, 0), true), Columns);
			if (!TestEqual(TEXT("a divisor a column"), Columns.SlopeDivisors.Num(), ChunkSize * ChunkSize))
			{
				Generator.Shutdown();
				return false;
			}
			for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
			{
				TArray<FVoxelData> Off;
				TArray<FVoxelData> On;
				bGenerated &= Generator.GenerateChunkCPU(At(Base, FIntVector(CX, CY, CZ), false), Off);
				bGenerated &= Generator.GenerateChunkCPU(At(Base, FIntVector(CX, CY, CZ), true), On);
				if (Off.Num() != ChunkSize * ChunkSize * ChunkSize || On.Num() != Off.Num())
				{
					bGenerated = false;
					continue;
				}
				// One edge: both ends saturated and of differing solidity
				auto Saturated = [](const TArray<FVoxelData>& Voxels, int32 A, int32 B)
				{
					const uint8 DA = Voxels[A].Density;
					const uint8 DB = Voxels[B].Density;
					return IsSaturated(DA) && IsSaturated(DB) && ((DA >= VOXEL_SURFACE_THRESHOLD) != (DB >= VOXEL_SURFACE_THRESHOLD));
				};
				for (int32 Z = 0; Z < ChunkSize; ++Z)
				{
					for (int32 Y = 0; Y < ChunkSize; ++Y)
					{
						for (int32 X = 0; X < ChunkSize; ++X)
						{
							const int32 Column = X + Y * ChunkSize;
							const int32 Index = Column + Z * ChunkSize * ChunkSize;
							if (Columns.SlopeDivisors[Column] >= 7.07f)
							{
								continue;
							}
							// The X edge and the Y edge from this voxel, inside the chunk
							if (X + 1 < ChunkSize && Columns.SlopeDivisors[Column + 1] < 7.07f)
							{
								++EdgesCounted;
								SaturatedOff += Saturated(Off, Index, Index + 1) ? 1 : 0;
								SaturatedOn += Saturated(On, Index, Index + 1) ? 1 : 0;
							}
							if (Y + 1 < ChunkSize && Columns.SlopeDivisors[Column + ChunkSize] < 7.07f)
							{
								++EdgesCounted;
								SaturatedOff += Saturated(Off, Index, Index + ChunkSize) ? 1 : 0;
								SaturatedOn += Saturated(On, Index, Index + ChunkSize) ? 1 : 0;
							}
						}
					}
				}
			}
		}
	}
	Generator.Shutdown();

	AddInfo(FString::Printf(TEXT("edges %lld; saturated across the surface: %lld without the flag, %lld with it"), EdgesCounted, SaturatedOff, SaturatedOn));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("control: today's density saturates across steep faces"), SaturatedOff >= 100);
	TestTrue(TEXT("the flag puts those edges on the ramp"), SaturatedOn * 100 <= SaturatedOff);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSlopeDensitySurfaceStaysTest, "VoxelWorlds.Generation.SlopeDensity.SurfaceStays",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelSlopeDensitySurfaceStaysTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSlopeDensityTest;
	const FVoxelNoiseGenerationRequest Base = VoxelGenerationTestRequests::MakeSteepPlane();
	const int32 ChunkSize = Base.ChunkSize;
	const int32 Layers = MaxZ - MinZ + 1;
	const int32 StackHeight = Layers * ChunkSize;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	int32 Compared = 0;
	int32 Skipped = 0;
	double Worst = 0.0;
	float WorstDivisor = 0.0f;
	bool bGenerated = true;
	for (int32 CY = 0; CY <= 2; ++CY)
	{
		for (int32 CX = 0; CX <= 2; ++CX)
		{
			FVoxelColumnHeights Columns;
			BuildColumns(At(Base, FIntVector(CX, CY, 0), true), Columns);
			if (!TestEqual(TEXT("a divisor a column"), Columns.SlopeDivisors.Num(), ChunkSize * ChunkSize))
			{
				Generator.Shutdown();
				return false;
			}
			// The chunk stack's densities per column, bottom to top, without the flag and with it
			TArray<uint8> Off;
			TArray<uint8> On;
			Off.SetNumZeroed(ChunkSize * ChunkSize * StackHeight);
			On.SetNumZeroed(ChunkSize * ChunkSize * StackHeight);
			for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
			{
				TArray<FVoxelData> VoxelsOff;
				TArray<FVoxelData> VoxelsOn;
				bGenerated &= Generator.GenerateChunkCPU(At(Base, FIntVector(CX, CY, CZ), false), VoxelsOff);
				bGenerated &= Generator.GenerateChunkCPU(At(Base, FIntVector(CX, CY, CZ), true), VoxelsOn);
				if (VoxelsOff.Num() != ChunkSize * ChunkSize * ChunkSize || VoxelsOn.Num() != VoxelsOff.Num())
				{
					bGenerated = false;
					continue;
				}
				for (int32 Z = 0; Z < ChunkSize; ++Z)
				{
					for (int32 Column = 0; Column < ChunkSize * ChunkSize; ++Column)
					{
						const int32 StackZ = (CZ - MinZ) * ChunkSize + Z;
						Off[Column * StackHeight + StackZ] = VoxelsOff[Column + Z * ChunkSize * ChunkSize].Density;
						On[Column * StackHeight + StackZ] = VoxelsOn[Column + Z * ChunkSize * ChunkSize].Density;
					}
				}
			}
			// The topmost crossing of the threshold along a column, in voxels from the stack's bottom, by linear interpolation
			// of the two densities about the threshold; -1 with none.
			auto Crossing = [StackHeight](const TArray<uint8>& Densities, int32 Column) -> double
			{
				const uint8* D = &Densities[Column * StackHeight];
				for (int32 Z = StackHeight - 2; Z >= 0; --Z)
				{
					if (D[Z] >= VOXEL_SURFACE_THRESHOLD && D[Z + 1] < VOXEL_SURFACE_THRESHOLD)
					{
						const double Below = D[Z];
						const double Above = D[Z + 1];
						return Z + (Below - VOXEL_SURFACE_THRESHOLD) / (Below - Above);
					}
				}
				return -1.0;
			};
			for (int32 Column = 0; Column < ChunkSize * ChunkSize; ++Column)
			{
				if (Columns.SlopeDivisors[Column] >= 8.06f)
				{
					continue;
				}
				const double ZOff = Crossing(Off, Column);
				const double ZOn = Crossing(On, Column);
				if (ZOff < 0.0 || ZOn < 0.0)
				{
					++Skipped;
					continue;
				}
				++Compared;
				const double Shift = FMath::Abs(ZOn - ZOff);
				if (Shift > Worst)
				{
					Worst = Shift;
					WorstDivisor = Columns.SlopeDivisors[Column];
				}
			}
		}
	}
	Generator.Shutdown();

	AddInfo(FString::Printf(TEXT("%d columns compared (%d with no crossing in the stack); the largest shift %.4f voxels, at a divisor of %.3f"),
		Compared, Skipped, Worst, WorstDivisor));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("columns compared"), Compared > 1000);
	TestTrue(FString::Printf(TEXT("the surface moves by at most 0.05 voxels (worst %.4f)"), Worst), Worst <= 0.05);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSlopeDensityDeepVoxelsTest, "VoxelWorlds.Generation.SlopeDensity.DeepVoxelsIdentical",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelSlopeDensityDeepVoxelsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSlopeDensityTest;
	namespace Requests = VoxelGenerationTestRequests;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();

	auto Check = [this, &Generator](const TCHAR* Case, FVoxelNoiseGenerationRequest Base)
	{
		// The steep plane's terrain under the case's biomes and caves; the case's chunk size and voxel size
		const FVoxelNoiseGenerationRequest Steep = Requests::MakeSteepPlane();
		Base.NoiseParams = Steep.NoiseParams;
		Base.SeaLevel = Steep.SeaLevel;
		Base.HeightScale = Steep.HeightScale;
		Base.BaseHeight = Steep.BaseHeight;
		const int32 ChunkSize = Base.ChunkSize;
		const float VoxelSize = Base.VoxelSize;

		int64 DeepCompared = 0;
		int64 DeepDiffer = 0;
		int64 NearCompared = 0;
		int64 NearDiffer = 0;
		bool bGenerated = true;
		bool bHeightsSame = true;
		for (int32 CX = Base.ChunkCoord.X; CX <= Base.ChunkCoord.X + 1; ++CX)
		{
			const FIntVector Column0(CX, Base.ChunkCoord.Y, 0);
			FVoxelColumnHeights ColumnsOff;
			FVoxelColumnHeights ColumnsOn;
			BuildColumns(At(Base, Column0, false), ColumnsOff);
			BuildColumns(At(Base, Column0, true), ColumnsOn);
			bHeightsSame &= ColumnsOff.Heights == ColumnsOn.Heights && ColumnsOff.Heights.Num() == ChunkSize * ChunkSize;
			if (ColumnsOff.Heights.Num() != ChunkSize * ChunkSize)
			{
				continue;
			}
			for (int32 CZ = -2; CZ <= 1; ++CZ)
			{
				const FVoxelNoiseGenerationRequest RequestOff = At(Base, FIntVector(CX, Base.ChunkCoord.Y, CZ), false);
				TArray<FVoxelData> Off;
				TArray<FVoxelData> On;
				bGenerated &= Generator.GenerateChunkCPU(RequestOff, Off);
				bGenerated &= Generator.GenerateChunkCPU(At(Base, FIntVector(CX, Base.ChunkCoord.Y, CZ), true), On);
				if (Off.Num() != ChunkSize * ChunkSize * ChunkSize || On.Num() != Off.Num())
				{
					bGenerated = false;
					continue;
				}
				const FVector ChunkWorldPos = RequestOff.GetChunkWorldPosition();
				for (int32 Z = 0; Z < ChunkSize; ++Z)
				{
					// The voxel's Z as the generator forms it
					const double WorldZ = (ChunkWorldPos + FVector(0.0f, 0.0f, Z * VoxelSize)).Z;
					for (int32 Column = 0; Column < ChunkSize * ChunkSize; ++Column)
					{
						const int32 Index = Column + Z * ChunkSize * ChunkSize;
						const double Distance = FMath::Abs(WorldZ - static_cast<double>(ColumnsOff.Heights[Column])) / VoxelSize;
						const bool bSame = FMemory::Memcmp(&Off[Index], &On[Index], sizeof(FVoxelData)) == 0;
						if (Distance >= VOXELGEN_DENSITY_REACH_VOXELS)
						{
							++DeepCompared;
							DeepDiffer += bSame ? 0 : 1;
						}
						else
						{
							++NearCompared;
							NearDiffer += bSame ? 0 : 1;
						}
					}
				}
			}
		}
		AddInfo(FString::Printf(TEXT("%s: %lld deep voxels compared, %lld differ; %lld near voxels, %lld differ"),
			Case, DeepCompared, DeepDiffer, NearCompared, NearDiffer));
		TestTrue(FString::Printf(TEXT("%s: generation succeeds"), Case), bGenerated);
		TestTrue(FString::Printf(TEXT("%s: the flag moves no column's height"), Case), bHeightsSame);
		TestTrue(FString::Printf(TEXT("%s: deep voxels compared"), Case), DeepCompared > 0);
		TestEqual(FString::Printf(TEXT("%s: every voxel %.2f voxels or more from the height is the same"), Case, VOXELGEN_DENSITY_REACH_VOXELS), DeepDiffer, static_cast<int64>(0));
		TestTrue(FString::Printf(TEXT("%s: some nearer voxel differs (the flag acts)"), Case), NearDiffer >= 1);
	};

	{
		const Requests::FHeldRequest Held = Requests::MakePlaneCaves();
		Check(TEXT("plane_caves"), Held.Request);
	}
	{
		const Requests::FHeldRequest Held = Requests::MakePlaneBiomes();
		Check(TEXT("plane_biomes"), Held.Request);
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSlopeDensityVoxelAtTest, "VoxelWorlds.Generation.SlopeDensity.VoxelAtMatchesChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelSlopeDensityVoxelAtTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSlopeDensityTest;
	const FVoxelNoiseGenerationRequest Steep = VoxelGenerationTestRequests::MakeSteepPlane();

	// Two worlds of the steep plane's terrain, smooth meshing, naming a terrain shape asset: the flag on and off
	auto MakeConfig = [&Steep](bool bSlope)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Asset->Settings.bSlopeCorrectedDensity = bSlope;
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->TerrainShapeConfiguration = Asset;
		Config->NoiseParams = Steep.NoiseParams;
		Config->SeaLevel = Steep.SeaLevel;
		Config->HeightScale = Steep.HeightScale;
		Config->BaseHeight = Steep.BaseHeight;
		Config->ChunkSize = Steep.ChunkSize;
		Config->VoxelSize = Steep.VoxelSize;
		return Config;
	};
	const UVoxelWorldConfiguration* OnConfig = MakeConfig(true);
	const UVoxelWorldConfiguration* OffConfig = MakeConfig(false);
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*OnConfig);
	const TSharedRef<IVoxelWorldMode> ControlMode = FVoxelWorldModeFactory::Create(*OffConfig);
	if (!TestTrue(TEXT("the flagged mode has the flag"), Mode->UsesSlopeCorrectedDensity())
		|| !TestFalse(TEXT("the control mode has not"), ControlMode->UsesSlopeCorrectedDensity()))
	{
		return false;
	}

	const int32 ChunkSize = Steep.ChunkSize;
	const float VoxelSize = Steep.VoxelSize;
	const double BorderX = static_cast<double>(ChunkSize) * VoxelSize;
	// A flatten zone 600 uu across on the border between chunks (0, 0, Zc) and (1, 0, Zc), Zc the layer the surface crosses there
	const double NaturalHeight = Mode->GetSurfaceOnUpLine(FVector(BorderX, 0.0, 0.0), Steep.NoiseParams).Position.Z;
	const int32 LayerZ = FMath::FloorToInt(NaturalHeight / (static_cast<double>(ChunkSize) * VoxelSize));
	FVoxelNoiseGenerationRequest Base = Steep;
	FVoxelWorldModeFactory::FillGenerationRequest(*OnConfig, Base);
	Base.Conditioning = FVoxelConditioning::OfZones({ FVoxelConditioningZone(FVector2D(BorderX, 0.0), 300.0f, 200.0f, static_cast<float>(NaturalHeight) + 400.0f) });
	if (!TestTrue(TEXT("the request has the flag"), Base.bSlopeCorrectedDensity))
	{
		return false;
	}

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int64 Compared = 0;
	int64 Close = 0;
	int64 ControlClose = 0;
	bool bGenerated = true;
	for (int32 CX = 0; CX <= 1; ++CX)
	{
		FVoxelNoiseGenerationRequest Request = Base;
		Request.ChunkCoord = FIntVector(CX, 0, LayerZ);
		FVoxelColumnHeights Columns;
		FVoxelColumnHeights::Build(Request, *Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
		TArray<FVoxelData> Voxels;
		bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
		if (Voxels.Num() != ChunkSize * ChunkSize * ChunkSize || Columns.Heights.Num() != ChunkSize * ChunkSize)
		{
			bGenerated = false;
			continue;
		}
		const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
		for (int32 Z = 0; Z < ChunkSize; ++Z)
		{
			for (int32 Y = 0; Y < ChunkSize; ++Y)
			{
				for (int32 X = 0; X < ChunkSize; ++X)
				{
					const int32 Column = X + Y * ChunkSize;
					const FVector WorldPos = ChunkWorldPos + FVector(X * VoxelSize, Y * VoxelSize, Z * VoxelSize);
					if (FMath::Abs(WorldPos.Z - static_cast<double>(Columns.Heights[Column])) > 10.0 * VoxelSize)
					{
						continue;
					}
					const int32 ChunkDensity = Voxels[Column + Z * ChunkSize * ChunkSize].Density;
					const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(*Mode, WorldPos, VoxelSize, Request.NoiseParams, &Request.Conditioning,
						nullptr, FVoxelWaterLevels(), false, 0);
					const FVoxelData ControlRead = FVoxelSurfaceQuery::GenerateVoxelAt(*ControlMode, WorldPos, VoxelSize, Request.NoiseParams, &Request.Conditioning,
						nullptr, FVoxelWaterLevels(), false, 0);
					++Compared;
					Close += FMath::Abs(static_cast<int32>(Read.Density) - ChunkDensity) <= 2 ? 1 : 0;
					ControlClose += FMath::Abs(static_cast<int32>(ControlRead.Density) - ChunkDensity) <= 2 ? 1 : 0;
				}
			}
		}
	}
	Generator.Shutdown();

	AddInfo(FString::Printf(TEXT("layer %d; voxels compared %lld; the reader within 2 steps of the chunk on %lld; a reader without the flag on %lld"),
		LayerZ, Compared, Close, ControlClose));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("voxels compared"), Compared > 5000);
	TestTrue(TEXT("the reader's density is the chunk's (within 2 steps, 99 %)"), Close * 100 >= Compared * 99);
	// Control: a mode made from the same configuration with the asset's flag off, against the same flagged chunk
	TestTrue(TEXT("control: without the flag the reader disagrees"), ControlClose * 100 < Compared * 90);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSlopeDensityTimingTest, "VoxelWorlds.Generation.SlopeDensity.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVoxelSlopeDensityTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelSlopeDensityTest;
	namespace Requests = VoxelGenerationTestRequests;
	// The digest's chunks (VoxelGenerationDigest::ChunkOffsets) and repeats, so the lines compare with the digest's
	constexpr int32 NumOffsets = 4;
	const FIntVector Offsets[NumOffsets] = { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
	constexpr int32 Repeats = 3;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	bool bGenerated = true;

	// One case timed as the digest times one: its four chunks generated once, then Repeats more times timed; the mean
	// a chunk logged as "[GenTiming] <Line> ms=<ms>".
	auto TimeCase = [&](const TCHAR* Line, const FVoxelNoiseGenerationRequest& Base, bool bSlope)
	{
		for (const FIntVector& Offset : Offsets)
		{
			TArray<FVoxelData> Voxels;
			bGenerated &= Generator.GenerateChunkCPU(At(Base, Base.ChunkCoord + Offset, bSlope), Voxels);
		}
		const double Start = FPlatformTime::Seconds();
		for (int32 Repeat = 0; Repeat < Repeats; ++Repeat)
		{
			for (const FIntVector& Offset : Offsets)
			{
				TArray<FVoxelData> Voxels;
				Generator.GenerateChunkCPU(At(Base, Base.ChunkCoord + Offset, bSlope), Voxels);
			}
		}
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0 / (Repeats * NumOffsets);
		UE_LOG(LogTemp, Display, TEXT("[GenTiming] %s ms=%.2f"), Line, Ms);
	};

	// The steep plane with the flag ("steep" without it is the digest's own line)
	TimeCase(TEXT("steep_slopedensity"), Requests::MakeSteepPlane(), true);

	// A full world, off and on: the DigestExtra cases' requests (biomes, valleys, a line, a zone; the plane also caves,
	// a sea and a lake), so the flag's cost is measured on a world and not on the bare steep plane alone.
	{
		bool bFound = false;
		const Requests::FHeldRequest Held = Requests::MakePlaneAll(bFound);
		TestTrue(TEXT("plane_all: the valley floor site is found"), bFound);
		if (bFound)
		{
			TimeCase(TEXT("plane_all"), Held.Request, false);
			TimeCase(TEXT("plane_all_slopedensity"), Held.Request, true);
		}
	}
	{
		bool bFound = false;
		const Requests::FHeldRequest Held = Requests::MakeIslandAll(bFound);
		TestTrue(TEXT("island_all: the valley floor site is found"), bFound);
		if (bFound)
		{
			TimeCase(TEXT("island_all"), Held.Request, false);
			TimeCase(TEXT("island_all_slopedensity"), Held.Request, true);
		}
	}

	Generator.Shutdown();
	TestTrue(TEXT("generation succeeds"), bGenerated);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
