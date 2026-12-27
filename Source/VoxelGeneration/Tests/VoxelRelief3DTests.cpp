// Copyright Daniel Raquel. All Rights Reserved.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "VoxelNoiseTypes.h"
#include "VoxelRelief3D.h"
#include "VoxelTerrainShape.h"
#include "VoxelTerrainShapeConfiguration.h"
#include "VoxelWorldConfiguration.h"
#include "VoxelWorldModeFactory.h"
#include "IVoxelWorldMode.h"
#include "VoxelColumnHeights.h"
#include "VoxelBiomeSnapshot.h"
#include "InfinitePlaneWorldMode.h"
#include "IslandBowlWorldMode.h"
#include "VoxelChunkReliefColumns.h"
#include "VoxelChunkWaterColumns.h"
#include "VoxelWaterLevels.h"
#include "VoxelValleyNetwork.h"
#include "VoxelSurfaceQuery.h"
#include "VoxelCaveConfiguration.h"
#include "VoxelCaveQuery.h"
#include "VoxelTerrainConditioning.h"
#include "VoxelCPUNoiseGenerator.h"
#include "VoxelGenerationTestRequests.h"

#if WITH_DEV_AUTOMATION_TESTS

// ---------------------------------------------------------------------------
// The 3D relief's settings, parameters and fingerprint (the terrain variety plan).
//
// - Generation.Relief3D.Fingerprint: a world with the relief on, on a plane or island, has a term of its own, different
//   from the steep-face flag's (a block world's is its smooth twin's); the relief off, or with no amplitude, is the plain
//   world; a planet has no term, nor has a block world with the flag alone; the flag's term is unchanged; two worlds
//   differing in FarFieldRockShare alone (the far field's look, no voxel) have the same generation hash and fingerprint.
// - Generation.Relief3D.Params: the relief reaches the request and the world mode on a plane or island, a block world's
//   too, with the steep-face flag on the smooth ones alone; the parameters resolved from the settings; an amplitude past
//   the reach limit is clamped, with a warning.
// - Generation.Relief3D.BlockGenerates: the block relief plane's CPU chunk (no steep-face density) differs from the chunk
//   with the relief off in at least 1,000 voxels, all inside the band.
// - Generation.Relief3D.Keep.*: the keep weight (what stands on the height takes the relief's amplitude to 0): its four
//   terms, and per kind (a zone, a line, a valley, a water body) the chunk's table against the point form.
// - Generation.Relief3D.ColumnAmplitudesProduct: a column's amplitude is the product of every weight and the keep.
// - Generation.Relief3D.Defaults: the settings' defaults have the slope weight on with its floor at 0.5 (D231) and the
//   far field's rock share at 0 (D224); a world
//   whose asset turns the relief on and names nothing else gets them, and on the steep plane where the region mask is 1
//   a gentle column (a slope up to SlopeWeightStart) takes half the amplitude, a column at SlopeWeightFull or past it all.
//   Every other test names the slope weight's values it generates with (off, or on with its floor at 0.25, the defaults
//   it was written under) unless its subject is the settings' plumbing.
//
// The field and the density on the CPU, on the relief plane (MakeReliefPlane: chunks X, Y 0..1, every layer the band
// reaches):
// - Generation.Relief3D.Field: the band, the field and the gradient's divisor on given values; the band's edges keep
//   their solidity at the noise's extremes with a bias of 1 and of -1; the field is 0 at MeanSurfaceZ with the noise at
//   0 for positive and negative biases with a pull of 1.5, MeanSurfaceZ is the height with a bias of 0 and reads a pull
//   of 0 as 1.
// - Generation.Relief3D.OutsideBandIdentical: every voxel outside its column's band is the steep-face density's alone;
//   at least 5 % of those in it differ; with a zone, every voxel of a column of amplitude 0 is the steep-face density's.
// - Generation.Relief3D.SurfaceInsideBand: farther than the reach over the height is air, under it solid (bias 0, 1, -1).
// - Generation.Relief3D.Overhangs: columns crossing the surface three times or more exist with the relief, not without.
// - Generation.Relief3D.NoBadDensities: with the region mask's fades, at most 5 % of the edges crossing the surface have
//   both ends saturated.
// - Generation.Relief3D.NearLakeWaterIdentical: a chunk beside a lake whose water columns are the sea's alone gives the
//   voxels the request without the bodies gives.
// - Generation.Relief3D.Depths: the depth a material reads in the band (up, down, slanted, beyond the reach) and the
//   depth a cave reads (under the lowest ground the relief can make in the column), on given values.
// - Generation.Relief3D.GrassOnTop: on the material parity request (chunks X 4..5, Y -4..-1), ground the relief moved
//   more than 4 voxels takes the biomes' surface materials (those of the topmost solid voxels with the relief off), an
//   underside in the band (rock with air under it and rock over it) does not.
// - Generation.Relief3D.CavesStaySealed: on the caves parity request with every layer at 16 voxels, over the field chunks
//   and four layers under them, no cave-carved voxel, in the band or under it, is nearer the relief's surface (its field)
//   or the height than that; the run without the relief carves voxels the run with it does not. A second pass at bias
//   0.5 over the field chunks: at least 200 cave-carved voxels in the band, none with a field under 16 voxels.
// - Generation.Relief3D.VoxelAtMatchesChunk: the single-voxel reader (FVoxelSurfaceQuery::GenerateVoxelAt) gives the
//   chunk's density, caves included, within the relief's reach of the height plus 10 voxels (a world with the region
//   mask, bias 0.5, caves from 16 voxels, a flatten zone on a chunk border), and at the border's two voxel planes; a
//   reader of the same world with the relief off disagrees; FVoxelRelief3D::AmplitudeBoundAt is at least each column's
//   amplitude. A second pass, the same asserts, on a world with the slope weight on, the sea suppressed under a water
//   level at the chunks' lower quartile height (columns under it at amplitude 0) and a region mask that is 0 on part
//   of them.
// - Generation.Relief3D.Timing: "[GenTiming] <case> ms=<mean ms a chunk>", measured as Generation.SlopeDensity.Timing
//   measures (each chunk generated once, then three more times timed); nothing is asserted about the times. The cases:
//   steep_relief and steep_relief_base (the relief plane with the relief, and with the flag alone, on the digest's
//   chunks); plane_all_relief and island_all_relief (the DigestExtra worlds' chunks); plane_live_relief and
//   plane_live_slopedensity (the plane_all world with its valleys, line, zone and lake taken out, over every chunk
//   layer the band reaches, with the relief and with the flag alone); plane_world_masked_relief,
//   plane_world_slope_relief, plane_world_slopemid_relief and plane_world_slopedensity (the plane_live world with the
//   relief at its settings' defaults with the region mask on and the slope weight off (masked), the same with the slope
//   weight on and its floor at 0.25 (slope), the slope weight with its floor at 0.5 (slopemid: the settings' defaults
//   since D231), and the flag alone, over 100 chunk columns on a 10 x 10 lattice one every 19 chunks, each through every
//   layer the masked relief's band reaches: a world's mean, the budget's figure); the same four with the caves
//   off on both sides (plane_world_nocaves_*), and
//   plane_live_nocaves_relief / plane_live_nocaves_slopedensity: the relief's noise cost without the caves' saving
//   under live columns. With the environment variable VOXEL_RELIEF_TIMING_FLAG_FIRST=1 the flag side of each pair runs
//   first. "[ReliefStats] <case> ..." gives each relief case's live columns, columns of keep 0 (and with the valleys
//   alone), voxels in the band and noise samples a chunk; "[ReliefStats] plane_world sample: ...
//   sample_mask_live_share=<share>" the region mask's share over the plane_world sample's columns; and "[ReliefStats]
//   mask_live_share=<share> mask_mean=<mean>" the default region mask over a 480,000 uu square. "[ReliefTopTiming]
//   get_relief_top us=<mean>" and "[ReliefTopTiming] get_generated_surface us=<mean>": the mean microseconds of a
//   FVoxelSurfaceQuery::GetReliefTop call and of a GetGeneratedSurface call over 10,000 columns of the slopemid world
//   (a 100 x 100 lattice one every 4,560 uu), with the share of those columns that have the relief.
//   "[SampleSurfaceTiming] <height|top> run=<n> us=<mean>": FVoxelSurfaceQuery::SampleSurfacePoint over the same columns
//   with the relief-top argument unset (height) and set (top), five runs each, interleaved.
// ---------------------------------------------------------------------------

namespace VoxelRelief3DTest
{
	/** A configuration of the given kind naming an asset made by Edit (null: none), with 75 uu voxels */
	UVoxelWorldConfiguration* MakeConfig(EWorldMode Mode, EMeshingMode Meshing, TFunctionRef<void(FVoxelTerrainShapeSettings&)> Edit)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		Edit(Asset->Settings);
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = Mode;
		Config->MeshingMode = Meshing;
		Config->VoxelSize = 75.0f;
		Config->WorldSeed = 1234;
		Config->TerrainShapeConfiguration = Asset;
		return Config;
	}

	void ReliefOn(FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; }
	void ReliefOff(FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = false; }
	void FlagOnly(FVoxelTerrainShapeSettings& S) { S.bSlopeCorrectedDensity = true; }
	void Nothing(FVoxelTerrainShapeSettings&) {}

	/** The default relief's parameters on a plane, with the mask and the slope weight as asked, the slope weight's floor at 0.25 */
	FVoxelRelief3DParams MakeParamsWith(bool bMask, bool bSlope, bool bSea = false)
	{
		const UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
			[&](FVoxelTerrainShapeSettings& S)
			{
				S.Relief3D.bEnabled = true;
				S.Relief3D.bRegionMask = bMask;
				S.Relief3D.bSlopeWeight = bSlope;
				S.Relief3D.MinSlopeWeight = 0.25f;
				S.Relief3D.bSuppressUnderSea = bSea;
			});
		return FVoxelRelief3D::MakeParams(*Config);
	}

	/**
	 * How closely a chunk's keep table (chunk forms, float, the chunk's frame) and KeepAt (point forms, double) agree: 6.3e-6
	 * at most measured (a valley's side; a zone, a lake and a floor agree exactly, a line within 4e-7), with headroom
	 */
	constexpr float KeepAgreement = 1e-4f;

	/** A plane world mode of a request's terrain, carrying its relief and its valley network */
	TSharedRef<FInfinitePlaneWorldMode> MakeReliefMode(const FVoxelNoiseGenerationRequest& Request)
	{
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		TSharedRef<FInfinitePlaneWorldMode> Mode = MakeShared<FInfinitePlaneWorldMode>(TerrainParams);
		Mode->SetRelief3D(Request.Relief3D);
		Mode->SetValleyNetwork(Request.Valleys);
		return Mode;
	}

	/** @return A column's position, as FVoxelColumnHeights forms it: the chunk's origin plus X and Y times the voxel size */
	FVector ColumnPosition(const FVoxelNoiseGenerationRequest& Request, int32 X, int32 Y)
	{
		return Request.GetChunkWorldPosition() + FVector(X * Request.VoxelSize, Y * Request.VoxelSize, 0.0f);
	}

	/** @return The worst difference between a chunk's table and KeepAt at each of its columns' positions */
	float WorstTableVsPoint(const FVoxelNoiseGenerationRequest& Request, const FVoxelChunkReliefColumns& Table)
	{
		const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeReliefMode(Request);
		const FVoxelWaterLevels Water = Request.WaterBodies.IsValid() ? *Request.WaterBodies : FVoxelWaterLevels();
		const int32 N = Request.ChunkSize;
		float Worst = 0.0f;
		for (int32 Y = 0; Y < N; ++Y)
		{
			for (int32 X = 0; X < N; ++X)
			{
				const FVector P = ColumnPosition(Request, X, Y);
				const float Point = FVoxelRelief3D::KeepAt(*Mode, P.X, P.Y, &Request.Conditioning, Water);
				Worst = FMath::Max(Worst, FMath::Abs(Table.Get(X + Y * N) - Point));
			}
		}
		return Worst;
	}

	/** Reports how closely a table and KeepAt agree, and tests it against KeepAgreement */
	void CheckAgreement(FAutomationTestBase& Test, const FString& What, float Worst)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: the table and KeepAt differ by %g at most"), *What, Worst));
		Test.TestTrue(FString::Printf(TEXT("%s: the table is KeepAt (worst %g)"), *What, Worst), Worst <= KeepAgreement);
	}

	/** @return How many of a table's columns hold exactly a value */
	int32 CountKeep(const FVoxelChunkReliefColumns& Table, int32 NumColumns, float Value)
	{
		int32 Count = 0;
		for (int32 Column = 0; Column < NumColumns; ++Column)
		{
			Count += Table.Get(Column) == Value ? 1 : 0;
		}
		return Count;
	}

	/** Builds a plane request's column heights */
	void BuildPlaneColumns(const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		FInfinitePlaneWorldMode Mode(TerrainParams);
		Mode.SetBiomeContext(Request.BiomeConfiguration);
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
		FVoxelColumnHeights::Build(Request, Mode, Snapshot, Out);
	}

	/**
	 * A voxel's Z as the generator forms it: the chunk's origin plus its index times the voxel size, read as a float.
	 * @param Request The chunk's request
	 * @param Z The voxel's index along Z
	 * @return The Z
	 */
	float VoxelZ(const FVoxelNoiseGenerationRequest& Request, int32 Z)
	{
		return static_cast<float>((Request.GetChunkWorldPosition() + FVector(0.0f, 0.0f, Z * Request.VoxelSize)).Z);
	}

	/**
	 * The chunk layers of a column of chunks from its lowest height less the relief's reach under it to its highest plus
	 * the reach over it.
	 * @param Request A request at the column of chunks
	 * @param Columns Its columns
	 * @param Reach The relief whose reach is taken
	 * @param OutMinZ The lowest layer
	 * @param OutMaxZ The highest layer
	 */
	void FieldLayers(const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const FVoxelRelief3DParams& Reach,
		int32& OutMinZ, int32& OutMaxZ)
	{
		float Low = TNumericLimits<float>::Max();
		float High = TNumericLimits<float>::Lowest();
		for (const float Height : Columns.Heights)
		{
			Low = FMath::Min(Low, Height);
			High = FMath::Max(High, Height);
		}
		const double Size = Request.ChunkSize * Request.VoxelSize;
		OutMinZ = FMath::FloorToInt32((Low - Reach.ReachBelow() - Request.WorldOrigin.Z) / Size);
		OutMaxZ = FMath::FloorToInt32((High + Reach.ReachAbove() - Request.WorldOrigin.Z) / Size);
	}

	/** The field tests' chunks: X and Y from 0 to FieldChunks - 1 */
	constexpr int32 FieldChunks = 2;

	/**
	 * Generates a request's field chunks (X, Y 0..1; every layer FieldLayers gives for the request's own relief) and
	 * visits each.
	 * @param Generator An initialised CPU generator
	 * @param Base The request (its relief on)
	 * @param Visit Called per chunk with its request, its columns (built from the request) and its voxels
	 * @param ExtraLayersBelow Chunk layers added under the lowest FieldLayers gives
	 * @return Whether every chunk generated
	 */
	bool ForEachFieldChunk(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base,
		TFunctionRef<void(const FVoxelNoiseGenerationRequest&, const FVoxelColumnHeights&, const TArray<FVoxelData>&)> Visit,
		int32 ExtraLayersBelow = 0)
	{
		const int32 N = Base.ChunkSize;
		bool bGenerated = true;
		for (int32 CY = 0; CY < FieldChunks; ++CY)
		{
			for (int32 CX = 0; CX < FieldChunks; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = FIntVector(CX, CY, 0);
				FVoxelColumnHeights Columns;
				BuildPlaneColumns(Request, Columns);
				if (Columns.Heights.Num() != N * N || Columns.ReliefAmplitudes.Num() != N * N)
				{
					bGenerated = false;
					continue;
				}
				int32 MinZ = 0;
				int32 MaxZ = 0;
				FieldLayers(Request, Columns, Base.Relief3D, MinZ, MaxZ);
				for (int32 CZ = MinZ - ExtraLayersBelow; CZ <= MaxZ; ++CZ)
				{
					Request.ChunkCoord.Z = CZ;
					TArray<FVoxelData> Voxels;
					bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
					if (Voxels.Num() != N * N * N)
					{
						bGenerated = false;
						continue;
					}
					Visit(Request, Columns, Voxels);
				}
			}
		}
		return bGenerated;
	}

	/**
	 * Whether a voxel of a chunk is in its column's band.
	 * @param Request The chunk's request (its relief)
	 * @param Columns The chunk's columns
	 * @param Column The column's index
	 * @param Z The voxel's index along Z
	 * @return FVoxelRelief3D::InBand at the voxel
	 */
	bool VoxelInBand(const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, int32 Column, int32 Z)
	{
		return FVoxelRelief3D::InBand(Request.Relief3D, Columns.Heights[Column], VoxelZ(Request, Z), Columns.ReliefAmplitudes[Column]);
	}

	/** @return Whether two voxels are equal in all of FVoxelData */
	bool SameVoxel(const FVoxelData& A, const FVoxelData& B)
	{
		return FMemory::Memcmp(&A, &B, sizeof(FVoxelData)) == 0;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DBlockGeneratesTest,
	"VoxelWorlds.Generation.Relief3D.BlockGenerates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DBlockGeneratesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;

	// The block relief plane (the relief with no steep-face density) against the same chunk with the relief off
	const FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeReliefBlockPlane();
	FVoxelNoiseGenerationRequest Without = Request;
	Without.Relief3D = FVoxelRelief3DParams();

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	TArray<FVoxelData> With, Plain;
	Generator.GenerateChunkCPU(Request, With);
	Generator.GenerateChunkCPU(Without, Plain);
	Generator.Shutdown();

	const int32 N = Request.ChunkSize;
	if (!TestEqual(TEXT("both chunks generate"), With.Num(), N * N * N) || !TestEqual(TEXT("both chunks generate (off)"), Plain.Num(), N * N * N))
	{
		return false;
	}
	FVoxelColumnHeights Columns;
	BuildPlaneColumns(Request, Columns);
	if (!TestEqual(TEXT("an amplitude a column"), Columns.ReliefAmplitudes.Num(), N * N))
	{
		return false;
	}
	int32 Differ = 0;
	int32 OutsideBand = 0;
	for (int32 Index = 0; Index < With.Num(); ++Index)
	{
		if (SameVoxel(With[Index], Plain[Index]))
		{
			continue;
		}
		++Differ;
		OutsideBand += VoxelInBand(Request, Columns, Index % (N * N), Index / (N * N)) ? 0 : 1;
	}
	AddInfo(FString::Printf(TEXT("the relief changes %d of %d voxels of the block plane's chunk, %d outside the band"), Differ, With.Num(), OutsideBand));
	TestTrue(TEXT("the relief changes at least 1,000 voxels"), Differ >= 1000);
	TestEqual(TEXT("no voxel outside the band differs"), OutsideBand, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DFingerprintTest,
	"VoxelWorlds.Generation.Relief3D.Fingerprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DFingerprintTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const UVoxelWorldConfiguration* Plain = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, Nothing);
	const UVoxelWorldConfiguration* FlagOnlyConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, FlagOnly);
	const UVoxelWorldConfiguration* Relief = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefAmplitude1200 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 1200.0f; });
	const UVoxelWorldConfiguration* ReliefMargin400 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.WaterMargin = 400.0f; });
	const UVoxelWorldConfiguration* ReliefOffConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOff);
	const UVoxelWorldConfiguration* ReliefZero = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 0.0f; });
	const UVoxelWorldConfiguration* ReliefRockShare0 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.FarFieldRockShare = 0.0f; });
	const UVoxelWorldConfiguration* ReliefRockShare1 = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.FarFieldRockShare = 1.0f; });
	const UVoxelWorldConfiguration* ReliefPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, ReliefOn);
	const UVoxelWorldConfiguration* PlainCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, Nothing);
	const UVoxelWorldConfiguration* FlagOnlyCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, FlagOnly);

	const FVoxelWorldFingerprint FPlain = FVoxelWorldModeFactory::MakeFingerprint(*Plain);
	const FVoxelWorldFingerprint FFlagOnly = FVoxelWorldModeFactory::MakeFingerprint(*FlagOnlyConfig);
	const FVoxelWorldFingerprint FRelief = FVoxelWorldModeFactory::MakeFingerprint(*Relief);
	const FVoxelWorldFingerprint FReliefAmplitude1200 = FVoxelWorldModeFactory::MakeFingerprint(*ReliefAmplitude1200);
	const FVoxelWorldFingerprint FReliefMargin400 = FVoxelWorldModeFactory::MakeFingerprint(*ReliefMargin400);
	const FVoxelWorldFingerprint FReliefOff = FVoxelWorldModeFactory::MakeFingerprint(*ReliefOffConfig);
	const FVoxelWorldFingerprint FReliefZero = FVoxelWorldModeFactory::MakeFingerprint(*ReliefZero);

	TestEqual(TEXT("T1's world keeps its term"), FVoxelTerrainShape::GetFingerprintTerm(*FlagOnlyConfig),
		FString::Printf(TEXT("TerrainShape=1:%08X"), FCrc::StrCrc32(TEXT("SlopeDensity=1"))));
	TestFalse(TEXT("the relief has a term"), FVoxelTerrainShape::GetFingerprintTerm(*Relief).IsEmpty());
	TestFalse(TEXT("the relief's saves are not T1's"), FRelief.Matches(FFlagOnly));
	TestFalse(TEXT("another amplitude is another world"), FRelief.Matches(FReliefAmplitude1200));
	TestFalse(TEXT("another water margin is another world"), FRelief.Matches(FReliefMargin400));
	TestTrue(TEXT("relief off in the asset: the plain world's fingerprint"), FReliefOff.Matches(FPlain));
	TestTrue(TEXT("amplitude 0: the plain world's fingerprint"), FReliefZero.Matches(FPlain));
	// The far field's rock share changes no voxel (D224 (a)): two worlds differing in it alone share their hash and saves
	TestEqual(TEXT("the far field's rock share is not in the generation hash"),
		ReliefRockShare0->TerrainShapeConfiguration->Settings.GetGenerationHash(), ReliefRockShare1->TerrainShapeConfiguration->Settings.GetGenerationHash());
	TestTrue(TEXT("the far field's rock share is not in the fingerprint"),
		FVoxelWorldModeFactory::MakeFingerprint(*ReliefRockShare0).Matches(FVoxelWorldModeFactory::MakeFingerprint(*ReliefRockShare1)));
	TestTrue(TEXT("the default share's world is the same world"), FVoxelWorldModeFactory::MakeFingerprint(*ReliefRockShare0).Matches(FRelief));
	TestEqual(TEXT("the generation version does not move"), FRelief.GenerationVersion, FVoxelWorldModeFactory::GenerationVersion);
	TestTrue(TEXT("a planet has no term"), FVoxelTerrainShape::GetFingerprintTerm(*ReliefPlanet).IsEmpty());
	// A block world takes the relief alone (D435): its term is its smooth twin's (the meshing mode is the fingerprint's own
	// field), so a save made before the world opted in is refused; the steep-face flag alone gives it none
	TestEqual(TEXT("a block relief world has its smooth twin's term"), FVoxelTerrainShape::GetFingerprintTerm(*ReliefCubic),
		FVoxelTerrainShape::GetFingerprintTerm(*Relief));
	TestFalse(TEXT("a block relief world's saves are not the block world's without it"),
		FVoxelWorldModeFactory::MakeFingerprint(*ReliefCubic).Matches(FVoxelWorldModeFactory::MakeFingerprint(*PlainCubic)));
	TestTrue(TEXT("a block world with the steep-face flag alone has no term"),
		FVoxelTerrainShape::GetFingerprintTerm(*FlagOnlyCubic).IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DParamsTest,
	"VoxelWorlds.Generation.Relief3D.Params",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DParamsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const UVoxelWorldConfiguration* Relief = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefIsland = MakeConfig(EWorldMode::IslandBowl, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefOffConfig = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOff);
	const UVoxelWorldConfiguration* Plain = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, Nothing);
	const UVoxelWorldConfiguration* ReliefPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, ReliefOn);
	const UVoxelWorldConfiguration* ReliefCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic, ReliefOn);

	const UVoxelWorldConfiguration* ReliefCubicIsland = MakeConfig(EWorldMode::IslandBowl, EMeshingMode::Cubic, ReliefOn);
	const UVoxelWorldConfiguration* ReliefAndFlagCubic = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::Cubic,
		[](FVoxelTerrainShapeSettings& S) { S.bSlopeCorrectedDensity = true; S.Relief3D.bEnabled = true; });

	// A block world takes the relief and never the steep-face density (D263 (4), D435)
	struct FCase { const TCHAR* Name; const UVoxelWorldConfiguration* Config; bool bRelief; bool bFlag; };
	const FCase Cases[] = {
		{ TEXT("Relief"), Relief, true, true },
		{ TEXT("ReliefIsland"), ReliefIsland, true, true },
		{ TEXT("ReliefOff"), ReliefOffConfig, false, false },
		{ TEXT("Plain"), Plain, false, false },
		{ TEXT("ReliefPlanet"), ReliefPlanet, false, false },
		{ TEXT("ReliefCubic"), ReliefCubic, true, false },
		{ TEXT("ReliefCubicIsland"), ReliefCubicIsland, true, false },
		{ TEXT("ReliefAndFlagCubic"), ReliefAndFlagCubic, true, false },
	};
	for (const FCase& Case : Cases)
	{
		FVoxelNoiseGenerationRequest Request;
		FVoxelWorldModeFactory::FillGenerationRequest(*Case.Config, Request);
		TestEqual(FString::Printf(TEXT("%s: the request's relief"), Case.Name), Request.Relief3D.bEnabled, Case.bRelief);
		TestEqual(FString::Printf(TEXT("%s: the request's flag"), Case.Name), Request.bSlopeCorrectedDensity, Case.bFlag);
		const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*Case.Config);
		TestEqual(FString::Printf(TEXT("%s: the mode has a relief"), Case.Name), Mode->GetRelief3D() != nullptr, Case.bRelief);
		TestEqual(FString::Printf(TEXT("%s: the mode's flag"), Case.Name), Mode->UsesSlopeCorrectedDensity(), Case.bFlag);
	}

	const FVoxelRelief3DParams Params = FVoxelRelief3D::MakeParams(*Relief);
	TestEqual(TEXT("frequency is 1 / wavelength"), Params.Frequency, 1.0f / 3300.0f);
	TestEqual(TEXT("reach under the height"), Params.ReachBelow(), 1800.0f);
	TestEqual(TEXT("reach over the height"), Params.ReachAbove(), 1200.0f);
	TestEqual(TEXT("the mask's seed follows the relief's"), Params.MaskSeed, Params.Seed + 1);
	TestEqual(TEXT("the seed is the world's plus the offset"), Params.Seed, 1234 + 7919);

	const UVoxelWorldConfiguration* Large = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.Amplitude = 9000.0f; S.Relief3D.Bias = -0.5f; });
	bool bClamped = false;
	const FVoxelRelief3DParams Clamped = FVoxelRelief3D::MakeParams(*Large, &bClamped);
	TestEqual(TEXT("an amplitude past 64 voxels of reach is clamped"), Clamped.ReachBelow(), 4800.0f);
	TestTrue(TEXT("the clamp is reported"), bClamped);
	bool bPlainClamped = true;
	FVoxelRelief3D::MakeParams(*Relief, &bPlainClamped);
	TestFalse(TEXT("no clamp is reported for a small amplitude"), bPlainClamped);

	// The one warning comes from making the world mode; the request, filled for every chunk, logs nothing
	AddExpectedError(TEXT("3D relief"), EAutomationExpectedErrorFlags::Contains, 1);
	const TSharedRef<IVoxelWorldMode> LargeMode = FVoxelWorldModeFactory::Create(*Large);
	TestEqual(TEXT("the mode carries the clamped reach"), LargeMode->GetRelief3D()->ReachBelow(), 4800.0f);
	for (int32 Call = 0; Call < 3; ++Call)
	{
		FVoxelNoiseGenerationRequest Request;
		FVoxelWorldModeFactory::FillGenerationRequest(*Large, Request);
		TestEqual(TEXT("the request carries the clamped reach"), Request.Relief3D.ReachBelow(), 4800.0f);
	}

	const UVoxelWorldConfiguration* Inverted = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring,
		[](FVoxelTerrainShapeSettings& S) { S.Relief3D.bEnabled = true; S.Relief3D.SlopeWeightStart = 1.0f; S.Relief3D.SlopeWeightFull = 0.5f; });
	const FVoxelRelief3DParams InvertedParams = FVoxelRelief3D::MakeParams(*Inverted);
	TestTrue(TEXT("the slope weight's full is over its start"), InvertedParams.SlopeWeightFull > InvertedParams.SlopeWeightStart);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DNoiseTest,
	"VoxelWorlds.Generation.Relief3D.Noise",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DNoiseTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelRelief3DParams Relief = MakeParamsWith(false, false);
	const FVector Origin(1000037.5, -1999887.5, 0.0);
	float Min = TNumericLimits<float>::Max();
	float Max = TNumericLimits<float>::Lowest();
	int32 OutOfRange = 0;
	float WorstSplit = 0.0f;
	float WorstScale = 0.0f;
	FVoxelRelief3DParams Scaled = Relief;
	Scaled.VerticalScale = 2.0f;
	for (int32 Index = 0; Index < 4096; ++Index)
	{
		const FVector3f Offset(300.0f * (Index % 16), 300.0f * ((Index / 16) % 16), 300.0f * (Index / 256));
		const float Value = FVoxelRelief3D::Noise(Relief, Origin, Offset);
		OutOfRange += (Value < -1.0f || Value > 1.0f) ? 1 : 0;
		Min = FMath::Min(Min, Value);
		Max = FMath::Max(Max, Value);
		const float Moved = FVoxelRelief3D::Noise(Relief, Origin + FVector(Offset), FVector3f::ZeroVector);
		WorstSplit = FMath::Max(WorstSplit, FMath::Abs(Value - Moved));
		const float ScaledValue = FVoxelRelief3D::Noise(Scaled, Origin, Offset);
		const float Doubled = FVoxelRelief3D::Noise(Relief, Origin, FVector3f(Offset.X, Offset.Y, 2.0f * Offset.Z));
		WorstScale = FMath::Max(WorstScale, FMath::Abs(ScaledValue - Doubled));
	}
	TestEqual(TEXT("every value is in [-1, 1]"), OutOfRange, 0);
	TestTrue(FString::Printf(TEXT("the values span at least 1.0 (%.3f to %.3f)"), Min, Max), Max - Min >= 1.0f);
	TestTrue(FString::Printf(TEXT("origin + offset is the position's noise (worst %g)"), WorstSplit), WorstSplit <= 1e-3f);
	TestTrue(FString::Printf(TEXT("the vertical scale multiplies z (worst %g)"), WorstScale), WorstScale <= 1e-3f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DMaskTest,
	"VoxelWorlds.Generation.Relief3D.Mask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DMaskTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const FVector Origin(1000037.5, -1999887.5, 0.0);
	const FVoxelRelief3DParams Off = MakeParamsWith(false, false);
	const FVoxelRelief3DParams On = MakeParamsWith(true, false);
	int32 NotOne = 0;
	int32 OutOfRange = 0;
	int32 Zeros = 0;
	int32 Ones = 0;
	int32 Over = 0;
	for (int32 Y = 0; Y < 64; ++Y)
	{
		for (int32 X = 0; X < 64; ++X)
		{
			const FVector3f Offset(2000.0f * X, 2000.0f * Y, 0.0f);
			NotOne += FVoxelRelief3D::RegionMask(Off, Origin, Offset) != 1.0f ? 1 : 0;
			const float Mask = FVoxelRelief3D::RegionMask(On, Origin, Offset);
			OutOfRange += (Mask < 0.0f || Mask > 1.0f) ? 1 : 0;
			Zeros += Mask == 0.0f ? 1 : 0;
			Ones += Mask == 1.0f ? 1 : 0;
			Over += Mask > 0.0f ? 1 : 0;
		}
	}
	TestEqual(TEXT("no mask is 1 everywhere"), NotOne, 0);
	TestEqual(TEXT("the mask is in [0, 1]"), OutOfRange, 0);
	TestTrue(TEXT("the mask has a 0 and a 1"), Zeros > 0 && Ones > 0);
	TestTrue(FString::Printf(TEXT("between 20%% and 80%% of the columns are over 0 (%d of 4096)"), Over), Over >= 819 && Over <= 3277);

	const FVoxelRelief3DParams SlopeOff = MakeParamsWith(false, false);
	const FVoxelRelief3DParams SlopeOn = MakeParamsWith(false, true);
	TestEqual(TEXT("no slope weight is 1"), FVoxelRelief3D::SlopeWeight(SlopeOff, 0.0f), 1.0f);
	TestTrue(TEXT("the weight at 0.5"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 0.5f), 0.25f, 1e-4f));
	TestTrue(TEXT("the weight at 1.5"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 1.5f), 1.0f, 1e-4f));
	TestTrue(TEXT("the weight at 1.0"), FMath::IsNearlyEqual(FVoxelRelief3D::SlopeWeight(SlopeOn, 1.0f), 0.625f, 1e-4f));

	FVoxelRelief3DParams SeaOff = MakeParamsWith(false, false, false);
	FVoxelRelief3DParams SeaOn = MakeParamsWith(false, false, true);
	SeaOn.WaterMargin = 800.0f;
	TestEqual(TEXT("no suppression keeps 1"), FVoxelRelief3D::SeaKeep(SeaOff, -10.0f, true, 0.0f), 1.0f);
	TestEqual(TEXT("no water level keeps 1"), FVoxelRelief3D::SeaKeep(SeaOn, -10.0f, false, 0.0f), 1.0f);
	TestEqual(TEXT("under the sea"), FVoxelRelief3D::SeaKeep(SeaOn, -10.0f, true, 0.0f), 0.0f);
	TestTrue(TEXT("half the margin"), FMath::IsNearlyEqual(FVoxelRelief3D::SeaKeep(SeaOn, 400.0f, true, 0.0f), 0.5f, 1e-4f));
	TestEqual(TEXT("past the margin"), FVoxelRelief3D::SeaKeep(SeaOn, 900.0f, true, 0.0f), 1.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DColumnAmplitudesTest,
	"VoxelWorlds.Generation.Relief3D.ColumnAmplitudes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DColumnAmplitudesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	auto BuildColumns = [](const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		const FWorldModeTerrainParams TerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight);
		FInfinitePlaneWorldMode Mode(TerrainParams);
		Mode.SetBiomeContext(Request.BiomeConfiguration);
		const FVoxelBiomeSnapshot Snapshot = FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration);
		FVoxelColumnHeights::Build(Request, Mode, Snapshot, Out);
	};

	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeSteepPlane();
	Request.bSlopeCorrectedDensity = true;
	Request.Relief3D = MakeParamsWith(false, false);
	const int32 N = Request.ChunkSize;
	FVoxelColumnHeights Columns;
	BuildColumns(Request, Columns);
	TestEqual(TEXT("an amplitude a column"), Columns.ReliefAmplitudes.Num(), N * N);
	TestEqual(TEXT("a gradient a column"), Columns.HeightGradients.Num(), N * N);
	int32 Wrong = 0;
	for (const float Amplitude : Columns.ReliefAmplitudes)
	{
		Wrong += Amplitude != Request.Relief3D.Amplitude ? 1 : 0;
	}
	TestEqual(TEXT("every amplitude is the setting's"), Wrong, 0);
	if (Columns.HeightGradients.Num() == N * N)
	{
		const int32 Column = 5 + 7 * N;
		const FVector2f Expected((Columns.Heights[Column + 1] - Columns.Heights[Column - 1]) / (2.0f * Request.VoxelSize),
			(Columns.Heights[Column + N] - Columns.Heights[Column - N]) / (2.0f * Request.VoxelSize));
		TestTrue(TEXT("an interior gradient is the central difference"), Columns.HeightGradients[Column].Equals(Expected, 1e-6f));
	}

	// Off: nothing is built
	FVoxelNoiseGenerationRequest OffRequest = VoxelGenerationTestRequests::MakeSteepPlane();
	OffRequest.bSlopeCorrectedDensity = true;
	FVoxelColumnHeights OffColumns;
	BuildColumns(OffRequest, OffColumns);
	TestEqual(TEXT("off: no amplitudes"), OffColumns.ReliefAmplitudes.Num(), 0);
	TestEqual(TEXT("off: no gradients"), OffColumns.HeightGradients.Num(), 0);

	// The slope weight scales each column
	FVoxelNoiseGenerationRequest Weighted = Request;
	Weighted.Relief3D = MakeParamsWith(false, true);
	FVoxelColumnHeights WeightedColumns;
	BuildColumns(Weighted, WeightedColumns);
	float Worst = 0.0f;
	if (WeightedColumns.ReliefAmplitudes.Num() == N * N)
	{
		for (int32 Column = 0; Column < N * N; ++Column)
		{
			const float Expected = Weighted.Relief3D.Amplitude
				* FVoxelRelief3D::SlopeWeight(Weighted.Relief3D, WeightedColumns.HeightGradients[Column].Size());
			Worst = FMath::Max(Worst, FMath::Abs(WeightedColumns.ReliefAmplitudes[Column] - Expected));
		}
	}
	else
	{
		AddError(TEXT("the weighted build has no amplitudes"));
	}
	TestTrue(FString::Printf(TEXT("a weighted amplitude is Amplitude * SlopeWeight (worst %g)"), Worst), Worst <= 1e-3f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DDefaultsTest,
	"VoxelWorlds.Generation.Relief3D.Defaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	// The settings' defaults (D231): the region mask and the slope weight on, the slope weight's floor at 0.5
	const FVoxelRelief3DSettings Defaults;
	TestTrue(TEXT("the region mask is on by default"), Defaults.bRegionMask);
	TestTrue(TEXT("the slope weight is on by default"), Defaults.bSlopeWeight);
	TestEqual(TEXT("the slope weight's floor is 0.5 by default"), Defaults.MinSlopeWeight, 0.5f);
	const FVoxelTerrainShapeSettings ShapeDefaults;
	TestTrue(TEXT("a terrain shape's relief takes the same defaults"),
		ShapeDefaults.Relief3D.bSlopeWeight && ShapeDefaults.Relief3D.MinSlopeWeight == 0.5f);
	// The far field's rock share is 0 by default (D224 (a), decided with the default at 0)
	TestEqual(TEXT("the far field's rock share is 0 by default"), Defaults.FarFieldRockShare, 0.0f);
	TestEqual(TEXT("a terrain shape's relief takes the same rock share"), ShapeDefaults.Relief3D.FarFieldRockShare, 0.0f);

	// The path a world takes: an asset that turns the relief on and names nothing else, resolved by MakeParams
	const UVoxelWorldConfiguration* Config = MakeConfig(EWorldMode::InfinitePlane, EMeshingMode::DualContouring, ReliefOn);
	const FVoxelRelief3DParams Params = FVoxelRelief3D::MakeParams(*Config);
	TestTrue(TEXT("the world's relief has the region mask"), Params.bEnabled && Params.bRegionMask);
	TestTrue(TEXT("the world's relief has the slope weight"), Params.bSlopeWeight);
	TestEqual(TEXT("the world's slope weight floor"), Params.MinSlopeWeight, 0.5f);
	TestEqual(TEXT("the world's far-field rock share"), Params.FarFieldRockShare, 0.0f);

	// A column's amplitude as a chunk builds it (FVoxelColumnHeights), on the steep plane's hills, where the region mask
	// is 1: half the amplitude on gentle ground (a slope up to SlopeWeightStart), all of it at SlopeWeightFull or past it.
	// The chunks: X and Y -10 to 10 in steps of 2 (about 48,000 uu a side, most of a mask wavelength), until both kinds of
	// column are found often enough.
	FVoxelNoiseGenerationRequest Base = VoxelGenerationTestRequests::MakeSteepPlane();
	Base.bSlopeCorrectedDensity = true;
	Base.Relief3D = Params;
	const int32 N = Base.ChunkSize;
	constexpr int32 Enough = 64;
	int32 Gentle = 0;
	int32 Steep = 0;
	float WorstGentle = 0.0f;
	float WorstSteep = 0.0f;
	for (int32 Y = -10; Y <= 10 && (Gentle < Enough || Steep < Enough); Y += 2)
	{
		for (int32 X = -10; X <= 10 && (Gentle < Enough || Steep < Enough); X += 2)
		{
			FVoxelNoiseGenerationRequest Request = Base;
			Request.ChunkCoord = FIntVector(X, Y, 0);
			FVoxelColumnHeights Columns;
			BuildPlaneColumns(Request, Columns);
			if (Columns.ReliefAmplitudes.Num() != N * N || Columns.HeightGradients.Num() != N * N)
			{
				AddError(FString::Printf(TEXT("chunk (%d, %d): the build has no amplitudes"), X, Y));
				return false;
			}
			const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
			for (int32 Column = 0; Column < N * N; ++Column)
			{
				const FVector3f Offset(static_cast<float>(Column % N) * Request.VoxelSize, static_cast<float>(Column / N) * Request.VoxelSize, 0.0f);
				if (FVoxelRelief3D::RegionMask(Params, ChunkWorldPos, Offset) != 1.0f)
				{
					continue;
				}
				const float Slope = Columns.HeightGradients[Column].Size();
				const float Amplitude = Columns.ReliefAmplitudes[Column];
				if (Slope <= Params.SlopeWeightStart)
				{
					++Gentle;
					WorstGentle = FMath::Max(WorstGentle, FMath::Abs(Amplitude - 0.5f * Params.Amplitude));
				}
				else if (Slope >= Params.SlopeWeightFull)
				{
					++Steep;
					WorstSteep = FMath::Max(WorstSteep, FMath::Abs(Amplitude - Params.Amplitude));
				}
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d gentle and %d steep columns where the mask is 1"), Gentle, Steep));
	TestTrue(FString::Printf(TEXT("gentle and steep columns where the mask is 1 were found (%d, %d)"), Gentle, Steep), Gentle > 0 && Steep > 0);
	TestTrue(FString::Printf(TEXT("a gentle column takes half the amplitude (worst %g uu off)"), WorstGentle), WorstGentle <= 1e-3f);
	TestTrue(FString::Printf(TEXT("a steep column takes all of it (worst %g uu off)"), WorstSteep), WorstSteep <= 1e-3f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DColumnAmplitudesProductTest,
	"VoxelWorlds.Generation.Relief3D.ColumnAmplitudesProduct",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DColumnAmplitudesProductTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	// Every weight on: the region mask (a threshold of 0 and a wide fade, so it is between 0.5 and 1 here), the slope, the
	// sea at 0 on hills either side of it, and a zone in the middle of the chunk.
	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeSteepPlane();
	Request.bSlopeCorrectedDensity = true;
	Request.Relief3D = MakeParamsWith(true, true, true);
	Request.Relief3D.MaskThreshold = 0.0f;
	Request.Relief3D.MaskFade = 0.5f;
	Request.bEnableWaterLevel = true;
	Request.WaterLevel = 0.0f;
	Request.Conditioning.Zones.Add(FVoxelConditioningZone(FVector2D(1200.0, 1200.0), 300.0f, 600.0f, 500.0f, 1.0f));
	const int32 N = Request.ChunkSize;

	FVoxelColumnHeights Columns;
	BuildPlaneColumns(Request, Columns);
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	if (Columns.ReliefAmplitudes.Num() != N * N || Columns.HeightGradients.Num() != N * N)
	{
		AddError(TEXT("the build has no amplitudes"));
		return false;
	}
	const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
	float Worst = 0.0f;
	int32 Over = 0;
	int32 Kept = 0;
	for (int32 Y = 0; Y < N; ++Y)
	{
		for (int32 X = 0; X < N; ++X)
		{
			const int32 Column = X + Y * N;
			const FVector3f Offset(static_cast<float>(X) * Request.VoxelSize, static_cast<float>(Y) * Request.VoxelSize, 0.0f);
			const float Expected = Request.Relief3D.Amplitude
				* FVoxelRelief3D::RegionMask(Request.Relief3D, ChunkWorldPos, Offset)
				* FVoxelRelief3D::SlopeWeight(Request.Relief3D, Columns.HeightGradients[Column].Size())
				* FVoxelRelief3D::SeaKeep(Request.Relief3D, Columns.Heights[Column], true, Request.WaterLevel)
				* Table.Get(Column);
			Worst = FMath::Max(Worst, FMath::Abs(Columns.ReliefAmplitudes[Column] - Expected));
			Over += Columns.ReliefAmplitudes[Column] > 0.0f ? 1 : 0;
			Kept += Table.Get(Column) == 0.0f ? 1 : 0;
		}
	}
	TestTrue(FString::Printf(TEXT("an amplitude is Amplitude * RegionMask * SlopeWeight * SeaKeep * Keep (worst %g)"), Worst), Worst <= 1e-3f);
	TestTrue(FString::Printf(TEXT("some columns keep an amplitude (%d)"), Over), Over > 0);
	TestTrue(FString::Printf(TEXT("the zone takes some columns' to 0 (%d)"), Kept), Kept > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepTermsTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Terms",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepTermsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelRelief3DParams R = MakeParamsWith(false, false);
	R.WaterMargin = 800.0f;
	TestEqual(TEXT("nothing stands: 1"), FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 0.0f, R.WaterMargin), 1.0f);
	TestEqual(TEXT("a zone's keep of 0"), FVoxelRelief3D::KeepFromTerms(R, 0.0f, 0.0f, 0.0f, R.WaterMargin), 0.0f);
	TestEqual(TEXT("a line's profile of 1"), FVoxelRelief3D::KeepFromTerms(R, 1.0f, 1.0f, 0.0f, R.WaterMargin), 0.0f);
	TestEqual(TEXT("a valley's floor"), FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 1.0f, R.WaterMargin), 0.0f);
	TestEqual(TEXT("in a water body"), FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 0.0f, 0.0f), 0.0f);
	TestEqual(TEXT("a valley weight of 0.5"), FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 0.5f, R.WaterMargin), 1.0f);
	TestTrue(TEXT("a valley weight of 0.75"), FMath::IsNearlyEqual(FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 0.75f, R.WaterMargin), 0.5f, 1e-5f));
	TestTrue(TEXT("400 uu from a body with a margin of 800"), FMath::IsNearlyEqual(FVoxelRelief3D::KeepFromTerms(R, 1.0f, 0.0f, 0.0f, 400.0f), 0.5f, 1e-5f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepZoneTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Zone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepZoneTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeMaterialParityRequest(nullptr);
	Request.Relief3D = MakeParamsWith(false, false);
	const FVoxelConditioningZone& Zone = Request.Conditioning.Zones[0];
	const double Beyond = Zone.InnerRadius + Zone.FalloffWidth + 1.0;
	const double Across = Zone.InnerRadius + 0.5 * Zone.FalloffWidth;
	TestEqual(TEXT("the profile is 1 at the centre"), Zone.GetProfileAt(Zone.Center.X, Zone.Center.Y), 1.0f);
	TestEqual(TEXT("the profile is 0 beyond the falloff"), Zone.GetProfileAt(Zone.Center.X + Beyond, Zone.Center.Y), 0.0f);
	FVoxelConditioningZone Weak = Zone;
	Weak.Strength = 0.0f;
	TestEqual(TEXT("strength 0: the same profile at the centre"), Weak.GetProfileAt(Zone.Center.X, Zone.Center.Y), 1.0f);
	TestEqual(TEXT("strength 0: the same profile across the falloff"), Weak.GetProfileAt(Zone.Center.X + Across, Zone.Center.Y),
		Zone.GetProfileAt(Zone.Center.X + Across, Zone.Center.Y));
	TestEqual(TEXT("strength 0: no weight"), Weak.GetWeightAt(Zone.Center.X, Zone.Center.Y), 0.0f);

	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	const int32 NumColumns = Request.ChunkSize * Request.ChunkSize;
	TestEqual(TEXT("a weight a column"), Table.Keep.Num(), NumColumns);
	TestTrue(TEXT("a column at 0"), CountKeep(Table, NumColumns, 0.0f) > 0);
	TestTrue(TEXT("a column at 1"), CountKeep(Table, NumColumns, 1.0f) > 0);
	const float Worst = WorstTableVsPoint(Request, Table);
	CheckAgreement(*this, TEXT("the zone"), Worst);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepLineTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Line",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepLineTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeLineParityDiagonalRequest(nullptr);
	Request.Relief3D = MakeParamsWith(false, false);
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	const int32 N = Request.ChunkSize;
	TestEqual(TEXT("a weight a column"), Table.Keep.Num(), N * N);
	const FVoxelConditioningLine& Line = *Request.Conditioning.Lines[0];
	int32 Core = 0, CoreWrong = 0, Outside = 0, OutsideWrong = 0;
	for (int32 Y = 0; Y < N; ++Y)
	{
		for (int32 X = 0; X < N; ++X)
		{
			const FVector P = ColumnPosition(Request, X, Y);
			const float Keep = Table.Get(X + Y * N);
			FVoxelConditioningLineSample At;
			const bool bReached = Line.Sample(P.X, P.Y, 0.0, At);
			if (bReached && At.Distance <= At.HalfWidth - 1.0f)
			{
				++Core;
				CoreWrong += Keep != 0.0f ? 1 : 0;
			}
			else if (!bReached || At.Distance >= At.HalfWidth + VoxelGenerationTestRequests::LineParity::Falloff + 1.0f)
			{
				++Outside;
				OutsideWrong += Keep != 1.0f ? 1 : 0;
			}
		}
	}
	TestTrue(FString::Printf(TEXT("columns on the core (%d) and beyond the falloff (%d)"), Core, Outside), Core > 0 && Outside > 0);
	TestEqual(TEXT("0 on the line's core"), CoreWrong, 0);
	TestEqual(TEXT("1 beyond its falloff"), OutsideWrong, 0);
	const float Worst = WorstTableVsPoint(Request, Table);
	CheckAgreement(*this, TEXT("the line"), Worst);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepValleyTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Valley",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepValleyTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	VoxelGenerationTestRequests::FHeldRequest Held;
	const VoxelGenerationTestRequests::FValleyParityWorld World(Held.Hold(VoxelGenerationTestRequests::MakeDefaultParityBiomes()));
	FVoxelNoiseGenerationRequest Request;
	if (!VoxelGenerationTestRequests::MakeValleyParityFloorRequest(World, Request))
	{
		AddError(TEXT("no valley floor found"));
		return false;
	}
	Request.Relief3D = MakeParamsWith(false, false);
	const int32 N = Request.ChunkSize;
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	int32 Floor = 0;
	float WorstFloor = 0.0f;
	for (int32 Y = 0; Y < N; ++Y)
	{
		for (int32 X = 0; X < N; ++X)
		{
			const FVector P = ColumnPosition(Request, X, Y);
			FVoxelValleySegment Segment;
			if (World.Network->FindFloorAt(FVector(P.X, P.Y, 0.0), Segment) && Segment.TaperA >= 1.0f && Segment.TaperB >= 1.0f)
			{
				++Floor;
				WorstFloor = FMath::Max(WorstFloor, Table.Get(X + Y * N));
			}
		}
	}
	TestTrue(FString::Printf(TEXT("columns on a floor at full taper (%d)"), Floor), Floor > 0);
	TestTrue(FString::Printf(TEXT("0 on the floor (worst %g)"), WorstFloor), WorstFloor <= 1e-3f);
	const float WorstFloorChunk = WorstTableVsPoint(Request, Table);
	CheckAgreement(*this, TEXT("the floor"), WorstFloorChunk);

	// A floor is kilometres wide: the chunk where the valley's side meets the hills, along X or Y from the floor's, has a
	// column at 1 and a column under it.
	bool bFound = false;
	const FIntVector Directions[] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0) };
	for (int32 Step = 1; Step <= 24 && !bFound; ++Step)
	{
		for (const FIntVector& Direction : Directions)
		{
			FVoxelNoiseGenerationRequest Side = Request;
			Side.ChunkCoord = Request.ChunkCoord + Direction * Step;
			FVoxelChunkReliefColumns SideTable;
			FVoxelChunkReliefColumns::Build(Side, SideTable);
			if (CountKeep(SideTable, N * N, 1.0f) > 0 && CountKeep(SideTable, N * N, 1.0f) < N * N)
			{
				bFound = true;
				const float WorstSide = WorstTableVsPoint(Side, SideTable);
				CheckAgreement(*this, FString::Printf(TEXT("the side (chunk %s)"), *Side.ChunkCoord.ToString()), WorstSide);
				break;
			}
		}
	}
	TestTrue(TEXT("a chunk of the valley's side has a column at 1"), bFound);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepWaterTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Water",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepWaterTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	using namespace VoxelGenerationTestRequests;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	FHeldRequest Held = MakeWaterBodies(Generator);
	FVoxelNoiseGenerationRequest& Request = Held.Request;
	Request.Relief3D = MakeParamsWith(false, false);
	if (!Request.WaterBodies.IsValid())
	{
		AddError(TEXT("the lake's request carries no water bodies"));
		return false;
	}

	// The lake: 10 x 10 cells of 150 uu from the footprint's corner
	const FVoxelWaterLevels& Water = *Request.WaterBodies;
	const FVector PlaneOrigin = WaterBodiesParity::PlaneOrigin();
	const FVector FootMin(PlaneOrigin.X + WaterBodiesParity::FootMinX, PlaneOrigin.Y + WaterBodiesParity::FootMinY, 0.0);
	const double MidY = FootMin.Y + 0.5 * WaterBodiesParity::FootSize;
	TestEqual(TEXT("0 inside the lake"), Water.GetDistanceToBodies(FVector(FootMin.X + 0.5 * WaterBodiesParity::FootSize, MidY, 0.0), 800.0f), 0.0f);
	const float Outside = Water.GetDistanceToBodies(FVector(FootMin.X - 200.0, MidY, 0.0), 800.0f);
	TestTrue(FString::Printf(TEXT("200 uu off its edge (%g)"), Outside), Outside >= 150.0f && Outside <= 250.0f);
	TestEqual(TEXT("MaxDistance 5,000 uu away"), Water.GetDistanceToBodies(FVector(FootMin.X - 5000.0, MidY, 0.0), 800.0f), 800.0f);

	// A river reach: GPUvsCPUWaterBodiesParity's, its footprint 525 uu either side of a straight polyline
	{
		const float VoxelSize = WaterBodiesParity::VoxelSize;
		const double HalfWidth = 7.0 * VoxelSize;
		const FVector2D A(6600.0, 1900.0), B(10200.0, 5300.0);
		const int32 Steps = FMath::CeilToInt32((B - A).Size() / (2.0 * VoxelSize));
		TArray<FVoxelWaterReachVertex> Vertices;
		for (int32 Step = 0; Step <= Steps; ++Step)
		{
			const double T = static_cast<double>(Step) / Steps;
			const FVector2D P = FMath::Lerp(A, B, T);
			const double Surface = FMath::Lerp(1500.0, 1100.0, T);
			Vertices.Add(FVoxelWaterReachVertex(FVector(PlaneOrigin.X + P.X, PlaneOrigin.Y + P.Y, 0.0), Surface - 2.5 * VoxelSize, Surface, HalfWidth));
		}
		const FVoxelWaterFrame Frame;
		const FVoxelWaterLevels River = FVoxelWaterLevels::Make(FVoxelSeaSurface::MakePlane(WaterBodiesParity::PlaneSeaLevel), Frame,
			FVoxelWaterLevels::WholeWorld(), { FVoxelWaterBody::MakeReach(22, FVoxelWaterReach::Make(Vertices, false, 150.0f), Frame) });
		const FVector2D Middle = 0.5 * (A + B);
		const FVector2D Across = (B - A).GetSafeNormal().GetRotated(90.0);
		const FVector2D Bank = Middle + Across * (HalfWidth + 300.0);
		TestEqual(TEXT("0 on the reach"), River.GetDistanceToBodies(FVector(PlaneOrigin.X + Middle.X, PlaneOrigin.Y + Middle.Y, 0.0), 800.0f), 0.0f);
		const float ToBank = River.GetDistanceToBodies(FVector(PlaneOrigin.X + Bank.X, PlaneOrigin.Y + Bank.Y, 0.0), 800.0f);
		TestTrue(FString::Printf(TEXT("the distance to the bank outside (%g)"), ToBank), FMath::IsNearlyEqual(ToBank, 300.0f, 1.0f));
	}

	// The table of the lake's chunk: 0 on every column with the lake's water, over 0 only where there is none
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	FVoxelChunkWaterColumns WaterColumns;
	FVoxelChunkWaterColumns::Build(Request, WaterColumns);
	const int32 NumColumns = Request.ChunkSize * Request.ChunkSize;
	if (WaterColumns.NumColumns() != NumColumns || Table.Keep.Num() != NumColumns)
	{
		AddError(FString::Printf(TEXT("the chunk has %d water columns and %d keep weights"), WaterColumns.NumColumns(), Table.Keep.Num()));
		return false;
	}
	int32 Wet = 0, WetWrong = 0, Over = 0, OverWrong = 0;
	for (int32 Column = 0; Column < NumColumns; ++Column)
	{
		// A column under the lake's level rather than the sea's
		const bool bWet = WaterColumns.GetRow(Column).X > WaterBodiesParity::PlaneSeaLevel + 1.0f;
		Wet += bWet ? 1 : 0;
		WetWrong += bWet && Table.Get(Column) != 0.0f ? 1 : 0;
		Over += Table.Get(Column) > 0.0f ? 1 : 0;
		OverWrong += Table.Get(Column) > 0.0f && bWet ? 1 : 0;
	}
	TestTrue(FString::Printf(TEXT("columns under the lake (%d) and over 0 (%d)"), Wet, Over), Wet > 0 && Over > 0);
	TestEqual(TEXT("0 on every column with water"), WetWrong, 0);
	TestEqual(TEXT("over 0 only where there is none"), OverWrong, 0);
	const float Worst = WorstTableVsPoint(Request, Table);
	CheckAgreement(*this, TEXT("the lake"), Worst);

	// The sea alone: no body, an empty table
	FVoxelNoiseGenerationRequest SeaOnly = MakeWaterBodiesParityPlaneRequest(WaterBodiesParity::LakeChunk(), true, nullptr);
	SeaOnly.Relief3D = MakeParamsWith(false, false);
	SeaOnly.WaterBodies = MakeShared<const FVoxelWaterLevels>(FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(WaterBodiesParity::PlaneSeaLevel)));
	FVoxelChunkReliefColumns SeaTable;
	FVoxelChunkReliefColumns::Build(SeaOnly, SeaTable);
	TestEqual(TEXT("the sea alone: an empty table"), SeaTable.Keep.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DKeepEmptyTest,
	"VoxelWorlds.Generation.Relief3D.Keep.Empty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DKeepEmptyTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelNoiseGenerationRequest Request = VoxelGenerationTestRequests::MakeSteepPlane();
	Request.Relief3D = MakeParamsWith(false, false);
	FVoxelChunkReliefColumns Table;
	FVoxelChunkReliefColumns::Build(Request, Table);
	TestEqual(TEXT("nothing stands: an empty table"), Table.Keep.Num(), 0);
	TestEqual(TEXT("an empty table reads 1"), Table.Get(0), 1.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DFieldTest,
	"VoxelWorlds.Generation.Relief3D.Field",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DFieldTest::RunTest(const FString& Parameters)
{
	FVoxelRelief3DParams R;
	R.bEnabled = true;
	R.Amplitude = 1000.0f;
	R.Bias = 0.0f;
	R.AboveHeightPull = 2.0f;
	TestTrue(TEXT("in the band under the height"), FVoxelRelief3D::InBand(R, 500.f, -500.f, 1000.f));
	TestFalse(TEXT("out of it under"), FVoxelRelief3D::InBand(R, 500.f, -501.f, 1000.f));
	TestTrue(TEXT("in the band over the height"), FVoxelRelief3D::InBand(R, 500.f, 1000.f, 1000.f));
	TestFalse(TEXT("out of it over (the pull halves the reach)"), FVoxelRelief3D::InBand(R, 500.f, 1001.f, 1000.f));
	TestFalse(TEXT("no amplitude, no band"), FVoxelRelief3D::InBand(R, 500.f, 500.f, 0.f));
	TestEqual(TEXT("under the height"), FVoxelRelief3D::Field(R, 500.f, 300.f, 1000.f, -0.5f), -300.f);
	TestEqual(TEXT("over the height, pulled"), FVoxelRelief3D::Field(R, 500.f, 600.f, 1000.f, 0.5f), 300.f);
	// The mean surface: Field's zero with the noise at 0, for a positive and a negative bias, with a pull other than 1
	for (const float MeanBias : { 0.5f, -0.5f, 0.3f, -0.8f })
	{
		FVoxelRelief3DParams M = R;
		M.Bias = MeanBias;
		M.AboveHeightPull = 1.5f;
		const float MeanZ = FVoxelRelief3D::MeanSurfaceZ(M, 500.f, 1800.f);
		TestEqual(FString::Printf(TEXT("bias %g, pull 1.5: the field is 0 at the mean surface (Z %g)"), MeanBias, MeanZ),
			FVoxelRelief3D::Field(M, 500.f, MeanZ, 1800.f, 0.0f), 0.0f, 1e-3f);
		TestTrue(FString::Printf(TEXT("bias %g: the mean surface is on the bias's side of the height"), MeanBias), (MeanZ - 500.f) * MeanBias > 0.0f);
	}
	{
		FVoxelRelief3DParams M = R;
		M.Bias = 0.0f;
		TestEqual(TEXT("bias 0: the mean surface is the height"), FVoxelRelief3D::MeanSurfaceZ(M, 123.456f, 1800.f), 123.456f);
		M.Bias = 0.5f;
		M.AboveHeightPull = 0.0f;
		TestEqual(TEXT("a pull of 0 is read as 1, not divided by"), FVoxelRelief3D::MeanSurfaceZ(M, 500.f, 1000.f), 1000.f);
	}
	TestEqual(TEXT("flat ground, no noise slope"), FVoxelRelief3D::GradientDivisor(FVector3f(0.f, 0.f, -1.f)), 1.0f);
	TestEqual(TEXT("a zero gradient is clamped"), FVoxelRelief3D::GradientDivisor(FVector3f::ZeroVector), 0.25f);
	TestEqual(TEXT("a steep one is clamped"), FVoxelRelief3D::GradientDivisor(FVector3f(20.f, 0.f, -1.f)), 8.06226f, 1e-4f);

	// The band's edges with a bias of 1 and of -1, at both of the noise's extremes: the lower edge is never air, the
	// upper never rock
	for (const float Bias : { 1.0f, -1.0f })
	{
		FVoxelRelief3DParams B = R;
		B.Bias = Bias;
		const float Height = 500.0f;
		const float Amplitude = 1000.0f;
		const float Reach = Amplitude * (1.0f + FMath::Abs(Bias));
		const float Lower = Height - Reach;
		const float Upper = Height + Reach / B.AboveHeightPull;
		TestTrue(FString::Printf(TEXT("bias %g: the lower edge is in the band"), Bias), FVoxelRelief3D::InBand(B, Height, Lower, Amplitude));
		TestTrue(FString::Printf(TEXT("bias %g: the upper edge is in the band"), Bias), FVoxelRelief3D::InBand(B, Height, Upper, Amplitude));
		for (const float Noise : { -1.0f, 1.0f })
		{
			const float AtLower = FVoxelRelief3D::Field(B, Height, Lower, Amplitude, Noise);
			const float AtUpper = FVoxelRelief3D::Field(B, Height, Upper, Amplitude, Noise);
			TestTrue(FString::Printf(TEXT("bias %g, noise %g: the field at the lower edge is at least 0 (%g)"), Bias, Noise, AtLower), AtLower >= 0.0f);
			TestTrue(FString::Printf(TEXT("bias %g, noise %g: the field at the upper edge is at most 0 (%g)"), Bias, Noise, AtUpper), AtUpper <= 0.0f);
		}
	}

	// The gradient: the height's and the vertical term, both times the pull over the height, and the noise's times the
	// amplitude
	const FVector3f Under = FVoxelRelief3D::FieldGradient(R, 500.f, 400.f, 1000.f, FVector2f(0.5f, -0.25f), FVector3f(0.001f, 0.002f, 0.003f));
	const FVector3f Over = FVoxelRelief3D::FieldGradient(R, 500.f, 600.f, 1000.f, FVector2f(0.5f, -0.25f), FVector3f(0.001f, 0.002f, 0.003f));
	TestTrue(TEXT("the gradient under the height"), Under.Equals(FVector3f(1.5f, 1.75f, 2.0f), 1e-5f));
	TestTrue(TEXT("the gradient over the height, pulled"), Over.Equals(FVector3f(2.0f, 1.5f, 1.0f), 1e-5f));
	// The height's slope alone: the pull scales its horizontal terms over the height, not under it
	const FVector3f SlopeOver = FVoxelRelief3D::FieldGradient(R, 500.f, 600.f, 1000.f, FVector2f(0.5f, -0.25f), FVector3f::ZeroVector);
	const FVector3f SlopeUnder = FVoxelRelief3D::FieldGradient(R, 500.f, 400.f, 1000.f, FVector2f(0.5f, -0.25f), FVector3f::ZeroVector);
	TestTrue(TEXT("over the height the pull scales the height's slope"), SlopeOver.Equals(FVector3f(1.0f, -0.5f, -2.0f), 1e-6f));
	TestTrue(TEXT("under the height the height's slope as it is"), SlopeUnder.Equals(FVector3f(0.5f, -0.25f, -1.0f), 1e-6f));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DOutsideBandTest,
	"VoxelWorlds.Generation.Relief3D.OutsideBandIdentical",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DOutsideBandTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	const FVoxelNoiseGenerationRequest Relief = VoxelGenerationTestRequests::MakeReliefPlane();
	const int32 N = Relief.ChunkSize;

	// The relief against the steep-face density alone (T1's flag, the relief off)
	{
		int64 Outside = 0, OutsideDiffer = 0, Inside = 0, InsideDiffer = 0;
		// A guard on the chunk skip: each chunk with at least 500 voxels in the band differs somewhere from the flag alone
		int32 BandChunks = 0, BandChunksSame = 0;
		bool bOffGenerated = true;
		const bool bGenerated = ForEachFieldChunk(Generator, Relief,
			[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& On)
			{
				FVoxelNoiseGenerationRequest OffRequest = Request;
				OffRequest.Relief3D.bEnabled = false;
				TArray<FVoxelData> Off;
				bOffGenerated &= Generator.GenerateChunkCPU(OffRequest, Off);
				if (Off.Num() != On.Num())
				{
					bOffGenerated = false;
					return;
				}
				int64 ChunkInBand = 0, ChunkDiffer = 0;
				for (int32 Z = 0; Z < N; ++Z)
				{
					for (int32 Column = 0; Column < N * N; ++Column)
					{
						const int32 Index = Column + Z * N * N;
						const bool bSame = SameVoxel(On[Index], Off[Index]);
						ChunkDiffer += bSame ? 0 : 1;
						if (VoxelInBand(Request, Columns, Column, Z))
						{
							++Inside;
							++ChunkInBand;
							InsideDiffer += bSame ? 0 : 1;
						}
						else
						{
							++Outside;
							OutsideDiffer += bSame ? 0 : 1;
						}
					}
				}
				if (ChunkInBand >= 500)
				{
					++BandChunks;
					BandChunksSame += ChunkDiffer == 0 ? 1 : 0;
				}
			});
		AddInfo(FString::Printf(TEXT("outside the band %lld voxels, %lld differ; in it %lld, %lld differ (%.1f %%)"),
			Outside, OutsideDiffer, Inside, InsideDiffer, Inside > 0 ? 100.0 * InsideDiffer / Inside : 0.0));
		TestTrue(TEXT("generation succeeds"), bGenerated && bOffGenerated);
		TestTrue(TEXT("voxels outside the band compared"), Outside > 0);
		TestEqual(TEXT("every voxel outside the band is the steep-face density's"), OutsideDiffer, static_cast<int64>(0));
		TestTrue(TEXT("voxels in the band compared"), Inside > 0);
		TestTrue(TEXT("at least 5 % of the voxels in the band differ"), InsideDiffer * 100 >= Inside * 5);
		AddInfo(FString::Printf(TEXT("%d chunks with 500 or more voxels in the band, %d of them the flag alone's"), BandChunks, BandChunksSame));
		TestTrue(TEXT("chunks with 500 or more voxels in the band"), BandChunks > 0);
		TestEqual(TEXT("no chunk with 500 or more voxels in the band is skipped"), BandChunksSame, 0);
	}

	// A zone on chunk (0, 0)'s centre takes its columns' amplitude to 0: their voxels are the steep-face density's
	{
		FVoxelNoiseGenerationRequest Zoned = Relief;
		FVoxelConditioningZone Zone = VoxelGenerationTestRequests::MakeMaterialParityRequest(nullptr).Conditioning.Zones[0];
		const double Half = 0.5 * N * Relief.VoxelSize;
		Zone.Center = FVector2D(Relief.WorldOrigin.X + Half, Relief.WorldOrigin.Y + Half);
		Zoned.Conditioning.Zones.Add(Zone);

		int32 ZeroColumns = 0;
		int64 Compared = 0, Differ = 0;
		bool bOffGenerated = true;
		const bool bGenerated = ForEachFieldChunk(Generator, Zoned,
			[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& On)
			{
				FVoxelNoiseGenerationRequest OffRequest = Request;
				OffRequest.Relief3D.bEnabled = false;
				TArray<FVoxelData> Off;
				bOffGenerated &= Generator.GenerateChunkCPU(OffRequest, Off);
				if (Off.Num() != On.Num())
				{
					bOffGenerated = false;
					return;
				}
				for (int32 Column = 0; Column < N * N; ++Column)
				{
					if (Columns.ReliefAmplitudes[Column] != 0.0f)
					{
						continue;
					}
					for (int32 Z = 0; Z < N; ++Z)
					{
						const int32 Index = Column + Z * N * N;
						++Compared;
						Differ += SameVoxel(On[Index], Off[Index]) ? 0 : 1;
					}
				}
			});
		for (int32 CY = 0; CY < FieldChunks; ++CY)
		{
			for (int32 CX = 0; CX < FieldChunks; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = Zoned;
				Request.ChunkCoord = FIntVector(CX, CY, 0);
				FVoxelColumnHeights Columns;
				BuildPlaneColumns(Request, Columns);
				for (const float Amplitude : Columns.ReliefAmplitudes)
				{
					ZeroColumns += Amplitude == 0.0f ? 1 : 0;
				}
			}
		}
		AddInfo(FString::Printf(TEXT("the zone: %d columns of amplitude 0; %lld of their voxels compared, %lld differ"), ZeroColumns, Compared, Differ));
		TestTrue(TEXT("the zone: generation succeeds"), bGenerated && bOffGenerated);
		TestTrue(TEXT("the zone: at least 16 columns of amplitude 0"), ZeroColumns >= 16);
		TestEqual(TEXT("the zone: every voxel of a column of amplitude 0 is the steep-face density's"), Differ, static_cast<int64>(0));
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DSurfaceInsideBandTest,
	"VoxelWorlds.Generation.Relief3D.SurfaceInsideBand",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DSurfaceInsideBandTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	for (const float Bias : { 0.0f, 1.0f, -1.0f })
	{
		FVoxelNoiseGenerationRequest Relief = VoxelGenerationTestRequests::MakeReliefPlane();
		Relief.bEnableCaves = false;
		Relief.Relief3D.Bias = Bias;
		const int32 N = Relief.ChunkSize;
		const float ReachAbove = Relief.Relief3D.ReachAbove();
		const float ReachBelow = Relief.Relief3D.ReachBelow();
		int64 Over = 0, OverSolid = 0, Under = 0, UnderAir = 0;
		const bool bGenerated = ForEachFieldChunk(Generator, Relief,
			[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& Voxels)
			{
				for (int32 Z = 0; Z < N; ++Z)
				{
					const float WorldZ = VoxelZ(Request, Z);
					for (int32 Column = 0; Column < N * N; ++Column)
					{
						const bool bSolid = Voxels[Column + Z * N * N].Density >= VOXEL_SURFACE_THRESHOLD;
						if (WorldZ - Columns.Heights[Column] > ReachAbove)
						{
							++Over;
							OverSolid += bSolid ? 1 : 0;
						}
						else if (Columns.Heights[Column] - WorldZ > ReachBelow)
						{
							++Under;
							UnderAir += bSolid ? 0 : 1;
						}
					}
				}
			});
		AddInfo(FString::Printf(TEXT("bias %g: %lld voxels over the reach, %lld solid; %lld under it, %lld air"), Bias, Over, OverSolid, Under, UnderAir));
		TestTrue(FString::Printf(TEXT("bias %g: generation succeeds"), Bias), bGenerated);
		TestTrue(FString::Printf(TEXT("bias %g: voxels over and under the reach"), Bias), Over > 0 && Under > 0);
		TestEqual(FString::Printf(TEXT("bias %g: every voxel over the reach is air"), Bias), OverSolid, static_cast<int64>(0));
		TestEqual(FString::Printf(TEXT("bias %g: every voxel under the reach is solid"), Bias), UnderAir, static_cast<int64>(0));
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DOverhangsTest,
	"VoxelWorlds.Generation.Relief3D.Overhangs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DOverhangsTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	const FVoxelNoiseGenerationRequest Relief = VoxelGenerationTestRequests::MakeReliefPlane();
	const int32 N = Relief.ChunkSize;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int32 OverhangsOn = 0;
	int32 OverhangsOff = 0;
	int32 ColumnsSeen = 0;
	bool bGenerated = true;
	for (int32 CY = 0; CY < FieldChunks; ++CY)
	{
		for (int32 CX = 0; CX < FieldChunks; ++CX)
		{
			FVoxelNoiseGenerationRequest Request = Relief;
			Request.ChunkCoord = FIntVector(CX, CY, 0);
			FVoxelColumnHeights Columns;
			BuildPlaneColumns(Request, Columns);
			if (Columns.Heights.Num() != N * N)
			{
				bGenerated = false;
				continue;
			}
			int32 MinZ = 0;
			int32 MaxZ = 0;
			FieldLayers(Request, Columns, Relief.Relief3D, MinZ, MaxZ);
			const int32 StackHeight = (MaxZ - MinZ + 1) * N;
			// Each column's solidity along the stack of chunks, bottom to top, with the relief and without it
			TArray<bool> On;
			TArray<bool> Off;
			On.Init(false, N * N * StackHeight);
			Off.Init(false, N * N * StackHeight);
			for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
			{
				Request.ChunkCoord.Z = CZ;
				FVoxelNoiseGenerationRequest OffRequest = Request;
				OffRequest.Relief3D.bEnabled = false;
				TArray<FVoxelData> VoxelsOn;
				TArray<FVoxelData> VoxelsOff;
				bGenerated &= Generator.GenerateChunkCPU(Request, VoxelsOn);
				bGenerated &= Generator.GenerateChunkCPU(OffRequest, VoxelsOff);
				if (VoxelsOn.Num() != N * N * N || VoxelsOff.Num() != VoxelsOn.Num())
				{
					bGenerated = false;
					continue;
				}
				for (int32 Z = 0; Z < N; ++Z)
				{
					for (int32 Column = 0; Column < N * N; ++Column)
					{
						const int32 StackZ = (CZ - MinZ) * N + Z;
						On[Column * StackHeight + StackZ] = VoxelsOn[Column + Z * N * N].Density >= VOXEL_SURFACE_THRESHOLD;
						Off[Column * StackHeight + StackZ] = VoxelsOff[Column + Z * N * N].Density >= VOXEL_SURFACE_THRESHOLD;
					}
				}
			}
			auto Crossings = [StackHeight](const TArray<bool>& Solid, int32 Column)
			{
				int32 Count = 0;
				for (int32 Z = 0; Z + 1 < StackHeight; ++Z)
				{
					Count += Solid[Column * StackHeight + Z] != Solid[Column * StackHeight + Z + 1] ? 1 : 0;
				}
				return Count;
			};
			for (int32 Column = 0; Column < N * N; ++Column)
			{
				++ColumnsSeen;
				OverhangsOn += Crossings(On, Column) >= 3 ? 1 : 0;
				OverhangsOff += Crossings(Off, Column) >= 3 ? 1 : 0;
			}
		}
	}
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("%d columns; crossing the surface three times or more: %d with the relief, %d without"), ColumnsSeen, OverhangsOn, OverhangsOff));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("at least 50 columns with an overhang with the relief"), OverhangsOn >= 50);
	TestEqual(TEXT("none without it"), OverhangsOff, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DNoBadDensitiesTest,
	"VoxelWorlds.Generation.Relief3D.NoBadDensities",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DNoBadDensitiesTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	// The region mask at a short wavelength, so a chunk holds a fade
	FVoxelNoiseGenerationRequest Relief = VoxelGenerationTestRequests::MakeReliefPlane();
	Relief.Relief3D.bRegionMask = true;
	Relief.Relief3D.MaskFrequency = 1.0f / 6000.0f;
	const int32 N = Relief.ChunkSize;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int64 Crossings = 0;
	int64 Saturated = 0;
	int32 FadeColumns = 0;
	const bool bGenerated = ForEachFieldChunk(Generator, Relief,
		[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& Voxels)
		{
			auto Edge = [&](int32 A, int32 B)
			{
				const uint8 DA = Voxels[A].Density;
				const uint8 DB = Voxels[B].Density;
				if ((DA >= VOXEL_SURFACE_THRESHOLD) == (DB >= VOXEL_SURFACE_THRESHOLD))
				{
					return;
				}
				++Crossings;
				Saturated += (DA == 0 || DA == 255) && (DB == 0 || DB == 255) ? 1 : 0;
			};
			for (int32 Z = 0; Z < N; ++Z)
			{
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const int32 Index = X + Y * N + Z * N * N;
						if (X + 1 < N)
						{
							Edge(Index, Index + 1);
						}
						if (Y + 1 < N)
						{
							Edge(Index, Index + N);
						}
						if (Z + 1 < N)
						{
							Edge(Index, Index + N * N);
						}
					}
				}
			}
			if (Request.ChunkCoord.Z == 0)
			{
				for (const float Amplitude : Columns.ReliefAmplitudes)
				{
					FadeColumns += Amplitude > 0.0f && Amplitude < Request.Relief3D.Amplitude ? 1 : 0;
				}
			}
		});
	Generator.Shutdown();
	const double Share = Crossings > 0 ? 100.0 * Saturated / Crossings : 0.0;
	AddInfo(FString::Printf(TEXT("%lld edges cross the surface, %lld with both ends saturated (%.2f %%); %d columns in a fade"),
		Crossings, Saturated, Share, FadeColumns));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("columns in the mask's fade"), FadeColumns > 0);
	TestTrue(TEXT("over 5,000 crossings"), Crossings > 5000);
	TestTrue(FString::Printf(TEXT("at most 5 %% saturated (%.2f %%)"), Share), Saturated * 100 <= Crossings * 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DNearLakeWaterTest,
	"VoxelWorlds.Generation.Relief3D.NearLakeWaterIdentical",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DNearLakeWaterTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	using namespace VoxelGenerationTestRequests;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	// The lake's request (the sea at 300 and the lake, as the fixture carries them); the chunks either side of the lake's
	// chunk lie 450 uu from its footprint, inside the relief's water margin, and hold none of it
	FHeldRequest Held = MakeWaterBodies(Generator);
	if (!Held.Request.WaterBodies.IsValid() || Held.Request.WaterBodies->IsSeaAlone())
	{
		AddError(TEXT("the lake's request carries no water bodies"));
		Generator.Shutdown();
		return false;
	}
	const int32 N = Held.Request.ChunkSize;
	const FIntVector Beside[] = { FIntVector(-1, 0, 0), FIntVector(1, 0, 0), FIntVector(0, -1, 0), FIntVector(0, 1, 0) };

	// One margin: generates each chunk beside the lake with the bodies and without them and compares the voxels of the
	// columns whose keep weight is the same in both: in all of FVoxelData (OutDiffer), and in the density, the material
	// and the biome alone (OutDensityDiffer)
	auto Compare = [&](float WaterMargin, int32& OutColumns, int32& OutExcluded, int64& OutVoxels, int64& OutInBand, int64& OutDiffer,
		int64& OutDensityDiffer, int32& OutBodyRows, bool& bOutTablesEmpty)
	{
		bool bGenerated = true;
		OutColumns = 0;
		OutExcluded = 0;
		OutVoxels = 0;
		OutInBand = 0;
		OutDiffer = 0;
		OutDensityDiffer = 0;
		OutBodyRows = 0;
		bOutTablesEmpty = true;
		for (const FIntVector& Step : Beside)
		{
			for (int32 CZ = -1; CZ <= 1; ++CZ)
			{
				FVoxelNoiseGenerationRequest WithBodies = Held.Request;
				WithBodies.ChunkCoord = WaterBodiesParity::LakeChunk() + Step + FIntVector(0, 0, CZ);
				WithBodies.bSlopeCorrectedDensity = true;
				WithBodies.Relief3D = MakeParamsWith(false, false);
				WithBodies.Relief3D.WaterMargin = WaterMargin;
				FVoxelNoiseGenerationRequest Scalar = WithBodies;
				Scalar.WaterBodies.Reset();

				// The chunk's water columns are the sea's alone: no row from a body
				FVoxelChunkWaterColumns WaterColumns;
				FVoxelChunkWaterColumns::Build(WithBodies, WaterColumns);
				if (WaterColumns.NumColumns() != N * N)
				{
					AddError(FString::Printf(TEXT("chunk %s: %d water columns"), *WithBodies.ChunkCoord.ToString(), WaterColumns.NumColumns()));
					bGenerated = false;
					continue;
				}
				for (int32 Column = 0; Column < N * N; ++Column)
				{
					const FVector4f& Row = WaterColumns.GetRow(Column);
					const bool bSea = Row.X == WaterBodiesParity::PlaneSeaLevel && Row.Y == WaterBodiesParity::PlaneSeaLevel && Row.Z == 0.0f;
					OutBodyRows += bSea || Row.X == FVoxelChunkWaterColumns::NoWater ? 0 : 1;
				}

				FVoxelChunkReliefColumns KeepWith;
				FVoxelChunkReliefColumns KeepScalar;
				FVoxelChunkReliefColumns::Build(WithBodies, KeepWith);
				FVoxelChunkReliefColumns::Build(Scalar, KeepScalar);
				bOutTablesEmpty &= KeepWith.Keep.Num() == 0 && KeepScalar.Keep.Num() == 0;
				FVoxelColumnHeights Columns;
				BuildPlaneColumns(WithBodies, Columns);

				TArray<FVoxelData> VoxelsWith;
				TArray<FVoxelData> VoxelsScalar;
				bGenerated &= Generator.GenerateChunkCPU(WithBodies, VoxelsWith);
				bGenerated &= Generator.GenerateChunkCPU(Scalar, VoxelsScalar);
				if (VoxelsWith.Num() != N * N * N || VoxelsScalar.Num() != VoxelsWith.Num() || Columns.ReliefAmplitudes.Num() != N * N)
				{
					bGenerated = false;
					continue;
				}
				for (int32 Column = 0; Column < N * N; ++Column)
				{
					if (KeepWith.Get(Column) != KeepScalar.Get(Column))
					{
						++OutExcluded;
						continue;
					}
					++OutColumns;
					for (int32 Z = 0; Z < N; ++Z)
					{
						const int32 Index = Column + Z * N * N;
						++OutVoxels;
						OutInBand += VoxelInBand(WithBodies, Columns, Column, Z) ? 1 : 0;
						const FVoxelData& A = VoxelsWith[Index];
						const FVoxelData& B = VoxelsScalar[Index];
						OutDiffer += SameVoxel(A, B) ? 0 : 1;
						OutDensityDiffer += A.Density == B.Density && A.MaterialID == B.MaterialID && A.BiomeID == B.BiomeID ? 0 : 1;
					}
				}
			}
		}
		return bGenerated;
	};

	// The default margin: the bodies take the keep of the columns near the lake under 1, so those columns' voxels differ,
	// and the underground classification's scan lines (VoxelGenerationPostPasses.cpp) carry that into a neighbouring
	// column's flags. The columns whose keep is the same in both runs are compared in the density, the material and the
	// biome; all of FVoxelData is only reported.
	// The smallest margin (0): the keep tables are empty in both runs, so every column's amplitude is the same; every
	// voxel of every column is compared in all of FVoxelData.
	for (const float WaterMargin : { MakeParamsWith(false, false).WaterMargin, 0.0f })
	{
		int32 Columns = 0, Excluded = 0, BodyRows = 0;
		int64 Voxels = 0, InBand = 0, Differ = 0, DensityDiffer = 0;
		bool bTablesEmpty = false;
		const bool bGenerated = Compare(WaterMargin, Columns, Excluded, Voxels, InBand, Differ, DensityDiffer, BodyRows, bTablesEmpty);
		AddInfo(FString::Printf(TEXT("margin %g: %d columns with the same keep weight, %d excluded as their keep differs (tables empty: %d), %lld voxels, %lld in the band; %lld differ in FVoxelData, %lld in the density, material or biome; %d rows from a body"),
			WaterMargin, Columns, Excluded, bTablesEmpty ? 1 : 0, Voxels, InBand, Differ, DensityDiffer, BodyRows));
		TestTrue(FString::Printf(TEXT("margin %g: generation succeeds"), WaterMargin), bGenerated);
		TestEqual(FString::Printf(TEXT("margin %g: no water row from a body beside the lake"), WaterMargin), BodyRows, 0);
		TestTrue(FString::Printf(TEXT("margin %g: voxels in the band compared"), WaterMargin), InBand > 0);
		TestEqual(FString::Printf(TEXT("margin %g: the sea's rows give the scalar path's density, material and biome"), WaterMargin), DensityDiffer, static_cast<int64>(0));
		if (WaterMargin == 0.0f)
		{
			TestTrue(TEXT("margin 0: both keep tables are empty"), bTablesEmpty);
			TestEqual(TEXT("margin 0: every column compared"), Columns, 4 * 3 * N * N);
			TestEqual(TEXT("margin 0: no column excluded"), Excluded, 0);
			TestEqual(TEXT("margin 0: the sea's rows give the scalar path's voxels, in all of FVoxelData"), Differ, static_cast<int64>(0));
		}
		else
		{
			TestFalse(TEXT("the margin reaches the chunks beside the lake (the bodies change the keep there)"), bTablesEmpty);
			TestTrue(FString::Printf(TEXT("some columns are excluded as the bodies change their keep (%d)"), Excluded), Excluded > 0);
		}
	}
	Generator.Shutdown();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DDepthsTest,
	"VoxelWorlds.Generation.Relief3D.Depths",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DDepthsTest::RunTest(const FString& Parameters)
{
	const FVector3f Up(0.0f, 0.0f, -1.0f);
	const FVector3f Down(0.0f, 0.0f, 1.0f);
	const FVector3f Slanted(3.0f, 0.0f, -1.0f);
	TestEqual(TEXT("a surface facing up: the field over the voxel size"), FVoxelRelief3D::MaterialDepthVoxels(150.f, &Up, 100.f), 1.5f);
	TestEqual(TEXT("a surface facing down: the underside's depth"), FVoxelRelief3D::MaterialDepthVoxels(150.f, &Down, 100.f), 64.0f);
	TestEqual(TEXT("a slanted surface: over the gradient's length"), FVoxelRelief3D::MaterialDepthVoxels(150.f, &Slanted, 100.f),
		150.0f / (FMath::Sqrt(10.0f) * 100.0f), 1e-6f);
	TestEqual(TEXT("beyond the reach: the field over the voxel size"), FVoxelRelief3D::MaterialDepthVoxels(900.f, nullptr, 100.f), 9.0f);
	// A cave's depth: under the lowest ground the relief can make, Amplitude * (1 - Bias) under the height
	FVoxelRelief3DParams Cave;
	Cave.bEnabled = true;
	Cave.Bias = 0.0f;
	TestEqual(TEXT("a cave, bias 0: the amplitude under the height"), FVoxelRelief3D::CaveDepthVoxels(Cave, 40.f, 1800.f, 75.f), 16.0f);
	Cave.Bias = -0.5f;
	TestEqual(TEXT("a cave, bias -0.5: one and a half amplitudes under it"), FVoxelRelief3D::CaveDepthVoxels(Cave, 40.f, 1800.f, 75.f), 4.0f);
	Cave.Bias = 1.0f;
	TestEqual(TEXT("a cave, bias 1: the height"), FVoxelRelief3D::CaveDepthVoxels(Cave, 40.f, 1800.f, 75.f), 40.0f);
	Cave.Bias = 0.0f;
	TestEqual(TEXT("a cave, amplitude 0: the height"), FVoxelRelief3D::CaveDepthVoxels(Cave, 40.f, 0.f, 75.f), 40.0f);
	return true;
}

namespace VoxelRelief3DTest
{
	/**
	 * The columns of a chunk column, X and Y given, through every layer FieldLayers gives for the request's relief, with
	 * the relief and with the relief off: each column's voxels bottom to top.
	 */
	struct FReliefStacks
	{
		/** The columns, built from the request with the relief */
		FVoxelColumnHeights Columns;
		/** Voxels in the stack, along Z */
		int32 Height = 0;
		/** The voxels with the relief, at Column * Height + StackZ */
		TArray<FVoxelData> On;
		/** The voxels with the relief off (the steep-face flag kept), at Column * Height + StackZ */
		TArray<FVoxelData> Off;
		/** Each stack voxel's Z, as the generator forms it */
		TArray<float> WorldZ;

		/** @return A voxel of a stack */
		const FVoxelData& At(const TArray<FVoxelData>& Voxels, int32 Column, int32 StackZ) const { return Voxels[Column * Height + StackZ]; }
	};

	/**
	 * Generates the stacks of a rectangle of chunk columns of a request with its relief on, and with it off.
	 * @param Generator An initialised CPU generator
	 * @param Base The request (its relief on)
	 * @param First The rectangle's first chunk X and Y
	 * @param Count The rectangle's chunks along X and along Y
	 * @param Out One entry a chunk column
	 * @return Whether every chunk generated
	 */
	bool BuildReliefStacks(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base, const FIntPoint& First, const FIntPoint& Count,
		TArray<FReliefStacks>& Out)
	{
		const int32 N = Base.ChunkSize;
		bool bGenerated = true;
		for (int32 CY = First.Y; CY < First.Y + Count.Y; ++CY)
		{
			for (int32 CX = First.X; CX < First.X + Count.X; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = FIntVector(CX, CY, 0);
				FReliefStacks& Stacks = Out.AddDefaulted_GetRef();
				BuildPlaneColumns(Request, Stacks.Columns);
				if (Stacks.Columns.Heights.Num() != N * N || Stacks.Columns.ReliefAmplitudes.Num() != N * N)
				{
					bGenerated = false;
					continue;
				}
				int32 MinZ = 0;
				int32 MaxZ = 0;
				FieldLayers(Request, Stacks.Columns, Base.Relief3D, MinZ, MaxZ);
				Stacks.Height = (MaxZ - MinZ + 1) * N;
				Stacks.On.SetNum(N * N * Stacks.Height);
				Stacks.Off.SetNum(N * N * Stacks.Height);
				Stacks.WorldZ.SetNum(Stacks.Height);
				for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
				{
					Request.ChunkCoord.Z = CZ;
					FVoxelNoiseGenerationRequest OffRequest = Request;
					OffRequest.Relief3D.bEnabled = false;
					TArray<FVoxelData> VoxelsOn;
					TArray<FVoxelData> VoxelsOff;
					bGenerated &= Generator.GenerateChunkCPU(Request, VoxelsOn);
					bGenerated &= Generator.GenerateChunkCPU(OffRequest, VoxelsOff);
					if (VoxelsOn.Num() != N * N * N || VoxelsOff.Num() != VoxelsOn.Num())
					{
						bGenerated = false;
						continue;
					}
					for (int32 Z = 0; Z < N; ++Z)
					{
						const int32 StackZ = (CZ - MinZ) * N + Z;
						Stacks.WorldZ[StackZ] = VoxelZ(Request, Z);
						for (int32 Column = 0; Column < N * N; ++Column)
						{
							Stacks.On[Column * Stacks.Height + StackZ] = VoxelsOn[Column + Z * N * N];
							Stacks.Off[Column * Stacks.Height + StackZ] = VoxelsOff[Column + Z * N * N];
						}
					}
				}
			}
		}
		return bGenerated;
	}

	/**
	 * @param Stacks The stacks
	 * @param Voxels Their voxels with the relief or without it
	 * @param Column The column
	 * @return The stack index of the column's topmost solid voxel with air above it; INDEX_NONE if none
	 */
	int32 TopmostSolid(const FReliefStacks& Stacks, const TArray<FVoxelData>& Voxels, int32 Column)
	{
		for (int32 StackZ = Stacks.Height - 2; StackZ >= 0; --StackZ)
		{
			if (Stacks.At(Voxels, Column, StackZ).IsSolid() && !Stacks.At(Voxels, Column, StackZ + 1).IsSolid())
			{
				return StackZ;
			}
		}
		return INDEX_NONE;
	}
}

namespace VoxelRelief3DTest
{
	/**
	 * GrassOnTop's chunk columns: X 4..5, Y -4..-1. The field chunks (X, Y 0..1) of the material parity request hold 34
	 * undersides in the band, too few to measure a share; and where the Mountain biome reaches the surface its surface
	 * material is stone, the deep material an underside takes, so no share tells them apart. These chunks hold 98
	 * undersides and no Mountain surface (their surface materials with the relief off are grass and sand).
	 */
	const FIntPoint GrassOnTopFirstChunk(4, -4);
	const FIntPoint GrassOnTopChunks(2, 4);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DGrassOnTopTest,
	"VoxelWorlds.Generation.Relief3D.GrassOnTop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DGrassOnTopTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	namespace Requests = VoxelGenerationTestRequests;
	// The material parity request (biomes, a height rule, an ore vein) with the relief plane's relief
	Requests::FHeldRequest Held = Requests::MakePlaneBiomes();
	Held.Request.Relief3D = Requests::MakeReliefPlane().Relief3D;
	Held.Request.bSlopeCorrectedDensity = true;
	const int32 N = Held.Request.ChunkSize;
	const float VoxelSize = Held.Request.VoxelSize;

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	TArray<FReliefStacks> AllStacks;
	const bool bGenerated = BuildReliefStacks(Generator, Held.Request, GrassOnTopFirstChunk, GrassOnTopChunks, AllStacks);
	Generator.Shutdown();
	TestTrue(TEXT("generation succeeds"), bGenerated);
	if (!bGenerated)
	{
		return false;
	}

	// The biomes' surface materials: those of the topmost solid voxels with the relief off
	TSet<uint8> SurfaceMaterials;
	for (const FReliefStacks& Stacks : AllStacks)
	{
		for (int32 Column = 0; Column < N * N; ++Column)
		{
			const int32 Top = TopmostSolid(Stacks, Stacks.Off, Column);
			if (Top != INDEX_NONE)
			{
				SurfaceMaterials.Add(Stacks.At(Stacks.Off, Column, Top).MaterialID);
			}
		}
	}
	FString SurfaceList;
	for (const uint8 Material : SurfaceMaterials)
	{
		SurfaceList += FString::Printf(TEXT("%d "), Material);
	}

	// With the relief: the tops the relief moved by more than 4 voxels, and the undersides in the band
	int32 Moved = 0, MovedSurface = 0, Undersides = 0, UndersidesSurface = 0, Sheets = 0;
	for (const FReliefStacks& Stacks : AllStacks)
	{
		for (int32 Column = 0; Column < N * N; ++Column)
		{
			const float Height = Stacks.Columns.Heights[Column];
			const int32 Top = TopmostSolid(Stacks, Stacks.On, Column);
			if (Top != INDEX_NONE && FMath::Abs(Stacks.WorldZ[Top] - Height) > 4.0f * VoxelSize)
			{
				++Moved;
				MovedSurface += SurfaceMaterials.Contains(Stacks.At(Stacks.On, Column, Top).MaterialID) ? 1 : 0;
			}
			for (int32 StackZ = 1; StackZ + 1 < Stacks.Height; ++StackZ)
			{
				const FVoxelData& Voxel = Stacks.At(Stacks.On, Column, StackZ);
				if (!Voxel.IsSolid() || Stacks.At(Stacks.On, Column, StackZ - 1).IsSolid()
					|| !FVoxelRelief3D::InBand(Held.Request.Relief3D, Height, Stacks.WorldZ[StackZ], Stacks.Columns.ReliefAmplitudes[Column]))
				{
					continue;
				}
				// A sheet one voxel thick, air above it and under it, faces up as much as down: its field peaks at the
				// voxel and its gradient's Z takes either sign. It is counted apart, not as an underside.
				if (!Stacks.At(Stacks.On, Column, StackZ + 1).IsSolid())
				{
					++Sheets;
					continue;
				}
				++Undersides;
				UndersidesSurface += SurfaceMaterials.Contains(Voxel.MaterialID) ? 1 : 0;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("surface materials (relief off): %s; tops moved over 4 voxels: %d, %d with a surface material; undersides in the band: %d, %d with a surface material; sheets one voxel thick: %d"),
		*SurfaceList, Moved, MovedSurface, Undersides, UndersidesSurface, Sheets));
	TestTrue(FString::Printf(TEXT("at least 200 tops the relief moved (%d)"), Moved), Moved >= 200);
	TestTrue(FString::Printf(TEXT("at least 90 %% of them carry a surface material (%d of %d)"), MovedSurface, Moved), MovedSurface * 10 >= Moved * 9);
	TestTrue(FString::Printf(TEXT("at least 50 undersides (%d)"), Undersides), Undersides >= 50);
	TestTrue(FString::Printf(TEXT("at most 10 %% of them carry a surface material (%d of %d)"), UndersidesSurface, Undersides), UndersidesSurface * 10 <= Undersides);
	return true;
}

namespace VoxelRelief3DTest
{
	/** What CavesStaySealed counts over a run's cave-carved voxels */
	struct FCarvedCounts
	{
		int64 Carved = 0;
		/** Carved voxels in their column's band */
		int64 CarvedInBand = 0;
		/** Carved voxels whose field (the noise sampled at the voxel) is under the minimum depth */
		int64 ShallowField = 0;
		/** Carved voxels whose vertical depth is under the minimum depth */
		int64 ShallowVertical = 0;
		/** The least field among the carved voxels, in voxels */
		float LeastField = TNumericLimits<float>::Max();
	};

	/**
	 * Generates a request's field chunks (ForEachFieldChunk) and counts their cave-carved voxels, each with its true field.
	 * @param Generator An initialised CPU generator
	 * @param Base The request (its relief and its caves on)
	 * @param MinDepth The depth, in voxels, a shallow voxel is under
	 * @param ExtraLayersBelow Chunk layers added under the field chunks
	 * @param Out The counts
	 * @param OutCarvedByChunk Optional: which voxels are carved, by chunk
	 * @return Whether every chunk generated
	 */
	bool CountCarved(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base, float MinDepth, int32 ExtraLayersBelow,
		FCarvedCounts& Out, TMap<FIntVector, TBitArray<>>* OutCarvedByChunk)
	{
		const int32 N = Base.ChunkSize;
		const float VoxelSize = Base.VoxelSize;
		return ForEachFieldChunk(Generator, Base,
			[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& Voxels)
			{
				const FVector Origin = Request.GetChunkWorldPosition();
				TBitArray<>* Flags = OutCarvedByChunk ? &OutCarvedByChunk->Add(Request.ChunkCoord, TBitArray<>(false, N * N * N)) : nullptr;
				for (int32 Z = 0; Z < N; ++Z)
				{
					const float WorldZ = VoxelZ(Request, Z);
					for (int32 Y = 0; Y < N; ++Y)
					{
						for (int32 X = 0; X < N; ++X)
						{
							const int32 Column = X + Y * N;
							const int32 Index = Column + Z * N * N;
							if (!Voxels[Index].HasCaveFlag())
							{
								continue;
							}
							if (Flags)
							{
								(*Flags)[Index] = true;
							}
							++Out.Carved;
							const float Height = Columns.Heights[Column];
							const float Amplitude = Columns.ReliefAmplitudes[Column];
							const float Noise = FVoxelRelief3D::Noise(Request.Relief3D, Origin, FVector3f(X * VoxelSize, Y * VoxelSize, Z * VoxelSize));
							const float FieldVoxels = FVoxelRelief3D::Field(Request.Relief3D, Height, WorldZ, Amplitude, Noise) / VoxelSize;
							Out.CarvedInBand += FVoxelRelief3D::InBand(Request.Relief3D, Height, WorldZ, Amplitude) ? 1 : 0;
							Out.ShallowField += FieldVoxels < MinDepth ? 1 : 0;
							Out.ShallowVertical += (Height - WorldZ) / VoxelSize < MinDepth ? 1 : 0;
							Out.LeastField = FMath::Min(Out.LeastField, FieldVoxels);
						}
					}
				}
			}, ExtraLayersBelow);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DCavesStaySealedTest,
	"VoxelWorlds.Generation.Relief3D.CavesStaySealed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DCavesStaySealedTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	namespace Requests = VoxelGenerationTestRequests;
	constexpr float MinDepth = 16.0f;
	// The caves parity request, every layer opening at 16 voxels with no fade above it (with a fade a layer carves, faded,
	// from MinDepth - DepthFadeWidth), with the relief plane's relief carving (bias -0.5: a cave's depth is shifted 27
	// voxels down in every column with the relief). The field chunks and four layers under them, so caves open under the
	// band as well as in it.
	constexpr int32 ExtraLayersBelow = 4;
	Requests::FHeldRequest Held = Requests::MakePlaneCaves();
	if (!Held.Request.CaveConfiguration)
	{
		AddError(TEXT("the caves request carries no cave configuration"));
		return false;
	}
	for (FCaveLayerConfig& Layer : Held.Request.CaveConfiguration->CaveLayers)
	{
		Layer.MinDepth = MinDepth;
		Layer.DepthFadeWidth = 0.0f;
	}
	FVoxelRelief3DParams Relief = Requests::MakeReliefPlane().Relief3D;
	Relief.Bias = -0.5f;
	Held.Request.Relief3D = Relief;
	Held.Request.bSlopeCorrectedDensity = true;
	const int32 N = Held.Request.ChunkSize;

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	// The ruled run: every cave-carved voxel's true field (the noise sampled at the voxel, in the band or under it) and
	// its vertical depth; and which voxels are carved, by chunk, for the control
	TMap<FIntVector, TBitArray<>> RuledCarved;
	FCarvedCounts Ruled;
	const bool bGenerated = CountCarved(Generator, Held.Request, MinDepth, ExtraLayersBelow, Ruled, &RuledCarved);
	const int64 Carved = Ruled.Carved;

	// The control: the same chunks with the relief off (the caves read the vertical depth) carve voxels the ruled run
	// does not, so the caves did move down
	FVoxelNoiseGenerationRequest Control = Held.Request;
	Control.Relief3D.bEnabled = false;
	int64 ControlCarved = 0, ControlOnly = 0;
	bool bControlGenerated = true;
	for (const TPair<FIntVector, TBitArray<>>& Chunk : RuledCarved)
	{
		FVoxelNoiseGenerationRequest Request = Control;
		Request.ChunkCoord = Chunk.Key;
		TArray<FVoxelData> Voxels;
		bControlGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
		if (Voxels.Num() != N * N * N)
		{
			bControlGenerated = false;
			continue;
		}
		for (int32 Index = 0; Index < N * N * N; ++Index)
		{
			if (Voxels[Index].HasCaveFlag())
			{
				++ControlCarved;
				ControlOnly += Chunk.Value[Index] ? 0 : 1;
			}
		}
	}
	AddInfo(FString::Printf(TEXT("%d chunks; %lld cave-carved voxels with the relief (%lld in the band; the least field %.2f voxels, %lld under %g, %lld with a vertical depth under %g); with the relief off %lld, %lld of them not carved with it"),
		RuledCarved.Num(), Carved, Ruled.CarvedInBand, Carved > 0 ? Ruled.LeastField : 0.0f, Ruled.ShallowField, MinDepth, Ruled.ShallowVertical, MinDepth,
		ControlCarved, ControlOnly));
	TestTrue(TEXT("generation succeeds"), bGenerated && bControlGenerated);
	TestTrue(FString::Printf(TEXT("at least 200 cave-carved voxels (%lld)"), Carved), Carved >= 200);
	TestEqual(TEXT("no cave-carved voxel has a field under 16 voxels"), Ruled.ShallowField, static_cast<int64>(0));
	TestEqual(TEXT("no cave-carved voxel has a vertical depth under 16 voxels"), Ruled.ShallowVertical, static_cast<int64>(0));
	TestTrue(FString::Printf(TEXT("the relief moves caves: the run without it carves voxels the run with it does not (%lld)"), ControlOnly), ControlOnly > 0);

	// The second pass: the relief's bias 0.5, a cave's depth shifted 12 voxels down and the band 36 voxels under the
	// height, so caves open inside the band. Over the field chunks: caves carve in the band, and none nearer the relief's
	// surface than the layers' minimum depth.
	FVoxelNoiseGenerationRequest BiasRequest = Held.Request;
	BiasRequest.Relief3D.Bias = 0.5f;
	FCarvedCounts Biased;
	const bool bBiasGenerated = CountCarved(Generator, BiasRequest, MinDepth, 0, Biased, nullptr);
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("bias 0.5: %lld cave-carved voxels, %lld in the band; the least field %.2f voxels, %lld under %g"),
		Biased.Carved, Biased.CarvedInBand, Biased.Carved > 0 ? Biased.LeastField : 0.0f, Biased.ShallowField, MinDepth));
	TestTrue(TEXT("bias 0.5: generation succeeds"), bBiasGenerated);
	TestTrue(FString::Printf(TEXT("bias 0.5: at least 200 cave-carved voxels in the band (%lld)"), Biased.CarvedInBand), Biased.CarvedInBand >= 200);
	TestEqual(TEXT("bias 0.5: no cave-carved voxel has a field under 16 voxels"), Biased.ShallowField, static_cast<int64>(0));
	return true;
}

namespace VoxelRelief3DTest
{
	/** What the relief does over a set of chunks: its columns, its voxels in the band and the noise positions it samples */
	struct FReliefChunkStats
	{
		int32 Chunks = 0;
		int64 Columns = 0;
		/** Columns with an amplitude over 0 */
		int64 LiveColumns = 0;
		int64 Voxels = 0;
		int64 InBand = 0;
		/** The distinct positions the generator samples the noise at (a voxel in the band, and its six neighbours within the density's reach) */
		int64 Samples = 0;
		/** Columns whose keep weight is 0 (FVoxelChunkReliefColumns) */
		int64 KeepZero = 0;
		/** Columns whose keep weight is 0 with the valleys alone (the request's conditioning and water bodies taken out) */
		int64 KeepZeroValleys = 0;
	};

	/**
	 * A heightmap request's columns as the generator builds them, on the plane or the island.
	 * @param Request The request
	 * @param Out The columns
	 */
	void BuildHeightmapColumns(const FVoxelNoiseGenerationRequest& Request, FVoxelColumnHeights& Out)
	{
		if (Request.WorldMode == EWorldMode::IslandBowl)
		{
			const FIslandBowlWorldMode Mode(FWorldModeTerrainParams(Request.SeaLevel, Request.HeightScale, Request.BaseHeight), Request.IslandParams);
			FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Out);
			return;
		}
		BuildPlaneColumns(Request, Out);
	}

	/**
	 * Adds one chunk's figures to the stats: the generator's band test and the positions its noise reads, worked out
	 * again here (the noise sampled at each voxel in the band, untimed).
	 * @param Request The chunk's request (its relief on)
	 * @param Stats The stats
	 */
	void AddReliefStats(const FVoxelNoiseGenerationRequest& Request, FReliefChunkStats& Stats)
	{
		const int32 N = Request.ChunkSize;
		const float VoxelSize = Request.VoxelSize;
		FVoxelColumnHeights Columns;
		BuildHeightmapColumns(Request, Columns);
		if (Columns.ReliefAmplitudes.Num() != N * N)
		{
			return;
		}
		++Stats.Chunks;
		Stats.Columns += N * N;
		Stats.Voxels += N * N * N;
		for (const float Amplitude : Columns.ReliefAmplitudes)
		{
			Stats.LiveColumns += Amplitude > 0.0f ? 1 : 0;
		}
		// What keeps the relief off: the keep table, and the same with the valleys alone
		FVoxelChunkReliefColumns Keep;
		FVoxelChunkReliefColumns::Build(Request, Keep);
		FVoxelNoiseGenerationRequest ValleysOnly = Request;
		ValleysOnly.Conditioning = FVoxelConditioning();
		ValleysOnly.WaterBodies.Reset();
		FVoxelChunkReliefColumns KeepValleys;
		FVoxelChunkReliefColumns::Build(ValleysOnly, KeepValleys);
		for (int32 Column = 0; Column < N * N; ++Column)
		{
			Stats.KeepZero += Keep.Get(Column) == 0.0f ? 1 : 0;
			Stats.KeepZeroValleys += KeepValleys.Get(Column) == 0.0f ? 1 : 0;
		}
		const int32 Span = N + 2;
		TBitArray<> Sampled(false, Span * Span * Span);
		auto Mark = [&Sampled, Span](int32 X, int32 Y, int32 Z) { Sampled[(X + 1) + (Y + 1) * Span + (Z + 1) * Span * Span] = true; };
		const FVector Origin = Request.GetChunkWorldPosition();
		for (int32 Z = 0; Z < N; ++Z)
		{
			const float WorldZ = VoxelZ(Request, Z);
			for (int32 Y = 0; Y < N; ++Y)
			{
				for (int32 X = 0; X < N; ++X)
				{
					const int32 Column = X + Y * N;
					const float Amplitude = Columns.ReliefAmplitudes[Column];
					if (!FVoxelRelief3D::InBand(Request.Relief3D, Columns.Heights[Column], WorldZ, Amplitude))
					{
						continue;
					}
					++Stats.InBand;
					Mark(X, Y, Z);
					const float Noise = FVoxelRelief3D::Noise(Request.Relief3D, Origin, FVector3f(X * VoxelSize, Y * VoxelSize, Z * VoxelSize));
					const float Field = FVoxelRelief3D::Field(Request.Relief3D, Columns.Heights[Column], WorldZ, Amplitude, Noise);
					if (FMath::Abs(Field) < VOXELGEN_DENSITY_REACH_VOXELS * VoxelSize)
					{
						Mark(X - 1, Y, Z);
						Mark(X + 1, Y, Z);
						Mark(X, Y - 1, Z);
						Mark(X, Y + 1, Z);
						Mark(X, Y, Z - 1);
						Mark(X, Y, Z + 1);
					}
				}
			}
		}
		Stats.Samples += Sampled.CountSetBits();
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DTimingTest,
	"VoxelWorlds.Generation.Relief3D.Timing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DTimingTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	namespace Requests = VoxelGenerationTestRequests;
	// The digest's chunks and repeats, as Generation.SlopeDensity.Timing takes them, so the lines compare with its
	const FIntVector Offsets[] = { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
	constexpr int32 Repeats = 3;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	bool bGenerated = true;

	/** A request at each of a list of chunks */
	auto At = [](const FVoxelNoiseGenerationRequest& Base, const FIntVector& Coord)
	{
		FVoxelNoiseGenerationRequest Request = Base;
		Request.ChunkCoord = Coord;
		Request.LODLevel = 0;
		return Request;
	};
	/** The digest's four chunks from a request's own */
	auto DigestChunks = [&Offsets](const FVoxelNoiseGenerationRequest& Base)
	{
		TArray<FIntVector> Chunks;
		for (const FIntVector& Offset : Offsets)
		{
			Chunks.Add(Base.ChunkCoord + Offset);
		}
		return Chunks;
	};

	// One case: its chunks generated once, then Repeats more times timed; the mean a chunk logged as
	// "[GenTiming] <Line> ms=<ms>"
	auto TimeCase = [&](const TCHAR* Line, const FVoxelNoiseGenerationRequest& Base, const TArray<FIntVector>& Chunks)
	{
		for (const FIntVector& Coord : Chunks)
		{
			TArray<FVoxelData> Voxels;
			bGenerated &= Generator.GenerateChunkCPU(At(Base, Coord), Voxels);
		}
		const double Start = FPlatformTime::Seconds();
		for (int32 Repeat = 0; Repeat < Repeats; ++Repeat)
		{
			for (const FIntVector& Coord : Chunks)
			{
				TArray<FVoxelData> Voxels;
				bGenerated &= Generator.GenerateChunkCPU(At(Base, Coord), Voxels);
			}
		}
		const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0 / (Repeats * FMath::Max(Chunks.Num(), 1));
		UE_LOG(LogTemp, Display, TEXT("[GenTiming] %s ms=%.2f"), Line, Ms);
	};

	// What the relief does in a case's chunks: "[ReliefStats] <Line> chunks=<n> live_columns=<%> keep0=<%>
	// keep0_valleys_alone=<%> band_voxels=<%> samples_per_chunk=<mean>"
	auto LogReliefStats = [&](const TCHAR* Line, const FVoxelNoiseGenerationRequest& Base, const TArray<FIntVector>& Chunks)
	{
		FReliefChunkStats Stats;
		for (const FIntVector& Coord : Chunks)
		{
			AddReliefStats(At(Base, Coord), Stats);
		}
		TestEqual(FString::Printf(TEXT("%s: every chunk's columns built"), Line), Stats.Chunks, Chunks.Num());
		UE_LOG(LogTemp, Display, TEXT("[ReliefStats] %s chunks=%d live_columns=%.1f%% keep0=%.1f%% keep0_valleys_alone=%.1f%% band_voxels=%.1f%% samples_per_chunk=%.0f"), Line, Stats.Chunks,
			Stats.Columns > 0 ? 100.0 * Stats.LiveColumns / Stats.Columns : 0.0,
			Stats.Columns > 0 ? 100.0 * Stats.KeepZero / Stats.Columns : 0.0,
			Stats.Columns > 0 ? 100.0 * Stats.KeepZeroValleys / Stats.Columns : 0.0,
			Stats.Voxels > 0 ? 100.0 * Stats.InBand / Stats.Voxels : 0.0,
			Stats.Chunks > 0 ? static_cast<double>(Stats.Samples) / Stats.Chunks : 0.0);
	};

	// The relief with the mask off (every column takes it: the worst case)
	const FVoxelNoiseGenerationRequest ReliefPlane = Requests::MakeReliefPlane();
	auto WithRelief = [&ReliefPlane](FVoxelNoiseGenerationRequest Request, bool bRelief)
	{
		Request.Relief3D = ReliefPlane.Relief3D;
		Request.Relief3D.bEnabled = bRelief;
		Request.bSlopeCorrectedDensity = true;
		return Request;
	};

	// The default region mask (on, wavelength 60,000, threshold 0.55, fade 0.1) with the timing world's seed: the share of
	// columns it leaves any relief and its mean, over a 480,000 uu square sampled every 600 uu, for the budget's estimate
	{
		FVoxelRelief3DParams Mask = ReliefPlane.Relief3D;
		Mask.bRegionMask = true;
		Mask.MaskFrequency = 1.0f / 60000.0f;
		Mask.MaskThreshold = 0.55f;
		Mask.MaskFade = 0.1f;
		constexpr int32 Samples = 800;
		constexpr float Spacing = 600.0f;
		int64 Live = 0;
		double Sum = 0.0;
		for (int32 Y = 0; Y < Samples; ++Y)
		{
			for (int32 X = 0; X < Samples; ++X)
			{
				const float Value = FVoxelRelief3D::RegionMask(Mask, FVector::ZeroVector, FVector3f(X * Spacing, Y * Spacing, 0.0f));
				Live += Value > 0.0f ? 1 : 0;
				Sum += Value;
			}
		}
		const double Count = static_cast<double>(Samples) * Samples;
		UE_LOG(LogTemp, Display, TEXT("[ReliefStats] mask_live_share=%.4f mask_mean=%.4f"), Live / Count, Sum / Count);
	}

	// The relief plane, and the same chunks with the flag alone
	{
		const TArray<FIntVector> Chunks = DigestChunks(ReliefPlane);
		TimeCase(TEXT("steep_relief"), ReliefPlane, Chunks);
		TimeCase(TEXT("steep_relief_base"), WithRelief(ReliefPlane, false), Chunks);
		LogReliefStats(TEXT("steep_relief"), ReliefPlane, Chunks);
	}

	// The full worlds (the DigestExtra cases' chunks: a valley floor, a line, a zone, on the plane a lake)
	{
		bool bFound = false;
		const Requests::FHeldRequest Held = Requests::MakePlaneAll(bFound);
		TestTrue(TEXT("plane_all: the valley floor site is found"), bFound);
		if (bFound)
		{
			const TArray<FIntVector> Chunks = DigestChunks(Held.Request);
			TimeCase(TEXT("plane_all_relief"), WithRelief(Held.Request, true), Chunks);
			LogReliefStats(TEXT("plane_all_relief"), WithRelief(Held.Request, true), Chunks);

			// plane_live: the plane_all world (its biomes, caves and sea) with the valleys, the line, the zone and the lake
			// taken out, so nothing keeps the relief off; the chunks X, Y 0..1 from the site's and every layer from the
			// lowest height less the reach under it to the highest plus the reach over it, as a streamed window holds
			// chunks wholly in the band, partly and not at all. Timed with the relief and with the flag alone.
			FVoxelNoiseGenerationRequest Live = Held.Request;
			Live.Valleys.Reset();
			Live.Conditioning = FVoxelConditioning();
			Live.WaterBodies.Reset();
			const FVoxelNoiseGenerationRequest LiveRelief = WithRelief(Live, true);
			TArray<FIntVector> LiveChunks;
			for (int32 DY = 0; DY < FieldChunks; ++DY)
			{
				for (int32 DX = 0; DX < FieldChunks; ++DX)
				{
					const FIntVector Column0(Live.ChunkCoord.X + DX, Live.ChunkCoord.Y + DY, 0);
					FVoxelColumnHeights Columns;
					BuildPlaneColumns(At(LiveRelief, Column0), Columns);
					if (Columns.Heights.Num() != Live.ChunkSize * Live.ChunkSize)
					{
						bGenerated = false;
						continue;
					}
					int32 MinZ = 0;
					int32 MaxZ = 0;
					FieldLayers(At(LiveRelief, Column0), Columns, LiveRelief.Relief3D, MinZ, MaxZ);
					for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
					{
						LiveChunks.Add(FIntVector(Column0.X, Column0.Y, CZ));
					}
				}
			}
			TimeCase(TEXT("plane_live_relief"), LiveRelief, LiveChunks);
			TimeCase(TEXT("plane_live_slopedensity"), WithRelief(Live, false), LiveChunks);
			LogReliefStats(TEXT("plane_live_relief"), LiveRelief, LiveChunks);

			// plane_world: the plane_live world with the relief at its settings' defaults with the region mask on and the
			// slope weight off (masked: the region mask alone), resolved as a world resolves them, against the same world
			// with the flag alone. The chunks: 100 chunk columns on a 10 x 10 lattice one every 19 chunks (45,600 uu: no
			// multiple or simple fraction of the mask's 60,000 uu wavelength, so the columns fall at different places in
			// the mask's cells), over a square of about 456,000 uu, each through every layer the masked relief's band
			// reaches from its lowest to its highest height; the same chunks on every side.
			UVoxelTerrainShapeConfiguration* DefaultAsset = NewObject<UVoxelTerrainShapeConfiguration>();
			DefaultAsset->Settings.Relief3D.bEnabled = true;
			DefaultAsset->Settings.Relief3D.bSlopeWeight = false;
			DefaultAsset->Settings.Relief3D.MinSlopeWeight = 0.25f;
			UVoxelWorldConfiguration* DefaultConfig = NewObject<UVoxelWorldConfiguration>();
			DefaultConfig->WorldMode = EWorldMode::InfinitePlane;
			DefaultConfig->MeshingMode = EMeshingMode::DualContouring;
			DefaultConfig->TerrainShapeConfiguration = DefaultAsset;
			DefaultConfig->NoiseParams = Live.NoiseParams;
			DefaultConfig->ChunkSize = Live.ChunkSize;
			DefaultConfig->VoxelSize = Live.VoxelSize;
			FVoxelNoiseGenerationRequest WorldRelief = Live;
			WorldRelief.Relief3D = FVoxelRelief3D::MakeParams(*DefaultConfig);
			WorldRelief.bSlopeCorrectedDensity = true;
			TestTrue(TEXT("plane_world: the masked relief resolves on, its region mask on, no slope weight"),
				WorldRelief.Relief3D.bEnabled && WorldRelief.Relief3D.bRegionMask && !WorldRelief.Relief3D.bSlopeWeight);
			FVoxelNoiseGenerationRequest WorldFlag = WorldRelief;
			WorldFlag.Relief3D.bEnabled = false;

			// The same with the slope weight on, its floor at 0.25, the mask on
			UVoxelTerrainShapeConfiguration* SlopeAsset = NewObject<UVoxelTerrainShapeConfiguration>();
			SlopeAsset->Settings.Relief3D.bEnabled = true;
			SlopeAsset->Settings.Relief3D.bSlopeWeight = true;
			SlopeAsset->Settings.Relief3D.MinSlopeWeight = 0.25f;
			UVoxelWorldConfiguration* SlopeConfig = DuplicateObject<UVoxelWorldConfiguration>(DefaultConfig, GetTransientPackage());
			SlopeConfig->TerrainShapeConfiguration = SlopeAsset;
			FVoxelNoiseGenerationRequest WorldSlope = WorldRelief;
			WorldSlope.Relief3D = FVoxelRelief3D::MakeParams(*SlopeConfig);
			TestTrue(TEXT("plane_world: the slope weight resolves on, the region mask on"),
				WorldSlope.Relief3D.bEnabled && WorldSlope.Relief3D.bRegionMask && WorldSlope.Relief3D.bSlopeWeight);

			// The slope weight with its floor at 0.5 (the settings' defaults since D231, named here), the mask on: the
			// gentle ground keeps half the amplitude
			UVoxelTerrainShapeConfiguration* SlopeMidAsset = NewObject<UVoxelTerrainShapeConfiguration>();
			SlopeMidAsset->Settings.Relief3D.bEnabled = true;
			SlopeMidAsset->Settings.Relief3D.bSlopeWeight = true;
			SlopeMidAsset->Settings.Relief3D.MinSlopeWeight = 0.5f;
			UVoxelWorldConfiguration* SlopeMidConfig = DuplicateObject<UVoxelWorldConfiguration>(DefaultConfig, GetTransientPackage());
			SlopeMidConfig->TerrainShapeConfiguration = SlopeMidAsset;
			FVoxelNoiseGenerationRequest WorldSlopeMid = WorldRelief;
			WorldSlopeMid.Relief3D = FVoxelRelief3D::MakeParams(*SlopeMidConfig);
			TestTrue(TEXT("plane_world: the slope weight at minimum 0.5 resolves on, the region mask on"),
				WorldSlopeMid.Relief3D.bEnabled && WorldSlopeMid.Relief3D.bRegionMask && WorldSlopeMid.Relief3D.bSlopeWeight
				&& FMath::IsNearlyEqual(WorldSlopeMid.Relief3D.MinSlopeWeight, 0.5f));

			constexpr int32 Lattice = 10;
			constexpr int32 Step = 19;
			TArray<FIntVector> WorldChunks;
			int64 SampleColumns = 0;
			int64 SampleMaskLive = 0;
			for (int32 LY = 0; LY < Lattice; ++LY)
			{
				for (int32 LX = 0; LX < Lattice; ++LX)
				{
					const FIntVector Column0(LX * Step, LY * Step, 0);
					FVoxelColumnHeights Columns;
					BuildPlaneColumns(At(WorldRelief, Column0), Columns);
					if (Columns.Heights.Num() != Live.ChunkSize * Live.ChunkSize)
					{
						bGenerated = false;
						continue;
					}
					// The mask alone over the column's voxel columns: the sample's share against the square's
					const FVector ChunkWorldPos = At(WorldRelief, Column0).GetChunkWorldPosition();
					for (int32 Y = 0; Y < Live.ChunkSize; ++Y)
					{
						for (int32 X = 0; X < Live.ChunkSize; ++X)
						{
							const FVector3f Offset(X * Live.VoxelSize, Y * Live.VoxelSize, 0.0f);
							SampleMaskLive += FVoxelRelief3D::RegionMask(WorldRelief.Relief3D, ChunkWorldPos, Offset) > 0.0f ? 1 : 0;
							++SampleColumns;
						}
					}
					int32 MinZ = 0;
					int32 MaxZ = 0;
					FieldLayers(At(WorldRelief, Column0), Columns, WorldRelief.Relief3D, MinZ, MaxZ);
					for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
					{
						WorldChunks.Add(FIntVector(Column0.X, Column0.Y, CZ));
					}
				}
			}
			UE_LOG(LogTemp, Display, TEXT("[ReliefStats] plane_world sample: columns=%d chunks=%d sample_mask_live_share=%.4f"),
				Lattice * Lattice, WorldChunks.Num(), SampleColumns > 0 ? static_cast<double>(SampleMaskLive) / SampleColumns : 0.0);

			// The caves off on both sides: since the caves start under the lowest ground the relief can make, a live column
			// carves fewer cave voxels, and that saving hides the relief's own noise cost in the pairs with caves. Same
			// chunks, same settings, the caves alone taken out.
			const auto WithoutCaves = [](const FVoxelNoiseGenerationRequest& Request)
			{
				FVoxelNoiseGenerationRequest Out = Request;
				Out.bEnableCaves = false;
				Out.CaveConfiguration = nullptr;
				return Out;
			};

			// Which side of a pair runs first: the relief's by default, the flag's when the environment variable
			// VOXEL_RELIEF_TIMING_FLAG_FIRST is 1 (a run of the three that flips the order)
			const bool bFlagFirst = FPlatformMisc::GetEnvironmentVariable(TEXT("VOXEL_RELIEF_TIMING_FLAG_FIRST")) == TEXT("1");
			UE_LOG(LogTemp, Display, TEXT("[GenTiming] order=%s"), bFlagFirst ? TEXT("flag_first") : TEXT("relief_first"));
			const FVoxelNoiseGenerationRequest WorldFlagNoCaves = WithoutCaves(WorldFlag);
			auto TimeAgainstFlag = [&](const TCHAR* ReliefLine, const FVoxelNoiseGenerationRequest& Relief, const TCHAR* FlagLine,
				const FVoxelNoiseGenerationRequest& Flag)
			{
				if (bFlagFirst)
				{
					TimeCase(FlagLine, Flag, WorldChunks);
					TimeCase(ReliefLine, Relief, WorldChunks);
				}
				else
				{
					TimeCase(ReliefLine, Relief, WorldChunks);
					TimeCase(FlagLine, Flag, WorldChunks);
				}
			};
			TimeAgainstFlag(TEXT("plane_world_masked_relief"), WorldRelief, TEXT("plane_world_slopedensity"), WorldFlag);
			TimeCase(TEXT("plane_world_slope_relief"), WorldSlope, WorldChunks);
			TimeCase(TEXT("plane_world_slopemid_relief"), WorldSlopeMid, WorldChunks);
			TimeAgainstFlag(TEXT("plane_world_nocaves_masked_relief"), WithoutCaves(WorldRelief), TEXT("plane_world_nocaves_slopedensity"),
				WorldFlagNoCaves);
			TimeCase(TEXT("plane_world_nocaves_slope_relief"), WithoutCaves(WorldSlope), WorldChunks);
			TimeCase(TEXT("plane_world_nocaves_slopemid_relief"), WithoutCaves(WorldSlopeMid), WorldChunks);
			LogReliefStats(TEXT("plane_world_masked_relief"), WorldRelief, WorldChunks);
			LogReliefStats(TEXT("plane_world_slope_relief"), WorldSlope, WorldChunks);
			LogReliefStats(TEXT("plane_world_slopemid_relief"), WorldSlopeMid, WorldChunks);

			// The relief's top on a column against the generated height, on the default relief world (slopemid: the
			// slope weight on with its floor at 0.5, the region mask on): 10,000 columns on a 100 x 100 lattice one every
			// 4,560 uu (the plane_world sample's square), each function over all of them once untimed, then timed.
			// "[ReliefTopTiming] <function> us=<mean microseconds a call> columns=<n> live_share=<share with the relief>"
			{
				const TSharedRef<FInfinitePlaneWorldMode> TopMode = MakeShared<FInfinitePlaneWorldMode>(
					FWorldModeTerrainParams(WorldSlopeMid.SeaLevel, WorldSlopeMid.HeightScale, WorldSlopeMid.BaseHeight));
				TopMode->SetRelief3D(WorldSlopeMid.Relief3D);
				const FVoxelWaterLevels TopWater = WorldSlopeMid.bEnableWaterLevel
					? FVoxelWaterLevels(FVoxelSeaSurface::MakePlane(WorldSlopeMid.WaterLevel)) : FVoxelWaterLevels();
				constexpr int32 TopLattice = 100;
				constexpr double TopSpacing = 4560.0;
				TArray<FVector2D> TopColumns;
				for (int32 Y = 0; Y < TopLattice; ++Y)
				{
					for (int32 X = 0; X < TopLattice; ++X)
					{
						TopColumns.Add(FVector2D(X * TopSpacing + 37.5, Y * TopSpacing + 12.5));
					}
				}
				const float TopVoxelSize = WorldSlopeMid.VoxelSize;
				// The sums keep the calls from being optimised away and are logged with the means
				double TopSum = 0.0;
				int32 TopLive = 0;
				auto RunTops = [&]()
				{
					for (const FVector2D& Column : TopColumns)
					{
						const FVoxelReliefTop Top = FVoxelSurfaceQuery::GetReliefTop(*TopMode, Column.X, Column.Y, TopVoxelSize,
							WorldSlopeMid.NoiseParams, nullptr, TopWater, WorldSlopeMid.WorldOrigin.Z);
						TopSum += Top.Z;
						TopLive += Top.Amplitude > 0.0f ? 1 : 0;
					}
				};
				double HeightSum = 0.0;
				auto RunHeights = [&]()
				{
					for (const FVector2D& Column : TopColumns)
					{
						HeightSum += FVoxelSurfaceQuery::GetGeneratedSurface(*TopMode, FVector(Column.X, Column.Y, 0.0), WorldSlopeMid.NoiseParams, nullptr).Position.Z;
					}
				};
				RunTops();
				RunHeights();
				TopLive = 0;
				double TopStart = FPlatformTime::Seconds();
				RunTops();
				const double TopUs = (FPlatformTime::Seconds() - TopStart) * 1.0e6 / TopColumns.Num();
				TopStart = FPlatformTime::Seconds();
				RunHeights();
				const double HeightUs = (FPlatformTime::Seconds() - TopStart) * 1.0e6 / TopColumns.Num();
				const double LiveShare = static_cast<double>(TopLive) / TopColumns.Num();
				UE_LOG(LogTemp, Display, TEXT("[ReliefTopTiming] get_relief_top us=%.3f columns=%d live_share=%.4f sum=%.1f"), TopUs, TopColumns.Num(), LiveShare, TopSum);
				UE_LOG(LogTemp, Display, TEXT("[ReliefTopTiming] get_generated_surface us=%.3f columns=%d live_share=%.4f sum=%.1f"), HeightUs, TopColumns.Num(), LiveShare, HeightSum);

				// A whole surface sample (the PCG sampler's fallback beyond the loaded chunks, QuerySurfacePoint's Generated rung):
				// FVoxelSurfaceQuery::SampleSurfacePoint at the height (the argument unset, the before) and at the relief's top
				// (the grid origin Z set), over the same 10,000 columns; five runs each, interleaved (height, top, height, ...)
				// after one untimed run of each, so the two arms share the machine's state.
				// "[SampleSurfaceTiming] <arm> run=<n> us=<mean microseconds a sample> columns=<n>" (the relief's share of the columns is get_relief_top's live_share)
				{
					const FVoxelBiomeSnapshot TopBiomes = FVoxelBiomeSnapshot::FromConfig(WorldSlopeMid.BiomeConfiguration);
					double SampleSum = 0.0;
					auto RunSamples = [&](bool bTop)
					{
						for (const FVector2D& Column : TopColumns)
						{
							const FVoxelSurfaceSample Sample = FVoxelSurfaceQuery::SampleSurfacePoint(*TopMode, FVector(Column.X, Column.Y, 0.0), TopVoxelSize,
								WorldSlopeMid.NoiseParams, TopBiomes, TopWater, nullptr,
								bTop ? TOptional<double>(WorldSlopeMid.WorldOrigin.Z) : TOptional<double>());
							SampleSum += Sample.Position.Z + Sample.SlopeDegrees + Sample.MaterialID;
						}
					};
					RunSamples(false);
					RunSamples(true);
					for (int32 Run = 1; Run <= 5; ++Run)
					{
						for (const bool bTop : { false, true })
						{
							const double SampleStart = FPlatformTime::Seconds();
							RunSamples(bTop);
							const double SampleUs = (FPlatformTime::Seconds() - SampleStart) * 1.0e6 / TopColumns.Num();
							UE_LOG(LogTemp, Display, TEXT("[SampleSurfaceTiming] %s run=%d us=%.3f columns=%d sum=%.1f"),
								bTop ? TEXT("top") : TEXT("height"), Run, SampleUs, TopColumns.Num(), SampleSum);
						}
					}
				}
			}

			if (bFlagFirst)
			{
				TimeCase(TEXT("plane_live_nocaves_slopedensity"), WithoutCaves(WithRelief(Live, false)), LiveChunks);
				TimeCase(TEXT("plane_live_nocaves_relief"), WithoutCaves(LiveRelief), LiveChunks);
			}
			else
			{
				TimeCase(TEXT("plane_live_nocaves_relief"), WithoutCaves(LiveRelief), LiveChunks);
				TimeCase(TEXT("plane_live_nocaves_slopedensity"), WithoutCaves(WithRelief(Live, false)), LiveChunks);
			}
		}
	}
	{
		bool bFound = false;
		const Requests::FHeldRequest Held = Requests::MakeIslandAll(bFound);
		TestTrue(TEXT("island_all: the valley floor site is found"), bFound);
		if (bFound)
		{
			const TArray<FIntVector> Chunks = DigestChunks(Held.Request);
			TimeCase(TEXT("island_all_relief"), WithRelief(Held.Request, true), Chunks);
			LogReliefStats(TEXT("island_all_relief"), WithRelief(Held.Request, true), Chunks);
		}
	}

	Generator.Shutdown();
	TestTrue(TEXT("generation succeeds"), bGenerated);
	return true;
}

namespace VoxelRelief3DTest
{
	/**
	 * A VoxelAtMatchesChunk world: the relief plane's terrain (MakeReliefPlane), smooth meshing, biomes off, the caves
	 * given, the water level as given.
	 * @param Plane The relief plane's request (its terrain)
	 * @param Caves The cave configuration
	 * @param bRelief The relief on with ReliefSettings; else off, with the steep-face flag
	 * @param ReliefSettings The relief's settings (read with bRelief)
	 * @param bWater The water level is on
	 * @param WaterLevel The water level (read with bWater)
	 * @return The configuration
	 */
	UVoxelWorldConfiguration* MakeVoxelAtConfig(const FVoxelNoiseGenerationRequest& Plane, UVoxelCaveConfiguration* Caves, bool bRelief,
		const FVoxelRelief3DSettings& ReliefSettings, bool bWater, float WaterLevel)
	{
		UVoxelTerrainShapeConfiguration* Asset = NewObject<UVoxelTerrainShapeConfiguration>();
		if (bRelief)
		{
			Asset->Settings.Relief3D = ReliefSettings;
			Asset->Settings.Relief3D.bEnabled = true;
		}
		else
		{
			Asset->Settings.bSlopeCorrectedDensity = true;
		}
		UVoxelWorldConfiguration* Config = NewObject<UVoxelWorldConfiguration>();
		Config->WorldMode = EWorldMode::InfinitePlane;
		Config->MeshingMode = EMeshingMode::DualContouring;
		Config->TerrainShapeConfiguration = Asset;
		Config->NoiseParams = Plane.NoiseParams;
		Config->SeaLevel = Plane.SeaLevel;
		Config->HeightScale = Plane.HeightScale;
		Config->BaseHeight = Plane.BaseHeight;
		Config->ChunkSize = Plane.ChunkSize;
		Config->VoxelSize = Plane.VoxelSize;
		Config->bEnableBiomes = false;
		Config->bEnableWaterLevel = bWater;
		Config->WaterLevel = WaterLevel;
		Config->bEnableCaves = true;
		Config->CaveConfiguration = Caves;
		return Config;
	}

	/**
	 * The relief settings of VoxelAtMatchesChunk's first world: amplitude 1800, wavelength 3300, 3 octaves, bias 0.5, the
	 * region mask at a wavelength of 6000, the slope weight off (its floor at 0.25 for the second world, which turns it on)
	 */
	FVoxelRelief3DSettings VoxelAtReliefSettings()
	{
		FVoxelRelief3DSettings S;
		S.bEnabled = true;
		S.bSlopeWeight = false;
		S.MinSlopeWeight = 0.25f;
		S.Amplitude = 1800.0f;
		S.Wavelength = 3300.0f;
		S.Octaves = 3;
		S.Bias = 0.5f;
		S.bRegionMask = true;
		S.MaskWavelength = 6000.0f;
		return S;
	}

	/** What a VoxelAtMatchesChunk pass counts */
	struct FVoxelAtCounts
	{
		int64 Compared = 0;
		int64 Close = 0;
		int64 ControlClose = 0;
		int64 BorderCompared = 0;
		int64 BorderClose = 0;
		int64 InBand = 0;
		int64 CaveCarved = 0;
		int64 CaveClose = 0;
		/** The columns the bound was checked at (the layer Zc of both chunks) */
		int32 BoundColumns = 0;
		int32 LiveColumns = 0;
		/** Columns whose bound is short of their amplitude by more than the tolerance */
		int32 BoundShort = 0;
		float WorstShort = 0.0f;
		bool bGenerated = true;
	};

	/** A VoxelAtMatchesChunk chunk: X 0 or 1, Y 0, the layer given */
	FIntVector VoxelAtChunk(int32 CX, int32 CZ) { return FIntVector(CX, 0, CZ); }

	/**
	 * Generates VoxelAtMatchesChunk's chunks (X 0..1, Y 0, layers MinZ to MaxZ) and compares each voxel within the relief's
	 * reach of its column's height plus 10 voxels with the reader's, on the mode and on the control mode; checks
	 * AmplitudeBoundAt at each column (on the layer MinZ: a column's values do not depend on the layer).
	 * @param Mode The world mode with the relief
	 * @param ControlMode The world mode of the same world with the relief off
	 * @param Base The request (the mode's, with the zone, the caves and the water level)
	 * @param Caves The cave configuration the reader takes
	 * @param Water The water levels the reader takes
	 * @param MinZ The lowest layer
	 * @param MaxZ The highest layer
	 * @param VisitColumns Called on each chunk of the layer MinZ with its request and its columns
	 * @return The counts
	 */
	FVoxelAtCounts CompareVoxelAt(const IVoxelWorldMode& Mode, const IVoxelWorldMode& ControlMode, const FVoxelNoiseGenerationRequest& Base,
		const UVoxelCaveConfiguration* Caves, const FVoxelWaterLevels& Water, int32 MinZ, int32 MaxZ,
		TFunctionRef<void(const FVoxelNoiseGenerationRequest&, const FVoxelColumnHeights&)> VisitColumns)
	{
		FVoxelAtCounts Out;
		const int32 N = Base.ChunkSize;
		const float VoxelSize = Base.VoxelSize;
		const FVoxelRelief3DParams& Relief = Base.Relief3D;
		const double ReachBelow = Relief.ReachBelow() + 10.0 * VoxelSize;
		const double ReachAbove = Relief.ReachAbove() + 10.0 * VoxelSize;
		FVoxelCPUNoiseGenerator Generator;
		Generator.Initialize();
		for (int32 CZ = MinZ; CZ <= MaxZ; ++CZ)
		{
			for (int32 CX = 0; CX <= 1; ++CX)
			{
				FVoxelNoiseGenerationRequest Request = Base;
				Request.ChunkCoord = VoxelAtChunk(CX, CZ);
				FVoxelColumnHeights Columns;
				FVoxelColumnHeights::Build(Request, Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
				TArray<FVoxelData> Voxels;
				Out.bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
				// The same chunk with the caves off: a cave-carved voxel is solid there and air with them (the cave flag is
				// cleared by the water fill on a world with water)
				FVoxelNoiseGenerationRequest NoCaves = Request;
				NoCaves.bEnableCaves = false;
				NoCaves.CaveConfiguration = nullptr;
				TArray<FVoxelData> NoCaveVoxels;
				Out.bGenerated &= Generator.GenerateChunkCPU(NoCaves, NoCaveVoxels);
				if (Voxels.Num() != N * N * N || NoCaveVoxels.Num() != Voxels.Num() || Columns.Heights.Num() != N * N || Columns.ReliefAmplitudes.Num() != N * N)
				{
					Out.bGenerated = false;
					continue;
				}
				const FVector ChunkWorldPos = Request.GetChunkWorldPosition();
				if (CZ == MinZ)
				{
					VisitColumns(Request, Columns);
					// The bound: at least each column's amplitude
					for (int32 Column = 0; Column < N * N; ++Column)
					{
						const FVector P = ColumnPosition(Request, Column % N, Column / N);
						const float Bound = FVoxelRelief3D::AmplitudeBoundAt(Mode, P.X, P.Y, &Request.Conditioning, Water);
						const float Amplitude = Columns.ReliefAmplitudes[Column];
						const float Short = Amplitude - Bound;
						++Out.BoundColumns;
						Out.LiveColumns += Amplitude > 0.0f ? 1 : 0;
						Out.BoundShort += Short > 1e-4f * Relief.Amplitude + 1.0f ? 1 : 0;
						Out.WorstShort = FMath::Max(Out.WorstShort, Short);
					}
				}
				for (int32 Z = 0; Z < N; ++Z)
				{
					for (int32 Y = 0; Y < N; ++Y)
					{
						for (int32 X = 0; X < N; ++X)
						{
							const int32 Column = X + Y * N;
							const FVector WorldPos = ChunkWorldPos + FVector(X * VoxelSize, Y * VoxelSize, Z * VoxelSize);
							const double Height = Columns.Heights[Column];
							if (WorldPos.Z < Height - ReachBelow || WorldPos.Z > Height + ReachAbove)
							{
								continue;
							}
							const FVoxelData& ChunkVoxel = Voxels[Column + Z * N * N];
							const int32 ChunkDensity = ChunkVoxel.Density;
							const FVoxelData Read = FVoxelSurfaceQuery::GenerateVoxelAt(Mode, WorldPos, VoxelSize, Request.NoiseParams, &Request.Conditioning,
								Caves, Water, false, 0);
							const FVoxelData ControlRead = FVoxelSurfaceQuery::GenerateVoxelAt(ControlMode, WorldPos, VoxelSize, Request.NoiseParams,
								&Request.Conditioning, Caves, Water, false, 0);
							const bool bClose = FMath::Abs(static_cast<int32>(Read.Density) - ChunkDensity) <= 2;
							++Out.Compared;
							Out.Close += bClose ? 1 : 0;
							Out.ControlClose += FMath::Abs(static_cast<int32>(ControlRead.Density) - ChunkDensity) <= 2 ? 1 : 0;
							Out.InBand += VoxelInBand(Request, Columns, Column, Z) ? 1 : 0;
							if (NoCaveVoxels[Column + Z * N * N].IsSolid() && !ChunkVoxel.IsSolid())
							{
								++Out.CaveCarved;
								Out.CaveClose += bClose ? 1 : 0;
							}
							if ((CX == 0 && X == N - 1) || (CX == 1 && X == 0))
							{
								++Out.BorderCompared;
								Out.BorderClose += bClose ? 1 : 0;
							}
						}
					}
				}
			}
		}
		Generator.Shutdown();
		return Out;
	}

	/**
	 * The asserts both passes of VoxelAtMatchesChunk make, and their counts as info.
	 * @param Test The test
	 * @param Pass The pass's name
	 * @param MinZ The lowest layer compared
	 * @param MaxZ The highest
	 * @param C The pass's counts
	 */
	void CheckVoxelAt(FAutomationTestBase& Test, const TCHAR* Pass, int32 MinZ, int32 MaxZ, const FVoxelAtCounts& C)
	{
		Test.AddInfo(FString::Printf(TEXT("%s: layers %d..%d; voxels compared %lld (%lld in the band, %lld cave-carved in the chunk, %lld of them close); the reader within 2 steps of the chunk on %lld; at the border %lld of %lld; a reader without the relief on %lld"),
			Pass, MinZ, MaxZ, C.Compared, C.InBand, C.CaveCarved, C.CaveClose, C.Close, C.BorderClose, C.BorderCompared, C.ControlClose));
		Test.AddInfo(FString::Printf(TEXT("%s: the bound: %d columns, %d with an amplitude over 0, %d short of their amplitude by more than the tolerance; the most short %g uu"),
			Pass, C.BoundColumns, C.LiveColumns, C.BoundShort, C.WorstShort));
		Test.TestTrue(FString::Printf(TEXT("%s: generation succeeds"), Pass), C.bGenerated);
		Test.TestTrue(FString::Printf(TEXT("%s: voxels compared"), Pass), C.Compared > 20000);
		Test.TestTrue(FString::Printf(TEXT("%s: the reader's density is the chunk's (within 2 steps, 99 %%)"), Pass), C.Close * 100 >= C.Compared * 99);
		Test.TestTrue(FString::Printf(TEXT("%s: the border's two voxel planes agree as well"), Pass), C.BorderClose * 100 >= C.BorderCompared * 99);
		Test.TestEqual(FString::Printf(TEXT("%s: AmplitudeBoundAt is at least each column's amplitude (less 1e-4 of the amplitude and 1 uu)"), Pass), C.BoundShort, 0);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DVoxelAtTest,
	"VoxelWorlds.Generation.Relief3D.VoxelAtMatchesChunk",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DVoxelAtTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	namespace Requests = VoxelGenerationTestRequests;
	const FVoxelNoiseGenerationRequest Plane = Requests::MakeReliefPlane();
	constexpr float CaveMinDepth = 16.0f;

	// The caves parity caves, every layer opening at 16 voxels: with bias 0.5 a cave's depth is shifted 12 voxels and the
	// band reaches 36 voxels under the height, so caves carve inside the band
	Requests::FHeldRequest Holder;
	UVoxelCaveConfiguration* Caves = Holder.Hold(Requests::MakeCavesParityCaves());
	for (FCaveLayerConfig& Layer : Caves->CaveLayers)
	{
		Layer.MinDepth = CaveMinDepth;
	}

	// The first world: the relief on (the region mask on at a wavelength of 6000, bias 0.5); the control, the relief off
	// with the steep-face flag; no water
	const FVoxelRelief3DSettings FirstSettings = VoxelAtReliefSettings();
	const UVoxelWorldConfiguration* OnConfig = MakeVoxelAtConfig(Plane, Caves, true, FirstSettings, false, 0.0f);
	const UVoxelWorldConfiguration* OffConfig = MakeVoxelAtConfig(Plane, Caves, false, FirstSettings, false, 0.0f);
	const TSharedRef<IVoxelWorldMode> Mode = FVoxelWorldModeFactory::Create(*OnConfig);
	const TSharedRef<IVoxelWorldMode> ControlMode = FVoxelWorldModeFactory::Create(*OffConfig);
	if (!TestNotNull(TEXT("the mode has the relief"), Mode->GetRelief3D())
		|| !TestNull(TEXT("the control mode has not"), ControlMode->GetRelief3D())
		|| !TestTrue(TEXT("the control mode has the steep-face density"), ControlMode->UsesSlopeCorrectedDensity()))
	{
		return false;
	}

	const int32 N = Plane.ChunkSize;
	const float VoxelSize = Plane.VoxelSize;
	const double BorderX = static_cast<double>(N) * VoxelSize;
	// A flatten zone 600 uu across on the border between chunks (0, 0, Zc) and (1, 0, Zc), Zc the layer the surface crosses
	const double NaturalHeight = Mode->GetSurfaceOnUpLine(FVector(BorderX, 0.0, 0.0), Plane.NoiseParams).Position.Z;
	const int32 LayerZ = FMath::FloorToInt(NaturalHeight / (static_cast<double>(N) * VoxelSize));
	// A world's request: the configuration's, with the zone, the caves, the biomes off and the water as the configuration has it
	auto MakeBase = [&](const UVoxelWorldConfiguration& Config)
	{
		FVoxelNoiseGenerationRequest Base = Plane;
		FVoxelWorldModeFactory::FillGenerationRequest(Config, Base);
		Base.Conditioning = FVoxelConditioning::OfZones({ FVoxelConditioningZone(FVector2D(BorderX, 0.0), 300.0f, 200.0f, static_cast<float>(NaturalHeight) + 400.0f) });
		Base.bEnableBiomes = false;
		Base.BiomeConfiguration = nullptr;
		Base.bEnableWaterLevel = Config.bEnableWaterLevel;
		Base.WaterLevel = Config.WaterLevel;
		Base.bEnableCaves = true;
		Base.CaveConfiguration = Caves;
		return Base;
	};

	// The first pass
	{
		const FVoxelNoiseGenerationRequest Base = MakeBase(*OnConfig);
		if (!TestTrue(TEXT("the request has the relief, with the region mask and bias 0.5"), Base.Relief3D.bEnabled && Base.Relief3D.bRegionMask && Base.Relief3D.Bias == 0.5f)
			|| !TestTrue(TEXT("the request has the steep-face density"), Base.bSlopeCorrectedDensity))
		{
			return false;
		}
		// The layer the surface crosses at the border and the one under it, where the caves open (28 voxels under the height)
		const FVoxelAtCounts Counts = CompareVoxelAt(*Mode, *ControlMode, Base, Caves, FVoxelWaterLevels::FromConfig(*OnConfig), LayerZ - 1, LayerZ,
			[](const FVoxelNoiseGenerationRequest&, const FVoxelColumnHeights&) {});
		CheckVoxelAt(*this, TEXT("mask"), LayerZ - 1, LayerZ, Counts);
		// Control: a mode from the same configuration with the relief off (the steep-face flag on), against the same chunks
		TestTrue(TEXT("mask: control: without the relief the reader disagrees"), Counts.ControlClose * 100 < Counts.Compared * 90);
		TestTrue(FString::Printf(TEXT("at least 200 compared voxels are cave-carved in the chunk (%lld)"), Counts.CaveCarved), Counts.CaveCarved >= 200);
		TestTrue(FString::Printf(TEXT("some columns have the relief (%d)"), Counts.LiveColumns), Counts.LiveColumns > 0);
	}

	// The second pass: the slope weight on (its default start, full and minimum), the sea suppressed with the water level
	// at the lower quartile of the layer Zc's columns' heights and a margin of 200 (so the ground over the sea takes the
	// relief within a few voxels of the shore), and a region mask that is 0 on part of the chunks. The heights do
	// not depend on the relief: the first world's columns give them.
	TArray<float> LayerHeights;
	{
		const FVoxelNoiseGenerationRequest Base = MakeBase(*OnConfig);
		for (int32 CX = 0; CX <= 1; ++CX)
		{
			FVoxelNoiseGenerationRequest Request = Base;
			Request.ChunkCoord = VoxelAtChunk(CX, LayerZ);
			FVoxelColumnHeights Columns;
			FVoxelColumnHeights::Build(Request, *Mode, FVoxelBiomeSnapshot::FromConfig(Request.BiomeConfiguration), Columns);
			LayerHeights.Append(Columns.Heights);
		}
	}
	if (!TestEqual(TEXT("the layer's columns are built"), LayerHeights.Num(), 2 * N * N))
	{
		return false;
	}
	LayerHeights.Sort();
	const float WaterLevel = LayerHeights[LayerHeights.Num() / 4];
	const float LowestHeight = LayerHeights[0];
	const float HighestHeight = LayerHeights.Last();

	FVoxelRelief3DSettings SecondSettings = VoxelAtReliefSettings();
	SecondSettings.bSlopeWeight = true;
	SecondSettings.bSuppressUnderSea = true;
	SecondSettings.WaterMargin = 200.0f;
	SecondSettings.MaskWavelength = 3000.0f;
	SecondSettings.MaskFade = 0.05f;
	// The mask's threshold: of 0.30 to 0.80, the one whose shares of the columns with mask 0 and with mask over 0 are
	// nearest even
	float BestThreshold = 0.0f;
	float BestShare = -1.0f;
	for (int32 Step = 0; Step <= 10; ++Step)
	{
		FVoxelRelief3DSettings Candidate = SecondSettings;
		Candidate.MaskThreshold = 0.30f + 0.05f * Step;
		const FVoxelRelief3DParams Params = FVoxelRelief3D::MakeParams(*MakeVoxelAtConfig(Plane, Caves, true, Candidate, true, WaterLevel));
		int32 Zero = 0;
		for (int32 CX = 0; CX <= 1; ++CX)
		{
			FVoxelNoiseGenerationRequest Request = Plane;
			Request.ChunkCoord = VoxelAtChunk(CX, LayerZ);
			for (int32 Column = 0; Column < N * N; ++Column)
			{
				const FVector3f Offset(static_cast<float>(Column % N) * VoxelSize, static_cast<float>(Column / N) * VoxelSize, 0.0f);
				Zero += FVoxelRelief3D::RegionMask(Params, Request.GetChunkWorldPosition(), Offset) <= 0.0f ? 1 : 0;
			}
		}
		const float ZeroShare = static_cast<float>(Zero) / (2 * N * N);
		const float Share = FMath::Min(ZeroShare, 1.0f - ZeroShare);
		if (Share > BestShare)
		{
			BestShare = Share;
			BestThreshold = Candidate.MaskThreshold;
		}
	}
	SecondSettings.MaskThreshold = BestThreshold;

	const UVoxelWorldConfiguration* SeaConfig = MakeVoxelAtConfig(Plane, Caves, true, SecondSettings, true, WaterLevel);
	const UVoxelWorldConfiguration* SeaOffConfig = MakeVoxelAtConfig(Plane, Caves, false, SecondSettings, true, WaterLevel);
	const TSharedRef<IVoxelWorldMode> SeaMode = FVoxelWorldModeFactory::Create(*SeaConfig);
	const TSharedRef<IVoxelWorldMode> SeaControlMode = FVoxelWorldModeFactory::Create(*SeaOffConfig);
	const FVoxelNoiseGenerationRequest SeaBase = MakeBase(*SeaConfig);
	if (!TestNotNull(TEXT("sea: the mode has the relief"), SeaMode->GetRelief3D())
		|| !TestTrue(TEXT("sea: the request has the slope weight, the sea's suppression and the water level"),
			SeaBase.Relief3D.bSlopeWeight && SeaBase.Relief3D.bSuppressUnderSea && SeaBase.bEnableWaterLevel))
	{
		return false;
	}
	// Every layer the columns' bands reach: from the lowest height less the reach under it, plus 10 voxels, to the highest
	// plus the reach over it and 10 voxels
	const double LayerSize = static_cast<double>(N) * VoxelSize;
	const int32 SeaMinZ = FMath::FloorToInt32((LowestHeight - SeaBase.Relief3D.ReachBelow() - 10.0 * VoxelSize) / LayerSize);
	const int32 SeaMaxZ = FMath::FloorToInt32((HighestHeight + SeaBase.Relief3D.ReachAbove() + 10.0 * VoxelSize) / LayerSize);
	int32 UnderSea = 0, OverSea = 0, UnderSeaZero = 0, OverSeaLive = 0, MaskZero = 0, MaskLive = 0, Columns = 0;
	float LeastWeight = 1.0f, MostWeight = 0.0f;
	const FVoxelAtCounts SeaCounts = CompareVoxelAt(*SeaMode, *SeaControlMode, SeaBase, Caves, FVoxelWaterLevels::FromConfig(*SeaConfig), SeaMinZ, SeaMaxZ,
		[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& ChunkColumns)
		{
			const FVoxelRelief3DParams& Relief = Request.Relief3D;
			for (int32 Column = 0; Column < N * N; ++Column)
			{
				++Columns;
				const float Height = ChunkColumns.Heights[Column];
				const float Amplitude = ChunkColumns.ReliefAmplitudes[Column];
				if (Height < WaterLevel)
				{
					++UnderSea;
					UnderSeaZero += Amplitude == 0.0f ? 1 : 0;
				}
				else
				{
					++OverSea;
					OverSeaLive += Amplitude > 0.0f ? 1 : 0;
				}
				const FVector3f Offset(static_cast<float>(Column % N) * VoxelSize, static_cast<float>(Column / N) * VoxelSize, 0.0f);
				const float Mask = FVoxelRelief3D::RegionMask(Relief, Request.GetChunkWorldPosition(), Offset);
				MaskZero += Mask <= 0.0f ? 1 : 0;
				MaskLive += Mask > 0.0f ? 1 : 0;
				const float Weight = FVoxelRelief3D::SlopeWeight(Relief, ChunkColumns.HeightGradients[Column].Size());
				LeastWeight = FMath::Min(LeastWeight, Weight);
				MostWeight = FMath::Max(MostWeight, Weight);
			}
		});
	CheckVoxelAt(*this, TEXT("slope and sea"), SeaMinZ, SeaMaxZ, SeaCounts);
	// Most of these columns have no relief by design (under the sea, or mask 0), so the first pass's control share does
	// not apply: the relief's path is exercised when voxels are in the band and the relief changes some of them
	TestTrue(FString::Printf(TEXT("slope and sea: at least 2000 compared voxels in the band (%lld)"), SeaCounts.InBand), SeaCounts.InBand >= 2000);
	TestTrue(FString::Printf(TEXT("slope and sea: the relief changes at least 500 compared voxels (%lld)"), SeaCounts.Compared - SeaCounts.ControlClose),
		SeaCounts.Compared - SeaCounts.ControlClose >= 500);
	AddInfo(FString::Printf(TEXT("slope and sea: water level %.1f; mask threshold %.2f; of %d columns: %d under the sea (%d of them at amplitude 0), %d over it (%d of them over 0); mask 0 on %d, over 0 on %d; the slope weight from %.3f to %.3f"),
		WaterLevel, BestThreshold, Columns, UnderSea, UnderSeaZero, OverSea, OverSeaLive, MaskZero, MaskLive, LeastWeight, MostWeight));
	TestTrue(FString::Printf(TEXT("slope and sea: at least 32 columns under the sea (%d)"), UnderSea), UnderSea >= 32);
	TestTrue(FString::Printf(TEXT("slope and sea: at least 32 columns over it (%d)"), OverSea), OverSea >= 32);
	TestEqual(TEXT("slope and sea: every column under the sea has amplitude 0"), UnderSeaZero, UnderSea);
	TestTrue(FString::Printf(TEXT("slope and sea: columns over the sea have the relief (%d)"), OverSeaLive), OverSeaLive > 0);
	TestTrue(FString::Printf(TEXT("slope and sea: at least 10 %% of the columns have mask 0 (%d of %d)"), MaskZero, Columns), MaskZero * 10 >= Columns);
	TestTrue(FString::Printf(TEXT("slope and sea: at least 10 %% of the columns have mask over 0 (%d of %d)"), MaskLive, Columns), MaskLive * 10 >= Columns);
	TestTrue(FString::Printf(TEXT("slope and sea: the slope weight varies over the columns (%.3f to %.3f)"), LeastWeight, MostWeight), MostWeight - LeastWeight >= 0.25f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DWindowTest,
	"VoxelWorlds.Generation.Relief3D.Window",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DWindowTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	// Reach 1800 under the height, 1200 over it; the slope weight off
	const auto Reach = [](FVoxelTerrainShapeSettings& S)
	{
		S.Relief3D.bEnabled = true;
		S.Relief3D.Amplitude = 1800.0f;
		S.Relief3D.Bias = 0.0f;
		S.Relief3D.AboveHeightPull = 1.5f;
		S.Relief3D.bSlopeWeight = false;
		S.Relief3D.MinSlopeWeight = 0.25f;
	};
	const FVector2D MinXY(0.0, 0.0);
	const FVector2D MaxXY(4800.0, 4800.0);

	for (const EWorldMode Mode : { EWorldMode::InfinitePlane, EWorldMode::IslandBowl })
	{
		const TCHAR* Name = Mode == EWorldMode::IslandBowl ? TEXT("island") : TEXT("plane");
		const UVoxelWorldConfiguration* ReliefConfig = MakeConfig(Mode, EMeshingMode::DualContouring, Reach);
		const UVoxelWorldConfiguration* PlainConfig = MakeConfig(Mode, EMeshingMode::DualContouring, Nothing);
		const TSharedRef<IVoxelWorldMode> ReliefMode = FVoxelWorldModeFactory::Create(*ReliefConfig);
		const TSharedRef<IVoxelWorldMode> PlainMode = FVoxelWorldModeFactory::Create(*PlainConfig);

		float Below = -1.0f, Above = -1.0f;
		ReliefMode->GetReliefReach(Below, Above);
		TestEqual(*FString::Printf(TEXT("%s: the reach under the height"), Name), Below, 1800.0f);
		TestEqual(*FString::Printf(TEXT("%s: the reach over the height"), Name), Above, 1200.0f);
		PlainMode->GetReliefReach(Below, Above);
		TestEqual(*FString::Printf(TEXT("%s: no relief, no reach under"), Name), Below, 0.0f);
		TestEqual(*FString::Printf(TEXT("%s: no relief, no reach over"), Name), Above, 0.0f);

		const FFloatInterval Plain = PlainMode->GetSurfaceRange(MinXY, MaxXY, PlainConfig->GetNoiseParams());
		const FFloatInterval Wide = ReliefMode->GetSurfaceRange(MinXY, MaxXY, ReliefConfig->GetNoiseParams());
		TestEqual(*FString::Printf(TEXT("%s: the surface range's minimum falls by the reach under"), Name), Wide.Min, Plain.Min - 1800.0f, 0.5f);
		TestEqual(*FString::Printf(TEXT("%s: the surface range's maximum rises by the reach over"), Name), Wide.Max, Plain.Max + 1200.0f, 0.5f);

		const FVoxelWorldBounds PlainBounds = PlainMode->GetWorldBounds();
		const FVoxelWorldBounds WideBounds = ReliefMode->GetWorldBounds();
		TestEqual(*FString::Printf(TEXT("%s: the world's bounds fall by the reach under"), Name), WideBounds.MinZ, PlainBounds.MinZ - 1800.0f, 0.5f);
		TestEqual(*FString::Printf(TEXT("%s: the world's bounds rise by the reach over"), Name), WideBounds.MaxZ, PlainBounds.MaxZ + 1200.0f, 0.5f);

		float PlainMin = 0.0f, PlainMax = 0.0f, WideMin = 0.0f, WideMax = 0.0f;
		PlainMode->GetAltitudeBounds(PlainMin, PlainMax);
		ReliefMode->GetAltitudeBounds(WideMin, WideMax);
		TestEqual(*FString::Printf(TEXT("%s: the altitude bounds fall by the reach under"), Name), WideMin, PlainMin - 1800.0f, 0.5f);
		TestEqual(*FString::Printf(TEXT("%s: the altitude bounds rise by the reach over"), Name), WideMax, PlainMax + 1200.0f, 0.5f);
	}

	// A planet that names the relief generates without it: its range and bounds are the plain planet's
	const UVoxelWorldConfiguration* ReliefPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, Reach);
	const UVoxelWorldConfiguration* PlainPlanet = MakeConfig(EWorldMode::SphericalPlanet, EMeshingMode::DualContouring, Nothing);
	const TSharedRef<IVoxelWorldMode> ReliefPlanetMode = FVoxelWorldModeFactory::Create(*ReliefPlanet);
	const TSharedRef<IVoxelWorldMode> PlainPlanetMode = FVoxelWorldModeFactory::Create(*PlainPlanet);
	const FFloatInterval PlanetRange = ReliefPlanetMode->GetSurfaceRange(MinXY, MaxXY, ReliefPlanet->GetNoiseParams());
	const FFloatInterval PlainPlanetRange = PlainPlanetMode->GetSurfaceRange(MinXY, MaxXY, PlainPlanet->GetNoiseParams());
	TestEqual(TEXT("planet: the surface range's minimum is unchanged"), PlanetRange.Min, PlainPlanetRange.Min);
	TestEqual(TEXT("planet: the surface range's maximum is unchanged"), PlanetRange.Max, PlainPlanetRange.Max);
	TestEqual(TEXT("planet: the bounds' minimum is unchanged"), ReliefPlanetMode->GetWorldBounds().MinZ, PlainPlanetMode->GetWorldBounds().MinZ);
	TestEqual(TEXT("planet: the bounds' maximum is unchanged"), ReliefPlanetMode->GetWorldBounds().MaxZ, PlainPlanetMode->GetWorldBounds().MaxZ);
	float PlanetBelow = -1.0f, PlanetAbove = -1.0f;
	ReliefPlanetMode->GetReliefReach(PlanetBelow, PlanetAbove);
	TestTrue(TEXT("planet: no reach"), PlanetBelow == 0.0f && PlanetAbove == 0.0f);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DSurfaceInsideSlabTest,
	"VoxelWorlds.Generation.Relief3D.SurfaceInsideSlab",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DSurfaceInsideSlabTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	FVoxelNoiseGenerationRequest Base = VoxelGenerationTestRequests::MakeReliefPlane();
	Base.bEnableCaves = false;
	const TSharedRef<FInfinitePlaneWorldMode> Mode = MakeReliefMode(Base);
	FVoxelNoiseGenerationRequest PlainRequest = Base;
	PlainRequest.Relief3D.bEnabled = false;
	const TSharedRef<FInfinitePlaneWorldMode> PlainMode = MakeReliefMode(PlainRequest);

	const float ChunkWorldSize = Base.ChunkSize * Base.VoxelSize;
	const double Slack = 1.5 * ChunkWorldSize;
	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	int32 Mixed = 0, Outside = 0, ReliefOnly = 0;
	bool bGenerated = true;
	for (int32 CY = 0; CY <= 2; ++CY)
	{
		for (int32 CX = 0; CX <= 2; ++CX)
		{
			FVoxelNoiseGenerationRequest Request = Base;
			Request.ChunkCoord = FIntVector(CX, CY, 0);
			const FVector Origin = Request.GetChunkWorldPosition();
			const FVector2D MinXY(Origin.X, Origin.Y);
			const FVector2D MaxXY = MinXY + FVector2D(ChunkWorldSize, ChunkWorldSize);
			const FFloatInterval Plain = PlainMode->GetSurfaceRange(MinXY, MaxXY, Request.NoiseParams);
			const FFloatInterval Wide = Mode->GetSurfaceRange(MinXY, MaxXY, Request.NoiseParams);
			// Every layer the relief's ground could reach, a chunk beyond them
			const int32 FirstLayer = FMath::FloorToInt32((Plain.Min - Base.Relief3D.ReachBelow()) / ChunkWorldSize) - 1;
			const int32 LastLayer = FMath::FloorToInt32((Plain.Max + Base.Relief3D.ReachAbove()) / ChunkWorldSize) + 1;
			for (int32 Layer = FirstLayer; Layer <= LastLayer; ++Layer)
			{
				Request.ChunkCoord.Z = Layer;
				TArray<FVoxelData> Voxels;
				bGenerated &= Generator.GenerateChunkCPU(Request, Voxels);
				bool bSolid = false, bAir = false;
				for (const FVoxelData& Voxel : Voxels)
				{
					const bool bIsSolid = Voxel.Density >= VOXEL_SURFACE_THRESHOLD;
					bSolid |= bIsSolid;
					bAir |= !bIsSolid;
				}
				if (!(bSolid && bAir))
				{
					continue;
				}
				++Mixed;
				const double Bottom = Request.GetChunkWorldPosition().Z;
				const double Top = Bottom + ChunkWorldSize;
				if (Top < Wide.Min - Slack || Bottom > Wide.Max + Slack)
				{
					++Outside;
				}
				if (Top < Plain.Min || Bottom > Plain.Max)
				{
					++ReliefOnly;
				}
			}
		}
	}
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("%d chunks holding the surface; %d outside the widened range; %d outside the plain range (without the slack)"), Mixed, Outside, ReliefOnly));
	TestTrue(TEXT("generation succeeds"), bGenerated);
	TestTrue(TEXT("chunks hold the surface"), Mixed > 0);
	TestEqual(TEXT("every chunk holding the surface is within the widened range"), Outside, 0);
	TestTrue(TEXT("the relief puts chunks holding the surface outside the plain range (the test is not vacuous)"), ReliefOnly > 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DFloatingCountTest,
	"VoxelWorlds.Generation.Relief3D.FloatingCount",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DFloatingCountTest::RunTest(const FString& Parameters)
{
	const FIntVector Size(8, 8, 8);
	TArray<uint8> Solid;
	Solid.Init(0, Size.X * Size.Y * Size.Z);
	const auto Fill = [&](int32 X0, int32 X1, int32 Y0, int32 Y1, int32 Z0, int32 Z1)
	{
		for (int32 Z = Z0; Z <= Z1; ++Z)
		{
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					Solid[X + Y * Size.X + Z * Size.X * Size.Y] = 1;
				}
			}
		}
	};
	Fill(0, 7, 0, 7, 0, 1);  // the ground: a slab two layers thick
	Fill(3, 4, 3, 4, 4, 5);  // a 2 x 2 x 2 cube in the air at the centre: floats
	Fill(0, 1, 3, 4, 4, 5);  // a cube in the air touching a side face: held by the volume's edge
	Fill(6, 6, 6, 6, 2, 4);  // a pillar standing on the slab
	TArray<int32> Sizes;
	TestEqual(TEXT("one floating component"), FVoxelRelief3D::CountFloatingComponents(Solid, Size, Sizes), 1);
	TestEqual(TEXT("one size"), Sizes.Num(), 1);
	TestEqual(TEXT("the cube's eight voxels"), Sizes.Num() == 1 ? Sizes[0] : -1, 8);

	// Voxels that touch nothing by a face are components of their own (6-connected)
	Fill(5, 5, 5, 5, 6, 6);
	Fill(2, 2, 2, 2, 6, 6);
	Sizes.Reset();
	TestEqual(TEXT("two more singles are floating"), FVoxelRelief3D::CountFloatingComponents(Solid, Size, Sizes), 3);
	Sizes.Sort();
	TestTrue(TEXT("sizes 1, 1, 8"), Sizes.Num() == 3 && Sizes[0] == 1 && Sizes[1] == 1 && Sizes[2] == 8);

	TArray<uint8> Air;
	Air.Init(0, Size.X * Size.Y * Size.Z);
	TArray<uint8> Full;
	Full.Init(1, Size.X * Size.Y * Size.Z);
	TestEqual(TEXT("all air: none"), FVoxelRelief3D::CountFloatingComponents(Air, Size, Sizes), 0);
	TestEqual(TEXT("all air: no sizes"), Sizes.Num(), 0);
	TestEqual(TEXT("all solid: none"), FVoxelRelief3D::CountFloatingComponents(Full, Size, Sizes), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DFloatingComponentsTest,
	"VoxelWorlds.Generation.Relief3D.FloatingComponents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DFloatingComponentsTest::RunTest(const FString& Parameters)
{
	const FIntVector Size(8, 8, 8);
	const auto Index = [&](int32 X, int32 Y, int32 Z) { return X + Y * Size.X + Z * Size.X * Size.Y; };
	TArray<uint8> Solid;
	Solid.Init(0, Size.X * Size.Y * Size.Z);
	for (int32 Y = 0; Y < 8; ++Y) { for (int32 X = 0; X < 8; ++X) { Solid[Index(X, Y, 0)] = 1; } }  // the ground
	for (int32 Z = 3; Z <= 4; ++Z) { for (int32 Y = 3; Y <= 4; ++Y) { for (int32 X = 3; X <= 4; ++X) { Solid[Index(X, Y, Z)] = 1; } } }  // a cube in the air
	Solid[Index(6, 6, 5)] = 1;  // a single voxel in the air
	TArray<TArray<int32>> Components;
	TestEqual(TEXT("two floating components"), FVoxelRelief3D::FindFloatingComponents(Solid, Size, TConstArrayView<uint8>(), Components), 2);
	if (Components.Num() == 2)
	{
		TestEqual(TEXT("the cube's voxels"), Components[0].Num(), 8);
		TestTrue(TEXT("the cube holds its voxel (3, 3, 3)"), Components[0].Contains(Index(3, 3, 3)));
		TestEqual(TEXT("the single voxel"), Components[1].Num(), 1);
		TestEqual(TEXT("its index"), Components[1][0], Index(6, 6, 5));
	}
	// An anchor in the cube holds it; one elsewhere does not
	TArray<uint8> Anchored;
	Anchored.Init(0, Solid.Num());
	Anchored[Index(4, 4, 4)] = 1;
	TestEqual(TEXT("an anchored cube is held"), FVoxelRelief3D::FindFloatingComponents(Solid, Size, Anchored, Components), 1);
	TestTrue(TEXT("the single voxel floats"), Components.Num() == 1 && Components[0].Num() == 1);
	Anchored[Index(4, 4, 4)] = 0;
	Anchored[Index(1, 1, 0)] = 1;
	TestEqual(TEXT("an anchor in the ground holds nothing else"), FVoxelRelief3D::FindFloatingComponents(Solid, Size, Anchored, Components), 2);
	return true;
}

namespace VoxelRelief3DTest
{
	/** What CaveViewMatchesGeneration counts over the voxels under the lowest relief ground */
	struct FCaveViewCounts
	{
		/** Columns whose amplitude is over 0 that were compared */
		int32 Columns = 0;
		/** Voxels compared: under the lowest ground the relief can make in their column, less a margin */
		int64 Compared = 0;
		/** Compared voxels the generated chunk carved to air */
		int64 GeneratedCave = 0;
		/** Compared voxels the view says are air (its carve takes the full density under the threshold) */
		int64 ViewCave = 0;
		/** Compared voxels where the view and the chunk disagree */
		int64 Disagree = 0;
	};

	/**
	 * Compares the editor's cave view (FVoxelCaveQuery::SampleCaveDensityAt, as the Cave Presence field calls it: the column's
	 * amplitude from GetReliefColumnAmplitude with no conditioning and no water) with the generated chunks' cave-carved voxels,
	 * at the voxels under the lowest ground the relief can make in their column (above it the air may be the relief's own)
	 * that the chunk without caves holds at the full density, so the carve alone decides whether each is air.
	 * @param Generator An initialised CPU generator
	 * @param Base The request (its relief and its caves on)
	 * @param bPassRelief Whether the view is given the amplitude and the relief (false: today's call, the vertical depth)
	 * @param Out The counts
	 * @return Whether every chunk generated
	 */
	bool CountCaveViewAgreement(FVoxelCPUNoiseGenerator& Generator, const FVoxelNoiseGenerationRequest& Base, bool bPassRelief,
		FCaveViewCounts& Out)
	{
		const int32 N = Base.ChunkSize;
		const float VoxelSize = Base.VoxelSize;
		FInfinitePlaneWorldMode Mode(FWorldModeTerrainParams(Base.SeaLevel, Base.HeightScale, Base.BaseHeight));
		Mode.SetRelief3D(Base.Relief3D);
		const FVoxelRelief3DParams* Relief = Mode.GetRelief3D();
		const FVoxelWaterLevels NoWater;
		TSet<FIntPoint> Seen;
		return ForEachFieldChunk(Generator, Base,
			[&](const FVoxelNoiseGenerationRequest& Request, const FVoxelColumnHeights& Columns, const TArray<FVoxelData>& Voxels)
			{
				const FVector Origin = Request.GetChunkWorldPosition();
				FVoxelNoiseGenerationRequest NoCavesRequest = Request;
				NoCavesRequest.bEnableCaves = false;
				TArray<FVoxelData> NoCaves;
				if (!Generator.GenerateChunkCPU(NoCavesRequest, NoCaves) || NoCaves.Num() != N * N * N)
				{
					++Out.Disagree;
					return;
				}
				for (int32 Y = 0; Y < N; ++Y)
				{
					for (int32 X = 0; X < N; ++X)
					{
						const double WorldX = Origin.X + X * VoxelSize;
						const double WorldY = Origin.Y + Y * VoxelSize;
						// The view's inputs, as the field forms them
						const float Height = FVoxelSurfaceQuery::GetSurfaceHeight(Mode, static_cast<float>(WorldX), static_cast<float>(WorldY), Request.NoiseParams);
						const float Amplitude = FVoxelSurfaceQuery::GetReliefColumnAmplitude(Mode, WorldX, WorldY, VoxelSize, Request.NoiseParams, nullptr, NoWater);
						if (Amplitude <= 0.0f)
						{
							continue;
						}
						const bool bFirst = !Seen.Contains(FIntPoint(Request.ChunkCoord.X * N + X, Request.ChunkCoord.Y * N + Y));
						if (bFirst)
						{
							Seen.Add(FIntPoint(Request.ChunkCoord.X * N + X, Request.ChunkCoord.Y * N + Y));
							++Out.Columns;
						}
						// The lowest ground the relief can make here, less two voxels so the density's ramp at that ground is not compared
						const float LowestGround = Height - Amplitude * (1.0f - Request.Relief3D.Bias) - 2.0f * VoxelSize;
						for (int32 Z = 0; Z < N; ++Z)
						{
							const float WorldZ = VoxelZ(Request, Z);
							const int32 Index = X + Y * N + Z * N * N;
							// Under the lowest ground, and solid to the full density with no caves (the same chunk without them), so the
							// carve is the only thing that can open the voxel
							if (WorldZ >= LowestGround || NoCaves[Index].Density < 255)
							{
								continue;
							}
							const float Carve = FVoxelCaveQuery::SampleCaveDensityAt(FVector(WorldX, WorldY, WorldZ), Height, VoxelSize, 0,
								Request.CaveConfiguration, Request.NoiseParams.Seed, false, bPassRelief ? Amplitude : 0.0f, bPassRelief ? Relief : nullptr);
							// The generator's rule: the carve takes Carve * 255 off the density, and a voxel under the threshold is air
							const uint8 ViewDensity = static_cast<uint8>(FMath::Clamp(255.0f - Carve * 255.0f, 0.0f, 255.0f));
							const bool bView = ViewDensity < VOXEL_SURFACE_THRESHOLD;
							const bool bGenerated = Voxels[Index].Density < VOXEL_SURFACE_THRESHOLD;
							++Out.Compared;
							Out.GeneratedCave += bGenerated ? 1 : 0;
							Out.ViewCave += bView ? 1 : 0;
							Out.Disagree += bView != bGenerated ? 1 : 0;
						}
					}
				}
			}, 4);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRelief3DCaveViewMatchesGenerationTest,
	"VoxelWorlds.Generation.Relief3D.CaveViewMatchesGeneration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRelief3DCaveViewMatchesGenerationTest::RunTest(const FString& Parameters)
{
	using namespace VoxelRelief3DTest;
	namespace Requests = VoxelGenerationTestRequests;
	// The caves parity request (caves on, every layer opening at 16 voxels with no fade) over the relief plane's relief at the
	// settings' defaults: amplitude 1800, wavelength 3300, the slope weight on with its floor at 0.5 (D231)
	Requests::FHeldRequest Held = Requests::MakePlaneCaves();
	if (!Held.Request.CaveConfiguration)
	{
		AddError(TEXT("the caves request carries no cave configuration"));
		return false;
	}
	for (FCaveLayerConfig& Layer : Held.Request.CaveConfiguration->CaveLayers)
	{
		Layer.MinDepth = 16.0f;
		Layer.DepthFadeWidth = 0.0f;
	}
	FVoxelRelief3DParams Relief = Requests::MakeReliefPlane().Relief3D;
	Relief.bSlopeWeight = true;
	Relief.MinSlopeWeight = 0.5f;
	Held.Request.Relief3D = Relief;
	Held.Request.bSlopeCorrectedDensity = true;

	FVoxelCPUNoiseGenerator Generator;
	Generator.Initialize();
	FCaveViewCounts View;
	// The control: today's call (no amplitude, no relief) reads the vertical depth, so on a relief column it disagrees with the chunk
	FCaveViewCounts Control;
	const bool bViewGenerated = CountCaveViewAgreement(Generator, Held.Request, true, View);
	const bool bControlGenerated = CountCaveViewAgreement(Generator, Held.Request, false, Control);
	Generator.Shutdown();
	AddInfo(FString::Printf(TEXT("%d relief columns, %lld voxels compared under the lowest ground: the chunks carved %lld, the view (relief passed) %lld, %lld disagreements; the view without the relief %lld, %lld disagreements"),
		View.Columns, View.Compared, View.GeneratedCave, View.ViewCave, View.Disagree, Control.ViewCave, Control.Disagree));
	TestTrue(TEXT("generation succeeds"), bViewGenerated && bControlGenerated);
	TestTrue(FString::Printf(TEXT("at least 50 relief columns compared (%d)"), View.Columns), View.Columns >= 50);
	TestTrue(FString::Printf(TEXT("voxels were compared (%lld)"), View.Compared), View.Compared > 0);
	TestTrue(FString::Printf(TEXT("the chunks carved caves in the compared voxels (%lld): a comparison with no cave proves nothing"), View.GeneratedCave), View.GeneratedCave >= 200);
	TestEqual(TEXT("the view agrees with the chunks at every compared voxel"), View.Disagree, static_cast<int64>(0));
	TestTrue(FString::Printf(TEXT("the control: the view without the relief disagrees with the chunks (%lld), so the test sees the defect"), Control.Disagree), Control.Disagree > 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
